/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_wordcards_audio.c -- word-cards pronunciation, see
 * muse_wordcards_audio.h.
 *
 * The fetch is one HTTP GET per word against the reply TTS's /tts
 * URL (muse_tts_url_for_text, with word=1 appended): the bridge
 * answers a word=1 request from its word-audio cache on disk in the
 * word voice (en-US-AriaNeural, -10%), so no Azure synthesis happens
 * for a flip and no Chinese reply voice ever reads an English word. The playback is minimp3 from the cached bytes, the same
 * decode shape as muse_audio_play.c (ID3 skip, stereo mix-down,
 * linear resample to 16 kHz) but from memory instead of HTTP, so a
 * flip plays at once with no network in the path.
 *
 * Both tasks keep their stacks and decode buffers in PSRAM: a 12 KB
 * stack does not fit internal RAM on the 185B (largest free block was
 * 9 KB), the same reason muse_tts.c gives its worker a PSRAM stack.
 */
#include "muse_wordcards_audio.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "minimp3.h"

#include "muse_audio.h"
#include "muse_quiz.h"
#include "muse_tts.h"

static const char *TAG = "muse.wordcards_audio";

/* The reply path owns the connection (muse_tts_fetch_raw); only the timeout
 * for one word request lives here. */
#define WC_HTTP_TIMEOUT_MS 8000
#define WC_TASK_STACK 12288
/* The playback task needs more than the fetch task: measured on the 185B it
 * overflowed 12288 (panic: "A stack overflow in task muse_wc_play") while
 * decoding + resampling + muse_audio_write ran. 24 KB still fits PSRAM
 * comfortably and leaves headroom for a deeper codec call path; the
 * high-water mark logged at the end of each playback is the number to tune
 * against, not this guess. */
#define WC_PLAY_STACK 24576
#define WC_TASK_PRIO 4

/* Trailing-silence trim. Azure pads a one-word MP3 to a fixed length: a
 * 11232-byte file is 1.872 s for ~0.5 s of speech, the rest silence. The
 * playback used to spend that tail in the task, holding the speaker and
 * the word's slot, so the next flip found a busy task and (before this
 * change) made the LVGL thread wait for it. Stop writing once the tail
 * has been silent this long. Silence inside a word is shorter, and the
 * trim only arms after the word has actually spoken. */
#define WC_SPEECH_PEAK     300      /* below this peak counts as silence */
#define WC_SPEECH_MIN_MS   200u     /* audible this long before trimming */
#define WC_TAIL_SILENCE_MS 200u     /* silent this long: the word is done */

/* A TLS client costs tens of KB of internal RAM (mbedTLS buffers) and the
 * LVGL renderer draws from the same pool. On 2026-11-11 a prefetch that
 * started while the chat session was reconnecting dropped the board into
 * `Guru Meditation (StoreProhibited)` inside lv_draw_sw_mask: internal heap
 * was down to 10 KB free / 4 KB largest, so the mask buffer came back NULL.
 * Below this much largest-free internal RAM the prefetch is skipped and the
 * cards stay silent -- a quiet card beats a crash.
 *
 * 16 KB was a guess (the crash case measured 4 KB largest). 2026-11-12, with
 * IDF 6.0.3, this board sits at 7.68 KB largest after boot and ~5 KB once Link
 * is connected (1.5.2d on 6.0.1 ran at 12.3 KB), so 16 KB refused every
 * prefetch and every word and quiz card went silent -- chat replies were
 * unaffected, which made it look like a server problem. Measured with the guard
 * off: a TLS client opens and whole sets play fine at that ~5 KB, no crash over
 * a full session (mbedTLS buffers come from PSRAM, so the client's internal
 * share is small). The floor now sits between the two measured points: 4.5 KB
 * refuses only below the 4 KB largest that crashed the renderer on 2026-11-11,
 * and lets the prefetch through at the ~5 KB this board actually runs at. */
#define WC_MIN_INTERNAL_FOR_TLS 4608u

/* Worst-case word playback: the 32 KB slot cap at the ~48 kbps the
 * word MP3s are encoded at is ~5.5 s (a typical 11 KB word is
 * ~1.9 s). The prefetch waits this long for a playback in flight
 * before giving up the round instead of overwriting the slot being
 * decoded (see fetch_task). */
#define WC_PLAY_MAX_WAIT_MS 6000u

/* PSRAM slots: one per word of the current set. Allocated on the
 * first prefetch and kept: a round reuses them, a restart refills
 * them. 32 KB each is the MUSE_WORDCARDS_MAX_MP3_BYTES cap. */
static uint8_t *s_slot[MUSE_WORDCARDS_WORDS];
static size_t s_slot_len[MUSE_WORDCARDS_WORDS];

/* The quiz's own pool (5 slots, one per question): separate from the
 * word cards' pool, so a quiz round can never overwrite a word-cards
 * round's bytes or the other way round -- the two pages share the
 * fetch task and the TLS client, but never a byte. */
static uint8_t *s_quiz_slot[MUSE_QUIZ_QUESTIONS];
static size_t s_quiz_slot_len[MUSE_QUIZ_QUESTIONS];

static TaskHandle_t s_fetch_task;
static volatile bool s_fetch_abort;
static volatile uint32_t s_fetch_gen;
/* A prefetch asked for while an older one is still running: the old
 * task is told to stop, and this one starts when it exits. The list
 * is copied by value -- its word strings are static table strings
 * and its pools are static, so the copy stays valid. */
static muse_wc_fetch_list_t s_fetch_wanted_list;
static bool s_fetch_wanted;

static TaskHandle_t s_play_task;
static volatile bool s_play_abort;
/* Set only by muse_wordcards_audio_stop(): the running playback and
 * any word queued behind it are both cancelled. Kept separate from
 * s_play_abort because play_request() also sets s_play_abort when it
 * queues a word behind a running one (supersede) -- gating the
 * queued start on s_play_abort would break fast-flip queueing. A
 * fresh play_request() clears it again. */
static volatile bool s_play_stopped;
/* A word asked for while another is still playing: the running task is
 * told to stop, and this one starts as it exits. Queued here instead of
 * waited for, because the caller is the LVGL thread (see
 * muse_wordcards_audio_play). The kind tag says which game's cache to
 * re-check when the running task exits (a restart meanwhile must drop
 * the queued word, not play it for the new round). */
typedef enum {
    WC_PLAY_WORDCARDS = 0,
    WC_PLAY_QUIZ,
} wc_play_kind_t;
static wc_play_kind_t s_play_wanted_kind;
static muse_wordcards_t *s_play_wanted_wc;
static muse_quiz_t *s_play_wanted_quiz;
static int s_play_wanted_idx = -1;

/* Decode state, PSRAM like muse_audio_play.c (6.7 KB decoder, touched
 * only by the decode path). */
static mp3dec_t *s_dec;
static int16_t *s_pcm;
static int16_t *s_pcm16;

typedef struct {
    uint32_t step; /* Q16 input samples per output sample */
    uint32_t pos;
    int16_t prev;
} wc_rs_t;

static void rs_init(wc_rs_t *r, int in_rate, int out_rate)
{
    r->step = (uint32_t)(((uint64_t)in_rate << 16) / out_rate);
    r->pos = 0;
    r->prev = 0;
}

static size_t rs_resample(wc_rs_t *r, const int16_t *in, size_t n,
                          int16_t *out)
{
    size_t o = 0;
    if (!n) {
        return 0;
    }
    while ((r->pos >> 16) < n) {
        size_t i = r->pos >> 16;
        int32_t a = i ? in[i - 1] : r->prev;
        int32_t b = in[i];
        out[o++] = (int16_t)(a + (int32_t)(((int64_t)(b - a) *
                                            (int64_t)(r->pos & 0xffff)) >> 16));
        r->pos += r->step;
    }
    r->pos -= (uint32_t)n << 16;
    r->prev = in[n - 1];
    return o;
}

/* An ID3v2 tag ahead of the audio would be read as a frame; the
 * bundled minimp3 has no ID3 handling. Same helper as
 * muse_audio_play.c. Returns how many bytes to drop. */
static size_t id3_len(const uint8_t *p, size_t n)
{
    if (n < 10 || memcmp(p, "ID3", 3) != 0) {
        return 0;
    }
    size_t sz = ((size_t)(p[6] & 0x7f) << 21) |
                ((size_t)(p[7] & 0x7f) << 14) |
                ((size_t)(p[8] & 0x7f) << 7) | (size_t)(p[9] & 0x7f);
    return 10 + sz + ((p[5] & 0x10) ? 10 : 0);
}

static bool ensure_slots(uint8_t **slots, int count)
{
    /* One slot per word: a 4-word set uses 4 x 32 KB, the merged
     * animal set 8 x 32 KB, the quiz 5 x 32 KB, instead of always
     * reserving the whole pool. */
    for (int i = 0; i < count; i++) {
        if (!slots[i]) {
            slots[i] = (uint8_t *)heap_caps_malloc(
                MUSE_WORDCARDS_MAX_MP3_BYTES, MALLOC_CAP_SPIRAM);
            if (!slots[i]) {
                ESP_LOGE(TAG, "no PSRAM for the word-audio cache");
                return false;
            }
        }
    }
    return true;
}

static bool ensure_decode_buffers(void)
{
    if (s_dec && s_pcm && s_pcm16) {
        return true;
    }
    s_dec = (mp3dec_t *)heap_caps_malloc(sizeof(mp3dec_t), MALLOC_CAP_SPIRAM);
    s_pcm = (int16_t *)heap_caps_malloc(
        MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    s_pcm16 = (int16_t *)heap_caps_malloc(
        MINIMP3_MAX_SAMPLES_PER_FRAME * 2 * sizeof(int16_t),
        MALLOC_CAP_SPIRAM);
    if (!s_dec || !s_pcm || !s_pcm16) {
        free(s_dec);
        s_dec = NULL;
        free(s_pcm);
        s_pcm = NULL;
        free(s_pcm16);
        s_pcm16 = NULL;
        ESP_LOGE(TAG, "no PSRAM for the decode buffers");
        return false;
    }
    return true;
}

/* --- prefetch ----------------------------------------------------- */

/* One fetch's write target, set by the task before each GET. The sink runs on
 * the HTTP client's task, but only this fetch task starts a fetch, so there is
 * no concurrent writer. `s_fetch_slots` is the current list's pool (word cards
 * or quiz). */
static int s_fetch_idx;
static uint8_t **s_fetch_slots;
static size_t s_fetch_len;
static bool s_fetch_overflow;

static void raw_sink(const uint8_t *data, size_t len, void *ctx)
{
    (void)ctx;
    if (s_fetch_abort) {
        return; /* drained, not stored */
    }
    size_t room = MUSE_WORDCARDS_MAX_MP3_BYTES - s_fetch_len;
    size_t take = len < room ? len : room;
    if (take) {
        memcpy(s_fetch_slots[s_fetch_idx] + s_fetch_len, data, take);
        s_fetch_len += take;
    }
    if (len > take) {
        s_fetch_overflow = true; /* file bigger than the cap: reject it */
    }
}

/* One GET on the connection the reply path owns. Returns 1 = cached READY,
 * 0 = failed (mark FAILED), -1 = transport failure (mark FAILED and abandon the
 * rest of the list). One retry: a kept-alive socket the server closed while it
 * was idle fails exactly like a real outage, and that retry is the difference
 * between a silent word and a word -- muse_tts_fetch_raw drops the socket on
 * failure, so the retry starts from a new one. */
static int fetch_one(const muse_wc_fetch_list_t *list, int idx,
                     uint32_t gen)
{
    char url[512];
    if (!muse_tts_url_for_text(list->en[idx], url, sizeof(url))) {
        return 0; /* no speech service configured */
    }
    int r = -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        s_fetch_idx = idx;
        s_fetch_slots = list->slots;
        s_fetch_len = 0;
        s_fetch_overflow = false;
        r = muse_tts_fetch_raw(url, WC_HTTP_TIMEOUT_MS, raw_sink, NULL);
        if (s_fetch_abort || gen != list->cur_gen(list->ctx)) {
            return 0; /* superseded: the bookkeeping ignores the mark */
        }
        if (r == -2) {
            /* Refused, not failed (N3): the reply fetch or the prewarm
             * probe holds the shared connection right now. Retry an
             * instant later would pay the same refusal, so fail only
             * this word -- never the rest of the list, and never the
             * whole-batch "host unreachable" branch below. */
            ESP_LOGW(TAG, "word %s: connection busy (reply/probe), word only",
                     list->en[idx]);
            return 0;
        }
        if (r != -1) {
            break;
        }
    }
    if (r == -1) {
        ESP_LOGW(TAG, "word %s: fetch failed (see muse.tts)", list->en[idx]);
        return -1;
    }
    if (r == 0) {
        ESP_LOGW(TAG, "word %s: endpoint did not answer 200", list->en[idx]);
        return 0;
    }
    if (s_fetch_overflow ||
        !muse_wordcards_mp3_ok(list->slots[idx], s_fetch_len)) {
        ESP_LOGW(TAG, "word %s: bad MP3 payload (%u bytes)",
                 list->en[idx], (unsigned)s_fetch_len);
        return 0;
    }
    list->lens[idx] = s_fetch_len;
    list->mark_ready(list->ctx, idx, gen, s_fetch_len);
    ESP_LOGI(TAG, "word %s: cached %u bytes", list->en[idx],
             (unsigned)s_fetch_len);
    return 1;
}
typedef struct {
    muse_wc_fetch_list_t list;
    uint32_t gen;
} fetch_req_t;

/* The task's only exit: clear the handle, then start a prefetch that
 * was asked for while this one was running (a restart during a slow
 * fetch). Starting it here, rather than in the caller, is what keeps
 * a restart from stranding the new generation with FETCHING marks and
 * no task to resolve them. */
static void fetch_task_exit(void)
{
    s_fetch_task = NULL;
    if (s_fetch_wanted) {
        muse_wc_fetch_list_t list = s_fetch_wanted_list;
        s_fetch_wanted = false;
        muse_wordcards_audio_prefetch_list(&list);
    }
    vTaskDeleteWithCaps(NULL);
}

/* Fail every word of `list` that is not READY yet: the single-fetch
 * tail (below) and the playback-abandon exit share it. A word left
 * FETCHING with no task to resolve it can never be retried by a tap
 * (the retry functions only accept FAILED), so the tail exists to
 * make sure a superseded prefetch leaves nothing dangling -- READY
 * words keep their bytes, and a stale generation ignores the marks
 * itself. */
static void fail_unready_words(const muse_wc_fetch_list_t *list,
                               uint32_t gen)
{
    for (int i = 0; i < list->count; i++) {
        if (!list->is_ready(list->ctx, i)) {
            list->mark_failed(list->ctx, i, gen);
        }
    }
}

static void fetch_task(void *arg)
{
    fetch_req_t *req = (fetch_req_t *)arg;
    muse_wc_fetch_list_t list = req->list;
    uint32_t gen = req->gen;
    free(req);
    const int words = list.count;
    /* A tap retry narrows the list to one slot (2026-11-17 fix,
     * option ②): `single` with an out-of-range slot falls back to
     * the whole list rather than fetching nothing. */
    const bool single = list.single && list.single_slot >= 0 &&
                        list.single_slot < words;
    const int lo = single ? list.single_slot : 0;
    const int hi = single ? list.single_slot + 1 : words;
    if (words == 0) {
        fetch_task_exit();
        return;
    }
    if (!ensure_slots(list.slots, words)) {
        /* READY slots keep their bytes (the cache_begin invariant):
         * only slots that are not READY yet are failed. */
        for (int i = 0; i < words; i++) {
            if (!list.is_ready(list.ctx, i)) {
                list.mark_failed(list.ctx, i, gen);
            }
        }
        fetch_task_exit();
        return;
    }
    /* Refuse to open a TLS client when the internal pool cannot spare the
     * buffers: this is the same pool the renderer allocates its masks and
     * layers from (see WC_MIN_INTERNAL_FOR_TLS). */
    size_t largest_int = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (largest_int < WC_MIN_INTERNAL_FOR_TLS) {
        size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        ESP_LOGW(TAG, "prefetch skipped: internal %u B free, largest %u B (floor %u)",
                 (unsigned)free_int, (unsigned)largest_int,
                 (unsigned)WC_MIN_INTERNAL_FOR_TLS);
        for (int i = 0; i < words; i++) {
            if (!list.is_ready(list.ctx, i)) {
                list.mark_failed(list.ctx, i, gen);
            }
        }
        /* M-17: a single-word retry died at the RAM floor without ever
         * reaching the network -- hand its retry back, but only for
         * the current generation (a stale fetch refunds nothing).
         * The word stays FAILED, so the next tap can retry it; the
         * whole-list case never spent a retry, so there is nothing
         * to refund. The ensure_slots branch above does not refund:
         * that failure means the slot pool itself is gone, not a
         * transient RAM dip. */
        if (single && gen == list.cur_gen(list.ctx) &&
            list.refund_retry) {
            list.refund_retry(list.ctx);
        }
        fetch_task_exit();
        return;
    }
    /* A playback in flight owns a slot's bytes: wait for it to finish
     * rather than overwrite audio being decoded. A word is not "~1 s":
     * the 32 KB slot cap is ~5.5 s at ~48 kbps, so wait out a whole
     * word (WC_PLAY_MAX_WAIT_MS). If it is still running after that,
     * give up this round instead of writing over the slot. Both modes
     * run the same tail as the normal exit below: a word left FETCHING
     * with no task to resolve it can never be retried by a tap, so
     * giving up silently left the user with a dead card until the set
     * was re-entered (S1, 2026-11-17). READY words keep their bytes
     * either way. */
    for (int i = 0; i < (int)(WC_PLAY_MAX_WAIT_MS / 100) &&
                    s_play_task && !s_fetch_abort;
         i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (s_play_task && !s_fetch_abort) {
        ESP_LOGW(TAG, "prefetch abandoned: playback still running");
        /* S1 (2026-11-17): the same tail as the normal exit below.
         * Failing only the retried slot left the other words a
         * superseded prefetch had marked FETCHING dangling, with no
         * task to resolve them -- and the whole-list case had the
         * same dead card until the set was re-entered. */
        fail_unready_words(&list, gen);
        fetch_task_exit();
        return;
    }
    /* A single-word retry re-marks only its own word FETCHING (the
     * caller did that through the retry function); a whole-list
     * mark_begin here would re-mark the other FAILED words FETCHING
     * with no task to resolve them. */
    if (!single) {
        list.mark_begin(list.ctx);
    }
    for (int i = lo; i < hi; i++) {
        if (s_fetch_abort || gen != list.cur_gen(list.ctx)) {
            break;
        }
        if (list.is_ready(list.ctx, i)) {
            continue; /* already in PSRAM for this generation */
        }
        int r = fetch_one(&list, i, gen);
        if (r == 0) {
            list.mark_failed(list.ctx, i, gen);
        } else if (r < 0) {
            /* Transport failure: the host is unreachable, so the rest
             * of the list would fail the same way -- mark them FAILED
             * now instead of paying more timeouts. Words past i were
             * never visited and may already be READY for this
             * generation (cache_begin keeps them); only fail the ones
             * that are not READY. */
            list.mark_failed(list.ctx, i, gen);
            for (int j = i + 1; j < hi; j++) {
                if (!list.is_ready(list.ctx, j)) {
                    list.mark_failed(list.ctx, j, gen);
                }
            }
            break;
        }
    }
    if (single) {
        /* The single fetch superseded a whole-list prefetch: the words
         * that prefetch left FETCHING (visited by neither task) must
         * not wait on a fetch that will never come. Fail them so a
         * later tap can retry them, or re-entry re-fetches the set;
         * READY words keep their bytes. A stale generation ignores
         * the marks itself. */
        fail_unready_words(&list, gen);
    }
    /* Only a fetch that stopped mid-body leaves unread bytes on the socket --
     * the reply path must not inherit those. A clean batch leaves the
     * connection warm for the next reply, which is the point of sharing it;
     * muse_tts retires it itself after TTS_IDLE_DROP_US. */
    if (s_fetch_abort || gen != list.cur_gen(list.ctx)) {
        muse_tts_release_client();
    }
    fetch_task_exit();
    return;
}

static void start_fetch(const muse_wc_fetch_list_t *list)
{
    fetch_req_t *req = (fetch_req_t *)calloc(1, sizeof(*req));
    if (!req) {
        return;
    }
    req->list = *list;
    req->gen = list->cur_gen(list->ctx);
    s_fetch_abort = false;
    if (xTaskCreatePinnedToCoreWithCaps(fetch_task, "muse_wc_fetch", WC_TASK_STACK,
                                        req, WC_TASK_PRIO, &s_fetch_task, 0,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        free(req);
        s_fetch_task = NULL;
        ESP_LOGW(TAG, "no task for word-audio prefetch");
    }
}

void muse_wordcards_audio_prefetch_list(const muse_wc_fetch_list_t *list)
{
    if (!list || list->count <= 0) {
        return;
    }
    if (s_fetch_task) {
        /* A fetch for the old generation is still running (a restart
         * during a slow fetch): remember to start this one when it
         * exits -- fetch_task_exit() picks it up. The old task may
         * have exited between the check and the flag, so check again:
         * if it is already gone, start now instead of waiting for an
         * exit that already happened. */
        s_fetch_wanted_list = *list;
        s_fetch_wanted = true;
        if (!list->single) {
            /* Whole-list prefetch supersedes the running fetch: ask
             * it to stop. A tap retry (single) only queues behind
             * the running fetch (S2, 2026-11-17): aborting for it
             * released the shared TLS client on exit, so the next
             * single fetch paid a fresh cold handshake -- rapid taps
             * degenerated into ~8 s of serial cold fetches with the
             * middle taps silent. Queued, the running fetch finishes
             * warm and the single starts on the warm connection. */
            s_fetch_abort = true;
        }
        if (!s_fetch_task && s_fetch_wanted) {
            s_fetch_wanted = false;
            start_fetch(list);
        }
        return;
    }
    start_fetch(list);
}

/* --- list builders: the word cards' set, and the quiz's round ---- */

static void wc_mark_begin(void *ctx)
{
    muse_wordcards_cache_begin((muse_wordcards_t *)ctx);
}

static void wc_mark_ready(void *ctx, int slot, uint32_t gen, size_t bytes)
{
    muse_wordcards_cache_ready((muse_wordcards_t *)ctx, slot, gen, bytes);
}

static void wc_mark_failed(void *ctx, int slot, uint32_t gen)
{
    muse_wordcards_cache_failed((muse_wordcards_t *)ctx, slot, gen);
}

static bool wc_is_ready(void *ctx, int slot)
{
    return muse_wordcards_cache_is_ready((muse_wordcards_t *)ctx, slot);
}

static uint32_t wc_cur_gen(void *ctx)
{
    return ((muse_wordcards_t *)ctx)->set_gen;
}

static void wc_refund_retry(void *ctx)
{
    muse_wordcards_refund_retry((muse_wordcards_t *)ctx);
}

static void quiz_mark_begin(void *ctx)
{
    muse_quiz_cache_begin((muse_quiz_t *)ctx);
}

static void quiz_mark_ready(void *ctx, int slot, uint32_t gen, size_t bytes)
{
    muse_quiz_cache_ready((muse_quiz_t *)ctx, slot, gen, bytes);
}

static void quiz_mark_failed(void *ctx, int slot, uint32_t gen)
{
    muse_quiz_cache_failed((muse_quiz_t *)ctx, slot, gen);
}

static bool quiz_is_ready(void *ctx, int slot)
{
    return muse_quiz_cache_is_ready((muse_quiz_t *)ctx, slot);
}

static uint32_t quiz_cur_gen(void *ctx)
{
    return ((muse_quiz_t *)ctx)->quiz_gen;
}

static void quiz_refund_retry(void *ctx)
{
    muse_quiz_refund_retry((muse_quiz_t *)ctx);
}

static void wc_list_for(muse_wordcards_t *g, muse_wc_fetch_list_t *list)
{
    list->count = muse_wordcards_set_words(g->set);
    for (int i = 0; i < list->count; i++) {
        list->en[i] = MUSE_WORDCARDS_SETS_TABLE[g->set].words[i].en;
    }
    list->slots = s_slot;
    list->lens = s_slot_len;
    list->mark_begin = wc_mark_begin;
    list->mark_ready = wc_mark_ready;
    list->mark_failed = wc_mark_failed;
    list->is_ready = wc_is_ready;
    list->cur_gen = wc_cur_gen;
    list->refund_retry = wc_refund_retry;
    list->ctx = g;
}

void muse_wordcards_audio_prefetch(muse_wordcards_t *g)
{
    if (!g) {
        return;
    }
    muse_wc_fetch_list_t list = {0};
    wc_list_for(g, &list);
    muse_wordcards_audio_prefetch_list(&list);
}

bool muse_wordcards_audio_fetch_one(muse_wordcards_t *g, int i)
{
    if (!g || i < 0 || i >= muse_wordcards_set_words(g->set)) {
        return false;
    }
    muse_wc_fetch_list_t list = {0};
    wc_list_for(g, &list);
    list.single = true;
    list.single_slot = i;
    muse_wordcards_audio_prefetch_list(&list);
    return s_fetch_task != NULL || s_fetch_wanted;
}

static void quiz_list_for(muse_quiz_t *g, muse_wc_fetch_list_t *list)
{
    /* One slot per question, in question order: slot i is question
     * i's answer word. */
    list->count = MUSE_QUIZ_QUESTIONS;
    for (int i = 0; i < list->count; i++) {
        list->en[i] = g->questions[i].answer
                         ? g->questions[i].answer->en
                         : "";
    }
    list->slots = s_quiz_slot;
    list->lens = s_quiz_slot_len;
    list->mark_begin = quiz_mark_begin;
    list->mark_ready = quiz_mark_ready;
    list->mark_failed = quiz_mark_failed;
    list->is_ready = quiz_is_ready;
    list->cur_gen = quiz_cur_gen;
    list->refund_retry = quiz_refund_retry;
    list->ctx = g;
}

void muse_wordcards_audio_prefetch_quiz(muse_quiz_t *g)
{
    if (!g) {
        return;
    }
    muse_wc_fetch_list_t list = {0};
    quiz_list_for(g, &list);
    muse_wordcards_audio_prefetch_list(&list);
}

bool muse_wordcards_audio_fetch_one_quiz(muse_quiz_t *g, int i)
{
    if (!g || i < 0 || i >= MUSE_QUIZ_QUESTIONS) {
        return false;
    }
    muse_wc_fetch_list_t list = {0};
    quiz_list_for(g, &list);
    list.single = true;
    list.single_slot = i;
    muse_wordcards_audio_prefetch_list(&list);
    return s_fetch_task != NULL || s_fetch_wanted;
}

bool muse_wordcards_audio_single_ok_now(void)
{
    /* The two conditions a single tap-retry cannot survive having spent
     * (N2/N3, 2026-11-21 review): the internal-RAM floor the fetch task
     * itself enforces (a task started below the floor skips, fails the
     * word FAILED and the one-shot retry mark is gone), and a shared
     * connection owned by the reply fetch or the prewarm probe (the raw
     * fetch refuses). Checking here lets the retry paths leave the mark
     * intact for the next tap instead of burning it on a certainty.
     * The refund in fetch_task's memory-gate branch (M-17) is the
     * backstop for the race between this check and the task start:
     * RAM can dip below the floor after the tap passed the check. */
    size_t largest_int = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (largest_int < WC_MIN_INTERNAL_FOR_TLS) {
        return false;
    }
    return !muse_tts_fetch_raw_blocked();
}

void muse_wordcards_audio_prefetch_abort(void)
{
    s_fetch_abort = true;
    /* Drop a prefetch queued behind the running one as well: it was
     * asked for by the page being left (or the set being changed),
     * and fetch_task_exit() would otherwise start it after this task
     * exits. A fetch asked for after this call re-queues itself
     * through muse_wordcards_audio_prefetch_list(). */
    s_fetch_wanted = false;
}

/* --- playback ----------------------------------------------------- */

typedef struct {
    size_t len;
    const uint8_t *slot; /* the PSRAM bytes (word-cards or quiz pool) */
    const char *en;   /* the word, for the log only (static table string) */
} play_req_t;

bool muse_wordcards_audio_play(muse_wordcards_t *g, int i);
bool muse_wordcards_audio_play_quiz(muse_quiz_t *g, int i);

/* Forward: play_task_exit() starts a queued word through this, not
 * through the public play entry points (see there). */
static bool start_play_task(wc_play_kind_t kind, muse_wordcards_t *wc,
                            muse_quiz_t *quiz, int idx);

/* The task's only exit: clear the handle, then start a word that was asked
 * for while this one was playing (a fast second flip), then delete. The
 * queued start must happen AFTER the handle is cleared, or the new call
 * sees a busy task and queues itself again. */
static void play_task_exit(void)
{
    s_play_task = NULL;
    /* Start a word queued behind this one -- unless stop() cancelled
     * it (leaving the page). The stop flag, not s_play_abort, is the
     * test: queueing a word also sets s_play_abort, so that flag
     * cannot tell "superseded" from "stopped". The queued entries are
     * taken and cleared first, so a dropped word can never start on
     * a later exit. The start goes through start_play_task()
     * directly, not the public play entry points, so a stop() landing
     * between this check and the start is still caught by
     * start_play_task()'s own check instead of being cleared again
     * by play_request(). The READY re-check is kept: a restart
     * meanwhile may have failed or replaced the slot. */
    if (s_play_wanted_idx >= 0) {
        wc_play_kind_t kind = s_play_wanted_kind;
        muse_wordcards_t *wc = s_play_wanted_wc;
        muse_quiz_t *quiz = s_play_wanted_quiz;
        int idx = s_play_wanted_idx;
        s_play_wanted_wc = NULL;
        s_play_wanted_quiz = NULL;
        s_play_wanted_idx = -1;
        if (!s_play_stopped) {
            if (kind == WC_PLAY_QUIZ) {
                if (quiz && muse_quiz_cache_is_ready(quiz, idx)) {
                    (void)start_play_task(kind, wc, quiz, idx);
                }
            } else {
                if (wc && muse_wordcards_cache_is_ready(wc, idx)) {
                    (void)start_play_task(kind, wc, quiz, idx);
                }
            }
        }
    }
    vTaskDeleteWithCaps(NULL);
}

static void play_task(void *arg)
{
    play_req_t *req = (play_req_t *)arg;
    size_t len = req->len;
    const char *en = req->en;
    const uint8_t *slot = req->slot;
    free(req);
    ESP_LOGI(TAG, "play %s: %u bytes (stack %u left at start)",
             en, (unsigned)len,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    muse_audio_power(true); /* left open: the voice task owns closing */
    if (!ensure_decode_buffers()) {
        play_task_exit();
        return;
    }
    /* The slot belongs to the current round; copy the length, not the
     * pointer, into this task -- the bytes stay put until the next
     * prefetch, which waits up to WC_PLAY_MAX_WAIT_MS for this task
     * and abandons its round rather than overwrite a slot still
     * being decoded. */
    mp3dec_init(s_dec);
    uint8_t *p = (uint8_t *)slot;
    size_t n = len;
    size_t drop = id3_len(p, n);
    if (drop && drop < n) {
        p += drop;
        n -= drop;
    }
    /* Initialised at declaration, not left to rs_init(): gcc cannot prove the
     * first rs_resample() comes after it and -Werror=maybe-uninitialized
     * rejects the build. A 1:1 step is also the safe default -- a zero step
     * would spin rs_resample() forever if it ever ran uninitialised. */
    wc_rs_t rs = {.step = 1u << 16, .pos = 0, .prev = 0};
    int in_rate = 0;
    size_t off = 0;
    mp3dec_frame_info_t info;
    uint32_t spoke_ms = 0;
    uint32_t silent_ms = 0;
    while (n - off > 0 && !s_play_abort) {
        int samples =
            mp3dec_decode_frame(s_dec, p + off, n - off, s_pcm, &info);
        if (!info.frame_bytes) {
            break;
        }
        off += info.frame_bytes;
        if (!samples) {
            continue;
        }
        if (info.channels == 2) {
            for (int k = 0; k < samples; k++) {
                s_pcm[k] =
                    (int16_t)((s_pcm[2 * k] + s_pcm[2 * k + 1]) / 2);
            }
        }
        if (in_rate != info.hz) {
            in_rate = info.hz;
            rs_init(&rs, info.hz, MUSE_AUDIO_RATE);
        }
        size_t out_n = rs_resample(&rs, s_pcm, samples, s_pcm16);
        if (out_n && !s_play_abort) {
            muse_audio_write(s_pcm16, out_n);
            /* Trailing-silence trim (see WC_TAIL_SILENCE_MS): a silent
             * tail is not worth holding the speaker for, and the next
             * flip would have to wait for it. */
            int16_t peak = 0;
            for (size_t k = 0; k < out_n; k++) {
                int16_t v = s_pcm16[k] < 0 ? (int16_t)-s_pcm16[k] : s_pcm16[k];
                if (v > peak) {
                    peak = v;
                }
            }
            uint32_t ms = (uint32_t)((out_n * 1000u) / MUSE_AUDIO_RATE);
            if (peak > WC_SPEECH_PEAK) {
                spoke_ms += ms;
                silent_ms = 0;
            } else if (spoke_ms >= WC_SPEECH_MIN_MS) {
                silent_ms += ms;
                if (silent_ms >= WC_TAIL_SILENCE_MS) {
                    ESP_LOGI(TAG, "play %s: tail silence trimmed at %u ms",
                             en, (unsigned)(spoke_ms + silent_ms));
                    break;
                }
            }
        }
    }
    ESP_LOGI(TAG, "play %s done: stack %u left", en,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    play_task_exit();
    return;
}

/* Build the play request for one word and start its task. The slot
 * pointer is copied at request time: the bytes stay put until the next
 * prefetch, which waits up to WC_PLAY_MAX_WAIT_MS for this task and
 * abandons its round rather than overwrite a slot still being
 * decoded. */
static bool start_play_task(wc_play_kind_t kind, muse_wordcards_t *wc,
                            muse_quiz_t *quiz, int idx)
{
    play_req_t *r = (play_req_t *)calloc(1, sizeof(*r));
    if (!r) {
        return false;
    }
    if (kind == WC_PLAY_QUIZ) {
        r->slot = s_quiz_slot[idx];
        r->len = s_quiz_slot_len[idx];
        r->en = quiz->questions[idx].answer
                    ? quiz->questions[idx].answer->en
                    : "";
    } else {
        r->slot = s_slot[idx];
        r->len = s_slot_len[idx];
        r->en = MUSE_WORDCARDS_SETS_TABLE[wc->set].words[idx].en;
    }
    s_play_abort = false;
    /* Refuse a start after stop(): a stop() that landed between
     * play_task_exit()'s check and this call must still win. The
     * abort is cleared before the check on purpose -- if stop() lands
     * after the check, s_play_abort stays set and the new task exits
     * before writing any audio. A fresh play_request() clears
     * s_play_stopped first, so a later tap is unaffected. */
    if (s_play_stopped) {
        free(r);
        return false;
    }
    if (xTaskCreateWithCaps(play_task, "muse_wc_play", WC_PLAY_STACK,
                            r, WC_TASK_PRIO, &s_play_task,
                            MALLOC_CAP_SPIRAM) != pdPASS) {
        free(r);
        s_play_task = NULL;
        ESP_LOGW(TAG, "no task for word-audio playback");
        return false;
    }
    return true;
}

/* Queue-or-start, shared by both play entry points: while a word is
 * playing, the new one is queued and starts when the running task
 * exits; the race re-check starts it at once when the task already
 * exited between the check and the queue. Returns true when the word
 * will play (now or queued). */
static bool play_request(wc_play_kind_t kind, muse_wordcards_t *wc,
                         muse_quiz_t *quiz, int idx)
{
    /* A fresh play request supersedes any earlier stop(): the user
     * tapped again after leaving (or the page re-showed and replays).
     * Without this, stop()'s flag would refuse every later play. */
    s_play_stopped = false;
    if (s_play_task) {
        /* Supersede, never wait: this is called from the LVGL tick
         * (drain_pending_audio), and waiting here for the running word
         * froze the whole UI for up to a second on every fast tap. Queue
         * this one and let the running task's exit start it. The caller
         * clears its pending mark on true, so the latest tap is the one
         * that plays. */
        s_play_wanted_kind = kind;
        s_play_wanted_wc = wc;
        s_play_wanted_quiz = quiz;
        s_play_wanted_idx = idx;
        s_play_abort = true;
        if (!s_play_task && s_play_wanted_idx >= 0) {
            /* It exited between the check and the queue: start now
             * instead of waiting for an exit that already happened. */
            s_play_wanted_idx = -1;
            s_play_wanted_wc = NULL;
            s_play_wanted_quiz = NULL;
            return start_play_task(kind, wc, quiz, idx);
        }
        return true;
    }
    return start_play_task(kind, wc, quiz, idx);
}

bool muse_wordcards_audio_play(muse_wordcards_t *g, int i)
{
    if (!g || i < 0 || i >= MUSE_WORDCARDS_WORDS) {
        return false;
    }
    if (!muse_wordcards_cache_is_ready(g, i)) {
        return false;
    }
    return play_request(WC_PLAY_WORDCARDS, g, NULL, i);
}

bool muse_wordcards_audio_play_quiz(muse_quiz_t *g, int i)
{
    if (!g || i < 0 || i >= MUSE_QUIZ_QUESTIONS) {
        return false;
    }
    if (!muse_quiz_cache_is_ready(g, i)) {
        return false;
    }
    return play_request(WC_PLAY_QUIZ, NULL, g, i);
}

void muse_wordcards_audio_stop(void)
{
    s_play_abort = true;
    /* A stop is a cancellation, not a supersede: drop any word queued
     * behind the running one, or it would start on the next page
     * after this one was left (fast flip, then `<`). The running task
     * sees s_play_abort and exits; play_task_exit() and
     * start_play_task() re-check s_play_stopped, so a word queued
     * between this clear and the exit is dropped too. */
    s_play_stopped = true;
    s_play_wanted_idx = -1;
    s_play_wanted_wc = NULL;
    s_play_wanted_quiz = NULL;
}

bool muse_wordcards_audio_busy(void)
{
    return s_play_task != NULL;
}
