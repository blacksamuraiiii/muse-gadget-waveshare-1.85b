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
 * Speaking replies out loud.
 *
 * The SDK ships the playback half of this (the turn's MP3 buffer, minimp3 and
 * the resampler) but no speech service, so by default replies are shown at
 * reading pace and the speaker stays quiet. This fills that in: the reply text
 * goes to CONFIG_MUSE_TTS_URL and the MP3 that comes back is handed to the
 * turn, which decodes and plays it.
 *
 * The URL carries the text in a {text} placeholder, so any HTTP service that
 * answers with MP3 works without touching this file:
 *
 *   https://fanyi.baidu.com/gettts?lan=zh&text={text}&spd=5&source=web
 *   http://192.168.1.1:5050/tts?voice=zh-CN-XiaoxiaoNeural&text={text}
 *
 * That second form is how an Edge TTS bridge slot in: the device side does not
 * care who synthesises, only that MP3 comes back.
 *
 * One fetch runs at a time, on its own task, feeding a stream buffer that the
 * chat session drains into the turn on its own task (the turn's MP3 buffer is
 * not shared). Long replies are split into several requests so the URL stays a
 * sane length and playback can start before the rest has been fetched.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Upstream muse_tts.h interface (meta/muse-gadget-sdk 22e0900, "let an app
 * speak replies through a text-to-speech provider"): a provider is four
 * callbacks the Muse session drives. START(text) takes one reply message;
 * TRUE means MP3 can be read from READ() until STATE() says DONE or FAILED;
 * CANCEL() drops the request in flight. The last headers stay unchanged:
 * one request active at a time, start()/cancel() invalidate the one before,
 * old bytes must never be returned by read().
 *
 * This fork keeps its own implementation (below): CONFIG_MUSE_TTS_URL fetch,
 * sentence chunking and streaming enqueue (muse_tts_speak/enqueue/read/
 * drained/last_chunk...), TLS prewarm, word-card prefetch. The interface is
 * aligned so an app can register a provider (muse_tts_set_provider) and the
 * session then speaks replies through it instead of the built-in fetch; the
 * built-in engine is also exposed as a provider (muse_tts_builtin_provider).
 */
typedef enum {
    MUSE_TTS_IDLE,     /* nothing started, or cancelled */
    MUSE_TTS_RUNNING,  /* fetching: read what has arrived */
    MUSE_TTS_DONE,     /* the whole MP3 has arrived: read the rest */
    MUSE_TTS_FAILED,   /* the request failed: what was read is all there is */
} muse_tts_state_t;

typedef struct {
    /* Starts speaking `text` (UTF-8, NUL-terminated; copy it, it doesn't
     * outlive the call). False to show this message in silence instead. */
    bool (*start)(const char *text);
    /* Copies up to `len` bytes of MP3 that have arrived; 0 if none yet. */
    size_t (*read)(uint8_t *buf, size_t len);
    /* The current request's state. The session reads it before draining with
     * read(), so once it says DONE or FAILED, a read of 0 means the end. */
    muse_tts_state_t (*state)(void);
    /* Drops the request in flight, if any. Called when a turn ends or is
     * interrupted; harmless when idle. */
    void (*cancel)(void);
} muse_tts_provider_t;

/* Sets the provider (all four functions required), or NULL to go back to the
 * built-in reply speech. Call once at startup, before the Muse session starts;
 * `provider` must stay valid for the life of the program. */
void muse_tts_set_provider(const muse_tts_provider_t *provider);

/* ---- fork extension: querying the provider ---- */

/* The provider registered with muse_tts_set_provider(), or NULL (built-in
 * behave: CONFIG_MUSE_TTS_URL streaming fetch). */
const muse_tts_provider_t *muse_tts_provider(void);

/* The built-in reply speech engine as a provider: start(text) is
 * muse_tts_speak(text, last=true); read/state/cancel map onto the engine. */
const muse_tts_provider_t *muse_tts_builtin_provider(void);

// Expand the template with one short text, for callers that fetch one
// pre-generated word audio file instead of a reply sentence (the
// word-cards prefetch). The bridge answers /tts with the cached MP3
// when it has one, so this is the same endpoint, host, key and voice
// the replies already use, and no second server is needed. The request
// is marked word=1, so the bridge answers with the word voice
// (en-US-AriaNeural, -10%) from its disk cache instead of the reply
// voice. Returns false when there is no template, no {text}
// placeholder, the text is longer than one TTS chunk, or the result
// would not fit in `out`.
bool muse_tts_url_for_text(const char *text, char *out, size_t cap);

// A new turn started: audio fetched for the old turn is stale, whatever state
// the previous turn ended in. Bumping the generation makes the worker drop
// those bytes instead of feeding them into the ring of the reply that
// replaces it (C4; the word prefetch already does this when a set restarts).
// The next muse_tts_speak() bumps it again, so this never affects the new
// turn's own audio.
void muse_tts_new_turn(void);

// Open the reply connection now, while the model is still writing: the TLS
// handshake (3-4 s on this board) then costs nothing the listener waits for.
// Fire and forget -- it returns at once, does nothing when a reply is already
// fetching or when the socket from the last turn is still fresh (under 45 s
// idle), and drops a stale one so the reconnect happens here, not on the first
// word of the reply. Needs no text, so it spends no synthesis quota.
void muse_tts_prewarm(void);

// Start speaking `text`. Returns false when a fetch is already running or the
// task could not be started. The text is copied, so the caller may free it.
// `last` is the message's final unit (C2): its last request carries &last=1,
// so the bridge can mark the last chunk and the turn can end on drained audio.
bool muse_tts_speak(const char *text, bool last);

// Queue `text` behind the request in flight, so its audio starts arriving while
// the current one is still being read out. Meant for the streaming speaker's
// next sentence. The buffered audio is kept, unlike muse_tts_speak(), which
// starts a fresh reply. The queue is one deep: false while a request is in
// flight (muse_tts_active()) or when nothing has fetched yet. `last` is the
// message's final unit, as for muse_tts_speak().
bool muse_tts_enqueue(const char *text, bool last);

// True when the most recent completed fetch carried the bridge's last-chunk
// marker (X-TTS-Last: 1): the audio of the reply's final unit really arrived.
// False after a new message starts, after a cancel, and for every fetch whose
// response did not carry the marker (including an old bridge that never sends
// one), so a missing marker is a slow finish, never a stuck one.
bool muse_tts_last_chunk(void);

// Copy up to `cap` bytes of MP3 out of the fetch, without blocking. Returns how
// many were copied, 0 when nothing is ready.
size_t muse_tts_read(uint8_t *out, size_t cap);

// True once every request has finished and the buffer has been drained. Until
// then the fetch may still add more audio.
bool muse_tts_drained(void);

// True while a fetch is in flight (including while its audio is still buffered).
bool muse_tts_active(void);

// Abandon the fetch and drop whatever it buffered. Safe to call when idle.
void muse_tts_cancel(void);

/* Raw fetches over the reply connection. The word and quiz cards pull their
 * audio from the same bridge with `&word=1` and want the bytes untouched, so
 * they reuse the keep-alive client instead of opening a second one (a fresh
 * handshake costs 3.5-4.3 s on this board). One perform at a time, enforced
 * with the client lock (B1): this refuses with -2 while a reply fetch is
 * running, a probe is running, or another fetch holds the socket, instead
 * of performing alongside it; the caller marks the word failed and retries
 * on re-entry. The reply worker waits on the same lock, so a card fetch
 * that started first only delays the reply by one request. */
typedef void (*muse_tts_raw_sink_t)(const uint8_t *data, size_t len, void *ctx);
/* Returns 1 = fetched OK, 0 = endpoint answered non-200 (socket dropped),
 * -1 = transport failure (socket dropped; the caller may treat the whole
 * batch as unreachable), -2 = REFUSED, not a failure: the reply fetch,
 * the prewarm probe or another raw fetch held the shared connection, so
 * nothing is known about the network -- the caller fails only the
 * current word and must not burn the one tap-retry (N3, 2026-11-21).
 * A NULL sink is a caller bug and also returns -1. */
int muse_tts_fetch_raw(const char *url, int timeout_ms,
                       muse_tts_raw_sink_t sink, void *ctx);

/* One extra header for muse_tts_post_raw(). */
typedef struct {
    const char *name;
    const char *value;
} muse_tts_header_t;

/* POST `body` over the same keep-alive speech connection the replies and the
 * prewarm use, so a speech upload (the local ASR gateway) skips the 3.5-4.3 s
 * TLS handshake the prewarm already paid. The response body goes to `sink`
 * untouched. Result codes match muse_tts_fetch_raw(): 1 = HTTP 200, 0 = the
 * endpoint answered another status (written to *status_out), -1 = transport
 * failure, -2 = refused (another fetch holds the connection). Unlike
 * fetch_raw(), this waits briefly for the lock because the turn's own prewarm
 * may still be finishing. The method, post field and headers are restored
 * before returning so the next reply fetch sees the client as before. */
int muse_tts_post_raw(const char *url, const void *body, size_t body_len, int timeout_ms,
                      const muse_tts_header_t *headers, size_t nheaders, int *status_out,
                      muse_tts_raw_sink_t sink, void *ctx);

/* True when muse_tts_fetch_raw() would refuse (-2) right now: the reply
 * fetch, the prewarm probe or another raw fetch owns the connection.
 * For a UI thread that wants to know BEFORE it marks a one-shot retry
 * as spent (N2/N3, 2026-11-21 review): cheap, never blocks, and the
 * booleans are single-byte reads across tasks, same as the alarm ring
 * flag. A false here is advisory -- the window until the actual fetch
 * can still race, and muse_tts_fetch_raw() remains the authority. */
bool muse_tts_fetch_raw_blocked(void);

/* Drop the kept-alive socket. A fetch that stopped mid-body leaves unread bytes
 * on it, so whoever knows that happened calls this; the next request
 * re-handshakes. If a fetch is in flight, the drop is deferred until it
 * finishes (cleanup under a live perform corrupts the heap), and every fetch
 * honours the deferred drop before performing, so a stale socket is never
 * reused. */
void muse_tts_release_client(void);

/* Reachability probe, so the settings rows can tell the truth instead of
 * claiming "Connected" the moment a host is filled in. The probe asks the
 * service for one very short line through the same template the replies use,
 * so host, certificate, key and voice are all exercised; the state is what the
 * UI shows, and it is never inferred from the configuration alone. */
typedef enum {
    MUSE_SPEECH_NOT_SET = 0,   /* no endpoint in the settings or the build */
    MUSE_SPEECH_OFFLINE,       /* saved, but there is no Wi-Fi to try it on */
    MUSE_SPEECH_UNTESTED,      /* saved, not probed since it was last changed */
    MUSE_SPEECH_TESTING,       /* the probe's request is in flight */
    MUSE_SPEECH_REACHABLE,     /* it answered with audio */
    MUSE_SPEECH_UNREACHABLE,   /* it did not answer, or answered without audio */
} muse_speech_state_t;

typedef struct {
    muse_speech_state_t state;
    char detail[48];   /* one short line, e.g. "HTTP 403" or "Waiting for Wi-Fi" */
} muse_speech_status_t;

// Probe now. Does nothing without an endpoint, without Wi-Fi, or while a probe
// is already running.
void muse_speech_test(void);

// Snapshot of the last probe. No Wi-Fi overrides a stored result, the way
// muse_hatch_status() does, so a row cannot keep saying "Connected" on a
// network that went away.
void muse_speech_status(muse_speech_status_t *out);

const char *muse_speech_state_name(muse_speech_state_t state);

// The speech settings changed: whatever was probed no longer describes them.
void muse_speech_config_changed(void);
