#!/usr/bin/env python3
# Copyright (c) Meta Platforms, Inc. and affiliates.
# SPDX-License-Identifier: Apache-2.0
"""Host coverage for the ASR-on path (1.6b review s-2).

Cuts the production asr_gateway_url()/asr_resp_sink()/asr_transcribe() out of
muse_chat_session.cpp, links the real cJSON, and drives it with a fake
muse_tts_post_raw() for: ok:true success, ok:false+text rejection, legacy
missing ok, empty transcript, and UTF-8-safe truncation at the 1024-byte cap.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
JSON = Path(os.environ.get(
    'CJSON_SOURCE_DIR', ROOT / 'managed_components/espressif__cjson/cJSON'))


class AsrTranscribe(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        out = Path(cls.tmp.name)
        source = (ROOT / 'components/muse/muse_chat_session.cpp').read_text()
        asr = source[source.index('static bool asr_gateway_url('):
                     source.index('/* Sends the recorded take as a Muse voice note')]
        deliver = source[source.index('static void asr_deliver(void)'):
                        source.index('/* Collects the take from s_in')]
        code = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include "host_compat.h"
#include "cJSON.h"
#include "muse_settings.h"
#include "muse_tts.h"
#define CONFIG_MUSE_TTS_URL "https://voice.test/tts?k=COMPILED&voice=V&rate=%2B8%25&text={text}"
#define ASR_HTTP_TIMEOUT_MS 8000
#define ASR_RESP_MAX 4096
static int64_t esp_timer_get_time(void) { return 0; }
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGE(tag, ...) ((void)(tag))
static const char *TAG = "asr_test";
enum phase_t { P_IDLE, P_LISTEN, P_WAIT_FINAL, P_WAIT_REPLY };
struct { size_t asr_len; uint32_t gen; phase_t phase; bool asr_empty; } s_turn = { 0, 1, P_LISTEN, false };
static std::atomic<uint32_t> s_gen{1};
static uint8_t s_asr_pcm[16];
static char g_posted[1024];
static int g_fallbacks, g_fails;
static void post_chat(const char *text, bool) { strlcpy(g_posted, text, sizeof(g_posted)); }
static bool send_buffered_note(void) { g_fallbacks++; return true; }
static void turn_fail(const char *why) { (void)why; g_fails++; }
static char g_url[256] = "";
static char g_resp[16384];
static int g_rc = 1;
static int g_status = 200;
static char g_seen_url[512];
static char g_seen_rate[64];
static size_t g_seen_len;
void muse_settings_speech(char url[], size_t uc, char voice[], size_t vc,
                          char key[], size_t kc, char rate[], size_t rc)
{
    (void)voice; (void)vc; (void)key; (void)kc; (void)rate; (void)rc;
    strlcpy(url, g_url, uc);
}
int muse_tts_post_raw(const char *url, const void *body, size_t body_len, int timeout_ms,
                      const muse_tts_header_t *headers, size_t nheaders, int *status_out,
                      muse_tts_raw_sink_t sink, void *ctx)
{
    (void)timeout_ms; (void)body;
    strlcpy(g_seen_url, url, sizeof(g_seen_url));
    g_seen_len = body_len;
    g_seen_rate[0] = '\0';
    for (size_t i = 0; i < nheaders; i++) {
        if (headers[i].name && !strcmp(headers[i].name, "X-Sample-Rate"))
            strlcpy(g_seen_rate, headers[i].value, sizeof(g_seen_rate));
    }
    if (status_out) *status_out = g_status;
    if (g_rc == 1 && sink) sink((const uint8_t *)g_resp, strlen(g_resp), ctx);
    return g_rc;
}
''' + asr + r'''
''' + deliver + r'''
static void set_resp(const char *s) { strlcpy(g_resp, s, sizeof(g_resp)); }
static void reset_flow(void)
{
    s_gen = 1;
    s_turn.gen = 1;
    s_turn.phase = P_LISTEN;
    s_turn.asr_empty = false;
    g_posted[0] = '\0';
    g_fallbacks = g_fails = 0;
}
int main(int argc, char **argv) {
    assert(argc == 2);
    char out[1024], err[48];
    int c = atoi(argv[1]);
    s_turn.asr_len = 32000;
    if (c == 0) {
        set_resp("{\"ok\":true,\"text\":\"你好\"}");
        assert(asr_transcribe(out, sizeof(out), err, sizeof(err)));
        assert(!strcmp(out, "你好"));
        assert(strstr(g_seen_url, "/asr?k=COMPILED") != nullptr);
        assert(!strcmp(g_seen_rate, "16000"));
        assert(g_seen_len == 32000);
    } else if (c == 1) {
        set_resp("{\"ok\":false,\"text\":\"must not send\"}");
        assert(!asr_transcribe(out, sizeof(out), err, sizeof(err)));
        assert(!strcmp(err, "ASR REJECTED"));
    } else if (c == 2) {
        set_resp("{\"text\":\"missing ok\"}");
        assert(!asr_transcribe(out, sizeof(out), err, sizeof(err)));
        assert(!strcmp(err, "ASR REJECTED"));
    } else if (c == 3) {
        /* 400 Chinese chars = 1200 bytes, cap 1024 must leave valid UTF-8. */
        static char resp[2048];
        strcpy(resp, "{\"ok\":true,\"text\":\"");
        for (int i = 0; i < 400; i++) strcat(resp, "你");
        strcat(resp, "\"}");
        set_resp(resp);
        assert(asr_transcribe(out, sizeof(out), err, sizeof(err)));
        assert(strlen(out) <= 1023 && strlen(out) % 3 == 0);
        puts(out);
    } else if (c == 4) {
        set_resp("{\"ok\":true,\"text\":\"\"}");
        assert(!asr_transcribe(out, sizeof(out), err, sizeof(err)));
        assert(!strcmp(err, "ASR EMPTY"));
    } else if (c == 5) {
        reset_flow();
        set_resp("{\"ok\":true,\"text\":\"你好\"}");
        asr_deliver();
        assert(!strcmp(g_posted, "你好"));   /* ASR-on success sends the transcript */
        assert(g_fallbacks == 0 && g_fails == 0);
    } else if (c == 6) {
        reset_flow();
        set_resp("{\"ok\":false,\"text\":\"bad\"}");
        asr_deliver();
        assert(g_posted[0] == '\0' && g_fallbacks == 1 && g_fails == 0);
    } else if (c == 7) {
        reset_flow();
        set_resp("{\"ok\":true,\"text\":\"\"}");
        asr_deliver();
        assert(g_posted[0] == '\0' && g_fallbacks == 0 && g_fails == 1);
        assert(s_turn.asr_empty);
    } else if (c == 8) {
        /* m-9 / A-1: a whitespace-only transcript is no speech at all. */
        set_resp("{\"ok\":true,\"text\":\"  \\t\\n \"}");
        assert(!asr_transcribe(out, sizeof(out), err, sizeof(err)));
        assert(!strcmp(err, "ASR EMPTY"));
        reset_flow();
        set_resp("{\"ok\":true,\"text\":\"  \\t\\n \"}");
        asr_deliver();
        assert(g_posted[0] == '\0' && g_fallbacks == 0 && g_fails == 1);
        assert(s_turn.asr_empty);
    } else {
        return 2;
    }
    return 0;
}
'''
        (out / 'asr.cpp').write_text(code)
        flags = ['-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                 '-Wno-unused-variable', '-Wno-unused-but-set-variable',
                 '-I', str(JSON),
                 '-I', str(ROOT / 'tests'),
                 '-I', str(ROOT / 'tests' / 'ptt_admission_fakes'),
                 '-I', str(ROOT / 'components/muse')]
        cc = shlex.split(os.environ.get('CC', 'cc'))
        cxx = shlex.split(os.environ.get('CXX', 'c++'))
        for tool in (cc, cxx):
            if not tool or shutil_which(tool[0]) is None:
                raise unittest.SkipTest('C/C++ compiler not available')
        commands = [
            [*cc, '-std=c11', *flags, '-c', str(JSON / 'cJSON.c'), '-o', str(out / 'cjson.o')],
            [*cxx, '-std=gnu++17', *flags, str(out / 'asr.cpp'), str(out / 'cjson.o'),
             '-o', str(out / 'asr')],
        ]
        for command in commands:
            result = subprocess.run(command, capture_output=True, text=True)
            if result.returncode:
                raise AssertionError(result.stdout + result.stderr)
        cls.binary = out / 'asr'

    def run_case(self, case):
        result = subprocess.run([str(self.binary), str(case)], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def test_ok_true_and_text_is_sent(self):
        self.run_case(0)

    def test_ok_false_with_text_is_rejected(self):
        self.run_case(1)

    def test_missing_ok_is_rejected(self):
        self.run_case(2)

    def test_long_transcript_truncates_on_utf8_boundary(self):
        out = self.run_case(3).strip()
        self.assertEqual(len(out.encode('utf-8')), 1023)
        out.encode('utf-8').decode('utf-8')  # must be valid UTF-8

    def test_empty_transcript_is_marked_empty(self):
        self.run_case(4)

    def test_asr_on_success_posts_transcript(self):
        self.run_case(5)

    def test_asr_on_rejected_response_falls_back_to_note(self):
        self.run_case(6)

    def test_asr_on_empty_transcript_drops_without_hold(self):
        self.run_case(7)

    def test_whitespace_only_transcript_is_empty_drop(self):
        self.run_case(8)


def shutil_which(name):
    import shutil
    return shutil.which(name)


if __name__ == '__main__':
    unittest.main()
