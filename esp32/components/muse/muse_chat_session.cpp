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

/*
 * The Muse chat session: one HTTP-over-Noise connection to the VM (the transport
 * Home Link uses: TLS, WebSocket upgrade on /v1/noise, Noise handshake, then
 * multiplexed request streams), and the push-to-talk turns that run over it.
 *
 * A turn:
 *   1. POST /api/voice/dictation, request body left open; the mic is streamed
 *      up as 24 kHz PCM16 while the button is held, then half-closed. The VM
 *      answers with NDJSON transcripts (cumulative partials, then a final).
 *   2. POST /chat/stream with the transcript. The reply arrives as events on
 *      the connection's long-lived POST /chat/subscribe stream: one or more
 *      assistant messages, each delta.message_start / text_append / message_done.
 *   3. Each finished message is shown at reading pace (see start_tts to
 *      speak it with a TTS API of your own; Muse doesn't speak gadget replies).
 * A turn has no explicit end event; like Sidekick, it settles once every
 * message is done and nothing has arrived for a few seconds.
 *
 * Everything network-side runs on one task. The voice task talks to it through
 * a command queue, a stream buffer of mic audio, an event queue (captions) and
 * a stream buffer of reply audio. A generation number tags each turn so that
 * events and audio of a cancelled turn are dropped.
 *
 * A typed turn (muse_hatch_text_turn, from the serial console) skips steps 1
 * and 3: the text goes to /chat/stream and the reply streams back to the
 * console as "@chat" lines instead of to the voice task.
 */

#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "esp_attr.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

extern "C" {
#include "cJSON.h"
#include "minimp3.h"
#include "muse_account_api.h"
#include "muse_link.h"
#include "muse_settings.h"
#include "muse_sentence.h"
#include "muse_tts.h"
#include "muse_wifi.h"
}
#include "muse_chat_priv.h"
#if CONFIG_MUSE_RESEND_NOTES
#include "muse_resend.h"
#endif

#include <xplat/noise/core/ClientSession.h>
#include <xplat/noise/core/PsaCryptoBackend.h>
#include <xplat/noise/core/ServiceCodec.h>

using namespace musegadgets::noise::core;

static const char *TAG = "muse_chat_session";

#define NOISE_PATH "/v1/noise"
#define NOISE_PORT 443
#define IO_TIMEOUT_US (15 * 1000000LL)

#define MIC_RATE 16000
#define DICT_RATE 24000
#define DICT_CHUNK_BYTES 8192              /* ~170 ms at 24 kHz, as hatch-test sends */
#define SCRATCH (64 * 1024)                /* inbound frames reassemble up to this */
#define NDJSON_LINE_MAX (16 * 1024)               /* one NDJSON line / the chat ack */
#define SUB_LINE_MAX (1024 * 1024)         /* an event line grows its buffer up to this (was 256 KB: long message_done lines were dropped whole, so replies never queued) */
#define CHAT_PART (16 * 1024)              /* one body chunk of a long typed message */
#if CONFIG_MUSE_HATCH_COMPACT_BUFFERS       /* 2 MB of PSRAM: see its Kconfig help */
#define MP3_BUF (128 * 1024)
#define IN_BYTES (MIC_RATE * 2 * 2)        /* 2 s of mic backlog while connecting */
#define OUT_BYTES (MIC_RATE * 2 * 1)       /* 1 s of decoded reply */
#else
#define MP3_BUF (512 * 1024)
#define IN_BYTES (MIC_RATE * 2 * 8)        /* 8 s of mic backlog while connecting */
#define OUT_BYTES (MIC_RATE * 2 * 2)       /* 2 s of decoded reply */
#endif
#define MP3_HOLD (1441 + 4)               /* the largest MP3 frame and the next header */
#define MP3_POLL_ROOM (SCRATCH + 8192)     /* stop reading the socket below this much MP3 room */
static_assert(MP3_BUF > MP3_POLL_ROOM + MP3_HOLD, "reads would stall with the MP3 buffer empty");
#define EV_TEXT 72
#define TEXT_MAX 1024                      /* a message's text, for captions timed to its speech */
#define SPEECH_CHARS_PER_S 14              /* until the speech's length is known */
#define TEXT_CHARS_PER_S 16                /* speaker off: reading pace, a little over speech */
#define TEXT_HOLD_S 2                      /* speaker off: how long a message's last lines stay up */

#define PING_US (20 * 1000000LL)
#define DEAD_US (60 * 1000000LL)           /* nothing from the server, pongs included */
#define IDLE_CLOSE_US (10 * 60 * 1000000LL)
#define AUTO_RETRY_MIN_US (5 * 1000000LL)  /* connecting without a turn, after a failure */
#define AUTO_RETRY_MAX_US (300 * 1000000LL) /* was 120: during the 2026-11-08 outage the
                                             * reconnect loop made 533 attempts in one hour,
                                             * every one answered 502, and the VM came back
                                             * the moment the device was rebooted. */
#define BUSY_RETRY_US (30 * 1000000LL)      /* the VM answered 502/503: try again after this */
#define BUSY_STREAK_US (120 * 1000000LL)    /* three of those in a row: stop for two minutes */
#define BUSY_STREAK_MIN 3
#define FINAL_TIMEOUT_US (15 * 1000000LL)  /* release -> final transcript */
#define REPLY_TIMEOUT_US (60 * 1000000LL)  /* chat posted -> first assistant message */
#define TURN_CAP_US (180 * 1000000LL)
#define SETTLE_US (3 * 1000000LL)          /* quiet period that ends a turn */
#define BUSY_HOLD_US (20 * 1000000LL)      /* how long a busy agent keeps it open */
#define TEXT_REPLY_TIMEOUT_US (5 * 60 * 1000000LL)   /* typed turns: agents can work a while */
#define TEXT_TURN_CAP_US (15 * 60 * 1000000LL)
#define TEXT_BUSY_HOLD_US (5 * 60 * 1000000LL)
/*
 * The VM's streaming dictation has no ASR behind it right now, so each press
 * goes to the chat as a voice note, the way the phone app sends them, and the
 * server transcribes it. Set to 0 to stream to /api/voice/dictation instead.
 */
#define VOICE_NOTE 1
#define NOTE_MAX_BYTES (MIC_RATE * 2 * 20) /* 20 s of 16 kHz PCM; Muse stops at 15 */
#define NOTE_PART_BYTES (DICT_CHUNK_BYTES / 4 * 3)   /* staged PCM that base64s to one body chunk */
/* Local ASR gateway: the whole take is uploaded as one 16 kHz PCM POST after
 * release (muse_voice.c holds at most 15 s). The cap mirrors MAX_SECS there. */
#define ASR_MAX_BYTES (MIC_RATE * 2 * 15)
/* The design value (Phase 2 doc: 8 s) for the ASR upload itself. A turn
 * can also queue behind the voice prewarm probe (up to
 * TTS_PREWARM_TIMEOUT_MS + TLS/connect slack, about 7 s), and the
 * perform phase segments its own timeout, so the worst-case block on the
 * hatch task is about 15 s (down from about 22 s before 1.6b), not 8 s. */
#define ASR_HTTP_TIMEOUT_MS 8000
#define ASR_RESP_MAX 4096

#define MAX_MSGS 8

/* ---- Voice task <-> session task ---- */

enum cmd_type_t : uint8_t { CMD_CONNECT, CMD_FORGET, CMD_BEGIN, CMD_END, CMD_CANCEL, CMD_TEXT, CMD_TEXT_CANCEL, CMD_WAKE };

struct cmd_t {
    cmd_type_t type;
    uint32_t gen;
    char *text;              /* CMD_TEXT: malloc'd, freed by the session task */
};

struct ev_t {
    muse_hatch_ev_t type;
    uint32_t gen;
    char text[EV_TEXT];
    muse_chat_fail_t fail;   /* MUSE_HATCH_EV_ERROR: what it means for the note */
};

static QueueHandle_t s_cmds, s_events;
static StreamBufferHandle_t s_in, s_out;
static std::atomic<uint32_t> s_gen{0};
static std::atomic<bool> s_resting{false};

/* ---- Connection ---- */

struct conn_t {
    esp_tls_t *tls;
    PsaCryptoBackend *crypto;
    ClientSession *session;
    uint8_t *ws, *rx, *tf, *sr, *svc, *env;   /* PSRAM scratch */
    bool bufs_pooled;                         /* ws..env are the reserved pool, not this session's */
    int64_t next_id;
    int64_t sub_id;
    int64_t last_rx_us, last_ping_us, last_use_us;
};

static conn_t s_conn;
static bool s_connected;
static muse_hatch_vm_t s_vm;       /* cached per-VM credentials */
static bool s_vm_direct;           /* s_vm.vm_token is the device token itself */
static char s_host[MUSE_HOST_MAX + 1];
/* When to connect without a turn asking: once Wi-Fi is up, again with backoff
 * if that fails or the connection drops, not after an idle close. */
static int64_t s_auto_next_us;
static int64_t s_auto_backoff_us = AUTO_RETRY_MIN_US;
static int s_busy_streak;   /* consecutive 502/503 answers from the VM's session route */

/* The session's six scratch buffers, held for the device's lifetime when the
 * board reserves them at boot (CONFIG_MUSE_SESSION_BUFFER_POOL). Asking for six
 * 64 KB spans on every connect is what fails once the UI has taken a few
 * hundred KB: the total free can be over 500 KB while no single 64 KB span is
 * left, and the connect then reports "Out of memory" (2026-11-29, 1.5.5c on
 * the 1.85B, free 528 KB). Reserved before the UI is built, a reconnect no
 * longer depends on what the pages hold. About 384 KB are then held for good;
 * if the reservation fails, connect falls back to per-session buffers. */
static struct {
    uint8_t *ws, *rx, *tf, *sr, *svc, *env;
} s_pool;
static bool s_pool_ready;

bool muse_hatch_reserve_buffers(void)
{
#if CONFIG_MUSE_SESSION_BUFFER_POOL
    if (s_pool_ready) {
        return true;   /* one reservation; the buffers never change owner */
    }
    const size_t sizes[] = { ClientSession::kMaxOutboundWebSocketPayloadSize, SCRATCH, SCRATCH,
                             SCRATCH, SCRATCH, SCRATCH };
    uint8_t **slots[] = { &s_pool.ws, &s_pool.rx, &s_pool.tf, &s_pool.sr, &s_pool.svc, &s_pool.env };
    size_t total = 0;
    for (int i = 0; i < 6; i++) {
        /* PSRAM only: on a board without it these would come out of internal
         * RAM, where 384 KB is not this module's to take. */
        *slots[i] = static_cast<uint8_t *>(heap_caps_malloc(sizes[i], MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!*slots[i]) {
            for (int j = 0; j < 6; j++) {
                heap_caps_free(*slots[j]);
                *slots[j] = nullptr;
            }
            ESP_LOGW(TAG, "session buffers not reserved (psram %u free, largest %u): reconnects use "
                          "per-session buffers",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
            return false;
        }
        total += sizes[i];
    }
    s_pool_ready = true;
    ESP_LOGI(TAG, "session buffers reserved: %u B, psram %u free, largest %u", (unsigned)total,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    return true;
#else
    return false;
#endif
}

/* ---- Streams on the connection ---- */

enum kind_t : uint8_t { K_NONE, K_SUB, K_DICT, K_CHAT, K_TTS };

struct stream_t {
    int64_t id;
    kind_t kind;
    int status;
    int msg;                 /* K_TTS: index into the turn's messages */
    char *line;              /* NDJSON line / buffered body */
    size_t cap;              /* line's size: NDJSON_LINE_MAX, grown for a long event line, then shrunk back */
    size_t len;
    bool overflow;
};

#define MAX_STREAMS 6
static stream_t s_streams[MAX_STREAMS];

/* ---- The current turn ---- */

enum phase_t : uint8_t { P_IDLE, P_LISTEN, P_WAIT_FINAL, P_WAIT_REPLY };

enum tts_t : uint8_t { TTS_NONE, TTS_QUEUED, TTS_ACTIVE, TTS_FINISHED };

struct msg_t {
    char id[80];
    size_t len;              /* reply text length so far */
    size_t spoken;           /* bytes already handed to muse_tts_speak; the rest is still to speak */
    char tail[128];          /* its last characters, for the caption */
    bool done;
    tts_t tts;
    uint32_t pcm_start;      /* where its speech starts in the reply audio */
    uint32_t pcm_frames;     /* how long it is; 0 until the MP3 has all arrived */
};

struct resampler_t {
    uint32_t step;           /* Q16 input samples per output sample */
    uint32_t pos;
    int16_t prev;
};

struct turn_t {
    phase_t phase;
    uint32_t gen;
    bool text;               /* typed at the console: the reply goes there, unspoken */
    bool asr;                /* voice turn: local ASR gateway instead of a voice note */
    bool end_requested, end_sent, chat_posted, acked;
    bool asr_empty;          /* ASR returned an empty transcript: drop, do not hold */
    int64_t dict_id, chat_id;
    int64_t start_us, end_sent_us, chat_us, last_event_us, last_content_us;
    uint64_t sent24;         /* 24 kHz frames sent to dictation */
    size_t asr_len;          /* bytes captured into s_asr_pcm */
    resampler_t up;
    uint8_t *chunk;          /* DICT_CHUNK_BYTES, plus the note's tail */
    size_t chunk_len;
    uint8_t *note;           /* NOTE_PART_BYTES of 16 kHz PCM waiting for base64 */
    size_t note_len;
    size_t pcm_bytes;        /* the note so far */
    size_t body_sent;
#if CONFIG_MUSE_RESEND_NOTES
    bool note_up;            /* the note's last body chunk went out */
    int note_status;         /* the note request's HTTP status, 0 before one */
#endif
    char *texts;             /* MAX_MSGS * TEXT_MAX: each message's text */
    uint32_t pcm_out;        /* reply audio frames handed to the voice task */
    char committed[512];     /* finals that arrived before the half-close */
    char partial[512];
    char user_ids[2][80];
    muse_chat_rejected_t rejected;
    msg_t msgs[MAX_MSGS];
    int nmsgs;
    bool agent_busy;
    /* TTS */
    int tts_msg;             /* message being fetched (or shown, speaker off), or -1 */
    bool silent;             /* speaker off: tts_msg is paced by silence, not fetched */
    uint8_t *mp3;            /* MP3_BUF */
    size_t mp3_len;
    bool mp3_ended;
    int64_t drain_us;        /* C2/F15: when the drain wait armed (stream ended, MP3 decoded) */
    bool drain_long;         /* F15: output was still queued when it armed: keep the long grace */
    mp3dec_t dec;
    resampler_t down;
    int kbps;
    int down_rate;
};

/* 10 KB, most of it the MP3 decoder: in PSRAM on boards that let static data go
 * there (the AIPI), so Wi-Fi setup and TLS have the internal RAM. */
EXT_RAM_BSS_ATTR static turn_t s_turn;

/* Turn milestones, logged together when the turn ends. */
enum mark_t : uint8_t { M_RELEASE, M_SENT, M_ACK, M_TEXT, M_DONE, M_TTS, M_MP3, M_AUDIO, M_COUNT };
static const char *const MARK_NAMES[M_COUNT] = { "release", "sent", "ack", "text", "done", "tts", "mp3", "audio" };
static int64_t s_marks[M_COUNT];
static char s_reply_shown[EV_TEXT];   /* the pre-speech caption last sent */

static void mark(mark_t m);
static bool open_note(void);
static void log_marks(void);
static int16_t *s_pcm;       /* MINIMP3_MAX_SAMPLES_PER_FRAME */
static int16_t *s_pcm16;     /* resampled output */
static uint8_t *s_asr_pcm;   /* ASR_MAX_BYTES: one full 16 kHz take for /asr */
static int64_t s_last_seq;

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

static void mark(mark_t m)
{
    if (!s_marks[m]) {
        s_marks[m] = now_us();
    }
}

static void log_marks(void)
{
    char line[160];
    int n = 0;
    for (int i = M_SENT; i < M_COUNT && n < (int)sizeof(line); i++) {
        if (s_marks[M_RELEASE] && s_marks[i]) {
            n += snprintf(line + n, sizeof(line) - n, " %s +%d", MARK_NAMES[i],
                          (int)((s_marks[i] - s_marks[M_RELEASE]) / 1000));
        }
    }
    ESP_LOGI(TAG, "timing (ms after release):%s", n ? line : " none");
}

static void *psram_alloc(size_t n)
{
    return heap_caps_malloc_prefer(n, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
}

static void *json_alloc(size_t n)
{
    return psram_alloc(n);
}

/* ---- Events to the voice task ---- */

static void emit(muse_hatch_ev_t type, const char *text)
{
    if (s_turn.text) {
        return;   /* typed turns report to the console instead */
    }
    ev_t ev = {};
    ev.type = type;
    ev.gen = s_turn.gen;
    if (type == MUSE_HATCH_EV_HEARD) {
        muse_hatch_tail_words(text ? text : "", ev.text, sizeof(ev.text));
    } else if (text) {
        strlcpy(ev.text, text, sizeof(ev.text));
    }
    if (type == MUSE_HATCH_EV_ERROR) {
        /* An ASR turn that already posted its transcript has put words in
         * Muse's hands; the kept recording is not what was sent, so a later
         * error must not make the voice task resend the audio (M-3, 1.6a
         * review: the old RETRY verdict duplicated the turn). An empty
         * transcript is a final no-speech result: drop the take instead of
         * holding it for another try (1.6b review m-9). The empty case is
         * reported outside the option so it also holds with RESEND off
         * (1.6c review: that option is off in the 1.85B build). */
        if (s_turn.asr && s_turn.asr_empty) {
            ev.fail = MUSE_CHAT_FAIL_DROP;
        }
#if CONFIG_MUSE_RESEND_NOTES
        else {
            ev.fail = (s_turn.asr && s_turn.chat_posted)
                          ? MUSE_CHAT_FAIL_UNKNOWN
                          : muse_resend_failure(s_turn.note_status, s_turn.note_up);
        }
#endif
    }
    /* Captions are lossy; the end of a turn, and whether the note got there, must get through. */
    TickType_t wait = (type == MUSE_HATCH_EV_DONE || type == MUSE_HATCH_EV_ERROR || type == MUSE_HATCH_EV_SENT)
                          ? pdMS_TO_TICKS(200)
                          : 0;
    xQueueSend(s_events, &ev, wait);
}

/* ---- TLS / WebSocket (from hatch-link's noise_control.cpp) ---- */

static bool write_all(esp_tls_t *tls, const void *buf, size_t len)
{
    const uint8_t *p = static_cast<const uint8_t *>(buf);
    int64_t deadline = now_us() + IO_TIMEOUT_US;
    while (len) {
        if (now_us() >= deadline) {
            return false;
        }
        ssize_t n = esp_tls_conn_write(tls, p, len);
        if (n > 0) {
            p += n;
            len -= n;
        } else if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) {
            vTaskDelay(1);
        } else {
            ESP_LOGW(TAG, "tls write: %d (errno %d)", (int)n, errno);
            return false;
        }
    }
    return true;
}

/* Reads exactly len bytes, waiting up to the I/O timeout. */
static bool read_all(esp_tls_t *tls, uint8_t *buf, size_t len)
{
    int64_t deadline = now_us() + IO_TIMEOUT_US;
    while (len) {
        if (now_us() >= deadline) {
            return false;
        }
        ssize_t n = esp_tls_conn_read(tls, buf, len);
        if (n > 0) {
            buf += n;
            len -= n;
        } else if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) {
            vTaskDelay(1);
        } else {
            return false;
        }
    }
    return true;
}

static bool ws_send_binary(esp_tls_t *tls, const uint8_t *payload, size_t len)
{
    uint8_t hdr[14];
    size_t hl;
    hdr[0] = 0x82;   /* FIN | binary */
    if (len < 126) {
        hdr[1] = 0x80 | len;
        hl = 2;
    } else if (len <= 65535) {
        hdr[1] = 0x80 | 126;
        hdr[2] = len >> 8;
        hdr[3] = len & 0xff;
        hl = 4;
    } else {
        hdr[1] = 0x80 | 127;
        for (int i = 0; i < 8; i++) {
            hdr[2 + i] = (uint64_t)len >> (56 - 8 * i);
        }
        hl = 10;
    }
    uint32_t key = esp_random();
    memcpy(hdr + hl, &key, 4);
    hl += 4;
    if (!write_all(tls, hdr, hl)) {
        return false;
    }
    const uint8_t *mk = reinterpret_cast<const uint8_t *>(&key);
    uint8_t chunk[512];
    for (size_t off = 0; off < len;) {
        size_t n = len - off < sizeof(chunk) ? len - off : sizeof(chunk);
        for (size_t i = 0; i < n; i++) {
            chunk[i] = payload[off + i] ^ mk[(off + i) & 3];
        }
        if (!write_all(tls, chunk, n)) {
            return false;
        }
        off += n;
    }
    return true;
}

static bool ws_send_ping(esp_tls_t *tls)
{
    uint8_t frame[6] = { 0x89, 0x80 };
    uint32_t key = esp_random();
    memcpy(frame + 2, &key, 4);
    return write_all(tls, frame, sizeof(frame));
}

/*
 * Reads one WebSocket frame. With `wait` false, returns -2 at once if nothing
 * is pending. Returns the payload length, -3 for a ping/pong (answered here),
 * 0 when the peer closed, -1 on error.
 */
static ssize_t ws_recv(esp_tls_t *tls, uint8_t *buf, size_t cap, bool wait)
{
    uint8_t hdr[2];
    int64_t deadline = now_us() + IO_TIMEOUT_US;
    for (;;) {
        ssize_t n = esp_tls_conn_read(tls, hdr, 1);
        if (n == 1) {
            break;
        }
        if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) {
            if (!wait) {
                return -2;
            }
            if (now_us() >= deadline) {
                return -1;
            }
            vTaskDelay(1);
            continue;
        }
        return n == 0 ? 0 : -1;
    }
    if (!read_all(tls, hdr + 1, 1)) {
        return -1;
    }
    uint8_t opcode = hdr[0] & 0x0f;
    bool masked = hdr[1] & 0x80;
    uint64_t plen = hdr[1] & 0x7f;
    uint8_t ext[8];
    if (plen == 126) {
        if (!read_all(tls, ext, 2)) {
            return -1;
        }
        plen = (ext[0] << 8) | ext[1];
    } else if (plen == 127) {
        if (!read_all(tls, ext, 8)) {
            return -1;
        }
        plen = 0;
        for (int i = 0; i < 8; i++) {
            plen = (plen << 8) | ext[i];
        }
    }
    uint8_t mask[4] = { 0 };
    if (masked && !read_all(tls, mask, 4)) {
        return -1;
    }
    if (plen > cap) {
        ESP_LOGE(TAG, "WS frame too large: %llu", (unsigned long long)plen);
        return -1;
    }
    /* RFC 6455 §5.5: control frames carry at most 125 bytes, and a pong's
     * 7-bit length couldn't echo more. Fail the connection, as Link does. */
    if (opcode >= 0x8 && plen > 125) {
        ESP_LOGE(TAG, "WS control frame too large: %llu", (unsigned long long)plen);
        return -1;
    }
    if (!read_all(tls, buf, plen)) {
        return -1;
    }
    if (masked) {
        for (size_t i = 0; i < plen; i++) {
            buf[i] ^= mask[i & 3];
        }
    }
    if (opcode == 0x8) {
        ESP_LOGW(TAG, "WS close frame");
        return -1;
    }
    if (opcode == 0x9) {
        uint8_t pong[6] = { 0x8A, (uint8_t)(0x80 | plen), 0, 0, 0, 0 };   /* mask key 0 */
        write_all(tls, pong, sizeof(pong));
        if (plen) {
            write_all(tls, buf, plen);
        }
        return -3;
    }
    if (opcode == 0xA) {
        return -3;
    }
    return (ssize_t)plen;
}

/* Query escaping as hatch-link's noise_upgrade.h: keeps RFC 3986 unreserved plus !~*'(). */
static void query_escape(const char *in, char *out, size_t cap)
{
    static const char *hex = "0123456789ABCDEF";
    size_t o = 0;
    for (; *in && o + 4 < cap; in++) {
        unsigned char c = *in;
        if (isalnum(c) || strchr("-_.!~*'()", c)) {
            out[o++] = c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    out[o] = '\0';
}

/* Returns the HTTP status of the upgrade (101 on success), or 0. */
/* The relay gates on k=<token>; a direct edge host ignores query extras, but we
 * only send the token when the host really is the relay, so nothing leaves the
 * device towards a host that did not ask for it. */
static const char *relay_token_for(const char *host)
{
    if (!CONFIG_MUSE_PROXY_TOKEN[0] || !CONFIG_MUSE_PROXY_VM_HOST[0]) {
        return "";
    }
    return host && strcmp(host, CONFIG_MUSE_PROXY_VM_HOST) == 0 ? CONFIG_MUSE_PROXY_TOKEN : "";
}

static int ws_upgrade(esp_tls_t *tls, const char *vm_id, const char *token)
{
    char id[3 * 128 + 1];
    query_escape(vm_id, id, sizeof(id));
    const char *relay_token = relay_token_for(s_host);
    size_t cap = 512 + strlen(id) + strlen(token) + strlen(s_host) + strlen(relay_token);
    char *req = static_cast<char *>(malloc(cap));
    if (!req) {
        ESP_LOGE(TAG, "ws upgrade: out of memory (%u B request)", (unsigned)cap);
        return 0;
    }
    int len = snprintf(req, cap,
                       "GET " NOISE_PATH "?vm_id=%s%s%s HTTP/1.1\r\n"
                       "Host: %s\r\n"
                       "Authorization: Bearer %s\r\n"
                       "Upgrade: websocket\r\n"
                       "Connection: Upgrade\r\n"
                       "Sec-WebSocket-Version: 13\r\n"
                       "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                       "\r\n",
                       id, relay_token[0] ? "&k=" : "", relay_token,
                       s_host, token);
    bool sent = write_all(tls, req, len);
    free(req);
    if (!sent) {
        ESP_LOGW(TAG, "ws upgrade: request write failed (%d B)", len);
        return 0;
    }
    /* Edge error responses carry a ~1.4 KB Proxy-Status header. */
    const size_t kCap = 4096;
    char *hdr = static_cast<char *>(malloc(kCap));
    if (!hdr) {
        ESP_LOGE(TAG, "ws upgrade: out of memory (%u B header)", (unsigned)kCap);
        return 0;
    }
    size_t have = 0;
    int status = 0;
    ssize_t read_err = 0;      /* last non-WANT read result: 0 = peer closed */
    bool closed_early = false;
    int64_t deadline = now_us() + IO_TIMEOUT_US;
    while (now_us() < deadline && have < kCap) {
        ssize_t n = esp_tls_conn_read(tls, hdr + have, kCap - have);
        if (n > 0) {
            size_t from = have >= 3 ? have - 3 : 0;
            have += n;
            bool end = false;
            for (size_t i = from; i + 3 < have; i++) {
                if (!memcmp(hdr + i, "\r\n\r\n", 4)) {
                    end = true;
                    break;
                }
            }
            if (end) {
                break;
            }
        } else if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) {
            vTaskDelay(1);
        } else {
            closed_early = true;
            read_err = n;
            break;
        }
    }
    /* Name the failure: "VM connect failed (HTTP 0)" alone cannot tell a
     * 15 s silent upstream from a peer close from a malformed reply, and
     * the relay's own logs sit on the server (2026-11-23: an eight-minute
     * Meta-side 502 window looked identical on the screen). */
    if (have >= 12 && !memcmp(hdr, "HTTP/", 5)) {
        /* hdr is not NUL-terminated (the header search above stops at
         * "\r\n\r\n" but keeps no terminator). atoi only needs the three
         * status digits at hdr[9..11]; stop the scan right after them so it
         * can never walk off into uninitialized heap when the read ended
         * exactly at 12 bytes. */
        char saved = have > 12 ? hdr[12] : '\0';
        hdr[12] = '\0';
        status = atoi(hdr + 9);
        hdr[12] = saved;
    } else {
        char peek[13];
        size_t k = have < 12 ? have : 12;
        memcpy(peek, hdr, k);
        peek[k] = '\0';
        ESP_LOGW(TAG, "ws upgrade: no status line (%u B, %s, read=%d, head=\"%s\")",
                 (unsigned)have,
                 closed_early ? "peer closed" : "read timed out",
                 (int)read_err, peek);
    }
    free(hdr);
    return status;
}

static bool noise_handshake(conn_t *c)
{
    ByteSpan out(c->ws, ClientSession::kMaxOutboundWebSocketPayloadSize);
    auto m1 = c->session->WriteHandshakeMessage1(out);
    if (!m1.ok() || !ws_send_binary(c->tls, c->ws, m1.size())) {
        ESP_LOGE(TAG, "handshake msg1 failed");
        return false;
    }
    ssize_t n = ws_recv(c->tls, c->rx, SCRATCH, true);
    if (n <= 0) {
        ESP_LOGE(TAG, "handshake msg2 not received (%d)", (int)n);
        return false;
    }
    uint8_t extra[256];
    size_t extra_len = 0;
    Status st = c->session->ReadHandshakeMessage2(ConstByteSpan(c->rx, n), ByteSpan(extra, sizeof(extra)), extra_len);
    if (!st.ok()) {
        ESP_LOGE(TAG, "handshake msg2: %s", st.str());
        return false;
    }
    /* The owner's msg3 payload is an empty protobuf; the bearer header authenticated us. */
    auto m3 = c->session->WriteHandshakeMessage3(ConstByteSpan(), out);
    if (!m3.ok() || !ws_send_binary(c->tls, c->ws, m3.size())) {
        ESP_LOGE(TAG, "handshake msg3 failed");
        return false;
    }
    return c->session->isEstablished();
}

static bool flush_outbound(conn_t *c)
{
    while (c->session->HasOutboundWebSocketPayload()) {
        auto r = c->session->WriteNextOutboundWebSocketPayload(
            ByteSpan(c->ws, ClientSession::kMaxOutboundWebSocketPayloadSize));
        if (!r.ok() || !ws_send_binary(c->tls, c->ws, r.size())) {
            ESP_LOGE(TAG, "send failed");
            return false;
        }
    }
    c->last_use_us = now_us();
    return true;
}

/* ---- Streams ---- */

static stream_t *find_stream(int64_t id)
{
    for (auto &s : s_streams) {
        if (s.kind != K_NONE && s.id == id) {
            return &s;
        }
    }
    return nullptr;
}

/* A handler may end a stream and a new one may take its slot. */
static bool alive(const stream_t *s, int64_t id)
{
    return s->kind != K_NONE && s->id == id;
}

/* A long event line doubles its buffer (feed_lines()); between lines it goes
 * back to NDJSON_LINE_MAX, so one long reply doesn't hold PSRAM until reboot.
 * Only when empty: a shrink that fails keeps the larger buffer. */
static void shrink_line(stream_t *s)
{
    if (s->len || s->cap <= NDJSON_LINE_MAX) {
        return;
    }
    char *small = static_cast<char *>(heap_caps_realloc(s->line, NDJSON_LINE_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (small) {
        s->line = small;
        s->cap = NDJSON_LINE_MAX;
    }
}

static void close_stream(stream_t *s)
{
    if (s) {
        s->kind = K_NONE;
    }
}

static bool send_reset(int64_t id)
{
    if (!s_connected || id <= 0) {
        return true;
    }
    close_stream(find_stream(id));
    ResetView rv{ ResetCode::Cancelled, StringView("cancelled") };
    auto r = s_conn.session->StartOutboundReset(ServiceType::Daemon, id, rv, ByteSpan(s_conn.svc, SCRATCH),
                                                ByteSpan(s_conn.env, SCRATCH));
    return r.ok() && flush_outbound(&s_conn);
}

/* Opens a request stream. Returns its id, or 0 if the connection failed. */
static int64_t open_stream(kind_t kind, const char *verb, const char *path, const char *content_type,
                           const char *accept, const char *body, bool end_body)
{
    stream_t *slot = nullptr;
    for (auto &s : s_streams) {
        if (s.kind == K_NONE) {
            slot = &s;
            break;
        }
    }
    if (!slot) {
        ESP_LOGE(TAG, "no free stream slot");
        return 0;
    }
    char req_id[40];
    snprintf(req_id, sizeof(req_id), "muse-%08lx-%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    HeaderView hdrs[4];
    size_t nh = 0;
    hdrs[nh++] = { StringView("x-request-id"), StringView(req_id) };
    hdrs[nh++] = { StringView("x-app-id"), StringView("hatch-web") };
    if (content_type) {
        hdrs[nh++] = { StringView("Content-Type"), StringView(content_type) };
    }
    if (accept) {
        hdrs[nh++] = { StringView("accept"), StringView(accept) };
    }
    int64_t id = s_conn.next_id++;
    ApplicationRequestView req;
    req.verb = StringView(verb);
    req.path = StringView(path);
    req.headers = Span<const HeaderView>(hdrs, nh);
    req.body = body ? ConstByteSpan(reinterpret_cast<const uint8_t *>(body), strlen(body)) : ConstByteSpan();
    req.end_body = end_body;
    auto r = s_conn.session->StartOutboundApplicationRequest(ServiceType::Daemon, id, req,
                                                             ByteSpan(s_conn.svc, SCRATCH),
                                                             ByteSpan(s_conn.env, SCRATCH));
    if (!r.ok()) {
        ESP_LOGE(TAG, "%s %s: %s", verb, path, r.status().str());
        return 0;
    }
    if (!flush_outbound(&s_conn)) {
        return 0;
    }
    slot->id = id;
    slot->kind = kind;
    slot->status = 0;
    slot->msg = -1;
    slot->len = 0;
    slot->overflow = false;
    shrink_line(slot);   /* a stream ended inside a long line's handler kept its buffer */
    ESP_LOGI(TAG, "stream %lld: %s %s", (long long)id, verb, path);
    return id;
}

static bool send_body(int64_t id, const uint8_t *data, size_t len, bool end_body)
{
    BodyChunkView chunk{ ConstByteSpan(data, len), end_body };
    auto r = s_conn.session->StartOutboundBodyChunk(ServiceType::Daemon, id, chunk, ByteSpan(s_conn.svc, SCRATCH),
                                                    ByteSpan(s_conn.env, SCRATCH));
    if (!r.ok()) {
        ESP_LOGE(TAG, "body chunk: %s", r.status().str());
        return false;
    }
    return flush_outbound(&s_conn);
}

/* ---- Connect / disconnect ---- */

static void disconnect(const char *why)
{
    if (s_conn.tls) {
        ESP_LOGI(TAG, "disconnect: %s", why);
        esp_tls_conn_destroy(s_conn.tls);
    }
    if (s_conn.session) {
        s_conn.session->~ClientSession();
        heap_caps_free(s_conn.session);
    }
    if (s_conn.crypto) {
        s_conn.crypto->~PsaCryptoBackend();
        heap_caps_free(s_conn.crypto);
    }
    if (!s_conn.bufs_pooled) {
        uint8_t *bufs[] = { s_conn.ws, s_conn.rx, s_conn.tf, s_conn.sr, s_conn.svc, s_conn.env };
        for (uint8_t *b : bufs) {
            heap_caps_free(b);
        }
    }
    s_conn = conn_t{};
    for (auto &s : s_streams) {
        s.kind = K_NONE;
        s.len = 0;
        shrink_line(&s);   /* not held while disconnected */
    }
    s_connected = false;
}

static void forget_vm(void)
{
    free(s_vm.vm_token);
    s_vm = muse_hatch_vm_t{};
    s_vm_direct = false;
}

/* Fills s_vm from the account API (or the token itself). */
static bool resolve_vm(char *err, size_t err_cap)
{
    if (s_vm.vm_token) {
        return true;
    }
    char want[MUSE_VM_MAX + 1];
    muse_settings_hatch_vm(want);
    if (!muse_settings_hatch_token_len()) {
        /* No token of our own: use Link's Hatch account. */
        if (muse_link_hatch_vm(want, s_vm.vm_id, sizeof(s_vm.vm_id), s_vm.vm_name, sizeof(s_vm.vm_name),
                               &s_vm.vm_token)) {
            ESP_LOGI(TAG, "VM %s (%s) via Link", s_vm.vm_id, s_vm.vm_name);
            return true;
        }
        strlcpy(err, muse_link_hatch_linked() ? "Can't reach Muse's server" : "Not paired", err_cap);
        return false;
    }
    char *token = static_cast<char *>(malloc(MUSE_TOKEN_MAX + 1));
    if (!token) {
        strlcpy(err, "Out of memory", err_cap);
        return false;
    }
    muse_settings_hatch_token(token);
    int rc = muse_hatch_api_find_vm(token, want, &s_vm);
    if (rc == 0) {
        ESP_LOGI(TAG, "VM %s (%s)", s_vm.vm_id, s_vm.vm_name);
        free(token);
        return true;
    }
    if (want[0]) {
        /* Not a device token (or the API is down): try it as the VM's own token. */
        ESP_LOGW(TAG, "account API %s; using the token for VM %s directly",
                 rc == MUSE_HATCH_API_AUTH ? "rejected the token" : "failed", want);
        strlcpy(s_vm.vm_id, want, sizeof(s_vm.vm_id));
        s_vm.vm_token = token;
        s_vm_direct = true;
        return true;
    }
    free(token);
    strlcpy(err, rc == MUSE_HATCH_API_AUTH ? "Token rejected" : "Can't reach Muse's server", err_cap);
    return false;
}

static bool open_subscription(void)
{
    s_last_seq = 0;
    s_conn.sub_id = open_stream(K_SUB, "POST", "/chat/subscribe", "application/json", "application/x-ndjson", "{}",
                                true);
    return s_conn.sub_id != 0;
}

#if CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
/* TLS session resumption for the voice session's WebSocket, as Link's own
 * (main/noise_control.cpp, CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS): a
 * reconnect offers the last session, and an edge that kept it resumes (no
 * certificate chain, no ECDHE); one it doesn't resume falls back to a full
 * handshake, verified against the same CA bundle. Kept per host.
 * Session-task-owned. */
static esp_tls_client_session_t *s_tls_session;
static char *s_tls_session_host;

static void tls_resume_forget(void)
{
    if (s_tls_session) {
        esp_tls_free_client_session(s_tls_session);
    }
    free(s_tls_session_host);
    s_tls_session = nullptr;
    s_tls_session_host = nullptr;
}

static void tls_resume_offer(esp_tls_cfg_t &cfg)
{
    if (s_tls_session && (!s_tls_session_host || strcmp(s_tls_session_host, s_host) != 0)) {
        tls_resume_forget();
    }
    cfg.client_session = s_tls_session;
}

static void tls_resume_keep(esp_tls_t *tls)
{
    esp_tls_client_session_t *fresh = esp_tls_get_client_session(tls);
    char *copy = fresh ? strdup(s_host) : nullptr;
    if (!copy) {
        if (fresh) {
            esp_tls_free_client_session(fresh);
        }
        tls_resume_forget();
        return;
    }
    tls_resume_forget();
    s_tls_session = fresh;
    s_tls_session_host = copy;
}
#endif

static bool connect_once(char *err, size_t err_cap, int *http_status)
{
    *http_status = 0;
    conn_t &c = s_conn;
    c.tls = esp_tls_init();
    if (!c.tls) {
        strlcpy(err, "Out of memory", err_cap);
        return false;
    }
    esp_tls_cfg_t cfg = {};
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 15000;
#if CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
    tls_resume_offer(cfg);
#endif
    int64_t t0 = now_us();
    if (esp_tls_conn_new_sync(s_host, strlen(s_host), NOISE_PORT, &cfg, c.tls) != 1) {
        snprintf(err, err_cap, "Can't reach %.35s", s_host);
#if CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
        tls_resume_forget();   // never retry with a session that may be what failed
#endif
        return false;
    }
#if CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
    ESP_LOGI(TAG, "TLS in %lld ms%s", (long long)((now_us() - t0) / 1000),
             cfg.client_session ? ", last session offered" : "");
    tls_resume_keep(c.tls);
#endif
    int status = ws_upgrade(c.tls, s_vm.vm_id, s_vm.vm_token);
    *http_status = status;
    if (status != 101) {
        ESP_LOGW(TAG, "upgrade rejected: HTTP %d", status);
        if (status == 401 || status == 403) {
            strlcpy(err, "VM refused the token", err_cap);
        } else {
            snprintf(err, err_cap, "VM connect failed (HTTP %d)", status);
        }
        return false;
    }
    void *mem = psram_alloc(sizeof(PsaCryptoBackend));
    c.crypto = mem ? new (mem) PsaCryptoBackend() : nullptr;
    mem = c.crypto ? psram_alloc(sizeof(ClientSession)) : nullptr;
    c.session = mem ? new (mem) ClientSession(*c.crypto) : nullptr;
    if (s_pool_ready) {
        c.ws = s_pool.ws;
        c.rx = s_pool.rx;
        c.tf = s_pool.tf;
        c.sr = s_pool.sr;
        c.svc = s_pool.svc;
        c.env = s_pool.env;
        c.bufs_pooled = true;   /* disconnect leaves them reserved */
    } else {
        c.ws = static_cast<uint8_t *>(psram_alloc(ClientSession::kMaxOutboundWebSocketPayloadSize));
        c.rx = static_cast<uint8_t *>(psram_alloc(SCRATCH));
        c.tf = static_cast<uint8_t *>(psram_alloc(SCRATCH));
        c.sr = static_cast<uint8_t *>(psram_alloc(SCRATCH));
        c.svc = static_cast<uint8_t *>(psram_alloc(SCRATCH));
        c.env = static_cast<uint8_t *>(psram_alloc(SCRATCH));
    }
    if (!c.session || !c.ws || !c.rx || !c.tf || !c.sr || !c.svc || !c.env) {
        strlcpy(err, "Out of memory", err_cap);
        return false;
    }
    if (!noise_handshake(&c)) {
        strlcpy(err, "Noise handshake failed", err_cap);
        return false;
    }
    int fd = -1;
    if (esp_tls_get_conn_sockfd(c.tls, &fd) != ESP_OK || fd < 0) {
        strlcpy(err, "Socket error", err_cap);
        return false;
    }
    lwip_fcntl(fd, F_SETFL, lwip_fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    c.next_id = 1;
    c.last_rx_us = c.last_ping_us = c.last_use_us = now_us();
    s_connected = true;
    if (!open_subscription()) {
        strlcpy(err, "Subscribe failed", err_cap);
        return false;
    }
    ESP_LOGI(TAG, "connected to VM %s in %d ms", s_vm.vm_id, (int)((now_us() - t0) / 1000));
    return true;
}

static bool ensure_connected(void)
{
    if (s_connected) {
        return true;
    }
    if (!muse_hatch_configured() || !muse_wifi_connected()) {
        return false;
    }
    muse_hatch_report(MUSE_HATCH_TESTING, "Connecting...");
    muse_settings_hatch_host(s_host);
    if (!s_host[0]) {
        strlcpy(s_host, "hatch.metaaivm.com", sizeof(s_host));
    }
    char err[48] = "";
    int status = 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!resolve_vm(err, sizeof(err))) {
            break;
        }
        if (connect_once(err, sizeof(err), &status)) {
            /* The settings page shows the VM in its VM ID row. */
            s_busy_streak = 0;
            muse_hatch_report_vm(s_vm.vm_id);
            muse_hatch_report(MUSE_HATCH_REACHABLE, "");
            return true;
        }
        disconnect(err);
        /* A refused VM token may just be stale: fetch a fresh one once. */
        if ((status == 401 || status == 403) && !s_vm_direct) {
            forget_vm();
            continue;
        }
        break;
    }
    if (status == 502 || status == 503) {
        /* The edge is up (401 came back for a bare probe) but this VM's
         * session route is not. Counted, so the reconnect loop backs off
         * instead of hammering it. */
        if (s_busy_streak < 1000) {
            s_busy_streak++;
        }
        ESP_LOGW(TAG, "VM session route busy (HTTP %d), %d in a row", status, s_busy_streak);
    }
    ESP_LOGW(TAG, "connect failed: %s", err);
    muse_hatch_report(MUSE_HATCH_UNREACHABLE, err);
    return false;
}

/* ---- Resampling ---- */

static void resampler_init(resampler_t *r, int in_rate, int out_rate)
{
    r->step = (uint32_t)(((uint64_t)in_rate << 16) / out_rate);
    r->pos = 0;
    r->prev = 0;
}

/* Linear interpolation; state carries across calls. out must hold n*out/in + 2. */
static size_t resample(resampler_t *r, const int16_t *in, size_t n, int16_t *out)
{
    size_t o = 0;
    if (!n) {
        return 0;
    }
    /* Position 0 is the previous call's last sample, k is in[k-1]. */
    while ((r->pos >> 16) < n) {
        size_t i = r->pos >> 16;
        int32_t a = i ? in[i - 1] : r->prev;
        int32_t b = in[i];
        /* (b - a) spans 17 bits and the fraction 16, so the product needs 64. */
        out[o++] = (int16_t)(a + (int32_t)(((int64_t)(b - a) * (int64_t)(r->pos & 0xffff)) >> 16));
        r->pos += r->step;
    }
    r->pos -= n << 16;
    r->prev = in[n - 1];
    return o;
}

/* ---- Turn: dictation ---- */

static void turn_reset_streams(void)
{
    send_reset(s_turn.dict_id);
    send_reset(s_turn.chat_id);
    for (auto &s : s_streams) {
        if (s.kind == K_TTS) {
            send_reset(s.id);
        }
    }
}

static void turn_finish(void)
{
    turn_reset_streams();
    muse_tts_cancel();          /* a fetch for a message nobody will hear */
    if (const muse_tts_provider_t *tts = muse_tts_provider()) {
        tts->cancel();          /* an app provider's request goes with the turn */
    }
    s_turn.phase = P_IDLE;
    s_turn.dict_id = s_turn.chat_id = 0;
    s_turn.tts_msg = -1;
    s_turn.silent = false;
    s_turn.asr = false;
    s_turn.asr_len = 0;
    s_turn.mp3_len = 0;
}

static void turn_fail(const char *why)
{
    ESP_LOGW(TAG, "turn failed: %s", why);
    if (s_turn.text) {
        muse_hatch_console("error", why, nullptr);
    }
    emit(MUSE_HATCH_EV_ERROR, why);
    turn_finish();
}

/* Ends the turn once its reply is in; `complete` is false when it was cut off
 * (the turn ceiling hit while the reply was still arriving). The DONE event
 * then carries "REPLY INCOMPLETE" so the voice path can fail the turn instead
 * of ending a truncated reply as if it were whole (upstream 91410c5). */
static void turn_done(bool complete)
{
    if (s_turn.text) {
        muse_hatch_console("done", nullptr, "\"messages\":%d,\"complete\":%s", s_turn.nmsgs,
                           complete ? "true" : "false");
    }
    emit(MUSE_HATCH_EV_DONE, complete ? nullptr : "REPLY INCOMPLETE");
    turn_finish();
}

/* Defined below the turn code; turn_start() drops a stale session before it
 * opens a new turn. */
static void drop_connection(const char *why);

/* Ends any turn in progress and starts a fresh one. False if Hatch can't be reached. */
static bool turn_start(uint32_t gen, bool text)
{
    /* C4: a new turn invalidates audio fetched for the old one, whatever state
     * the previous turn ended in -- the fetch worker drops those bytes instead
     * of feeding them into this turn's reply. */
    muse_tts_new_turn();
    if (s_turn.phase != P_IDLE) {
        if (s_turn.text) {
            turn_fail("INTERRUPTED");
        } else {
            turn_finish();
        }
    }
    uint8_t *chunk = s_turn.chunk, *mp3 = s_turn.mp3, *note = s_turn.note;
    char *texts = s_turn.texts;
    s_turn = turn_t{};
    s_turn.chunk = chunk;
    s_turn.mp3 = mp3;
    s_turn.note = note;
    s_turn.texts = texts;
    s_turn.gen = gen;
    s_turn.text = text;
    s_turn.tts_msg = -1;
    memset(s_marks, 0, sizeof(s_marks));
    s_reply_shown[0] = '\0';
    s_turn.start_us = now_us();
    resampler_init(&s_turn.up, MIC_RATE, DICT_RATE);
    /* A session that has been silent for longer than two keepalive intervals
     * is not worth a request: the relay or a NAT can drop the tunnel while
     * s_connected still says "up", and then the turn's first POST is the one
     * that finds out -- the owner sees "CAN'T REACH MUSE" and presses again.
     * Drop it here, so the turn opens on a fresh session instead. P_IDLE was
     * just restored above, so drop_connection() cannot fail a turn. */
    if (s_connected && now_us() - s_conn.last_rx_us > 2 * PING_US) {
        drop_connection("stale before turn");
    }
    /* The reply's speech service is idle from here until the first sentence
     * lands, and that gap is 4-7 s of the model writing: worth spending it on
     * the TTS connection's TLS handshake instead of making the listener wait
     * for it afterwards (user 2026-11-10, reply TTS latency). */
    muse_tts_prewarm();
    if (!ensure_connected()) {
        /* A 502 from the VM's session route is not the same as an unreachable
         * server: say what it is, so the press is not retried against a route
         * that is down for a known reason. */
        turn_fail(!muse_hatch_configured() ? "MUSE NOT SET UP"
                                           : s_busy_streak ? "MUSE IS BUSY" : "CAN'T REACH MUSE");
        return false;
    }
    return true;
}

static void turn_begin(uint32_t gen)
{
    if (!turn_start(gen, false)) {
        return;
    }
    const bool want_asr = muse_settings_asr();
    if (want_asr && !s_asr_pcm) {
        /* 480 KB only when Local ASR is actually used (1.6b review s-1):
         * the ASR-off boot keeps this PSRAM free. A failed allocation still
         * falls back to a voice note (1.6a review, Minor). */
        s_asr_pcm = static_cast<uint8_t *>(psram_alloc(ASR_MAX_BYTES));
        if (!s_asr_pcm) {
            ESP_LOGW(TAG, "no PSRAM for the ASR buffer; falling back to a voice note");
        }
    }
    s_turn.asr = want_asr && s_asr_pcm;
    if (want_asr && !s_asr_pcm) {
        ESP_LOGW(TAG, "no ASR buffer: falling back to a voice note");
    }
    if (s_turn.asr) {
        s_turn.asr_len = 0;
        s_turn.phase = P_LISTEN;
        return;
    }
    if (VOICE_NOTE) {
        if (!open_note()) {
            disconnect("chat open failed");
            turn_fail("CAN'T REACH MUSE");
            return;
        }
        s_turn.phase = P_LISTEN;
        return;
    }
    char path[64];
    snprintf(path, sizeof(path), "/api/voice/dictation?sample_rate_hz=%d", DICT_RATE);
    s_turn.dict_id = open_stream(K_DICT, "POST", path, nullptr, "application/x-ndjson", nullptr, false);
    if (!s_turn.dict_id) {
        disconnect("dictation open failed");
        turn_fail("CAN'T REACH MUSE");
        return;
    }
    s_turn.phase = P_LISTEN;
}

/* Moves mic audio to the dictation stream, paced like a live mic. */
static bool pump_mic(void)
{
    static int16_t in[MIC_RATE / 50];
    static int16_t up[MIC_RATE / 50 * DICT_RATE / MIC_RATE + 4];
    bool did = false;
    for (;;) {
        /* Never run more than a second ahead of real time: the ASR upstream drops floods. */
        double elapsed = (now_us() - s_turn.start_us) / 1e6;
        if ((s_turn.sent24 + DICT_CHUNK_BYTES / 2) / (double)DICT_RATE > 1.0 + 1.5 * elapsed) {
            return did;
        }
        size_t got = xStreamBufferReceive(s_in, in, sizeof(in), 0) / sizeof(int16_t);
        if (!got) {
            break;
        }
        did = true;
        size_t n = resample(&s_turn.up, in, got, up);
        const uint8_t *p = reinterpret_cast<const uint8_t *>(up);
        size_t bytes = n * sizeof(int16_t);
        while (bytes) {
            size_t take = DICT_CHUNK_BYTES - s_turn.chunk_len < bytes ? DICT_CHUNK_BYTES - s_turn.chunk_len : bytes;
            memcpy(s_turn.chunk + s_turn.chunk_len, p, take);
            s_turn.chunk_len += take;
            p += take;
            bytes -= take;
            if (s_turn.chunk_len == DICT_CHUNK_BYTES) {
                if (!send_body(s_turn.dict_id, s_turn.chunk, DICT_CHUNK_BYTES, false)) {
                    return false;
                }
                s_turn.sent24 += DICT_CHUNK_BYTES / 2;
                s_turn.chunk_len = 0;
            }
        }
    }
    if (s_turn.end_requested && !s_turn.end_sent) {
        if (s_turn.chunk_len && !send_body(s_turn.dict_id, s_turn.chunk, s_turn.chunk_len, false)) {
            return false;
        }
        s_turn.sent24 += s_turn.chunk_len / 2;
        s_turn.chunk_len = 0;
        if (!send_body(s_turn.dict_id, nullptr, 0, true)) {
            return false;
        }
        s_turn.end_sent = true;
        s_turn.end_sent_us = now_us();
        s_turn.phase = P_WAIT_FINAL;
        ESP_LOGI(TAG, "sent %.2fs of speech", (double)s_turn.sent24 / DICT_RATE);
    }
    return true;
}

/* ---- Turn: voice note ---- */

/* Base64-encodes the staged PCM into one body chunk; `last` pads and closes the request. */
static bool send_note_part(bool last)
{
    char *o = reinterpret_cast<char *>(s_turn.chunk);
    o += muse_hatch_base64(s_turn.note, s_turn.note_len, o);
    if (last) {
        memcpy(o, MUSE_HATCH_NOTE_TAIL, sizeof(MUSE_HATCH_NOTE_TAIL) - 1);
        o += sizeof(MUSE_HATCH_NOTE_TAIL) - 1;
    }
    size_t n = o - reinterpret_cast<char *>(s_turn.chunk);
    s_turn.body_sent += n;
    s_turn.note_len = 0;
    return send_body(s_turn.chat_id, s_turn.chunk, n, last);
}

/*
 * Opens the chat request at the press and streams the note while it's
 * recorded, so only the last chunk goes out after the release. The length
 * isn't known until the end, so the WAV header gives the streaming "unknown"
 * size and the server reads to the end of the data.
 */
static bool open_note(void)
{
    s_turn.chat_id = open_stream(K_CHAT, "POST", "/chat/stream", "application/json", nullptr, nullptr, false);
    if (!s_turn.chat_id) {
        return false;
    }
    s_turn.body_sent = sizeof(MUSE_HATCH_NOTE_HEAD) - 1;
    if (!send_body(s_turn.chat_id, reinterpret_cast<const uint8_t *>(MUSE_HATCH_NOTE_HEAD), sizeof(MUSE_HATCH_NOTE_HEAD) - 1, false)) {
        return false;
    }
    muse_hatch_wav_header(s_turn.note, MIC_RATE);
    s_turn.note_len = MUSE_HATCH_WAV_HEADER;
    return true;
}

/* Moves the mic into the note request; on release, sends the rest and waits for the reply. */
static bool record_note(void)
{
    for (;;) {
        size_t room = NOTE_PART_BYTES - s_turn.note_len;
        size_t left = NOTE_MAX_BYTES - s_turn.pcm_bytes;
        room = (room < left ? room : left) & ~(size_t)1;
        size_t got = room ? xStreamBufferReceive(s_in, s_turn.note + s_turn.note_len, room, 0) : 0;
        if (!got) {
            break;
        }
        s_turn.note_len += got;
        s_turn.pcm_bytes += got;
        if (s_turn.note_len == NOTE_PART_BYTES && !send_note_part(false)) {
            return false;
        }
    }
    if (!s_turn.end_requested && s_turn.pcm_bytes < NOTE_MAX_BYTES) {
        return true;
    }
    mark(M_RELEASE);
    double secs = (double)s_turn.pcm_bytes / (MIC_RATE * 2);
    if (secs < 0.3) {
        turn_fail("DIDN'T CATCH THAT");   /* resets the half-sent request */
        return true;
    }
    if (!send_note_part(true)) {
        return false;
    }
#if CONFIG_MUSE_RESEND_NOTES
    s_turn.note_up = true;   /* from here Muse may have it, ack or not */
#endif
    ESP_LOGI(TAG, "voice note: %.2fs, %u byte request", secs, (unsigned)s_turn.body_sent);
    mark(M_SENT);
    s_turn.chat_posted = true;
    s_turn.chat_us = s_turn.last_event_us = now_us();
    s_turn.phase = P_WAIT_REPLY;
    return true;
}

/*
 * Posts `text` to the chat and waits for the reply. A long message goes up in
 * parts, since each frame has to fit SCRATCH.
 */
static void send_chat(const char *text, const char *modality, bool spoken)
{
    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "message", text);
    cJSON_AddStringToObject(body, "output_modality", modality);
    if (spoken) {
        /* A spoken turn names the device, so Muse answers in short plain
         * sentences without Markdown -- which is what the sentence-by-sentence
         * TTS wants (upstream 314). A typed turn keeps full replies. */
        cJSON_AddStringToObject(body, "device", MUSE_CHAT_SPOKEN_DEVICE);
    }
    char *json = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    size_t len = json ? strlen(json) : 0;
    bool whole = len <= CHAT_PART;
    bool ok = false;
    /* One automatic retry on a fresh session. The long-lived connection can be
     * dead without s_connected knowing (a relay restart, a NAT timeout), and
     * the first POST is what finds out -- the owner then pressed again until
     * it went through. Reconnecting here does that press for them. A turn that
     * never got an ack cannot have reached Muse, so the retry cannot post the
     * same message twice. */
    for (int attempt = 0; json && attempt < 2; attempt++) {
        s_turn.chat_id = open_stream(K_CHAT, "POST", "/chat/stream", "application/json", nullptr,
                                     whole ? json : nullptr, whole);
        ok = s_turn.chat_id != 0;
        for (size_t off = 0; ok && !whole && off < len; off += CHAT_PART) {
            size_t n = len - off < CHAT_PART ? len - off : CHAT_PART;
            ok = send_body(s_turn.chat_id, reinterpret_cast<const uint8_t *>(json) + off, n, off + n == len);
        }
        if (ok || attempt > 0) {
            break;
        }
        ESP_LOGW(TAG, "chat/stream failed, reconnecting once");
        disconnect("chat/stream retry");
        if (!ensure_connected()) {
            break;
        }
    }
    cJSON_free(json);
    if (!ok) {
        disconnect("chat/stream failed");
        turn_fail("CAN'T REACH MUSE");
        return;
    }
    s_turn.body_sent = len;
    s_turn.chat_us = s_turn.last_event_us = now_us();
    /* Only a POST that reached Muse counts as delivered. A failed or empty
     * transcript keeps chat_posted false so the note path can hold/retry
     * instead of being treated as already posted (review n-2, 1.6b). */
    s_turn.chat_posted = true;
    s_turn.phase = P_WAIT_REPLY;
}

/* heard_caption: show the transcript on screen. The local ASR path passes
 * false -- the text goes to Muse without being printed on the face. */
static void post_chat(const char *text, bool heard_caption)
{
    if (s_turn.chat_posted) {
        return;
    }
    send_reset(s_turn.dict_id);
    s_turn.dict_id = 0;
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') {
        text++;
    }
    if (!*text) {
        turn_fail("DIDN'T CATCH THAT");
        return;
    }
    ESP_LOGI(TAG, "heard: \"%s\"", text);
    if (heard_caption) {
        emit(MUSE_HATCH_EV_HEARD, text);
    }
    send_chat(text, "text", true);
}

/* ---- Turn: local ASR ---- */

/* /asr on the same speech server the replies use: the stored host (or the
 * compiled TTS endpoint when the host field is empty), with the shared key as
 * k=. The device sends 16 kHz PCM, so X-Sample-Rate says 16000. */
static bool asr_gateway_url(char *out, size_t cap)
{
    char url[MUSE_SPEECH_URL_MAX + 1] = {0}, voice[MUSE_SPEECH_VOICE_MAX + 1] = {0};
    char key[MUSE_SPEECH_KEY_MAX + 1] = {0}, rate[MUSE_SPEECH_RATE_MAX + 1] = {0};
    muse_settings_speech(url, sizeof(url), voice, sizeof(voice), key, sizeof(key), rate, sizeof(rate));
    char base[MUSE_SPEECH_URL_MAX + 16] = {0};
    if (url[0]) {
        if (strstr(url, "://")) {
            strlcpy(base, url, sizeof(base));
        } else {
            strlcpy(base, "https://", sizeof(base));
            strlcat(base, url, sizeof(base));
        }
    } else {
        strlcpy(base, CONFIG_MUSE_TTS_URL, sizeof(base));
    }
    if (!key[0]) {
        /* The settings page promises the compiled endpoint as the fallback
         * key too: a custom host with an empty key still needs the shared k=
         * (1.6a review, Minor). */
        const char *q = strchr(CONFIG_MUSE_TTS_URL, '?');
        const char *at = q ? strstr(q, "k=") : nullptr;
        if (at) {
            at += 2;
            size_t n = strcspn(at, "&");
            if (n >= sizeof(key)) {
                n = sizeof(key) - 1;
            }
            memcpy(key, at, n);
            key[n] = '\0';
        }
    }
    char *scheme = strstr(base, "://");
    if (!scheme) {
        return false;
    }
    char *host = scheme + 3;
    char *cut = strpbrk(host, "/?#");
    if (cut) {
        *cut = '\0';
    }
    if (!host[0]) {
        return false;
    }
    strlcpy(out, base, cap);
    if (strlcat(out, "/asr", cap) >= cap) {
        return false;
    }
    if (key[0]) {
        size_t used = strlen(out);
        if (used + 4 + strlen(key) >= cap) {
            return false;
        }
        strlcat(out, "?k=", cap);
        strlcat(out, key, cap);
    }
    return true;
}

static char s_asr_resp[ASR_RESP_MAX];
static size_t s_asr_resp_len;
static bool s_asr_resp_overflow;

static void asr_resp_sink(const uint8_t *data, size_t len, void *ctx)
{
    (void)ctx;
    size_t room = s_asr_resp_len + 1 < sizeof(s_asr_resp)
                      ? sizeof(s_asr_resp) - 1 - s_asr_resp_len
                      : 0;
    size_t n = len < room ? len : room;
    if (n) {
        memcpy(s_asr_resp + s_asr_resp_len, data, n);
        s_asr_resp_len += n;
        s_asr_resp[s_asr_resp_len] = '\0';
    }
    if (n < len) {
        s_asr_resp_overflow = true;   /* say so instead of parsing a cut JSON */
    }
}

/* Copies `text` into `out[0..cap)` without leaving a partial UTF-8 code
 * point at the end (1.6b review m-7). When the text exceeds cap-1 bytes,
 * back up over continuation bytes to the start of the cut code point. */
static void utf8_truncate_copy(char *out, size_t cap, const char *text)
{
    if (!out || cap == 0) {
        return;
    }
    size_t n = strlen(text);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(out, text, n);
    out[n] = '\0';
}

static bool asr_transcribe(char *out, size_t cap, char *err, size_t errcap)
{
    char url[MUSE_SPEECH_URL_MAX + MUSE_SPEECH_KEY_MAX + 32] = {0};
    if (!asr_gateway_url(url, sizeof(url))) {
        strlcpy(err, "ASR NOT SET UP", errcap);
        return false;
    }
    s_asr_resp_len = 0;
    s_asr_resp[0] = '\0';
    s_asr_resp_overflow = false;
    const muse_tts_header_t hdrs[] = {
        { "X-Sample-Rate", "16000" },
    };
    int status = 0;
    int64_t t0 = esp_timer_get_time();
    int r = muse_tts_post_raw(url, s_asr_pcm, s_turn.asr_len, ASR_HTTP_TIMEOUT_MS,
                              hdrs, sizeof(hdrs) / sizeof(hdrs[0]), &status, asr_resp_sink, nullptr);
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    if (r != 1) {
        if (r == 0) {
            snprintf(err, errcap, "ASR HTTP %d", status);
        } else if (r == -2) {
            strlcpy(err, "ASR BUSY", errcap);
        } else {
            strlcpy(err, "ASR FAILED", errcap);
        }
        ESP_LOGW(TAG, "asr failed: %s (%d ms, %u bytes)", err, ms, (unsigned)s_turn.asr_len);
        return false;
    }
    if (s_asr_resp_overflow) {
        strlcpy(err, "ASR REPLY TOO LONG", errcap);
        ESP_LOGW(TAG, "asr reply cut at %u bytes", (unsigned)s_asr_resp_len);
        return false;
    }
    cJSON *root = cJSON_Parse(s_asr_resp);
    if (!root) {
        strlcpy(err, "ASR BAD REPLY", errcap);
        ESP_LOGW(TAG, "asr bad reply (%u bytes, %d ms)", (unsigned)s_asr_resp_len, ms);
        return false;
    }
    cJSON *ok_item = cJSON_GetObjectItemCaseSensitive(root, "ok");
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(root, "text"));
    if (!ok_item || !cJSON_IsTrue(ok_item)) {
        cJSON_Delete(root);
        strlcpy(err, "ASR REJECTED", errcap);
        ESP_LOGW(TAG, "asr rejected (ok!=true, %u bytes, %d ms)", (unsigned)s_asr_resp_len, ms);
        return false;
    }
    if (!text) {
        cJSON_Delete(root);
        strlcpy(err, "ASR BAD REPLY", errcap);
        ESP_LOGW(TAG, "asr bad reply (%u bytes, %d ms)", (unsigned)s_asr_resp_len, ms);
        return false;
    }
    const char *first = text;
    while (*first == ' ' || *first == '\t' || *first == '\r' || *first == '\n') {
        first++;
    }
    if (!*first) {
        /* Whitespace-only is the same no-speech result as an empty string:
         * without this it slipped past m-9 and could hold/retry the take
         * (1.6c review A-1). */
        cJSON_Delete(root);
        strlcpy(err, "ASR EMPTY", errcap);
        ESP_LOGI(TAG, "asr empty transcript (%d ms)", ms);
        return false;
    }
    utf8_truncate_copy(out, cap, text);
    ESP_LOGI(TAG, "asr: %u bytes, %u chars, %d ms", (unsigned)s_turn.asr_len,
             (unsigned)strlen(out), ms);
    cJSON_Delete(root);
    return true;
}

/* Sends the recorded take as a Muse voice note: the fallback when the ASR
 * gateway cannot be reached, so the turn still lands instead of dropping the
 * audio the speaker just gave. */
static bool send_buffered_note(void)
{
    if (!s_turn.note || !open_note()) {
        return false;
    }
    size_t off = 0;
    while (off + 1 < s_turn.asr_len) {
        size_t room = NOTE_PART_BYTES - s_turn.note_len;
        room &= ~(size_t)1;
        if (!room) {
            return false;
        }
        size_t n = s_turn.asr_len - off;
        if (n > room) {
            n = room;
        }
        n &= ~(size_t)1;
        if (!n) {
            break;
        }
        memcpy(s_turn.note + s_turn.note_len, s_asr_pcm + off, n);
        s_turn.note_len += n;
        s_turn.pcm_bytes += n;
        off += n;
        bool last = off + 1 >= s_turn.asr_len;
        if (s_turn.note_len == NOTE_PART_BYTES || last) {
            if (!send_note_part(last)) {
                return false;
            }
        }
    }
#if CONFIG_MUSE_RESEND_NOTES
    s_turn.note_up = (true);   /* from here Muse may have the note, ack or not */
#endif
    s_turn.chat_posted = true;
    s_turn.chat_us = s_turn.last_event_us = now_us();
    s_turn.phase = P_WAIT_REPLY;
    mark(M_SENT);
    ESP_LOGI(TAG, "asr fallback: voice note %.2fs, %u byte request",
             (double)(s_turn.asr_len / 2) / MIC_RATE, (unsigned)s_turn.body_sent);
    return true;
}

static void asr_deliver(void)
{
    const uint32_t gen = s_turn.gen;
    char text[1024] = {0};
    char err[48] = {0};
    bool ok = asr_transcribe(text, sizeof(text), err, sizeof(err));
    if (gen != s_gen.load() || s_turn.phase != P_LISTEN) {
        return;   /* cancelled or replaced while the upload was in flight */
    }
    if (ok) {
        if (!text[0]) {
            s_turn.asr_empty = true;
            turn_fail("DIDN'T CATCH THAT");
            return;
        }
        post_chat(text, false);
        return;
    }
    if (!strcmp(err, "ASR EMPTY")) {
        /* Accepted behaviour from 1.6b (m-9): an empty transcript is a
         * no-speech result, not a retryable failure; do not hold the audio. */
        s_turn.asr_empty = true;
        turn_fail("DIDN'T CATCH THAT");
        return;
    }
    ESP_LOGW(TAG, "asr unavailable (%s): falling back to a Muse voice note", err);
    if (!send_buffered_note()) {
        turn_fail("CAN'T REACH MUSE");
    }
}

/* Collects the take from s_in; once the release landed, uploads it once. */
static bool pump_asr(void)
{
    for (;;) {
        size_t room = ASR_MAX_BYTES - s_turn.asr_len;
        room &= ~(size_t)1;
        if (!room) {
            break;
        }
        size_t got = xStreamBufferReceive(s_in, s_asr_pcm + s_turn.asr_len, room, 0);
        if (!got) {
            break;
        }
        s_turn.asr_len += got;
    }
    if (!s_turn.end_requested || s_turn.end_sent) {
        return true;
    }
    mark(M_RELEASE);
    s_turn.asr_len &= ~(size_t)1;
    double secs = (double)(s_turn.asr_len / 2) / MIC_RATE;
    if (secs < 0.3) {
        turn_fail("DIDN'T CATCH THAT");
        return true;
    }
    s_turn.end_sent = true;
    asr_deliver();
    return true;
}

/* A typed turn: the text goes straight to the chat. */
static void text_begin(const char *text)
{
    if (!turn_start(0, true)) {
        return;
    }
    ESP_LOGI(TAG, "typed turn: %u bytes", (unsigned)strlen(text));
    send_chat(text, "text", false);
    if (s_turn.phase == P_WAIT_REPLY) {
        mark(M_SENT);
        muse_hatch_console("sent", nullptr, "\"bytes\":%u", (unsigned)strlen(text));
    }
}

static void on_dictation_line(cJSON *line)
{
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(line, "type"));
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(line, "text"));
    if (!type) {
        return;
    }
    char heard[1024];
    if (!strcmp(type, "partial") && text) {
        strlcpy(s_turn.partial, text, sizeof(s_turn.partial));
        snprintf(heard, sizeof(heard), "%s%s%s", s_turn.committed, s_turn.committed[0] ? " " : "", text);
        emit(MUSE_HATCH_EV_HEARD, heard);
    } else if (!strcmp(type, "final")) {
        snprintf(heard, sizeof(heard), "%s%s%s", s_turn.committed, s_turn.committed[0] && text ? " " : "",
                 text ? text : "");
        s_turn.partial[0] = '\0';
        if (s_turn.end_sent) {
            post_chat(heard, true);
        } else {
            /* A mid-utterance segment; the rest follows. */
            strlcpy(s_turn.committed, heard, sizeof(s_turn.committed));
            emit(MUSE_HATCH_EV_HEARD, heard);
        }
    } else if (!strcmp(type, "error")) {
        char *s = cJSON_PrintUnformatted(line);
        ESP_LOGW(TAG, "dictation: %s", s ? s : "error");
        cJSON_free(s);
    }
}

static void on_dictation_end(bool ok)
{
    s_turn.dict_id = 0;
    if (s_turn.chat_posted || s_turn.phase == P_IDLE) {
        return;
    }
    if (!s_turn.end_sent) {
        turn_fail(ok ? "MUSE STOPPED LISTENING" : "MUSE COULDN'T LISTEN");
        return;
    }
    char heard[1024];
    snprintf(heard, sizeof(heard), "%s%s%s", s_turn.committed, s_turn.committed[0] ? " " : "", s_turn.partial);
    post_chat(heard, true);
}

/* ---- Turn: reply ---- */

static int find_msg(const char *id)
{
    for (int i = 0; i < s_turn.nmsgs; i++) {
        if (!strcmp(s_turn.msgs[i].id, id)) {
            return i;
        }
    }
    return -1;
}

static bool is_user_id(const char *id)
{
    return id && id[0] && (!strcmp(id, s_turn.user_ids[0]) || !strcmp(id, s_turn.user_ids[1]));
}

/* The message `id` if it belongs to this turn, binding it on first sight; else -1. */
static int bind_msg(const char *id, cJSON *payload)
{
    if (muse_chat_is_rejected(&s_turn.rejected, id)) {
        return -1;
    }
    int i = find_msg(id);
    if (i >= 0 || s_turn.phase != P_WAIT_REPLY) {
        return i;
    }
    const char *parent = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "reply_to_message_id"));
    if (!parent) {
        parent = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "parent_message_id"));
    }
    /* Once the ack names our message, replies to anything else are someone else's. */
    if (parent && parent[0] && s_turn.acked && !is_user_id(parent) && find_msg(parent) < 0) {
        muse_chat_reject(&s_turn.rejected, id);
        return -1;
    }
    if ((!parent || !parent[0]) && s_turn.rejected.overflow) {
        return -1;
    }
    if (s_turn.nmsgs == MAX_MSGS) {
        return -1;
    }
    msg_t &m = s_turn.msgs[s_turn.nmsgs];
    m = msg_t{};
    strlcpy(m.id, id, sizeof(m.id));
    if (s_turn.texts) {
        /* A new message's caption slice must read as empty before its first
         * delta: psram_alloc is not zeroed and the buffer is reused turn to
         * turn, so the next turn's streaming loop could see old text. */
        s_turn.texts[s_turn.nmsgs * TEXT_MAX] = '\0';
    }
    return s_turn.nmsgs++;
}

static void append_text(msg_t &m, const char *text)
{
    /* Bounded walk in case a caller ever hands us a longer/non-terminated
     * buffer (1.6c review D-2); replies are far shorter in practice. */
    size_t add = strnlen(text, 4096);
    if (s_turn.texts) {
        char *full = s_turn.texts + (&m - s_turn.msgs) * TEXT_MAX;
        if (!m.len) {
            full[0] = '\0';
        }
        /* Append whole UTF-8 characters even when the caption buffer is
         * nearly full: strlcat cuts mid-character, and the caption would
         * end in a broken glyph. Same trick as muse_chat_link.c's
         * text_append. m.len below still counts every byte sent. */
        size_t used = strlen(full);
        size_t n = add;
        if (used + n >= TEXT_MAX) {
            n = TEXT_MAX - used - 1;
            while (n && ((unsigned char)text[n] & 0xc0) == 0x80) n--;
        }
        memcpy(full + used, text, n);
        full[used + n] = '\0';
    }
    m.len += add;
    size_t have = strlen(m.tail);
    if (add >= sizeof(m.tail) - 1) {
        strlcpy(m.tail, text + add - (sizeof(m.tail) - 1), sizeof(m.tail));
        return;
    }
    if (have + add >= sizeof(m.tail)) {
        size_t drop = have + add - (sizeof(m.tail) - 1);
        memmove(m.tail, m.tail + drop, have - drop + 1);
    }
    strlcat(m.tail, text, sizeof(m.tail));
}

/* Reading pace for the silent path (no TTS, or TTS refused): what the
 * captions will actually show -- the kept TEXT_MAX-1 bytes -- not the full
 * reply. m.len also counts bytes the caption buffer dropped, so pacing to
 * it would leave the captions finished but the turn silent for a while
 * (upstream 793eca7). Without a texts buffer m.len is all there is. */
static uint32_t silent_frames(const msg_t &m, int idx)
{
    size_t kept = s_turn.texts
                      ? strnlen(s_turn.texts + idx * TEXT_MAX, TEXT_MAX - 1)
                      : m.len;
    return (uint32_t)(kept * MIC_RATE / TEXT_CHARS_PER_S);
}

/*
 * Shows a reply that hasn't started speaking: its opening lines, which the
 * speech starts with, so they can be read while the audio is on its way.
 * The spoken captions carry on from there.
 */static void show_reply_start(const msg_t &m)
{
    char line[EV_TEXT];
    if (s_turn.texts) {
        if (!muse_hatch_caption_at_n(s_turn.texts + (&m - s_turn.msgs) * TEXT_MAX, TEXT_MAX - 1,
                                     0, line, sizeof(line))) {
            return;
        }
    } else {
        muse_hatch_tail_words(m.tail, line, sizeof(line));
    }
    if (strcmp(line, s_reply_shown) != 0) {
        strlcpy(s_reply_shown, line, sizeof(s_reply_shown));
        emit(MUSE_HATCH_EV_REPLY, line);
    }
}

static void message_done(int i, const char *final_text)
{
    msg_t &m = s_turn.msgs[i];
    if (m.done) {
        return;
    }
    m.done = true;
    mark(M_DONE);
    if (s_turn.text) {
        /* The whole text if the pieces didn't add up to it (a line skipped, say): the reader uses it instead. */
        size_t n = m.len;
        if (final_text && final_text[0] && strlen(final_text) != m.len) {
            n = strlen(final_text);
            muse_hatch_console("final", final_text, "\"msg\":%d", i);
        }
        muse_hatch_console("message_done", nullptr, "\"msg\":%d,\"bytes\":%u", i, (unsigned)n);
        ESP_LOGI(TAG, "message %s done (%u chars)", m.id, (unsigned)n);
        return;
    }
    if (!m.len && final_text && final_text[0]) {
        append_text(m, final_text);
    }
    if (m.len && m.tts == TTS_NONE) {
        m.tts = TTS_QUEUED;
    }
    ESP_LOGI(TAG, "message %s done (%u chars)", m.id, (unsigned)m.len);
}

static const char *msg_id(cJSON *payload, cJSON *event)
{
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "message_id"));
    if (!id || !id[0]) {
        id = cJSON_GetStringValue(cJSON_GetObjectItem(event, "message_id"));
    }
    if (!id || !id[0]) {
        id = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "id"));
    }
    return id && id[0] ? id : nullptr;
}

static void on_event(cJSON *line)
{
    if (strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(line, "type")) ?: "", "event") != 0) {
        return;   /* the subscription ack */
    }
    cJSON *seq = cJSON_GetObjectItem(line, "seq");
    if (cJSON_IsNumber(seq)) {
        int64_t v = (int64_t)seq->valuedouble;
        if (v > 0 && v <= s_last_seq) {
            return;
        }
        s_last_seq = v > s_last_seq ? v : s_last_seq;
    }
    if (s_turn.phase != P_WAIT_REPLY) {
        return;
    }
    const char *event = cJSON_GetStringValue(cJSON_GetObjectItem(line, "event")) ?: "";
    cJSON *payload = cJSON_GetObjectItem(line, "payload");

    if (!strcmp(event, "agent.status") || !strcmp(event, "task.status")) {
        const char *code = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "activity_code"));
        const char *status = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "status"));
        bool was = s_turn.agent_busy;
        if (code) {
            s_turn.agent_busy = code[0] && strcmp(code, "online") && strcmp(code, "idle");
        } else if (status) {
            s_turn.agent_busy = status[0] && strcmp(status, "completed") && strcmp(status, "failed");
        }
        if (s_turn.text && s_turn.agent_busy != was) {
            muse_hatch_console("busy", nullptr, "\"on\":%s", s_turn.agent_busy ? "true" : "false");
        }
        s_turn.last_event_us = now_us();
        return;
    }
    bool start = !strcmp(event, "delta.message_start");
    bool append = !strcmp(event, "delta.text_append");
    bool done = !strcmp(event, "delta.message_done");
    bool full = !strcmp(event, "message.assistant");
    if (!start && !append && !done && !full) {
        return;
    }
    const char *id = msg_id(payload, line);
    int i = id ? bind_msg(id, payload) : -1;
    if (i < 0) {
        return;
    }
    s_turn.last_event_us = s_turn.last_content_us = now_us();
    msg_t &m = s_turn.msgs[i];
    if (append) {
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "text"));
        if (text && text[0] && s_turn.text) {
            mark(M_TEXT);
            m.len += strlen(text);
            muse_hatch_console("text", text, "\"msg\":%d", i);
        } else if (text && text[0]) {
            mark(M_TEXT);
            append_text(m, text);
            show_reply_start(m);   /* ignored once the speech starts */
        }
    } else if (done || full) {
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "display_text"));
        if (!text) {
            text = cJSON_GetStringValue(cJSON_GetObjectItem(payload, "content"));
        }
        cJSON *ready = cJSON_GetObjectItem(payload, "display_text_ready");
        if (done || !cJSON_IsFalse(ready)) {
            message_done(i, text);
        }
    }
}

static void on_chat_ack(stream_t *s)
{
    s->line[s->len] = '\0';
    cJSON *root = cJSON_Parse(s->line);
    cJSON *result = cJSON_GetObjectItem(root, "result");
    cJSON *obj = cJSON_IsObject(result) ? result : root;
    const char *keys[] = { "message_id", "reply_to_message_id" };
    for (int k = 0; k < 2; k++) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(obj, keys[k]));
        if (id) {
            strlcpy(s_turn.user_ids[k], id, sizeof(s_turn.user_ids[k]));
        }
    }
    s_turn.acked = true;
    mark(M_ACK);
    ESP_LOGI(TAG, "chat/stream ack: user message %s", s_turn.user_ids[0]);
    cJSON_Delete(root);
    emit(MUSE_HATCH_EV_SENT, nullptr);
}

/* ---- Turn: speech ---- */

#if CONFIG_MUSE_STREAMING_TTS
/*
 * Streaming speech: speak the first unfinished message's next sentence as
 * soon as it is complete, without waiting for message_done. Order is strict:
 * a later message never starts while an earlier one still has unspoken
 * buffered text or has not finished arriving, so replies never overtake
 * each other. A finished message flushes its tail even without a boundary.
 *
 * The sentences of one message are one continuous MP3 stream: the next one is
 * queued while the one playing still has audio left (muse_tts_enqueue), so the
 * gap between them is the service's first byte rather than its whole synthesis
 * time. The decoder and the MP3 buffer are therefore reset once per message,
 * not once per sentence.
 */

/* Hands one sentence to the speech service. `first` starts the message: it owns
 * pcm_start, the MP3 buffer and the decoder, so that the sentences after it
 * simply append to the stream already being played. `last` is the message's
 * final unit (C2): the fetch tags its last request &last=1, so the bridge can
 * mark the last chunk and the turn can end on the drained audio. */
static void hand_sentence(int i, const char *text, size_t unit, size_t buffered, bool last)
{
    msg_t &m = s_turn.msgs[i];
    if (unit == 0) {
        return;
    }
    if (unit > TEXT_MAX) {
        /* Cannot fit unit_text. Stop this message's speech instead of
         * retrying the same unit on every pass until timeout (1.6c D-1). */
        ESP_LOGW(TAG, "message %s speech unit %u exceeds %u bytes; stopping",
                 m.id, (unsigned)unit, (unsigned)TEXT_MAX);
        m.tts = TTS_FINISHED;
        return;
    }
    bool first = (s_turn.tts_msg < 0);
    char unit_text[TEXT_MAX + 1];
    memcpy(unit_text, text, unit);
    unit_text[unit] = '\0';
    ESP_LOGI(TAG, "speaking message %s sentence %u chars (%u/%u buffered)", m.id, (unsigned)unit,
             (unsigned)(m.spoken + unit), (unsigned)buffered);
    bool ok = first ? muse_tts_speak(unit_text, last) : muse_tts_enqueue(unit_text, last);
    if (!ok) {
        if (!first) {
            return;   /* queue full or no fetch: try again on the next pass */
        }
        /* Nothing is coming back: read the rest at reading pace so the turn
         * still ends on its own. pace_silently() finishes it. */
        m.pcm_start = s_turn.pcm_out;
        s_turn.tts_msg = i;
        m.tts = TTS_ACTIVE;
        s_turn.silent = true;
        m.pcm_frames = silent_frames(m, i);
        return;
    }
    if (first) {
        /* The message starts here: it owns the MP3 buffer, the decoder and the
         * caption clock, so the sentences after it only append to the stream. */
        m.pcm_start = s_turn.pcm_out;
        s_turn.tts_msg = i;
        m.tts = TTS_ACTIVE;
        s_turn.silent = false;
        s_turn.mp3_len = 0;
        s_turn.mp3_ended = false;
        s_turn.drain_us = 0;   /* C2/F15: the drain wait arms when the stream ends, see decode() */
        s_turn.drain_long = false;
        s_turn.kbps = 0;
        s_turn.down_rate = 0;
        mp3dec_init(&s_turn.dec);
        show_reply_start(m);
    }
    m.spoken += unit;
}

static void start_tts_streaming(void)
{
    /* One request in flight at a time: the queue is one deep, and the audio of
     * a queued sentence must not overtake the one being played. */
    if (muse_tts_active()) {
        return;
    }
    for (int i = 0; i < s_turn.nmsgs; i++) {
        msg_t &m = s_turn.msgs[i];
        if (m.tts == TTS_FINISHED) {
            continue;
        }
        if (s_turn.tts_msg >= 0 && s_turn.tts_msg != i) {
            return;   /* the message before this one is still speaking */
        }
        if (!m.len) {
            /* No text for this message yet (or it is empty): the slice may
             * still hold the previous turn's caption, or uninitialized PSRAM.
             * Walking it here either speaks stale text or lets a huge strlen
             * overflow hand_sentence()'s unit_text buffer. */
            if (m.done && s_turn.tts_msg < 0) {
                m.tts = TTS_FINISHED;
                continue;
            }
            return;
        }
        const char *text = s_turn.texts + i * TEXT_MAX;
        size_t buffered = strnlen(text, TEXT_MAX - 1);
        if (m.spoken >= buffered) {
            if (m.done && s_turn.tts_msg < 0) {
                m.tts = TTS_FINISHED;
                continue;
            }
            return;
        }
        size_t unit = 0;
        /* C2: a finished message's tail walks the normal sentence path instead
         * of flushing whole: the next sentence, or the final fragment when no
         * boundary is left. An unfinished message still waits for a boundary. */
        if (m.done) {
            unit = muse_sentence_next_unit_final(text + m.spoken, buffered - m.spoken);
        } else {
            unit = muse_sentence_next_unit(text + m.spoken, buffered - m.spoken);
        }
        if (!unit) {
            if (m.done && s_turn.tts_msg < 0) {
                m.tts = TTS_FINISHED;   /* empty, or already fully spoken */
                continue;
            }
            return;   /* nothing speakable yet; later messages wait too */
        }
        bool last = m.done && (m.spoken + unit >= buffered);
        hand_sentence(i, text + m.spoken, unit, buffered, last);
        return;
    }
}
#endif

static void start_tts(void)
{
    /* An app registered a provider (upstream muse_tts.h interface): speak the
     * whole message through it, one message at a time. Typed turns stay
     * silent, as they do without a provider. No provider: the built-in
     * sentence streaming (CONFIG_MUSE_TTS_URL) or silent pacing below. */
    if (const muse_tts_provider_t *tts = muse_tts_provider()) {
        if (s_turn.tts_msg >= 0) {
            return;
        }
        for (int i = 0; i < s_turn.nmsgs; i++) {
            msg_t &m = s_turn.msgs[i];
            if (m.tts != TTS_QUEUED) {
                continue;
            }
            m.pcm_start = s_turn.pcm_out;
            m.tts = TTS_ACTIVE;
            s_turn.tts_msg = i;
            const char *src = s_turn.texts ? s_turn.texts + i * TEXT_MAX : nullptr;
            size_t len = src ? strnlen(src, TEXT_MAX - 1) : 0;
            if (!s_turn.text && len && tts->start(src)) {
                m.pcm_frames = 0;
                s_turn.silent = false;
                s_turn.mp3_len = 0;
                s_turn.mp3_ended = false;
                s_turn.kbps = 0;
                s_turn.down_rate = 0;
                mp3dec_init(&s_turn.dec);
                m.spoken = len;
                ESP_LOGI(TAG, "speaking message %s (%u chars) via TTS provider",
                         m.id, (unsigned)m.len);
            } else {
                s_turn.silent = true;
                m.pcm_frames = silent_frames(m, i);
                ESP_LOGI(TAG, "showing message %s (%u chars)", m.id,
                         (unsigned)m.len);
            }
            show_reply_start(m);
            return;
        }
        return;
    }
#if CONFIG_MUSE_STREAMING_TTS
    if (!s_turn.text && CONFIG_MUSE_TTS_URL[0] && s_turn.texts) {
        /* Runs while a message is still speaking too: that is where the next
         * sentence is queued behind the one playing. */
        start_tts_streaming();
        return;
    }
#endif
    if (s_turn.tts_msg >= 0) {
        return;
    }
    for (int i = 0; i < s_turn.nmsgs; i++) {
        msg_t &m = s_turn.msgs[i];
        if (m.tts != TTS_QUEUED) {
            continue;
        }
        /*
         * Replies are text. With CONFIG_MUSE_TTS_URL set they are also spoken:
         * the text goes to the speech service named there and the MP3 it
         * answers with is decoded and played (muse_tts.h). Without it - the
         * default - silence in place of speech paces the captions and ends the
         * turn. Either way the rest of the turn follows the SDK's own note:
         * keep TTS_ACTIVE and tts_msg, hand the MP3 to tts_data() as it
         * arrives, and finish with mp3_ended.
         */
        m.pcm_start = s_turn.pcm_out;
        m.tts = TTS_ACTIVE;
        s_turn.tts_msg = i;
        if (CONFIG_MUSE_TTS_URL[0] && s_turn.texts) {
            m.pcm_frames = 0;
            s_turn.silent = false;
            s_turn.mp3_len = 0;
            s_turn.mp3_ended = false;
            s_turn.kbps = 0;
            s_turn.down_rate = 0;
            mp3dec_init(&s_turn.dec);
            ESP_LOGI(TAG, "speaking message %s (%u chars)", m.id,
                     (unsigned)m.len);
            /* The whole message at once: it is also its own last unit. */
            size_t len = strnlen(s_turn.texts + i * TEXT_MAX, TEXT_MAX - 1);
            if (!len || !muse_tts_speak(s_turn.texts + i * TEXT_MAX, true)) {
                /* Nothing is coming back: read the captions at reading pace so
                 * the turn still ends on its own. */
                s_turn.silent = true;
                m.pcm_frames = silent_frames(m, i);
            } else {
                /* The whole message is handed at once; the caption clamp below
                 * is a no-op for it, as it is for streaming's handed sentences. */
                m.spoken = len;
            }
        } else {
            m.pcm_frames = silent_frames(m, i);
            s_turn.silent = true;
            ESP_LOGI(TAG, "showing message %s (%u chars)", m.id,
                     (unsigned)(m.pcm_frames * TEXT_CHARS_PER_S / MIC_RATE));
        }
        show_reply_start(m);
        return;
    }
}

static void tts_data(const uint8_t *data, size_t len)
{
    if (s_turn.mp3_len + len > MP3_BUF) {
        ESP_LOGW(TAG, "MP3 buffer full, dropping %u bytes", (unsigned)len);
        len = MP3_BUF - s_turn.mp3_len;
    }
    mark(M_MP3);
    memcpy(s_turn.mp3 + s_turn.mp3_len, data, len);
    s_turn.mp3_len += len;
}

/*
 * Moves the speech service's MP3 into the turn. Runs here, in the turn loop,
 * because s_turn.mp3 and its length are only ever touched on this task;
 * muse_tts.c fetches on its own task and hands bytes over through a stream
 * buffer. Stops pulling once the buffer is close to full - decode() runs next
 * and makes room - so audio is never dropped.
 */
static void pump_tts(void)
{
    if (s_turn.tts_msg < 0 || s_turn.silent) {
        return;
    }
    /* Provider replies: read what has arrived, in the order muse_tts.h asks
     * for (state first, then drain: once it says DONE or FAILED a read of 0
     * means the end). Failed before any audio: show the message in silence. */
    if (const muse_tts_provider_t *tts = muse_tts_provider()) {
        muse_tts_state_t st = tts->state();
        uint8_t pbuf[512];
        bool full = false;
        for (;;) {
            if (s_turn.mp3_len + sizeof(pbuf) > MP3_BUF) {
                full = true;
                break;
            }
            size_t n = tts->read(pbuf, sizeof(pbuf));
            if (!n) {
                break;
            }
            tts_data(pbuf, n);
        }
        msg_t &pm = s_turn.msgs[s_turn.tts_msg];
        if (st == MUSE_TTS_FAILED && !s_turn.mp3_len
            && s_turn.pcm_out == pm.pcm_start) {
            s_turn.silent = true;
            pm.pcm_frames = silent_frames(pm, s_turn.tts_msg);
            return;
        }
        if (st != MUSE_TTS_RUNNING && !full) {
            s_turn.mp3_ended = true;   /* decode() drains the rest, then finishes */
        }
        return;
    }
    uint8_t buf[512];
    while (s_turn.mp3_len + sizeof(buf) <= MP3_BUF) {
        size_t n = muse_tts_read(buf, sizeof(buf));
        if (!n) {
            break;
        }
        tts_data(buf, n);
    }
    if (muse_tts_drained()) {
        s_turn.mp3_ended = true;   /* decode() drains the rest, then finishes */
    }
}

static void tts_end(stream_t *s, bool ok)
{
    int i = s->msg;
    close_stream(s);
    if (i < 0 || i != s_turn.tts_msg) {
        return;
    }
    if (ok) {
        s_turn.mp3_ended = true;   /* decode() drains the rest, then finishes */
    } else {
        s_turn.msgs[i].tts = TTS_FINISHED;
        s_turn.tts_msg = -1;
    }
}

/* Speaker off: queues the shown message's silence while the reply buffer has room. */
static void pace_silently(void)
{
    static const int16_t zeros[256] = {};
    msg_t &m = s_turn.msgs[s_turn.tts_msg];
    uint32_t end = m.pcm_start + m.pcm_frames + TEXT_HOLD_S * MIC_RATE;
    while (s_turn.pcm_out < end && xStreamBufferSpacesAvailable(s_out) >= sizeof(zeros)) {
        uint32_t n = end - s_turn.pcm_out < 256 ? end - s_turn.pcm_out : 256;
        xStreamBufferSend(s_out, zeros, n * sizeof(int16_t), 0);
        s_turn.pcm_out += n;
    }
    if (s_turn.pcm_out >= end) {
        m.tts = TTS_FINISHED;
        s_turn.tts_msg = -1;
        s_turn.silent = false;
    }
}

/* C2/F15: after the stream has ended, how long to wait before ending the
 * message -- a margin for the decoder's trailing frame and the output buffer.
 * Short (120 ms) once the last chunk's marker arrived. Without a marker (an
 * old bridge, or a lost marker) the wait used to be a flat 2 s grace after
 * the playback queue ran dry, so every message tail of a multi-message
 * reply on an old bridge cost 2 s of silence. The grace now runs from when
 * the stream ended, overlapping the drain instead of following it, and it
 * is long (2 s) only when output was still queued at that moment; a stream
 * that ended with the queue already dry only waits 500 ms. Either way the
 * margin is finite, so a missing marker still finishes the message -- it
 * must never hang a turn. */
#define TTS_DRAIN_MARGIN_US (120 * 1000LL)
#define TTS_DRAIN_GRACE_US (2 * 1000 * 1000LL)
#define TTS_DRAIN_SHORT_US (500 * 1000LL)

/* Decodes buffered MP3 while the reply buffer has room. */
static void decode(void)
{
    if (s_turn.tts_msg < 0) {
        return;
    }
    if (s_turn.silent) {
        pace_silently();
        return;
    }
    /*
     * minimp3 only takes a frame once it can see the next one's header. Given
     * less, it resets and says to skip all of it, which drops speech and clicks.
     * So until the stream ends, leave the last MP3_HOLD bytes for more to arrive.
     */
    size_t hold = s_turn.mp3_ended ? 0 : MP3_HOLD;
    size_t off = 0;
    while (s_turn.mp3_len - off > hold &&
           xStreamBufferSpacesAvailable(s_out) >= (MINIMP3_MAX_SAMPLES_PER_FRAME / 2 + 8) * sizeof(int16_t)) {
        mp3dec_frame_info_t info;
        int samples = mp3dec_decode_frame(&s_turn.dec, s_turn.mp3 + off, s_turn.mp3_len - off, s_pcm, &info);
        if (!info.frame_bytes) {
            if (s_turn.mp3_ended) {
                off = s_turn.mp3_len;   /* trailing junk */
            }
            break;
        }
        off += info.frame_bytes;
        if (!samples) {
            continue;
        }
        if (info.channels == 2) {
            for (int k = 0; k < samples; k++) {
                s_pcm[k] = (s_pcm[2 * k] + s_pcm[2 * k + 1]) / 2;
            }
        }
        if (s_turn.down_rate != info.hz) {
            ESP_LOGI(TAG, "reply audio: %d Hz, %d ch, %d kbps", info.hz, info.channels, info.bitrate_kbps);
            s_turn.down_rate = info.hz;
            resampler_init(&s_turn.down, info.hz, MIC_RATE);
        }
        size_t n = resample(&s_turn.down, s_pcm, samples, s_pcm16);
        if (s_turn.gen == s_gen.load()) {
            mark(M_AUDIO);
            xStreamBufferSend(s_out, s_pcm16, n * sizeof(int16_t), 0);
        }
        s_turn.pcm_out += n;
        s_turn.kbps = info.bitrate_kbps;
    }
    if (off) {
        memmove(s_turn.mp3, s_turn.mp3 + off, s_turn.mp3_len - off);
        s_turn.mp3_len -= off;
    }
    msg_t &m = s_turn.msgs[s_turn.tts_msg];
#if CONFIG_MUSE_STREAMING_TTS
    if (!s_turn.mp3_ended || s_turn.mp3_len) {
        /* Mid-stream: more sentences may still be queued behind this one, and
         * the bitrate estimate below would put the captions ahead of the
         * speech, so nothing is settled here. */
        return;
    }
    size_t text_len = s_turn.texts ? strnlen(s_turn.texts + s_turn.tts_msg * TEXT_MAX, TEXT_MAX - 1) : 0;
    if (m.done && m.spoken >= text_len && !muse_tts_active()) {
        if (s_turn.kbps == 0) {
            /* Not one frame came back (bad payload, or no service): read the
             * rest at reading pace so the turn still ends on its own;
             * pace_silently() finishes it. */
            s_turn.silent = true;
            m.pcm_frames = (uint32_t)(m.len * MIC_RATE / TEXT_CHARS_PER_S);
            return;
        }
        /* C2/F15: wait for the playback queue to drain plus a margin for the
         * decoder's trailing frame and the output buffer before ending the
         * message, so a long tail is never cut by the turn ending under it.
         * The wait arms the first time the stream has ended and the MP3
         * buffer is decoded -- even while the queue is still draining -- so
         * the margin runs from there and overlaps the drain, instead of
         * adding a flat 2 s after it. The margin is short (120 ms) once the
         * last chunk's marker arrived; without it the wait keeps the 2 s
         * grace only when output was still queued when the wait armed, and
         * drops to 500 ms when the stream ended with the queue already dry.
         * Either way the message still finishes -- a missing marker must
         * never hang a turn. */
        if (!s_turn.drain_us) {
            s_turn.drain_us = now_us();
            s_turn.drain_long = !xStreamBufferIsEmpty(s_out);
            return;
        }
        if (!xStreamBufferIsEmpty(s_out)) {
            return;   /* still draining: finish only once it runs dry */
        }
        int64_t margin = muse_tts_last_chunk() ? TTS_DRAIN_MARGIN_US
                       : s_turn.drain_long ? TTS_DRAIN_GRACE_US : TTS_DRAIN_SHORT_US;
        if (now_us() - s_turn.drain_us < margin) {
            return;
        }
        m.pcm_frames = s_turn.pcm_out - m.pcm_start;
        m.tts = TTS_FINISHED;
        s_turn.tts_msg = -1;
        return;
    }
    /* The fetch queue ran dry while the message still has text to say: take the
     * end back, so the next sentence's stream is decoded with its trailing
     * frame intact. A drain wait armed for the ended stream is stale with it. */
    s_turn.mp3_ended = false;
    s_turn.drain_us = 0;
    s_turn.drain_long = false;
    return;
#endif
    if (s_turn.mp3_ended && s_turn.kbps > 0) {
        /* All of it is here: what's decoded plus what the bitrate says the rest holds. */
        uint32_t rest = (uint32_t)((uint64_t)s_turn.mp3_len * 8 * MIC_RATE / (s_turn.kbps * 1000));
        m.pcm_frames = s_turn.pcm_out - m.pcm_start + rest;
    }
    if (s_turn.mp3_ended && !s_turn.mp3_len) {
        m.pcm_frames = s_turn.pcm_out - m.pcm_start;
        m.tts = TTS_FINISHED;
        s_turn.tts_msg = -1;
    }
}

/* Ends the turn once the reply is complete and spoken, or on timeouts. */
static void check_turn(void)
{
    int64_t t = now_us();
    if (s_turn.phase == P_WAIT_FINAL && t - s_turn.end_sent_us > FINAL_TIMEOUT_US) {
        on_dictation_end(true);
        return;
    }
    if (s_turn.phase != P_WAIT_REPLY) {
        return;
    }
    bool text = s_turn.text;
    if (t - s_turn.start_us > (text ? TEXT_TURN_CAP_US : TURN_CAP_US)) {
        ESP_LOGW(TAG, "turn hit the time cap");
        /* A voice turn that waited out the cap on a busy agent got no reply at all. */
        if (!text && !s_turn.nmsgs) {
            turn_fail("NO REPLY FROM MUSE");
            return;
        }
        turn_done(false);
        return;
    }
    if (!s_turn.nmsgs) {
        /* Wait as long as the agent says it's working; the turn cap still applies. */
        if (t - s_turn.chat_us > (text ? TEXT_REPLY_TIMEOUT_US : REPLY_TIMEOUT_US) && !s_turn.agent_busy) {
            turn_fail("NO REPLY FROM MUSE");
        }
        return;
    }
    for (int i = 0; i < s_turn.nmsgs; i++) {
        if (!s_turn.msgs[i].done || s_turn.msgs[i].tts == TTS_QUEUED || s_turn.msgs[i].tts == TTS_ACTIVE) {
            return;
        }
    }
    if (t - s_turn.last_event_us < SETTLE_US) {
        return;
    }
    if (s_turn.agent_busy && t - s_turn.last_content_us < (text ? TEXT_BUSY_HOLD_US : BUSY_HOLD_US)) {
        return;
    }
    ESP_LOGI(TAG, "turn done: %d message(s) in %.1fs", s_turn.nmsgs, (t - s_turn.start_us) / 1e6);
    log_marks();
    turn_done(true);
}

/* ---- Inbound dispatch ---- */

/* Splits NDJSON; calls fn for each complete line. */
static void feed_lines(stream_t *s, const uint8_t *data, size_t len, void (*fn)(cJSON *))
{
    int64_t id = s->id;
    for (size_t i = 0; i < len; i++) {
        char ch = data[i];
        if (ch != '\n') {
            if (s->len == s->cap - 1 && !s->overflow && s->cap < SUB_LINE_MAX) {
                /* A long reply's done event carries its whole text. */
                char *grown = static_cast<char *>(heap_caps_realloc(s->line, s->cap * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                if (grown) {
                    s->line = grown;
                    s->cap *= 2;
                }
            }
            if (s->len < s->cap - 1) {
                s->line[s->len++] = ch;
            } else {
                s->overflow = true;
            }
            continue;
        }
        if (s->overflow) {
            ESP_LOGW(TAG, "stream %lld: skipped a line over %u bytes", (long long)s->id, (unsigned)s->cap);
        } else if (s->len) {
            cJSON *j = cJSON_ParseWithLength(s->line, s->len);
            if (j) {
                fn(j);
                cJSON_Delete(j);
            }
        }
        if (!alive(s, id)) {
            return;   /* fn ended the stream */
        }
        s->len = 0;
        s->overflow = false;
        shrink_line(s);
    }
}

static void stream_data(stream_t *s, ConstByteSpan data)
{
    if (data.empty()) {
        return;
    }
    switch (s->kind) {
    case K_SUB:
        feed_lines(s, data.data(), data.size(), on_event);
        break;
    case K_DICT:
        feed_lines(s, data.data(), data.size(), on_dictation_line);
        break;
    case K_CHAT: {
        size_t take = data.size() < s->cap - 1 - s->len ? data.size() : s->cap - 1 - s->len;
        memcpy(s->line + s->len, data.data(), take);
        s->len += take;
        break;
    }
    case K_TTS:
        if (s->msg == s_turn.tts_msg) {
            tts_data(data.data(), data.size());
        }
        break;
    default:
        break;
    }
}

/* Returns false when the connection has to go. */
static bool stream_end(stream_t *s, bool ok)
{
    switch (s->kind) {
    case K_SUB:
        ESP_LOGW(TAG, "subscription ended");
        return false;
    case K_DICT:
        close_stream(s);
        on_dictation_end(ok);
        break;
    case K_CHAT:
        if (ok) {
            on_chat_ack(s);
        }
        close_stream(s);
        s_turn.chat_id = 0;
        if (!ok) {
#if CONFIG_MUSE_RESEND_NOTES
            s_turn.note_status = s->status;
#endif
            turn_fail("MUSE DIDN'T TAKE IT");
        }
        break;
    case K_TTS:
        tts_end(s, ok);
        break;
    default:
        break;
    }
    return true;
}

static bool on_http_error(stream_t *s, const ApplicationResponseView &resp)
{
    char body[160];
    size_t n = resp.body.size() < sizeof(body) - 1 ? resp.body.size() : sizeof(body) - 1;
    memcpy(body, resp.body.data(), n);
    body[n] = '\0';
    ESP_LOGW(TAG, "stream %lld: HTTP %d %s", (long long)s->id, (int)resp.status, body);
    return stream_end(s, false);
}

static bool on_frame(const DecodedServiceFrame &f)
{
    stream_t *s = find_stream(f.stream_id);
    if (!s) {
        return true;
    }
    switch (f.kind) {
    case ServiceFrameKind::Response:
        s->status = f.response.status;
        if (f.response.status >= 400) {
            return on_http_error(s, f.response);
        }
        stream_data(s, f.response.body);
        if (f.response.end_body && alive(s, f.stream_id)) {
            return stream_end(s, true);
        }
        break;
    case ServiceFrameKind::BodyChunk:
        stream_data(s, f.body_chunk.data);
        if (f.body_chunk.end_body && alive(s, f.stream_id)) {
            return stream_end(s, true);
        }
        break;
    case ServiceFrameKind::Reset:
        ESP_LOGW(TAG, "stream %lld reset: %.*s", (long long)f.stream_id, (int)f.reset.reason.size(),
                 f.reset.reason.data());
        return stream_end(s, false);
    default:
        break;
    }
    return true;
}

/* Handles whatever the server sent. Returns false if the connection failed. */
static bool poll_socket(void)
{
    static HeaderView hdrs[16];
    for (int budget = 0; budget < 8; budget++) {
        /* Hold off while the MP3 buffer is nearly full: TCP pushes back on the VM. */
        if (s_turn.tts_msg >= 0 && MP3_BUF - s_turn.mp3_len < MP3_POLL_ROOM) {
            return true;
        }
        ssize_t n = ws_recv(s_conn.tls, s_conn.rx, SCRATCH, false);
        if (n == -2) {
            return true;
        }
        if (n == 0 || n == -1) {
            ESP_LOGW(TAG, "%s", n ? "receive error" : "server closed the connection");
            return false;
        }
        s_conn.last_rx_us = now_us();
        if (n == -3) {
            continue;
        }
        auto in = s_conn.session->ProcessInboundWebSocketPayload(ConstByteSpan(s_conn.rx, n),
                                                                 ByteSpan(s_conn.tf, SCRATCH),
                                                                 ByteSpan(s_conn.sr, SCRATCH),
                                                                 Span<HeaderView>(hdrs, 16));
        if (!in.ok()) {
            ESP_LOGW(TAG, "inbound frame: %s", in.status.str());
            return false;
        }
        if (in.frame_status == InboundFrameStatus::Complete && !on_frame(in.frame)) {
            return false;
        }
        if (!s_connected) {
            return false;   /* a handler hit a send failure */
        }
    }
    return true;
}

/* ---- Task ---- */

static void drop_connection(const char *why)
{
    bool in_turn = s_turn.phase != P_IDLE;
    disconnect(why);
    s_auto_next_us = now_us() + s_auto_backoff_us;
    if (in_turn) {
        turn_fail("LOST CONNECTION TO MUSE");
    }
    muse_hatch_report(MUSE_HATCH_UNTESTED, "");
}

static void handle(const cmd_t &cmd)
{
    switch (cmd.type) {
    case CMD_CONNECT:
        if (s_turn.phase == P_IDLE) {
            disconnect("reconnect requested");
            ensure_connected();
        }
        break;
    case CMD_FORGET:
        if (s_turn.phase != P_IDLE) {
            turn_fail("SETTINGS CHANGED");
        }
        disconnect("settings changed");
        forget_vm();
        s_auto_next_us = 0;
        s_auto_backoff_us = AUTO_RETRY_MIN_US;
        break;
    case CMD_BEGIN:
        if (cmd.gen == s_gen.load()) {
            turn_begin(cmd.gen);
        }
        break;
    case CMD_END:
        if (cmd.gen == s_turn.gen && !s_turn.text && s_turn.phase == P_LISTEN) {
            s_turn.end_requested = true;
        }
        break;
    case CMD_CANCEL:
        if (cmd.gen == s_turn.gen && !s_turn.text && s_turn.phase != P_IDLE) {
            ESP_LOGI(TAG, "turn cancelled");
            turn_finish();
        }
        break;
    case CMD_TEXT:
        if (s_turn.phase != P_IDLE && !s_turn.text) {
            muse_hatch_console("error", "BUSY WITH A VOICE TURN", nullptr);
        } else {
            text_begin(cmd.text);
        }
        free(cmd.text);
        break;
    case CMD_TEXT_CANCEL:
        if (s_turn.text && s_turn.phase != P_IDLE) {
            turn_fail("CANCELLED");
        }
        break;
    case CMD_WAKE:   /* only ends hatch_task's resting wait */
        break;
    }
}

/* How long the reconnect loop waits before its next attempt. A 502/503 means
 * the VM's session route is down while the edge itself answers (see the
 * 2026-11-08 outage: 533 attempts in one hour, all 502, and a reboot fixed it
 * at once). One such answer earns a slower retry; three in a row stop the
 * hammering for two minutes, so the VM gets room to come back instead of
 * being flooded. */
static int64_t retry_wait_us(void)
{
    if (s_busy_streak >= BUSY_STREAK_MIN) {
        return BUSY_STREAK_US;
    }
    if (s_busy_streak) {
        return BUSY_RETRY_US;
    }
    return s_auto_backoff_us;
}

static void hatch_task(void *arg)
{
    (void)arg;
    for (;;) {
        cmd_t cmd;
        /* Resting, the socket's keepalive (PING_US) needs no quicker polls.
         * Resting unconnected, Wi-Fi may nap (muse_wifi_nap): wait for a
         * turn or for waking (CMD_WAKE) instead of watching it. */
        int wait_ms = !s_connected ? (s_resting ? -1 : 200) : s_turn.phase != P_IDLE ? 2 : s_resting ? 500 : 20;
        TickType_t wait = wait_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(wait_ms);
        if (xQueueReceive(s_cmds, &cmd, wait) == pdTRUE) {
            handle(cmd);
            while (xQueueReceive(s_cmds, &cmd, 0) == pdTRUE) {
                handle(cmd);
            }
        }
        if (!s_connected) {
            if (!muse_wifi_connected()) {
                s_auto_next_us = 0;
                s_auto_backoff_us = AUTO_RETRY_MIN_US;
            } else if (muse_hatch_configured() && now_us() >= s_auto_next_us) {
                if (ensure_connected()) {
                    s_auto_next_us = INT64_MAX;   /* until it drops */
                    s_auto_backoff_us = AUTO_RETRY_MIN_US;
                } else {
                    s_auto_next_us = now_us() + retry_wait_us();
                    s_auto_backoff_us = s_auto_backoff_us * 2 < AUTO_RETRY_MAX_US ? s_auto_backoff_us * 2
                                                                                   : AUTO_RETRY_MAX_US;
                }
            }
            continue;
        }

        /* Resting, Wi-Fi may nap; don't wait for the server to go quiet. */
        if (s_resting && !muse_wifi_connected()) {
            drop_connection("Wi-Fi down");
            continue;
        }
        if (!poll_socket()) {
            drop_connection("receive failed");
            continue;
        }
        bool sent = true;
        if (s_turn.phase == P_LISTEN) {
            sent = s_turn.asr ? pump_asr() : (VOICE_NOTE ? record_note() : pump_mic());
        }
        if (!sent) {
            drop_connection("send failed");
            continue;
        }
        if (s_turn.phase == P_WAIT_REPLY) {
            start_tts();
            pump_tts();
            decode();
        }
        if (!s_connected) {
            continue;
        }
        check_turn();

        int64_t t = now_us();
        if (t - s_conn.last_rx_us > DEAD_US) {
            drop_connection("server went quiet");
        } else if (s_turn.phase == P_IDLE && t - s_conn.last_use_us > IDLE_CLOSE_US) {
            disconnect("idle");
            muse_hatch_report(MUSE_HATCH_UNTESTED, "");
            s_auto_next_us = INT64_MAX;   /* the next turn connects */
        } else if (t - s_conn.last_ping_us > PING_US) {
            s_conn.last_ping_us = t;
            if (!ws_send_ping(s_conn.tls)) {
                drop_connection("ping failed");
            }
        }
    }
}

/* ---- Public API ---- */

static void post(cmd_type_t type, uint32_t gen)
{
    if (s_cmds) {
        cmd_t cmd{ type, gen, nullptr };
        xQueueSend(s_cmds, &cmd, pdMS_TO_TICKS(100));
    }
}

static void drain_out(void)
{
    static int16_t junk[256];
    while (xStreamBufferReceive(s_out, junk, sizeof(junk), 0)) {
    }
}

extern "C" void muse_hatch_start(void)
{
    if (s_cmds) {
        return;
    }
    cJSON_Hooks hooks = { json_alloc, heap_caps_free };
    cJSON_InitHooks(&hooks);
    /* Keep the command/event queues out of internal DRAM, which Wi-Fi, BLE and
     * mbedTLS can exhaust: when the allocation failed here hatch_task never
     * started and every turn was silently dropped. Fall back to internal RAM
     * on parts without usable PSRAM. */
    s_cmds = xQueueCreateWithCaps(16, sizeof(cmd_t), MALLOC_CAP_SPIRAM);
    if (!s_cmds) {
        s_cmds = xQueueCreate(16, sizeof(cmd_t));
    }
    s_events = xQueueCreateWithCaps(16, sizeof(ev_t), MALLOC_CAP_SPIRAM);
    if (!s_events) {
        s_events = xQueueCreate(16, sizeof(ev_t));
    }
    /* A byte over: a stream buffer made with caps keeps one back (FreeRTOS's
     * static buffers do), so an even IN_BYTES would leave an odd number of
     * bytes of room and a send that fills it would stop halfway through a
     * 16-bit sample (upstream 300, 2026-11-03). */
    s_in = xStreamBufferCreateWithCaps(IN_BYTES + 1, 1, MALLOC_CAP_SPIRAM);
    s_out = xStreamBufferCreateWithCaps(OUT_BYTES, 1, MALLOC_CAP_SPIRAM);
    s_turn.chunk = static_cast<uint8_t *>(psram_alloc(DICT_CHUNK_BYTES + sizeof(MUSE_HATCH_NOTE_TAIL)));
    s_turn.mp3 = static_cast<uint8_t *>(psram_alloc(MP3_BUF));
    s_turn.note = VOICE_NOTE ? static_cast<uint8_t *>(psram_alloc(NOTE_PART_BYTES)) : nullptr;
    s_turn.texts = static_cast<char *>(psram_alloc(MAX_MSGS * TEXT_MAX));   /* captions just stay untimed without it */
    s_pcm = static_cast<int16_t *>(psram_alloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t)));
    s_pcm16 = static_cast<int16_t *>(psram_alloc((MINIMP3_MAX_SAMPLES_PER_FRAME + 8) * sizeof(int16_t)));
    s_asr_pcm = nullptr;   /* allocated lazily on the first Local ASR turn (s-1) */
    for (auto &s : s_streams) {
        s.line = static_cast<char *>(psram_alloc(NDJSON_LINE_MAX));
        s.cap = NDJSON_LINE_MAX;
    }
    bool streams_ok = true;
    for (auto &s : s_streams) {
        if (!s.line) streams_ok = false;
    }
    s_turn.tts_msg = -1;
    /* Stack in PSRAM: TLS, Noise and the MP3 decoder (~16 KB of scratch) all
     * run here. Every resource must exist before hatch_task runs: feed_lines()
     * writes through s_streams[i].line on the first reply byte. And if
     * anything is missing, the queues must be torn down with it -- with
     * s_cmds alive but no task serving it, a typed turn's text is queued and
     * never freed while the caller believes it was sent. */
    if (!s_cmds || !s_events || !s_in || !s_out || !s_turn.chunk || !s_turn.mp3 || (VOICE_NOTE && !s_turn.note) || !s_pcm || !s_pcm16 || !streams_ok ||
        xTaskCreatePinnedToCoreWithCaps(hatch_task, "muse_chat", 48 * 1024, nullptr, 5, nullptr, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "start failed");
        for (auto &s : s_streams) {   /* only the task uses these */
            heap_caps_free(s.line);
            s.line = nullptr;
        }
        s_cmds = nullptr;
        s_events = nullptr;
        s_in = nullptr;
        s_out = nullptr;
        /* The other PSRAM blocks allocated above stay leaked: start failure leaves
         * the device unusable for turns either way, and a later
         * muse_hatch_start() retry re-allocates what it needs. */
    }
}

extern "C" void muse_hatch_chat_connect(void)
{
    post(CMD_CONNECT, 0);
}

extern "C" void muse_hatch_chat_forget(void)
{
    post(CMD_FORGET, 0);
}

extern "C" bool muse_hatch_ready(void)
{
    return s_cmds && muse_hatch_configured() && muse_wifi_connected();
}

#if CONFIG_MUSE_RESEND_NOTES
static muse_chat_fail_t s_last_fail;   /* voice task: muse_chat_turn_failure() */

extern "C" muse_chat_fail_t muse_chat_turn_failure(void)
{
    return s_last_fail;
}
#endif
static bool s_last_drop;   /* voice task: muse_chat_turn_dropped() */

extern "C" bool muse_chat_turn_dropped(void)
{
    return s_last_drop;
}

extern "C" void muse_hatch_turn_begin(void)
{
#if CONFIG_MUSE_RESEND_NOTES
    s_last_fail = MUSE_CHAT_FAIL_NONE;
#endif
    s_last_drop = false;
    uint32_t gen = ++s_gen;
    xStreamBufferReset(s_in);
    drain_out();
    post(CMD_BEGIN, gen);
}

extern "C" void muse_hatch_turn_audio(const int16_t *pcm, size_t frames)
{
    size_t bytes = frames * sizeof(int16_t);
    if (xStreamBufferSend(s_in, pcm, bytes, 0) != bytes) {
        ESP_LOGW(TAG, "mic backlog full, dropped audio");
    }
}

/* Both ends move whole frames, so the buffer never splits one. */
extern "C" size_t muse_hatch_turn_audio_wait(const int16_t *pcm, size_t frames, int wait_ms)
{
    return xStreamBufferSend(s_in, pcm, frames * sizeof(int16_t), pdMS_TO_TICKS(wait_ms)) / sizeof(int16_t);
}

extern "C" void muse_hatch_turn_end(void)
{
    post(CMD_END, s_gen.load());
}

extern "C" void muse_hatch_turn_cancel(void)
{
    uint32_t gen = s_gen.load();
    ++s_gen;
    post(CMD_CANCEL, gen);
    drain_out();
}

extern "C" void muse_hatch_set_resting(bool resting)
{
    if (s_resting.exchange(resting) && !resting) {
        post(CMD_WAKE, 0);
    }
}

extern "C" void muse_hatch_text_turn(char *text)
{
    cmd_t cmd{ CMD_TEXT, 0, text };
    if (!s_cmds || !muse_hatch_configured()) {
        muse_hatch_console("error", "MUSE NOT SET UP", nullptr);
        free(text);
    } else if (xQueueSend(s_cmds, &cmd, pdMS_TO_TICKS(1000)) != pdTRUE) {
        muse_hatch_console("error", "BUSY", nullptr);
        free(text);
    }
}

extern "C" void muse_hatch_text_cancel(void)
{
    post(CMD_TEXT_CANCEL, 0);
}

extern "C" muse_hatch_ev_t muse_hatch_turn_event(char *text, size_t cap)
{
    ev_t ev;
    while (xQueueReceive(s_events, &ev, 0) == pdTRUE) {
        if (ev.gen == s_gen.load()) {
            strlcpy(text, ev.text, cap);
            if (ev.type == MUSE_HATCH_EV_ERROR) {
                s_last_drop = ev.fail == MUSE_CHAT_FAIL_DROP;
#if CONFIG_MUSE_RESEND_NOTES
                s_last_fail = ev.fail;
#endif
            }
            return ev.type;
        }
    }
    return MUSE_HATCH_EV_NONE;
}

extern "C" bool muse_hatch_turn_caption(size_t played, char *out, size_t cap)
{
    /* Written by the session task, read here from the UI task: no lock, so
     * take one snapshot of the two fields that bound the walk (the turn may be
     * reset under us) and clamp every index and length against the arrays.
     * The visible worst case used to be a character or two of another
     * sentence; the bound check keeps it from ever becoming an overrun. */
    char *const texts = s_turn.texts;
    int nmsgs = s_turn.nmsgs;
    if (nmsgs < 0) nmsgs = 0;
    if (nmsgs > MAX_MSGS) nmsgs = MAX_MSGS;
    /* The message being spoken: the last one whose speech has started. */
    const msg_t *m = nullptr;
    const char *text = nullptr;
    for (int i = 0; i < nmsgs && texts; i++) {
        const msg_t &c = s_turn.msgs[i];
        if (c.len && c.len <= TEXT_MAX && c.tts >= TTS_ACTIVE && c.pcm_start <= played) {
            m = &c;
            text = texts + i * TEXT_MAX;
        }
    }
    if (!m) {
        /* Nothing said yet: the reply's opening page, to read while the speech is on its way. */
        for (int i = 0; i < nmsgs && texts; i++) {
            if (s_turn.msgs[i].len) {
                return muse_hatch_caption_at_n(texts + i * TEXT_MAX, TEXT_MAX - 1, 0, out, cap);
            }
        }
        return false;
    }
    /* Bounded strlen: the buffer is TEXT_MAX and is rewritten while the turn
     * resets, so never walk past it looking for a NUL (m->len counts bytes the
     * caption buffer may have dropped, so it is not the same number). */
    size_t len = strnlen(text, TEXT_MAX - 1);
    uint32_t frames = m->pcm_frames ? m->pcm_frames : (uint32_t)(len * MIC_RATE / SPEECH_CHARS_PER_S);
    size_t at = frames ? (size_t)((uint64_t)(played - m->pcm_start) * len / frames) : 0;
    if (!s_turn.silent && at > m->spoken) {
        /* Time-paced captions can run ahead when the voice is faster than the
         * estimate; never show text from a sentence that has not started.
         * Silent pacing skips this: there is no speech to stay behind. */
        at = m->spoken;
    }
    if (at >= len) {
        at = len ? len - 1 : 0;
    }

    return muse_hatch_caption_at_n(text, len, at, out, cap);
}

extern "C" size_t muse_hatch_turn_read(int16_t *pcm, size_t frames, int wait_ms)
{
    return xStreamBufferReceive(s_out, pcm, frames * sizeof(int16_t), pdMS_TO_TICKS(wait_ms)) / sizeof(int16_t);
}

#if CONFIG_MUSE_MP3_SELFTEST
/* Bench test: decodes the embedded test_reply.mp3 exactly as a reply is decoded. */
static size_t mp3_selftest(int16_t **pcm_out)
{
    extern const uint8_t mp3_start[] asm("_binary_test_reply_mp3_start");
    extern const uint8_t mp3_end[] asm("_binary_test_reply_mp3_end");
    size_t len = mp3_end - mp3_start;
    mp3dec_t *dec = (mp3dec_t *)psram_alloc(sizeof(mp3dec_t));
    int16_t *pcm = (int16_t *)psram_alloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t));
    size_t cap = MIC_RATE * 10;
    int16_t *out = (int16_t *)psram_alloc(cap * sizeof(int16_t));
    if (!dec || !pcm || !out) {
        free(dec);
        free(pcm);
        free(out);
        return 0;
    }
    mp3dec_init(dec);
    resampler_t rs;
    int rate = 0, frames = 0;
    size_t off = 0, n = 0;
    int64_t t0 = now_us();
    while (off < len) {
        mp3dec_frame_info_t info;
        int samples = mp3dec_decode_frame(dec, mp3_start + off, len - off, pcm, &info);
        if (!info.frame_bytes) {
            break;
        }
        off += info.frame_bytes;
        if (!samples) {
            continue;
        }
        frames++;
        if (info.channels == 2) {
            for (int k = 0; k < samples; k++) {
                pcm[k] = (pcm[2 * k] + pcm[2 * k + 1]) / 2;
            }
        }
        if (rate != info.hz) {
            rate = info.hz;
            resampler_init(&rs, info.hz, MIC_RATE);
        }
        if (n + (size_t)samples * MIC_RATE / rate + 2 > cap) {
            break;
        }
        n += resample(&rs, pcm, samples, out + n);
    }
    ESP_LOGI(TAG, "mp3 selftest: %u bytes, %d frames at %d Hz -> %u samples (%.2f s) in %lld ms",
             (unsigned)len, frames, rate, (unsigned)n, n / (double)MIC_RATE, (now_us() - t0) / 1000);
    free(dec);
    free(pcm);
    *pcm_out = out;
    return n;
}

struct selftest_t {
    TaskHandle_t caller;
    int16_t *pcm;
    size_t n;
};

/* minimp3 wants ~16 KB of stack, more than the voice task has. */
extern "C" size_t muse_hatch_mp3_selftest(int16_t **pcm_out)
{
    selftest_t st = { xTaskGetCurrentTaskHandle(), nullptr, 0 };
    auto body = [](void *arg) {
        auto *st = (selftest_t *)arg;
        st->n = mp3_selftest(&st->pcm);
        xTaskNotifyGive(st->caller);
        vTaskSuspend(NULL);   /* the caller deletes it, which frees the PSRAM stack */
    };
    TaskHandle_t task;
    if (xTaskCreatePinnedToCoreWithCaps(body, "mp3_selftest", 32 * 1024, &st, 5, &task, 0,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        return 0;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    vTaskDeleteWithCaps(task);
    *pcm_out = st.pcm;
    return st.n;
}
#else
/* The 22 KB fixture is opt-in (CONFIG_MUSE_MP3_SELFTEST) for the 1.85B
 * slimming batch; keep the console 'm' path linkable without it. */
extern "C" size_t muse_hatch_mp3_selftest(int16_t **pcm_out)
{
    if (pcm_out) {
        *pcm_out = nullptr;
    }
    return 0;
}
#endif
