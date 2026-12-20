#!/usr/bin/env python3
"""Pre-generate the word-card MP3s into the TTS bridge's word directory.

Run it on the host, inside the bridge container (the Azure key is already in
its environment):

    docker exec muse-tts python gen_word_audio.py

One Azure call per word, none on a flip afterwards: the firmware asks
/tts?word=1&text=apple and the bridge answers with the file this script wrote.
Words already present and valid are skipped, so re-running is safe (that is how
a rebuilt container gets its files back).

The word list is the firmware's own table, same order:
esp32/components/muse/muse_wordcards.c (MUSE_WORDCARDS_SETS_TABLE).
Add a word there, add it here, run again. The bridge runs on the
Tencent Cloud host as the muse-tts container; after adding words,
copy this file to that host and pre-cache inside the container
(docker exec muse-tts python gen_word_audio.py), then check one
new word answers from cache (word=1 request, hit, no Azure call).
"""

import os
import sys

# In the container this file sits beside tts_server.py; run it from the repo's
# tts-server/ directory and it works the same way.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import tts_server as srv            # noqa: E402

# 水果 / 动物1 / 颜色 / 身体 / 数字 / 学校 / 食物 / 家庭 / 动物2 / 物品
WORDS = [
    "apple", "banana", "cherry", "peach",
    "cat", "dog", "bird", "fish",
    "red", "blue", "green", "yellow",
    "eye", "nose", "mouth", "ear",
    "one", "two", "three", "four",
    "book", "pen", "bag", "pencil",
    "cake", "milk", "bread", "egg",
    "mum", "dad", "sister", "brother",
    # Phase 2 (2026-11-11): animal 2 + things. "bag" is already
    # listed above (school set); the things set's "bag" (手提包)
    # shares that one MP3, so it is not repeated here.
    "bear", "duck", "frog", "fox",
    "balloon", "box", "robot",
    # Clothes + actions (2026-12-20, 牛津译林版一年级上册 U8/U7):
    # pre-cache on the Tencent Cloud muse-tts container before the
    # firmware ships, so the first flip never waits on Azure.
    "coat", "scarf", "beanie", "sweater",
    "dance", "sing", "draw", "cook",
]


def main() -> int:
    print("voice %s rate %s dir %s" % (srv.WORD_VOICE, srv.WORD_RATE, srv.WORD_AUDIO_DIR))
    generated = cached = failed = 0
    for word in WORDS:
        if srv.word_audio_get(word) is not None:
            print("%s: already cached" % word)
            cached += 1
            continue
        try:
            audio = srv.synth_word(word)
        except Exception as e:  # noqa: BLE001 - one bad word must not stop the batch
            print("%s: FAILED %s" % (word, e))
            failed += 1
            continue
        path = srv.word_path(word)
        if not srv.word_audio_put(word, audio):
            print("%s: FAILED could not write %s" % (word, path))
            failed += 1
            continue
        over = " OVER 32KB" if len(audio) > srv.WORD_MAX_BYTES else ""
        print("%s: %d bytes -> %s%s" % (word, len(audio), path, over))
        generated += 1
    print("done: %d generated, %d already cached, %d failed"
          % (generated, cached, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
