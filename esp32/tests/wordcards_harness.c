/* Host harness for 英语单词卡片 (mockup v4, 2026-11-10).
 * Builds with plain cc on the host (same pattern as
 * tictactoe_harness.c):
 *   cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -I components/muse tests/wordcards_harness.c \
 *      components/muse/muse_wordcards.c -o /tmp/wordcards
 * Covers the pure logic only (muse_wordcards.c has no LVGL and no
 * ESP-IDF -- the UI owns the 50 ms timer, the flip animation and the
 * audio tasks; the round has no clock since 2026-11-11, so there is
 * nothing time-based to drive):
 *  1. Word table: 11 sets, fruit, animal (8 words), things, food,
 *     clothes and actions fully wired (fruit art 0..3, animal art
 *     4..11, things art 12..15, food art 16..19, clothes art 20..23,
 *     actions art 24..27, colours), every other
 *     set data-only (ART_NONE) and not offered; offered_sets() == 6.
 *     select_set() switches sets for a fresh round and refuses a
 *     set without art or out of range.
 *  2. Flip state machine: flip to back counts a card once (distinct),
 *     flip back and forth never inflates the count, replay only works
 *     on a flipped card, flips are refused outside PLAYING.
 *  3. (removed) The 2-minute clock: the round has no time limit any
 *     more (user decision 2026-11-11), so there is no clock to test.
 *  4. Cache bookkeeping: begin -> FETCHING, ready/failed marks,
 *     a mark from an older set generation is ignored (a slow fetch
 *     cannot resurrect audio for a round the player left), all-ready.
 *  5. MP3 prefix gate: the same >64 B + 0xFF/ID3 rule as the bridge.
 *  6. Pending audio: set by flip/replay, cleared on demand. (The UI
 *     also clears it when a card is flipped back or the page is left
 *     -- that is UI behaviour, not logic, and is not covered here.)
 *  7. Tap retry for a FAILED word (2026-11-17 fix, option ②): the
 *     retry re-marks FETCHING once per pending mark, never for
 *     READY/FETCHING/EMPTY/out-of-range words, and a fresh mark
 *     (replay) or a restart earns a fresh retry.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "muse_wordcards.h"

static void test_table(void)
{
    assert(MUSE_WORDCARDS_SETS == 11);
    assert(MUSE_WORDCARDS_WORDS == 8);
    assert(MUSE_WORDCARDS_PER_PAGE == 4);
    assert(MUSE_WORDCARDS_PAGES == 2);
    /* Fruit set: fully wired, art 0..3, in table order. */
    const muse_wordcards_set_t *fruit = &MUSE_WORDCARDS_SETS_TABLE[0];
    assert(strcmp(fruit->title, "水果 · Fruit") == 0);
    assert(strcmp(fruit->words[0].en, "apple") == 0);
    assert(strcmp(fruit->words[0].zh, "苹果") == 0);
    assert(fruit->words[0].color == 0xff5c5c);
    assert(fruit->words[0].art == 0);
    assert(strcmp(fruit->words[1].en, "banana") == 0);
    assert(strcmp(fruit->words[1].zh, "香蕉") == 0);
    assert(fruit->words[1].color == 0xf6cb4b);
    assert(fruit->words[1].art == 1);
    assert(strcmp(fruit->words[2].en, "cherry") == 0);
    assert(strcmp(fruit->words[2].zh, "樱桃") == 0);
    assert(fruit->words[2].color == 0xff5c5c);
    assert(fruit->words[2].art == 2);
    assert(strcmp(fruit->words[3].en, "peach") == 0);
    assert(strcmp(fruit->words[3].zh, "桃子") == 0);
    assert(fruit->words[3].color == 0xffaa78);
    assert(fruit->words[3].art == 3);
    /* Animal set: the merged 8-word group (user decision 2026-11-11),
     * art 4..11, page 1 cat/dog/bird/fish, page 2 bear/duck/frog/fox. */
    const muse_wordcards_set_t *animal = &MUSE_WORDCARDS_SETS_TABLE[1];
    assert(strcmp(animal->title, "动物 · Animal") == 0);
    assert(strcmp(animal->words[0].en, "cat") == 0);
    assert(strcmp(animal->words[0].zh, "猫") == 0);
    assert(animal->words[0].color == 0xe8a04c);
    assert(animal->words[0].art == 4);
    assert(strcmp(animal->words[1].en, "dog") == 0);
    assert(strcmp(animal->words[1].zh, "狗") == 0);
    assert(animal->words[1].color == 0xb07a4a);
    assert(animal->words[1].art == 5);
    assert(strcmp(animal->words[2].en, "bird") == 0);
    assert(strcmp(animal->words[2].zh, "鸟") == 0);
    assert(animal->words[2].color == 0x6ff0bf);
    assert(animal->words[2].art == 6);
    assert(strcmp(animal->words[3].en, "fish") == 0);
    assert(strcmp(animal->words[3].zh, "鱼") == 0);
    assert(animal->words[3].color == 0x6aa8ff);
    assert(animal->words[3].art == 7);
    assert(strcmp(animal->words[4].en, "bear") == 0);
    assert(strcmp(animal->words[4].zh, "熊") == 0);
    assert(animal->words[4].color == 0xa8763e);
    assert(animal->words[4].art == 8);
    assert(strcmp(animal->words[5].en, "duck") == 0);
    assert(strcmp(animal->words[5].zh, "鸭子") == 0);
    assert(animal->words[5].color == 0xf6cb4b);
    assert(animal->words[5].art == 9);
    assert(strcmp(animal->words[6].en, "frog") == 0);
    assert(strcmp(animal->words[6].zh, "青蛙") == 0);
    assert(animal->words[6].color == 0x6ff0bf);
    assert(animal->words[6].art == 10);
    assert(strcmp(animal->words[7].en, "fox") == 0);
    assert(strcmp(animal->words[7].zh, "狐狸") == 0);
    assert(animal->words[7].color == 0xff8c42);
    assert(animal->words[7].art == 11);
    /* Things set: fully wired, art 12..15, table index 8. */
    const muse_wordcards_set_t *things = &MUSE_WORDCARDS_SETS_TABLE[8];
    assert(strcmp(things->title, "物品 · Things") == 0);
    assert(strcmp(things->words[0].en, "balloon") == 0);
    assert(strcmp(things->words[0].zh, "气球") == 0);
    assert(things->words[0].color == 0xff5c5c);
    assert(things->words[0].art == 12);
    assert(strcmp(things->words[1].en, "box") == 0);
    assert(strcmp(things->words[1].zh, "盒子") == 0);
    assert(things->words[1].color == 0xb07a4a);
    assert(things->words[1].art == 13);
    assert(strcmp(things->words[2].en, "bag") == 0);
    assert(strcmp(things->words[2].zh, "包") == 0);
    assert(things->words[2].color == 0xa77dff);
    assert(things->words[2].art == 14);
    assert(strcmp(things->words[3].en, "robot") == 0);
    assert(strcmp(things->words[3].zh, "机器人") == 0);
    assert(things->words[3].color == 0x7dadcb);
    assert(things->words[3].art == 15);
    /* Food set (1.5.3a B1, user decision 2026-11-11): fully wired,
     * art 16..19, table index 6, user-confirmed colours. */
    const muse_wordcards_set_t *food = &MUSE_WORDCARDS_SETS_TABLE[6];
    assert(strcmp(food->title, "食物 · Food") == 0);
    assert(strcmp(food->words[0].en, "cake") == 0);
    assert(strcmp(food->words[0].zh, "蛋糕") == 0);
    assert(food->words[0].color == 0xff8fb3);
    assert(food->words[0].art == 16);
    assert(strcmp(food->words[1].en, "milk") == 0);
    assert(strcmp(food->words[1].zh, "牛奶") == 0);
    assert(food->words[1].color == 0x8ec9ff);
    assert(food->words[1].art == 17);
    assert(strcmp(food->words[2].en, "bread") == 0);
    assert(strcmp(food->words[2].zh, "面包") == 0);
    assert(food->words[2].color == 0xe0a458);
    assert(food->words[2].art == 18);
    assert(strcmp(food->words[3].en, "egg") == 0);
    assert(strcmp(food->words[3].zh, "鸡蛋") == 0);
    assert(food->words[3].color == 0xffd23e);
    assert(food->words[3].art == 19);
    /* Clothes set (2026-12-20, 牛津译林版一年级上册 U8): fully
     * wired, art 20..23, table index 9, user-confirmed colours. */
    const muse_wordcards_set_t *clothes = &MUSE_WORDCARDS_SETS_TABLE[9];
    assert(strcmp(clothes->title, "衣物 · Clothes") == 0);
    assert(strcmp(clothes->words[0].en, "coat") == 0);
    assert(strcmp(clothes->words[0].zh, "外套") == 0);
    assert(clothes->words[0].color == 0x8ec9ff);
    assert(clothes->words[0].art == 20);
    assert(strcmp(clothes->words[1].en, "scarf") == 0);
    assert(strcmp(clothes->words[1].zh, "围巾") == 0);
    assert(clothes->words[1].color == 0xff5c5c);
    assert(clothes->words[1].art == 21);
    assert(strcmp(clothes->words[2].en, "beanie") == 0);
    assert(strcmp(clothes->words[2].zh, "小便帽") == 0);
    assert(clothes->words[2].color == 0xf6cb4b);
    assert(clothes->words[2].art == 22);
    assert(strcmp(clothes->words[3].en, "sweater") == 0);
    assert(strcmp(clothes->words[3].zh, "毛衣") == 0);
    assert(clothes->words[3].color == 0xff8fb3);
    assert(clothes->words[3].art == 23);
    /* Actions set (2026-12-20, U7): art 24..27, table index 10;
     * dance is the pink ballerina the user picked. */
    const muse_wordcards_set_t *actions = &MUSE_WORDCARDS_SETS_TABLE[10];
    assert(strcmp(actions->title, "动作 · Actions") == 0);
    assert(strcmp(actions->words[0].en, "dance") == 0);
    assert(strcmp(actions->words[0].zh, "跳舞") == 0);
    assert(actions->words[0].color == 0xff8fb3);
    assert(actions->words[0].art == 24);
    assert(strcmp(actions->words[1].en, "sing") == 0);
    assert(strcmp(actions->words[1].zh, "唱歌") == 0);
    assert(actions->words[1].color == 0x6aa8ff);
    assert(actions->words[1].art == 25);
    assert(strcmp(actions->words[2].en, "draw") == 0);
    assert(strcmp(actions->words[2].zh, "画画") == 0);
    assert(actions->words[2].color == 0xf6cb4b);
    assert(actions->words[2].art == 26);
    assert(strcmp(actions->words[3].en, "cook") == 0);
    assert(strcmp(actions->words[3].zh, "做饭") == 0);
    assert(actions->words[3].color == 0xff8c42);
    assert(actions->words[3].art == 27);
    /* Every other set is data-only: no art, so not offered. Slots past
     * the set's four words are empty (en == NULL). */
    assert(muse_wordcards_offered_sets() == 6);
    assert(muse_wordcards_set_has_art(0));
    assert(muse_wordcards_set_has_art(1));
    assert(muse_wordcards_set_has_art(6));
    assert(muse_wordcards_set_has_art(8));
    assert(muse_wordcards_set_has_art(9));
    assert(muse_wordcards_set_has_art(10));
    assert(!muse_wordcards_set_has_art(2));
    for (int s = 2; s < 8; s++) {
        if (s == 6) {
            continue; /* food has art since 1.5.3a B1 */
        }
        assert(!muse_wordcards_set_has_art(s));
        assert(muse_wordcards_set_words(s) == 4);
        for (int i = 0; i < MUSE_WORDCARDS_WORDS; i++) {
            const muse_wordcards_word_t *w =
                &MUSE_WORDCARDS_SETS_TABLE[s].words[i];
            if (i < 4) {
                assert(w->art == MUSE_WORDCARDS_ART_NONE);
                assert(w->en && w->en[0] != '\0');
                assert(w->zh && w->zh[0] != '\0');
            } else {
                assert(w->en == NULL);
            }
        }
    }
    assert(muse_wordcards_set_words(0) == 4);
    assert(muse_wordcards_set_words(1) == 8);
    assert(muse_wordcards_set_words(8) == 4);
    assert(muse_wordcards_set_words(9) == 4);
    assert(muse_wordcards_set_words(10) == 4);
    assert(muse_wordcards_set_words(MUSE_WORDCARDS_SETS) == 0);
    assert(!muse_wordcards_set_has_art(-1));
    assert(!muse_wordcards_set_has_art(MUSE_WORDCARDS_SETS));
}

static muse_wordcards_t playing_game(void)
{
    muse_wordcards_t g;
    muse_wordcards_init(&g);
    muse_wordcards_start(&g);
    assert(g.phase == MUSE_WORDCARDS_PLAYING);
    return g;
}

static void test_select_set(void)
{
    muse_wordcards_t g;
    muse_wordcards_init(&g);
    assert(g.set == 0);
    assert(g.phase == MUSE_WORDCARDS_START);
    /* Switching to the animal set: fresh round, new generation,
     * cache cleared. */
    uint32_t gen = g.set_gen;
    assert(muse_wordcards_select_set(&g, 1));
    assert(g.set == 1);
    assert(g.phase == MUSE_WORDCARDS_START);
    assert(g.set_gen == gen + 1);
    assert(g.flipped_count == 0);
    for (int i = 0; i < MUSE_WORDCARDS_WORDS; i++) {
        assert(!g.flipped[i] && !g.seen[i]);
        assert(g.cache[i] == MUSE_WORDCARDS_CACHE_EMPTY);
    }
    /* A round in the new set plays and flips count. */
    muse_wordcards_start(&g);
    assert(muse_wordcards_flip_to_back(&g, 0));
    assert(g.flipped_count == 1);
    /* Selecting the fruit set back resets the round: the animal
     * flips do not carry over. */
    assert(muse_wordcards_select_set(&g, 0));
    assert(g.set == 0);
    assert(g.phase == MUSE_WORDCARDS_START);
    assert(g.flipped_count == 0);
    for (int i = 0; i < MUSE_WORDCARDS_WORDS; i++) {
        assert(!g.flipped[i] && !g.seen[i]);
    }
    /* A set without art, or out of range, is refused with no change. */
    gen = g.set_gen;
    assert(!muse_wordcards_select_set(&g, 2));
    assert(!muse_wordcards_select_set(&g, -1));
    assert(!muse_wordcards_select_set(&g, MUSE_WORDCARDS_SETS));
    assert(g.set == 0);
    assert(g.set_gen == gen);
    /* Selecting the current set again is still a fresh round (the
     * category page always starts a set fresh). */
    muse_wordcards_start(&g);
    assert(muse_wordcards_flip_to_back(&g, 2));
    assert(muse_wordcards_select_set(&g, 0));
    assert(g.phase == MUSE_WORDCARDS_START);
    assert(g.flipped_count == 0 && !g.flipped[2]);
}

static void test_flip_counts_distinct(void)
{
    muse_wordcards_t g = playing_game();
    assert(muse_wordcards_pending_audio(&g) == -1);
    /* A flip before start is refused (fresh init, START phase). */
    muse_wordcards_t fresh;
    muse_wordcards_init(&fresh);
    assert(!muse_wordcards_flip_to_back(&fresh, 0));
    assert(!muse_wordcards_flip_to_front(&fresh, 0));
    assert(!muse_wordcards_replay(&fresh, 0));
    /* First flip of card 0: counted, pending audio set. */
    assert(muse_wordcards_flip_to_back(&g, 0));
    assert(g.flipped[0] && g.seen[0]);
    assert(g.flipped_count == 1);
    assert(muse_wordcards_pending_audio(&g) == 0);
    /* Flipping the same card again is refused; replay works. */
    assert(!muse_wordcards_flip_to_back(&g, 0));
    assert(muse_wordcards_replay(&g, 0));
    assert(muse_wordcards_pending_audio(&g) == 0);
    /* Replay of a front card is refused. */
    assert(!muse_wordcards_replay(&g, 1));
    /* Flip back and forth: the count never inflates. */
    assert(muse_wordcards_flip_to_front(&g, 0));
    assert(!g.flipped[0] && g.seen[0]);
    assert(g.flipped_count == 1);
    assert(muse_wordcards_flip_to_back(&g, 0));
    assert(g.flipped_count == 1);
    /* Out of range is refused either way. */
    assert(!muse_wordcards_flip_to_back(&g, -1));
    assert(!muse_wordcards_flip_to_back(&g, MUSE_WORDCARDS_WORDS));
    assert(!muse_wordcards_flip_to_front(&g, -1));
    assert(!muse_wordcards_replay(&g, MUSE_WORDCARDS_WORDS));
    /* Flip the other three: the count reaches 4. */
    assert(muse_wordcards_flip_to_back(&g, 1));
    assert(muse_wordcards_flip_to_back(&g, 2));
    assert(muse_wordcards_flip_to_back(&g, 3));
    assert(g.flipped_count == 4);
    /* Clearing pending works. */
    muse_wordcards_clear_pending_audio(&g);
    assert(muse_wordcards_pending_audio(&g) == -1);
}

static void test_restart(void)
{
    muse_wordcards_t g = playing_game();
    assert(muse_wordcards_flip_to_back(&g, 1));
    /* Restart: a fresh round, a new generation, same set. */
    uint32_t gen = g.set_gen;
    muse_wordcards_restart(&g);
    assert(g.phase == MUSE_WORDCARDS_PLAYING);
    assert(g.set_gen == gen + 1);
    assert(g.flipped_count == 0);
    for (int i = 0; i < MUSE_WORDCARDS_WORDS; i++) {
        assert(!g.flipped[i] && !g.seen[i]);
    }
    /* A start from START does not bump the generation (the show-time
     * prefetch stays valid across the 开始 tap). */
    muse_wordcards_t h;
    muse_wordcards_init(&h);
    assert(h.set_gen == 0);
    muse_wordcards_start(&h);
    assert(h.set_gen == 0);
    /* Starting twice is a no-op. */
    muse_wordcards_start(&h);
    assert(h.phase == MUSE_WORDCARDS_PLAYING);
}

static void test_cache(void)
{
    muse_wordcards_t g = playing_game();
    for (int i = 0; i < MUSE_WORDCARDS_WORDS; i++) {
        assert(g.cache[i] == MUSE_WORDCARDS_CACHE_EMPTY);
        assert(!muse_wordcards_cache_is_ready(&g, i));
    }
    assert(!muse_wordcards_cache_all_ready(&g));
    muse_wordcards_cache_begin(&g);
    /* The fruit set has four words: only those become FETCHING, the
     * four empty slots stay EMPTY (nothing to download). */
    for (int i = 0; i < MUSE_WORDCARDS_WORDS; i++) {
        assert(g.cache[i] == (i < MUSE_WORDCARDS_PER_PAGE
                                  ? MUSE_WORDCARDS_CACHE_FETCHING
                                  : MUSE_WORDCARDS_CACHE_EMPTY));
    }
    muse_wordcards_cache_ready(&g, 0, g.set_gen, 1234);
    assert(muse_wordcards_cache_is_ready(&g, 0));
    assert(g.cache_bytes[0] == 1234);
    assert(!muse_wordcards_cache_all_ready(&g));
    /* A second begin keeps a READY word READY (re-entering the page must
     * not re-download it) and re-arms the others. */
    muse_wordcards_cache_begin(&g);
    assert(muse_wordcards_cache_is_ready(&g, 0));
    assert(g.cache[1] == MUSE_WORDCARDS_CACHE_FETCHING);
    muse_wordcards_cache_failed(&g, 1, g.set_gen);
    assert(g.cache[1] == MUSE_WORDCARDS_CACHE_FAILED);
    assert(g.cache_bytes[1] == 0);
    /* A mark from an older generation is ignored: a slow fetch from
     * the previous round cannot resurrect audio for a card the player
     * already left behind. */
    muse_wordcards_restart(&g);
    uint32_t old_gen = g.set_gen - 1;
    muse_wordcards_cache_ready(&g, 2, old_gen, 999);
    assert(g.cache[2] != MUSE_WORDCARDS_CACHE_READY);
    muse_wordcards_cache_failed(&g, 3, old_gen);
    assert(g.cache[3] != MUSE_WORDCARDS_CACHE_FAILED);
    /* The current generation's marks still land. */
    muse_wordcards_cache_ready(&g, 2, g.set_gen, 2345);
    assert(muse_wordcards_cache_is_ready(&g, 2));
    /* Out of range is ignored, never crashes. */
    muse_wordcards_cache_ready(&g, -1, g.set_gen, 1);
    muse_wordcards_cache_ready(&g, MUSE_WORDCARDS_WORDS, g.set_gen, 1);
    muse_wordcards_cache_failed(&g, -1, g.set_gen);
    assert(!muse_wordcards_cache_is_ready(&g, -1));
    assert(!muse_wordcards_cache_is_ready(&g, MUSE_WORDCARDS_WORDS));
    /* All ready once every word is marked. */
    for (int i = 0; i < MUSE_WORDCARDS_WORDS; i++) {
        muse_wordcards_cache_ready(&g, i, g.set_gen, 100 + (size_t)i);
    }
    assert(muse_wordcards_cache_all_ready(&g));
}

static void test_retry_failed_audio(void)
{
    muse_wordcards_t g = playing_game();
    assert(muse_wordcards_flip_to_back(&g, 0)); /* sets the mark */
    muse_wordcards_cache_begin(&g);
    muse_wordcards_cache_failed(&g, 0, g.set_gen);
    /* First retry for this mark: re-marks FETCHING, bytes cleared. */
    assert(muse_wordcards_retry_failed_audio(&g, 0));
    assert(g.cache[0] == MUSE_WORDCARDS_CACHE_FETCHING);
    assert(g.cache_bytes[0] == 0);
    /* Same mark again: one retry only. */
    assert(!muse_wordcards_retry_failed_audio(&g, 0));
    assert(g.cache[0] == MUSE_WORDCARDS_CACHE_FETCHING);
    /* Fail it again, then a fresh mark (replay) earns a fresh retry. */
    muse_wordcards_cache_failed(&g, 0, g.set_gen);
    assert(muse_wordcards_replay(&g, 0));
    assert(muse_wordcards_retry_failed_audio(&g, 0));
    assert(!muse_wordcards_retry_failed_audio(&g, 0));
    /* Non-FAILED states never retry. */
    muse_wordcards_cache_ready(&g, 0, g.set_gen, 100);
    assert(!muse_wordcards_retry_failed_audio(&g, 0));
    /* Out of range and empty slots never retry and never crash. */
    assert(!muse_wordcards_retry_failed_audio(&g, -1));
    assert(!muse_wordcards_retry_failed_audio(&g, MUSE_WORDCARDS_WORDS));
    assert(!muse_wordcards_retry_failed_audio(&g, 7)); /* empty slot */
    /* A restart clears the retry flag for the new round. */
    muse_wordcards_cache_failed(&g, 1, g.set_gen);
    muse_wordcards_restart(&g);
    assert(muse_wordcards_flip_to_back(&g, 1));
    assert(muse_wordcards_retry_failed_audio(&g, 1));
}

static void test_mp3_gate(void)
{
    uint8_t good_sync[65];
    memset(good_sync, 0, sizeof(good_sync));
    good_sync[0] = 0xFF;
    good_sync[1] = 0xFB;
    assert(muse_wordcards_mp3_ok(good_sync, sizeof(good_sync)));
    uint8_t good_id3[65];
    memset(good_id3, 0, sizeof(good_id3));
    memcpy(good_id3, "ID3", 3);
    assert(muse_wordcards_mp3_ok(good_id3, sizeof(good_id3)));
    /* Too short: the bridge's own rule is >64 bytes. */
    assert(!muse_wordcards_mp3_ok(good_sync, 64));
    assert(!muse_wordcards_mp3_ok(good_sync, 0));
    assert(!muse_wordcards_mp3_ok(NULL, 100));
    uint8_t bad[65];
    memset(bad, 'x', sizeof(bad));
    assert(!muse_wordcards_mp3_ok(bad, sizeof(bad)));
    uint8_t html[65];
    memset(html, 0, sizeof(html));
    memcpy(html, "<htm", 4);
    assert(!muse_wordcards_mp3_ok(html, sizeof(html)));
}

int main(void)
{
    test_table();
    test_select_set();
    test_flip_counts_distinct();
    test_restart();
    test_cache();
    test_retry_failed_audio();
    test_mp3_gate();
    printf("ok\n");
    return 0;
}
