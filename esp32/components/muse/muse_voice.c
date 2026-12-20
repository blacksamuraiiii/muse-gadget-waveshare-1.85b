/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "muse_voice.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "muse_adpcm.h"
#include "muse_audio.h"
#include "muse_board.h"
#include "muse_chat.h"
#include "muse_input.h"
#include "muse_mem.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_wifi.h"
#if CONFIG_MUSE_RESEND_NOTES
#include "muse_resend.h"
#endif

static const char *TAG = "muse_voice";

#define MAX_SECS 15
/* Energy gate. An accidental touch on the mic icon records silence, and sending
 * it costs a round trip and gets an answer to nothing.
 *
 * The threshold is relative to the room, not a fixed number. A fixed -45 dBFS
 * was the first attempt and it let everything through: the default microphone
 * gain is 30 dB, which puts this microphone's noise floor around -50 dBFS in a
 * quiet room, so a table brushing the panel cleared the bar on its own. What
 * the gate measures instead is the pre-roll - the 320 ms captured before the
 * press, i.e. the room with no finger on it - and speech has to stand
 * GATE_MARGIN_DB above that.
 *
 * Loudness alone still cannot tell a word from a knock: a table thump is
 * briefly louder than speech. So the gate also counts how many 20 ms chunks
 * clear the threshold, and asks for GATE_VOICED_CHUNKS of them. A knock is one
 * or two; a syllable is five or more. */
#define GATE_MARGIN_DB 12.0f        /* how far above the room a chunk has to be */
#define GATE_MIN_DBFS (-45.0f)      /* ...but never easier than this, whatever the room */
#define GATE_MAX_DBFS (-20.0f)      /* ...and never harder, or a noisy room eats a quiet voice */
#define GATE_NOISE_DEFAULT (-50.0f) /* no pre-roll to measure (barge-in): assume this */
#define GATE_VOICED_CHUNKS 5        /* 100 ms above the threshold: a syllable, not a knock */
/* A whole take whose loudest sample never reached this is not speech at all: a
 * finger on the glass, the case shifting in a pocket, a table thump through the
 * shell. The chunk gate above judges each 20 ms against the room, which a quiet
 * room makes easy to pass; this one judges the take against the microphone's
 * full scale and is the last thing between "held the button by accident" and a
 * voice note in the app. Kconfig, not a constant: the right value depends on
 * this board's mic gain and how far the mouth is. */
#define MIN_PEAK_DBFS ((float)CONFIG_MUSE_VOICE_MIN_PEAK_DBFS)
#define TAIL_FRAMES (MUSE_AUDIO_RATE * 12 / 100)   /* capture lag + poll interval, stops before the release click */
#define MAX_FRAMES (MUSE_AUDIO_RATE * MAX_SECS)
/* A voice note needs a 600 ms hold and at least 500 ms of audio captured
 * while held (upstream d0a65ab, user decision 2026-11-11): presses just over
 * the old 300 ms cutoff sent accidental short notes, partly because audio
 * captured after release counted toward it. Pre-roll and the release tail
 * stay in accepted notes but don't count toward either minimum; both checks
 * measure duration, not detected speech. A 300-600 ms press shows "Hold
 * longer to talk". This replaces the 1 s hold the user set 2026-10-16 (which
 * itself replaced upstream's 3/10 s); the 3 s patch is dead, do not revive it. */
#define NOTE_MIN_HOLD_US 600000
#define CALL_TAP_US 300000   /* a tap's length; tap-to-call keeps it on boards with calls */
#define CHUNK_US (MUSE_AUDIO_CHUNK * 1000000 / MUSE_AUDIO_RATE)
#define NOTE_MIN_RECORD_FRAMES (MUSE_AUDIO_RATE / 2)   /* duration, not detected speech */
#if CONFIG_MUSE_BOARD_M5STACK_CARDPUTER_ADV || CONFIG_MUSE_BOARD_AI_PASSPORT
#define PRE_CHUNKS 6                                   /* 120 ms; a 320 ms upload burst stalls on the ADV and C3 */
#else
#define PRE_CHUNKS 16                                  /* 320 ms of audio kept from before the press */
#endif
#define PRE_CAP_CHUNKS (PRE_CHUNKS + NOTE_MIN_HOLD_US / CHUNK_US)
/* Barge-in (talk pressed while Muse is speaking) throws away this much
 * capture first: it is the speaker's own tail still sounding. Tunable per
 * board at build time (MUSE_BARGE_IN_SETTLE_MS); 200 ms is the measured
 * tail on the reference boards. */
#define SETTLE_CHUNKS (CONFIG_MUSE_BARGE_IN_SETTLE_MS * MUSE_AUDIO_RATE / 1000 / MUSE_AUDIO_CHUNK)
#define REST_BACKSTOP_MS 60000

#if CONFIG_MUSE_HATCH
/* A note recorded while Hatch is out of reach is saved in PSRAM, and goes once it's back. */
#define HOLD_NOTES 1
#else
#define HOLD_NOTES 0   /* no PSRAM: a press needs Hatch */
#endif
#if CONFIG_MUSE_RESEND_NOTES
/* Tried until Muse has it (muse_resend.h); the oldest makes room for a new one. */
#define HELD_MAX CONFIG_MUSE_RESEND_NOTES_MAX
#define HELD_BYTES ((size_t)CONFIG_MUSE_RESEND_NOTES_KB * 1024)
#define MAY_HAVE_IT "MAY HAVE SENT - SEE MUSE APP"
#else
#define HELD_MAX 4
#endif
#define HELD_TRIES 8                            /* then a saved note is dropped */
#define HELD_POLL_MS 5000                       /* resting with notes saved: check for Wi-Fi this often */
#define HELD_KEEP_US (30LL * 60 * 1000000)      /* muse_voice_notes_waiting() */
#define RETRY_MIN_US (15LL * 1000000)
#define RETRY_MAX_US (120LL * 1000000)
#define STALL_US (30LL * 1000000)               /* Hatch took none of a note this long: give up */
#define ACK_WAIT_US (30LL * 1000000)            /* asleep, waiting for the VM to have a note */

static QueueHandle_t s_queue;
static int64_t s_press_us;
static volatile bool s_monitor;
static volatile float s_monitor_db = -100.0f;
static volatile bool s_chirp;
static volatile bool s_loopback;
static volatile bool s_mp3test;

/*
 * Pre-roll: while idle the mic keeps running into this ring, so a recording
 * can start a little before the press. People start talking as they press,
 * and the power key reports the press late.
 */
typedef struct {
#if MUSE_LOW_MEM
    muse_adpcm_t start;   /* encoder state before this chunk, to decode it alone */
    uint8_t adpcm[MUSE_AUDIO_CHUNK / 2];
#else
    int16_t pcm[MUSE_AUDIO_CHUNK];
#endif
} pre_chunk_t;

static pre_chunk_t *s_pre;   /* PRE_CAP_CHUNKS: idle pre-roll plus the unsent hold */
static size_t s_pre_next, s_pre_fill;
#if MUSE_LOW_MEM
static muse_adpcm_t s_pre_enc;
#endif
static int16_t s_chunk[MUSE_AUDIO_CHUNK];
static int s_settle;

/*
 * The note being recorded (HOLD_NOTES), kept whole in case it can't go now.
 * Streaming, Hatch has had s_sent frames of it.
 */
static int16_t *s_rec;   /* MAX_FRAMES */
static size_t s_rec_n, s_sent;
static bool s_live = true;
static bool s_fail_caption;   /* the idle caption is a failed turn's */
static bool s_fail_away;      /* and Muse has been out of reach since */
static bool s_tried;     /* it went to Hatch */

typedef struct {
    int16_t *pcm;
    size_t frames;
    int64_t at_us;   /* when it was recorded */
    int tries;
} held_note_t;

static int s_held_count;
static volatile bool s_waiting;        /* muse_voice_notes_waiting() */
#if HOLD_NOTES
static held_note_t s_held[HELD_MAX];   /* oldest first */
static int64_t s_next_send_us;
static int64_t s_send_backoff_us = RETRY_MIN_US;
#endif

/* The i-th oldest pre-roll chunk, into out. */
static void pre_get(size_t i, int16_t *out)
{
    const pre_chunk_t *c = &s_pre[(s_pre_next + PRE_CAP_CHUNKS - s_pre_fill + i) % PRE_CAP_CHUNKS];
#if MUSE_LOW_MEM
    muse_adpcm_t dec = c->start;
    muse_adpcm_decode_block(&dec, c->adpcm, MUSE_AUDIO_CHUNK, out);
#else
    memcpy(out, c->pcm, sizeof(c->pcm));
#endif
}

/* Call after Muse plays anything: its own sound must not become pre-roll. */
static void pre_reset(void)
{
    s_pre_fill = 0;
    s_settle = SETTLE_CHUNKS;
}

/* The fresh chunk into the ring. */
static void pre_put(void)
{
    pre_chunk_t *c = &s_pre[s_pre_next];
#if MUSE_LOW_MEM
    c->start = s_pre_enc;
    muse_adpcm_encode_block(&s_pre_enc, s_chunk, MUSE_AUDIO_CHUNK, c->adpcm);
#else
    memcpy(c->pcm, s_chunk, sizeof(c->pcm));
#endif
    s_pre_next = (s_pre_next + 1) % PRE_CAP_CHUNKS;
    s_pre_fill = s_pre_fill < PRE_CAP_CHUNKS ? s_pre_fill + 1 : PRE_CAP_CHUNKS;
}

/* Outside a note's hold, the ring keeps only PRE_CHUNKS of pre-roll. */
static void pre_put_preroll(void)
{
    pre_put();
    if (s_pre_fill > PRE_CHUNKS) s_pre_fill = PRE_CHUNKS;
}

/* One 20 ms idle read: feeds the pre-roll ring and the settings mic meter. */
static void idle_capture(void)
{
    if (muse_audio_read(s_chunk, MUSE_AUDIO_CHUNK) != ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(20));
        return;
    }
    if (s_monitor) {
        float db = muse_audio_dbfs(s_chunk, MUSE_AUDIO_CHUNK);
        s_monitor_db = db > s_monitor_db ? db : s_monitor_db * 0.9f + db * 0.1f;
    }
    if (s_settle > 0) {
        s_settle--;
        return;
    }
    pre_put_preroll();
}

/* Non-blocking: returns true if an event of `type` arrived (others dropped). */
/* Drains the queue, true if the type was seen. A DOWN seen here is the press
 * note_held() will qualify (an interruption found while a reply plays, or a
 * press that arrived during a recording): its timestamp is the hold's start,
 * so the hold is measured from the press, not from when the task got to it. */
static bool got_event(muse_ptt_t type)
{
    muse_input_event_t ev;
    bool hit = false;
    while (xQueueReceive(s_queue, &ev, 0) == pdTRUE) {
        muse_state_poke();
        if (ev.type == MUSE_PTT_DOWN) s_press_us = ev.at_us;
        hit |= ev.type == type;
    }
    return hit;
}

/* Level stats of a recording, gathered chunk by chunk for the log. */
typedef struct {
    double acc;
    size_t frames;
    int peak, clipped;
    float floor_db;
    float loud_db;       /* loudest 20 ms chunk: what the log reports */
    float gate_db;       /* what a chunk has to beat to count as voice */
    int voiced;          /* 20 ms chunks that did */
    float tail_db[25];   /* the last 0.5 s, to see where speech ends and the release click lands */
    size_t chunks;
} rec_stats_t;

/* Speech has to stand GATE_MARGIN_DB above the room, between the two clamps. */
static float gate_thresh(float room_db)
{
    float t = room_db + GATE_MARGIN_DB;
    if (t < GATE_MIN_DBFS) {
        t = GATE_MIN_DBFS;
    }
    if (t > GATE_MAX_DBFS) {
        t = GATE_MAX_DBFS;
    }
    return t;
}

/* Adds one captured chunk (up to MUSE_AUDIO_CHUNK frames) to the stats and
 * returns its level, so the gate can count it without a second pass. */
static float keep(rec_stats_t *st, const int16_t *pcm, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        int v = abs(pcm[i]);
        st->peak = v > st->peak ? v : st->peak;
        st->clipped += v >= 32000;
        st->acc += (double)pcm[i] * pcm[i];
    }
    st->frames += n;
    if (n == MUSE_AUDIO_CHUNK) {
        float db = muse_audio_dbfs(pcm, n);
        st->floor_db = db < st->floor_db ? db : st->floor_db;
        st->loud_db = db > st->loud_db ? db : st->loud_db;
        st->tail_db[st->chunks++ % 25] = db;
        return db;
    }
    return -100.0f;
}

/* Gives Hatch what it has room for of the note being recorded. */
static void feed_live(void)
{
#if HOLD_NOTES
    if (s_live && s_sent < s_rec_n) {
        s_sent += muse_hatch_turn_audio_wait(s_rec + s_sent, s_rec_n - s_sent, 0);
    }
#endif
}

/* Streams the note being recorded from its start, then the rest as it comes. */
static void go_live(void)
{
    muse_hatch_turn_begin();
    s_live = s_tried = true;
    s_sent = 0;
    feed_live();
}

/* One chunk of speech: into the stats, and on to Hatch, by way of the kept note if there is one. */
static void take(rec_stats_t *st, const int16_t *pcm)
{
    float db = keep(st, pcm, MUSE_AUDIO_CHUNK);
    /* gate_db stays 0 while the pre-roll is being collected, so none of the
     * audio from before the press can count as voice - it is the room the
     * threshold is measured against, not evidence. */
    if (db >= st->gate_db) {
        st->voiced++;
    }
    if (!s_rec) {
        if (s_live) {
            muse_hatch_turn_audio(pcm, MUSE_AUDIO_CHUNK);
        }
        return;
    }
    memcpy(s_rec + s_rec_n, pcm, MUSE_AUDIO_CHUNK * sizeof(int16_t));
    s_rec_n += MUSE_AUDIO_CHUNK;
    feed_live();
}

/* Consume buffered audio in order, freeing ring space for new mic reads. */
static void take_pre(rec_stats_t *st, size_t chunks)
{
    while (chunks-- && s_pre_fill) {
        pre_get(0, s_chunk);
        s_pre_fill--;
        take(st, s_chunk);
    }
}

/*
 * Records an admitted note until release or MAX_SECS, starting with the
 * buffered pre-roll and hold. It streams to Hatch as it goes if it can.
 * If not, the note is kept in s_rec to send later, and streams from partway
 * if Hatch comes within reach. Returns false if Hatch failed the turn with no
 * kept note to fall back on (why says what failed). There is no start chirp:
 * anything played now would land on top of the first words.
 *
 * Admission (600 ms hold, 500 ms captured while held) already happened in
 * note_held(): this only records. The gate still measures the room over the
 * replayed pre-roll, as before -- take_pre() feeds it through take() with
 * gate_db still 0, so pre-roll never counts as voice. The replayed hold
 * does count: it is post-press speech, taken with the gate live.
 */
static bool record(char *why, size_t cap)
{
    muse_state_set_mode(MUSE_MODE_LISTENING);
    muse_state_set_progress(0);
    s_rec_n = s_sent = 0;
    s_live = s_tried = false;
    /* With a buffer to hold the take (HOLD_NOTES), the turn is opened only once
     * the gate has seen something worth sending, so a false touch uploads
     * nothing at all. Without one there is nowhere to keep the pre-roll while
     * the gate decides: stream from the first chunk as before and let the check
     * at the end of the take do the work. */
    if (!s_rec) {
        go_live();
    }
    muse_state_set_caption(s_live ? "LISTENING..." : "RECORDING...");
    bool heard = false, ok = true;
    bool gave_up = false;   /* Hatch failed this note: it's kept, and goes later */
    char text[96];
    rec_stats_t st = { .loud_db = -100.0f };

    size_t n = s_pre_fill * MUSE_AUDIO_CHUNK;
    /* Replay the pre-roll first: it is the room the threshold is measured
     * against, not evidence. Only then set the gate and replay the hold:
     * the user was speaking while holding, so it counts toward the gate
     * like live capture does -- otherwise a note whose mic dies just after
     * admission would be dropped as "not speech" despite a ring full of
     * loud audio. Without PSRAM the hold stays buffered and drains between
     * mic reads below, already past the gate, in short bursts rather than
     * stalling capture while sending the prefix. */
    take_pre(&st, MUSE_LOW_MEM ? PRE_CHUNKS : (s_pre_fill < PRE_CHUNKS ? s_pre_fill : PRE_CHUNKS));
    /* The room, measured over the pre-roll. Barge-in has none: note_held()
     * cleared the ring and settled the speaker's tail, so it assumes a quiet
     * one rather than deriving a threshold from a reply. */
    float room_db = n ? st.floor_db : GATE_NOISE_DEFAULT;
    st.gate_db = gate_thresh(room_db);
    if (!MUSE_LOW_MEM) take_pre(&st, s_pre_fill);
    ESP_LOGI(TAG, "gate: room %.1f dBFS, threshold %.1f dBFS (gain %d dB)",
             room_db, st.gate_db, muse_settings_mic_gain());
    bool released = false;
    size_t stop_at = MAX_FRAMES;
    while (n + MUSE_AUDIO_CHUNK <= stop_at) {
        if (muse_audio_read(s_chunk, MUSE_AUDIO_CHUNK) != ESP_OK) {
            break;
        }
        muse_state_set_level(muse_audio_level(s_chunk, MUSE_AUDIO_CHUNK));
#if MUSE_LOW_MEM
        if (s_pre_fill) {
            /* Keep new input behind the opening backlog until it drains. */
            pre_put();
            take_pre(&st, PRE_CHUNKS);
        } else
#endif
        {
            take(&st, s_chunk);   /* fresh PCM needs no lossy buffer round-trip */
        }
        /* Live transcript as the caption. A failure stops the streaming; the
         * kept note goes later, or without one the failure is the caption. */
        muse_hatch_ev_t ev;
        while (s_live && (ev = muse_hatch_turn_event(text, sizeof(text))) != MUSE_HATCH_EV_NONE) {
            if (ev == MUSE_HATCH_EV_HEARD && text[0]) {
                heard = true;
                muse_state_set_caption("%s", text);
            } else if (ev == MUSE_HATCH_EV_ERROR) {
                ESP_LOGW(TAG, "muse: %s", text);
                muse_hatch_turn_cancel();
                s_live = false;
                gave_up = true;
                if (!s_rec) {
                    ok = false;
                    strlcpy(why, text, cap);
                    muse_state_set_caption("%s", text);
                }
            }
        }
        n += MUSE_AUDIO_CHUNK;
        bool tick = n % (MUSE_AUDIO_CHUNK * 5) == 0;
        /* The gate, and Hatch coming within reach mid-note, are the same
         * question: is there a turn to stream yet. Opening it only once enough
         * chunks have cleared the threshold is what keeps a false touch from
         * uploading anything at all. */
        if (!s_live && !gave_up && !s_held_count && muse_hatch_ready()
            && st.voiced >= GATE_VOICED_CHUNKS) {
            ESP_LOGI(TAG, "gate open: %d chunks over %.1f dBFS, streaming the note so far",
                     st.voiced, st.gate_db);
            go_live();
        }
        muse_state_set_progress((float)n / MAX_FRAMES);
        if (!heard && ok && tick) {
            muse_state_set_caption("%s %.1fs", s_live ? "LISTENING" : "RECORDING", (double)n / MUSE_AUDIO_RATE);
        }
        /*
         * Capture runs 60-80 ms behind real time and people let go on their
         * last syllable, so keep going briefly after release.
         */
        if (!released && got_event(MUSE_PTT_UP)) {
            released = true;
            stop_at = n + TAIL_FRAMES < MAX_FRAMES ? n + TAIL_FRAMES : MAX_FRAMES;
        }
    }
    take_pre(&st, s_pre_fill);
    muse_state_set_level(0);

    char tail[160];
    int tl = 0;
    size_t shown = st.chunks < 25 ? st.chunks : 25;
    for (size_t i = st.chunks - shown; i < st.chunks; i++) {
        tl += snprintf(tail + tl, sizeof(tail) - tl, " %.0f", st.tail_db[i % 25]);
    }
    ESP_LOGI(TAG, "end levels:%s", tail);
    float rms_db = st.frames ? 10.0f * log10f((float)(st.acc / st.frames / (32768.0 * 32768.0)) + 1e-10f) : -100.0f;
    const float peak_db = 20.0f * log10f((st.peak + 1) / 32768.0f);
    ESP_LOGI(TAG, "recorded %.2fs%s: rms %.1f dBFS, peak %.1f dBFS, floor %.1f dBFS, %d clipped, gain %d dB",
             (double)n / MUSE_AUDIO_RATE, released ? "" : " (max)", rms_db < -100.0f ? -100.0f : rms_db,
             peak_db, st.floor_db, st.clipped, muse_settings_mic_gain());

    if (peak_db < MIN_PEAK_DBFS) {
        /* Nothing in the take ever got close to the threshold, so there is no
         * speech in it to lose: the same shape as the gate below, one level up.
         * Checked first because it is the cheaper verdict to argue with - the
         * peak is a property of the whole take, not of a window inside it. */
        ESP_LOGI(TAG, "take never rose above %.0f dBFS (peak %.1f): not sending",
                 (double)MIN_PEAK_DBFS, peak_db);
        if (s_tried) {
            muse_hatch_turn_cancel();
        }
        strlcpy(why, "TOO QUIET", cap);
        return false;
    }

    if (st.voiced < GATE_VOICED_CHUNKS) {
        /* Not enough of the take stood above the room: an accidental touch, a
         * knock, or a cough, not a note. The turn is cancelled before it is
         * ended, so nothing is delivered - which matters on the builds that
         * stream from the first chunk, where the gate could not hold the audio
         * back. */
        ESP_LOGI(TAG, "take is not speech (room %.1f, threshold %.1f, loudest %.1f dBFS, "
                      "%d/%d voiced chunks): not sending",
                 room_db, st.gate_db, st.loud_db, st.voiced, GATE_VOICED_CHUNKS);
        if (s_tried) {
            muse_hatch_turn_cancel();
        }
        strlcpy(why, "TOO QUIET", cap);
        return false;
    }
    return ok;
}

static void go_idle(const char *caption);

/*
 * Plays Hatch's reply as it arrives, with its text as the caption. Returns
 * true if interrupted by a new press. *delivered: the VM has the note.
 * opening: the caption until there's a transcript or reply.
 */
static bool hatch_reply(bool *delivered, const char *opening)
{
    muse_state_set_mode(MUSE_MODE_THINKING);
    muse_state_set_caption("%s", opening);   /* until there's a transcript or reply */
    static int16_t buf[MUSE_AUDIO_CHUNK];
    static const int16_t silence[MUSE_AUDIO_CHUNK];
    char text[96];
    static char page[MUSE_CAPTION_MAX];
    bool done = false, speaking = false, replied = false, incomplete = false;
    size_t played = 0;
    int64_t t0 = esp_timer_get_time();
    *delivered = false;
    for (;;) {
        muse_state_poke();   /* an active turn is activity: don't auto-sleep mid-reply */
        muse_hatch_ev_t ev;
        while ((ev = muse_hatch_turn_event(text, sizeof(text))) != MUSE_HATCH_EV_NONE) {
            switch (ev) {
            case MUSE_HATCH_EV_HEARD:
                if (!speaking && !replied) {
                    muse_state_set_caption("\"%s\"", text);
                }
                break;
            case MUSE_HATCH_EV_SENT:
                *delivered = true;
                if (!speaking && !replied) {
                    muse_state_set_caption("NOTE SENT - WAITING FOR MUSE");
                }
                break;
            case MUSE_HATCH_EV_REPLY:
                replied = *delivered = true;
                /* Once speech starts, the caption follows it. The event only
                 * has room for the page's start; the page itself comes below. */
                if (!speaking && !muse_hatch_turn_caption(played, page, sizeof(page))) {
                    muse_state_set_caption("%s", text);
                }
                break;
            case MUSE_HATCH_EV_DONE:
                done = *delivered = true;
                /* "REPLY INCOMPLETE" means the turn ceiling hit while the
                 * reply was still arriving: the audio that plays is a
                 * truncated reply, so end it as a failure instead of a
                 * normal finish (upstream 91410c5). */
                if (text[0]) {
                    incomplete = true;
                }
                break;
            case MUSE_HATCH_EV_ERROR:
                ESP_LOGW(TAG, "muse: %s", text);
                muse_state_set_level(0);
                go_idle(text);
                s_fail_caption = true;   /* cleared once Muse is back (voice_task) */
                s_fail_away = false;
                return false;
            default:
                break;
            }
        }
        if (got_event(MUSE_PTT_DOWN)) {
            ESP_LOGI(TAG, "reply interrupted");
            muse_hatch_turn_cancel();
            muse_state_set_level(0);
            return true;
        }
        size_t n = muse_hatch_turn_read(buf, MUSE_AUDIO_CHUNK, speaking || done ? 0 : 20);
        if (n) {
            if (!speaking) {
                speaking = true;
                muse_state_set_mode(MUSE_MODE_SPEAKING);
                ESP_LOGI(TAG, "reply audio after %.2fs", (esp_timer_get_time() - t0) / 1e6);
            }
            muse_state_set_level(muse_audio_level(buf, n));
            muse_audio_write(buf, n);
            played += n;
        } else if (done) {
            break;
        } else if (speaking) {
            /* Between messages: keep the speaker fed so it doesn't replay stale DMA. */
            muse_state_set_level(0);
            muse_audio_write(silence, MUSE_AUDIO_CHUNK);
        }
        /* The page being said, or before the speech the reply's opening page. */
        if ((speaking || replied) && muse_hatch_turn_caption(played, page, sizeof(page))) {
            muse_state_set_caption("%s", page);
        }
    }
    muse_state_set_level(0);
    ESP_LOGI(TAG, "muse reply: %.2fs of audio, %.2fs total", (double)played / MUSE_AUDIO_RATE,
             (esp_timer_get_time() - t0) / 1e6);
    if (incomplete) {
        /* The reply was cut off by the turn ceiling: say so on the face
         * instead of ending a truncated reply as if it were whole. */
        ESP_LOGW(TAG, "reply incomplete");
        go_idle("REPLY INCOMPLETE");
        return false;
    }
    if (!played) {
        /* No speech (TTS unavailable): leave the reply text up for a moment. */
        vTaskDelay(pdMS_TO_TICKS(2500));
    }
    return false;
}

static void go_idle(const char *caption)
{
    muse_state_set_progress(0);
    muse_state_set_mode(MUSE_MODE_IDLE);
    /* The turn just ended: pin the idle clock here, at the turn end
     * rather than at the last loop poke mid-reply. */
    muse_state_poke();
    muse_state_set_caption("%s", caption);
    s_fail_caption = false;   /* a newer caption replaces a failed turn's */
}

/* Why a press can't go to Hatch; voice notes only go there. */
static const char *not_ready_reason(void)
{
    muse_hatch_status_t st;
    muse_hatch_status(&st);
    switch (st.state) {
    case MUSE_HATCH_NOT_SET: return "SET UP MUSE FIRST";
    case MUSE_HATCH_OFFLINE: return "NO WI-FI";
    default: return "CAN'T REACH MUSE";
    }
}

static volatile bool s_resting;

/*
 * Asleep on battery with nothing to do: power the codecs down (the loop rests
 * Wi-Fi alongside). They come back within one wait on waking, and a talk press
 * that woke Muse is kept for the loop (a note may follow). On USB power
 * nothing changes asleep.
 */
static void set_resting(bool rest)
{
    if (rest == s_resting) {
        return;
    }
    s_resting = rest;
    muse_audio_power(!rest);
    muse_hatch_set_resting(rest);
    if (rest) {
        /* Presses from before sleeping are stale, but not one that just woke Muse. */
        muse_input_event_t ev;
        while (xQueueReceive(s_queue, &ev, 0) == pdTRUE) {
            if (ev.wake) {
                xQueueSendToFront(s_queue, &ev, 0);
                break;
            }
        }
    } else {
        pre_reset();
    }
    ESP_LOGI(TAG, "%s", rest ? "resting: codecs off, Wi-Fi modem sleep" : "awake: codecs on");
}

/* A press too short to count: only the hint-length notice, not a held state.
 * Upstream 16adad8 makes this a 5 s hint; here it is a plain caption until
 * that lands -- see notes/20261112-上游同步-D流.md. */
static void too_short(void)
{
    muse_state_set_progress(0);
    muse_state_set_mode(MUSE_MODE_IDLE);
    muse_state_set_caption("HOLD LONGER TO TALK");
}

static bool note_requires_hold(void)
{
#if CONFIG_MUSE_BOARD_SENSECAP_WATCHER
    /* The Watcher's input layer already distinguishes wheel clicks from holds,
     * so the hold check does not apply there. Upstream also exempts it only
     * when realtime voice is off; this fork has no realtime voice at all. */
    return false;
#else
    return true;
#endif
}

typedef enum {
    NOTE_ACCEPTED,
    NOTE_TAP,               /* released within CALL_TAP_US: may start a call */
    NOTE_SHORT_HOLD,        /* released after a tap but before NOTE_MIN_HOLD_US */
    NOTE_INSUFFICIENT_CAPTURE,   /* held long enough but not enough audio was captured */
    NOTE_CAPTURE_ERROR,
    NOTE_CANCELLED,         /* a new DOWN arrived while holding */
} note_result_t;

/*
 * Wait for the current press to qualify as a note: held for at least
 * NOTE_MIN_HOLD_US with at least NOTE_MIN_RECORD_FRAMES captured while
 * held. The clock uses the input layer's timestamp, not the voice task's,
 * so a delayed task can't stretch the press: the press had to actually last
 * long enough, and the audio had to actually be captured. Buffered audio
 * stays in the ring while waiting, so it becomes the note's prefix once
 * admitted.
 *
 * Callers with a tap-to-call board use NOTE_TAP to start the call; this
 * fork has no calls, so a tap is just a tap. A waking press returns early
 * without changing the mode or caption: nothing shows until it qualifies.
 * The settle tail of a barge-in is discarded before the gate measures the
 * room, so the reply doesn't inflate the room measurement.
 */
static note_result_t note_held(bool wake, bool barge_in)
{
    if (wake || barge_in) s_pre_fill = 0;
    int settle = barge_in ? SETTLE_CHUNKS : 0;
    size_t captured = 0;
    if (!wake) {
        muse_state_set_mode(MUSE_MODE_LISTENING);
        muse_state_set_caption("RECORDING...");
    }
    for (;;) {
        muse_input_event_t ev;
        bool edge = xQueuePeek(s_queue, &ev, 0) == pdTRUE;
        int64_t until = edge ? ev.at_us : esp_timer_get_time();
        bool eligible = !settle && (!note_requires_hold() ||
            (until - s_press_us >= NOTE_MIN_HOLD_US && captured >= NOTE_MIN_RECORD_FRAMES));
        if (edge) {
            if (ev.type == MUSE_PTT_UP) {
                if (eligible) return NOTE_ACCEPTED;
                xQueueReceive(s_queue, &ev, 0);
                int64_t held_us = until - s_press_us;
                return held_us < CALL_TAP_US ? NOTE_TAP :
                    held_us < NOTE_MIN_HOLD_US ? NOTE_SHORT_HOLD : NOTE_INSUFFICIENT_CAPTURE;
            }
            /* A later DOWN: a stale edge for the next gesture. */
            return NOTE_CANCELLED;
        }
        if (eligible) return NOTE_ACCEPTED;
        if (muse_audio_read(s_chunk, MUSE_AUDIO_CHUNK) != ESP_OK) {
            return NOTE_CAPTURE_ERROR;
        }
        if (settle) {
            settle--;
            continue;
        }
        pre_put();
        if (!wake) muse_state_set_level(muse_audio_level(s_chunk, MUSE_AUDIO_CHUNK));
        /* Conservatively exclude a block whose read overlapped release. */
        if (xQueuePeek(s_queue, &ev, 0) != pdTRUE) captured += MUSE_AUDIO_CHUNK;
    }
}

static void drop_rec(void)
{
    free(s_rec);
    s_rec = NULL;
}

#if HOLD_NOTES
/* True if a press is queued, left there for the loop; releases ahead of it are dropped. */
static bool press_waiting(void)
{
    muse_input_event_t ev;
    while (xQueuePeek(s_queue, &ev, 0) == pdTRUE) {
        if (ev.type == MUSE_PTT_DOWN) {
            return true;
        }
        xQueueReceive(s_queue, &ev, 0);
    }
    return false;
}

static void back_off(void)
{
#if CONFIG_MUSE_RESEND_NOTES
    s_next_send_us = esp_timer_get_time() + muse_resend_delay_us(s_held[0].tries);
#else
    s_next_send_us = esp_timer_get_time() + s_send_backoff_us;
    s_send_backoff_us = s_send_backoff_us * 2 > RETRY_MAX_US ? RETRY_MAX_US : s_send_backoff_us * 2;
#endif
}

static void drop_oldest(void)
{
    free(s_held[0].pcm);
    s_held_count--;
    memmove(s_held, s_held + 1, s_held_count * sizeof(s_held[0]));
    if (!s_held_count) {
        s_next_send_us = 0;
        s_send_backoff_us = RETRY_MIN_US;
    }
}

#if CONFIG_MUSE_RESEND_NOTES
/* Drops the oldest saved notes until one more of `frames` fits; false if it can't. */
static bool make_room(size_t frames)
{
    size_t sizes[HELD_MAX];
    for (int i = 0; i < s_held_count; i++) {
        sizes[i] = s_held[i].frames * sizeof(int16_t);
    }
    int drop = muse_resend_make_room(sizes, s_held_count, HELD_MAX, HELD_BYTES, frames * sizeof(int16_t));
    if (drop < 0) {
        ESP_LOGW(TAG, "a %.1fs note is more than the %u KB kept to send again", (double)frames / MUSE_AUDIO_RATE,
                 (unsigned)(HELD_BYTES / 1024));
        return false;
    }
    while (drop--) {
        ESP_LOGW(TAG, "dropped the oldest saved note (%.1fs, %d tries) to keep a new one",
                 (double)s_held[0].frames / MUSE_AUDIO_RATE, s_held[0].tries);
        drop_oldest();
    }
    return true;
}

/* A note that isn't kept to send again: Muse refused it, or may have it. */
static void drop_unsendable(muse_chat_fail_t why, bool quiet)
{
    bool refused = why == MUSE_CHAT_FAIL_REFUSED;
    ESP_LOGW(TAG, "not sending a note again: %s", refused ? "Muse refused it" : "it went up whole, unacknowledged");
    const char *caption = refused ? "MUSE DIDN'T TAKE IT" : MAY_HAVE_IT;
    if (quiet) {
        muse_state_set_caption("%s", caption);
    } else {
        go_idle(caption);
    }
}
#endif

/* Saves the note just recorded to send later. `tried`: Hatch failed it, so it waits out the backoff. */
static void hold_rec(bool tried)
{
#if CONFIG_MUSE_RESEND_NOTES
    if (s_rec_n && !make_room(s_rec_n)) {
        drop_rec();
        go_idle("COULDN'T SAVE THE NOTE");
        return;
    }
#endif
    if (s_held_count >= HELD_MAX) {   /* can_record() leaves room: not expected */
        drop_rec();
        go_idle("COULDN'T SAVE THE NOTE");
        return;
    }
    if (!s_rec_n) {   /* nothing captured: realloc to 0 would free s_rec and return NULL */
        drop_rec();
        too_short();
        return;
    }
    int16_t *pcm = heap_caps_realloc(s_rec, s_rec_n * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_held[s_held_count++] = (held_note_t){
        .pcm = pcm ? pcm : s_rec,
        .frames = s_rec_n,
        .at_us = esp_timer_get_time(),
        .tries = tried,
    };
    s_rec = NULL;
    if (tried) {
        back_off();
        /* The one send-failure sound: this note went live and Hatch
         * failed it. Retries of a saved note (send_held) stay silent,
         * and so does an offline save (tried == false). */
        muse_audio_sfx(MUSE_SFX_BAD);
    }
    ESP_LOGI(TAG, "saved a %.1fs note to send later (%d waiting)", (double)s_rec_n / MUSE_AUDIO_RATE, s_held_count);
    go_idle(tried ? "SAVED, WILL TRY AGAIN" : "SAVED, SENDS WHEN ONLINE");
}

typedef enum {
    FED,
    FEED_FAILED,    /* the turn failed, or Hatch stopped taking audio */
    FEED_PRESSED,   /* a press is queued: it goes first */
} feed_t;

/*
 * Gives Hatch a note from *sent on, waiting for room as it goes, then ends
 * the turn. Stops for a press only if `yield`.
 */
static feed_t feed_rest(const int16_t *pcm, size_t frames, size_t *sent, bool yield)
{
    char text[96];
    int64_t moved = esp_timer_get_time();
    for (;;) {
        muse_hatch_ev_t ev;
        while ((ev = muse_hatch_turn_event(text, sizeof(text))) != MUSE_HATCH_EV_NONE) {
            if (ev == MUSE_HATCH_EV_ERROR) {
                ESP_LOGW(TAG, "muse: %s", text);
                return FEED_FAILED;
            }
        }
        if (*sent == frames) {
            break;
        }
        if (yield && press_waiting()) {
            return FEED_PRESSED;
        }
        size_t n = muse_hatch_turn_audio_wait(pcm + *sent, frames - *sent, 100);
        *sent += n;
        int64_t now = esp_timer_get_time();
        if (n) {
            moved = now;
        } else if (now - moved > STALL_US) {
            ESP_LOGW(TAG, "Muse stopped taking the note");
            return FEED_FAILED;
        }
    }
    muse_hatch_turn_end();
    return FED;
}

/* Waits for the VM to have the note just sent; returns the event that says so, or NONE. */
static muse_hatch_ev_t wait_landed(void)
{
    char text[96];
    int64_t give_up = esp_timer_get_time() + ACK_WAIT_US;
    while (esp_timer_get_time() < give_up) {
        muse_hatch_ev_t ev;
        while ((ev = muse_hatch_turn_event(text, sizeof(text))) != MUSE_HATCH_EV_NONE) {
            if (ev == MUSE_HATCH_EV_SENT || ev == MUSE_HATCH_EV_REPLY || ev == MUSE_HATCH_EV_DONE) {
                return ev;
            }
            if (ev == MUSE_HATCH_EV_ERROR) {
                ESP_LOGW(TAG, "muse: %s", text);
                return MUSE_HATCH_EV_NONE;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    ESP_LOGW(TAG, "no word that the note arrived");
    return MUSE_HATCH_EV_NONE;
}

#if CONFIG_MUSE_RESEND_NOTES
/*
 * Sends the oldest saved note again, quietly: the screen changes only once
 * it lands or won't be sent again. Once the VM has it, awake, its reply
 * plays like any other; asleep, the reply waits in the app. A try that
 * failed in a way worth another waits out muse_resend_delay_us(). A press
 * while it goes up comes first, and the note stays saved. Returns true if a
 * press interrupted the reply.
 */
static bool send_held(bool asleep)
{
    held_note_t *h = &s_held[0];
    ESP_LOGI(TAG, "sending a saved note%s: %.1fs, from %llds ago, try %d", asleep ? " (asleep)" : "",
             (double)h->frames / MUSE_AUDIO_RATE, (long long)((esp_timer_get_time() - h->at_us) / 1000000),
             h->tries + 1);
    muse_hatch_turn_begin();
    size_t sent = 0;
    feed_t fed = feed_rest(h->pcm, h->frames, &sent, true);
    muse_hatch_ev_t landed = fed == FED ? wait_landed() : MUSE_HATCH_EV_NONE;
    if (landed == MUSE_HATCH_EV_NONE) {
        muse_hatch_turn_cancel();
        if (fed == FEED_PRESSED) {
            return false;
        }
        muse_chat_fail_t why = muse_resend_outcome(muse_chat_turn_failure(), fed == FED);
        if (why == MUSE_CHAT_FAIL_RETRY) {
            h->tries++;
            back_off();
            ESP_LOGI(TAG, "saved note not sent, next try in %llds",
                     (long long)((s_next_send_us - esp_timer_get_time()) / 1000000));
            return false;
        }
        drop_oldest();
        if (why != MUSE_CHAT_FAIL_DROP) {
            drop_unsendable(why, asleep);
        }
        return false;
    }
    ESP_LOGI(TAG, "saved note sent");
    drop_oldest();
    s_next_send_us = 0;   /* the next one right away */
    if (asleep || landed == MUSE_HATCH_EV_DONE) {
        muse_hatch_turn_cancel();   /* asleep, the reply is left for the app */
        if (asleep) {
            muse_state_set_caption("SAVED NOTE SENT");
        } else {
            go_idle("SAVED NOTE SENT");
        }
        return false;
    }
    bool delivered;
    return hatch_reply(&delivered, "SAVED NOTE SENT");
}
#else
/*
 * Sends the oldest saved note. Awake, it's a turn like any other, reply and
 * all; asleep (quiet), it's done once the VM has the note, and the reply
 * waits in the app. A press while it goes up comes first, and the note stays
 * saved. Returns true if a press interrupted the reply.
 */
static bool send_held(bool quiet)
{
    held_note_t *h = &s_held[0];
    ESP_LOGI(TAG, "sending a saved note%s: %.1fs, from %llds ago, try %d", quiet ? " (asleep)" : "",
             (double)h->frames / MUSE_AUDIO_RATE, (long long)((esp_timer_get_time() - h->at_us) / 1000000),
             h->tries + 1);
    if (!quiet) {
        muse_state_set_mode(MUSE_MODE_THINKING);
        muse_state_set_caption("SENDING SAVED NOTE");
    }
    muse_hatch_turn_begin();
    size_t sent = 0;
    feed_t fed = feed_rest(h->pcm, h->frames, &sent, true);
    bool delivered = false, interrupted = false;
    if (fed == FED && quiet) {
        delivered = wait_landed() != MUSE_HATCH_EV_NONE;
    } else if (fed == FED) {
        interrupted = hatch_reply(&delivered, "SENDING VOICE NOTE");
    }
    if (fed != FED || quiet) {
        muse_hatch_turn_cancel();   /* asleep, the reply is left for the app */
    }
    if (fed == FEED_PRESSED) {
        if (!quiet) {
            go_idle("");
        }
        return false;
    }
    const char *caption;
    if (delivered || interrupted) {
        drop_oldest();
        s_next_send_us = 0;   /* the next one right away */
        s_send_backoff_us = RETRY_MIN_US;
        if (quiet) {
            muse_state_set_caption("SAVED NOTE SENT");
        }
        return interrupted;
    } else if (++h->tries >= HELD_TRIES) {
        ESP_LOGW(TAG, "giving up on a saved note after %d tries", h->tries);
        drop_oldest();
        caption = "COULDN'T SEND A SAVED NOTE";
    } else {
        back_off();
        caption = "SAVED NOTE: WILL TRY AGAIN";
    }
    if (quiet) {
        muse_state_set_caption("%s", caption);
    } else {
        go_idle(caption);
    }
    return false;
}
#endif

/*
 * Whether to send a saved note now: Hatch within reach and the backoff over.
 * Coming within reach starts the backoff over. Keeps s_waiting too.
 */
static bool held_due(void)
{
    static bool was_ready = true;
    if (!s_held_count) {
        was_ready = true;
        s_waiting = false;
        return false;
    }
    int64_t now = esp_timer_get_time();
    s_waiting = now - s_held[0].at_us < HELD_KEEP_US;
    bool ready = muse_hatch_ready();
    if (ready && !was_ready) {
        s_next_send_us = 0;
        s_send_backoff_us = RETRY_MIN_US;
    }
    was_ready = ready;
    return ready && now >= s_next_send_us;
}
#endif

/* What the face says once the finger is off. Same caption whether the take
 * goes to the local ASR gateway or to Muse as a voice note: the mode line
 * above the face already says THINKING. */
static const char *voice_send_caption(void)
{
    return "SENDING VOICE NOTE";
}

/*
 * After the release: the rest of the note goes to Hatch and the reply plays,
 * or if it can't go now it's saved to send later. Returns true if a press
 * interrupted the reply.
 */
static bool finish_note(void)
{
    bool delivered;
#if HOLD_NOTES
    if (s_rec) {
        bool fed = false, interrupted = false;
        delivered = false;
        if (s_live && s_sent == s_rec_n) {
            muse_hatch_turn_end();   /* before the chirp, which takes ~90 ms */
            fed = true;
        }
        muse_audio_chirp(0);
        if (s_live && !fed) {
            /* Hatch is behind (still connecting, say): the rest from the kept note. */
            muse_state_set_mode(MUSE_MODE_THINKING);
            muse_state_set_caption("%s", voice_send_caption());
            fed = feed_rest(s_rec, s_rec_n, &s_sent, false) == FED;
            if (!fed) {
                muse_hatch_turn_cancel();
            }
        }
        if (fed) {
            interrupted = hatch_reply(&delivered, voice_send_caption());
        }
        if (delivered || interrupted) {
            drop_rec();
            return interrupted;
        }
#if CONFIG_MUSE_RESEND_NOTES
        /* Saved only if Muse can't have it: not refused, and not all of it went up. */
        muse_chat_fail_t why = s_tried ? muse_resend_outcome(muse_chat_turn_failure(), fed) : MUSE_CHAT_FAIL_RETRY;
        if (why != MUSE_CHAT_FAIL_RETRY) {
            drop_rec();
            if (why != MUSE_CHAT_FAIL_DROP) {
                drop_unsendable(why, false);
            }
            return false;
        }
#else
        /* Empty/whitespace ASR is a final no-speech result (m-9): do not
         * hold or resend it even though MUSE_RESEND_NOTES is off. */
        if (muse_chat_turn_dropped()) {
            drop_rec();
            return false;
        }
#endif
        hold_rec(s_tried);
        return interrupted;
    }
#endif
    muse_hatch_turn_end();   /* before the chirp, which takes ~90 ms */
    muse_audio_chirp(0);
    return hatch_reply(&delivered, voice_send_caption());
}

/*
 * Whether a press can record: Hatch within reach, or (HOLD_NOTES) set up
 * with room to save the note. If not, the caption says why.
 */
static bool can_record(void)
{
    if (!muse_wifi_connected()) {
        muse_wifi_apply();   /* retry now, not after the backoff */
    }
    bool ready = muse_hatch_ready();
#if HOLD_NOTES
    muse_hatch_status_t st;
    muse_hatch_status(&st);
    if (st.state == MUSE_HATCH_NOT_SET) {
        go_idle("SET UP MUSE FIRST");
        return false;
    }
#if !CONFIG_MUSE_RESEND_NOTES   /* with it, the oldest saved note makes room */
    if ((!ready || s_held_count) && s_held_count >= HELD_MAX) {
        go_idle("NOTES STILL WAITING TO SEND");
        return false;
    }
#endif
    if (ready && s_held_count) {
        s_next_send_us = 0;   /* the saved ones go first, right after */
    }
    s_rec = heap_caps_malloc(MAX_FRAMES * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_rec) {
        ESP_LOGE(TAG, "no memory to keep a note");
    }
#endif
    if (!ready && !s_rec) {
        go_idle(not_ready_reason());
        return false;
    }
    return true;
}

static void voice_task(void *arg)
{
    bool pending_down = false;
    muse_audio_selftest();
    for (;;) {
        bool wake = false;
        if (!pending_down) {
            muse_input_event_t ev;
            bool asleep = muse_state_asleep();
            bool battery = muse_state_on_battery();
            bool rest = asleep && battery && !s_chirp && !s_mp3test && !s_loopback;
#if HOLD_NOTES
            /* A press goes first: send_held() leaves it queued and returns
             * without backing off, so retrying before it's read would spin. */
            if (held_due() && !press_waiting()) {
                set_resting(false);   /* full power while it goes, even asleep */
                muse_wifi_power(MUSE_WIFI_FULL);
                pending_down = send_held(asleep);
                pre_reset();
                if (!pending_down && !asleep && muse_state_mode(NULL) != MUSE_MODE_IDLE) {
                    muse_state_make_happy();
                    go_idle("");
                }
                continue;
            }
#endif
            set_resting(rest);
            /* On battery Wi-Fi rests with the codecs, and between turns dozes
             * between beacons as xiaozhi's idle does; a press wakes it fully. */
            muse_wifi_power(rest ? MUSE_WIFI_REST : battery ? MUSE_WIFI_DOZE : MUSE_WIFI_FULL);
            if (rest) {
                /* Wait for waking, USB power or a bench request without
                 * polling (the timeout is only a backstop, or a look for
                 * Wi-Fi to send saved notes), so the CPU can stay asleep. */
                muse_state_wait_awake(s_waiting ? HELD_POLL_MS : REST_BACKSTOP_MS);
                continue;
            }
            if (s_chirp) {
                s_chirp = false;
                muse_audio_chirp(1);
                pre_reset();
            }
            if (s_mp3test) {
                s_mp3test = false;
#if CONFIG_MUSE_MP3_SELFTEST
                int16_t *pcm = NULL;
                size_t n = muse_hatch_mp3_selftest(&pcm);
                for (size_t i = 0; i < n; i += MUSE_AUDIO_CHUNK) {
                    muse_audio_write(pcm + i, n - i < MUSE_AUDIO_CHUNK ? n - i : MUSE_AUDIO_CHUNK);
                }
                free(pcm);
#endif
                pre_reset();
            }
            if (s_loopback) {
                s_loopback = false;
                muse_audio_loopback_test(muse_settings_volume());
                pre_reset();
            }
            if (s_fail_caption && muse_state_mode(NULL) == MUSE_MODE_IDLE) {
                /* A turn that failed as Muse went out of reach keeps its
                 * caption until Muse is back. One that failed with Muse
                 * still connected (no reply, say) keeps it. */
                muse_hatch_status_t hst;
                muse_hatch_status(&hst);
                if (hst.state != MUSE_HATCH_REACHABLE) {
                    s_fail_away = true;
                } else if (s_fail_away) {
                    s_fail_caption = false;
                    muse_state_set_caption("%s", "");
                }
            }
            /* The 20 ms read paces this loop. */
            idle_capture();
            if (xQueueReceive(s_queue, &ev, 0) != pdTRUE) {
                continue;
            }
            muse_state_poke();
            if (ev.type != MUSE_PTT_DOWN) {
                continue;
            }
            s_press_us = ev.at_us;
            wake = ev.wake;
        }
        note_result_t result = NOTE_CANCELLED;
        if (wake) {
            /* A waking press only wakes until it qualifies as a note: no
             * readiness check, mode or caption change before that. */
            result = note_held(true, false);
            if (result != NOTE_ACCEPTED) {
                pre_reset();
                muse_state_set_level(0);
                if (result == NOTE_CAPTURE_ERROR && muse_state_mode(NULL) != MUSE_MODE_OFF) {
                    go_idle("MICROPHONE ERROR - TRY AGAIN");
                }
                continue;
            }
        }
        muse_wifi_power(MUSE_WIFI_FULL);
        if (!can_record()) {
            pending_down = false;
            pre_reset();
            continue;
        }
        if (!wake) result = note_held(false, pending_down);
        pending_down = false;
        if (result != NOTE_ACCEPTED) {
            drop_rec();
            pre_reset();
            muse_state_set_level(0);
            if (muse_state_mode(NULL) == MUSE_MODE_OFF) continue;
            if (result == NOTE_CAPTURE_ERROR) go_idle("MICROPHONE ERROR - TRY AGAIN");
            else if (result == NOTE_CANCELLED) go_idle("");
            else too_short();
            continue;
        }
        char why[96];
        bool ok = record(why, sizeof(why));
        if (!ok) {
            pre_reset();
            go_idle(why);   /* Hatch failed it while recording */
            continue;
        }
        pending_down = finish_note();
        pre_reset();
        if (!pending_down && muse_state_mode(NULL) != MUSE_MODE_IDLE) {
            muse_state_make_happy();
            go_idle("");
        }
    }
}

/* Audio init needs ~17 KB of internal DMA RAM: two I2S rings (tx 6 x 960 B,
 * rx TDM 6 x 1920 B) plus the codec objects. A boot that has Wi-Fi up can
 * leave a few hundred bytes of largest internal block for a moment - the
 * boot animation, Wi-Fi's buffers and the first TLS handshake peak together
 * at ~6 s - and one failed attempt used to mean AUDIO INIT FAILED for the
 * whole boot, i.e. no TTS and no PTT. The peak passes within a second. */
#define VOICE_INIT_ATTEMPTS 3
#define VOICE_INIT_RETRY_MS 500

esp_err_t muse_voice_start(QueueHandle_t queue)
{
    s_queue = queue;
    if (!s_pre) {
        s_pre = heap_caps_malloc(PRE_CAP_CHUNKS * sizeof(pre_chunk_t), MUSE_BIG_CAPS);
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    for (int attempt = 1; attempt <= VOICE_INIT_ATTEMPTS; attempt++) {
        size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
        if (s_pre) {
            err = muse_audio_init(muse_settings_volume(), muse_settings_mic_gain());
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "audio init ok: attempt %d, internal free %u, largest %u",
                         attempt, (unsigned)free_int, (unsigned)largest);
                break;
            }
        }
        ESP_LOGW(TAG, "audio init failed: attempt %d/%d (%s), internal free %u, largest %u",
                 attempt, VOICE_INIT_ATTEMPTS, esp_err_to_name(err),
                 (unsigned)free_int, (unsigned)largest);
        if (attempt < VOICE_INIT_ATTEMPTS) {
            vTaskDelay(pdMS_TO_TICKS(VOICE_INIT_RETRY_MS));
        }
    }
    if (!s_pre) {
        ESP_LOGE(TAG, "pre-chunk ring");
        err = ESP_ERR_NO_MEM;
    }
    if (err != ESP_OK) {
        muse_state_set_mode(MUSE_MODE_ERROR);
        muse_state_set_caption("AUDIO INIT FAILED");
        return ESP_FAIL;
    }
    /* Stack in PSRAM if there is any (this task never writes flash) to spare internal RAM for Wi-Fi/BLE. */
    if (xTaskCreatePinnedToCoreWithCaps(voice_task, "muse_voice", 6144, NULL, 6, NULL, MUSE_AUDIO_CORE,
                                        MUSE_BIG_CAPS) != pdPASS) {
        /* Without the task nothing would ever rest the codecs, which
         * muse_audio_init() left open: on the Watcher that's ~33 mA. */
        muse_audio_power(false);
        muse_state_set_mode(MUSE_MODE_ERROR);
        muse_state_set_caption("AUDIO INIT FAILED");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void muse_voice_set_monitor(bool on)
{
    s_monitor_db = -100.0f;
    s_monitor = on;
}

float muse_voice_monitor_db(void)
{
    return s_monitor_db;
}

void muse_voice_request_chirp(void)
{
    s_chirp = true;
    muse_state_nudge();
}

void muse_voice_request_loopback(void)
{
    s_loopback = true;
    muse_state_nudge();
}

void muse_voice_request_mp3test(void)
{
#if CONFIG_MUSE_MP3_SELFTEST
    s_mp3test = true;
    muse_state_nudge();
#endif
}

bool muse_voice_resting(void)
{
    return s_resting;
}

bool muse_voice_notes_waiting(void)
{
    return s_waiting;
}
