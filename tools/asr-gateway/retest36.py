#!/usr/bin/env python3
"""36 条复测：把实测包 36 条 wav POST 到网关，同口径评分并对比。

口径与 asr-phase0-20261217/phase0_score.py 一致：核心错字率
（去掉句首毛/妈/啊/某/么重复称呼）、称呼「毛毛」认对条数、
误作妈妈条数、关键词命中。对比列：网关返回 text（X-ASR 真热词
+ 规则纠错）、X-ASR 原文（review.tsv 的 xasr 列，Phase 0 无热词
生效版）、Muse 手动纠错版参考（llm-corrected.tsv）。
预期网关约核心错字率 0.4–0.6%、称呼 33/36、关键词 24/24。

用法（腾讯主机部署后）：
  ASR_TOKEN=<token> python3 retest36.py --gateway http://127.0.0.1:8766
可选：--phase0-dir <实测包目录>（默认 ../asr-phase0-20261217，
      需含 reference-lite.tsv / review.tsv / llm-corrected.tsv / wav-all/）
"""
import argparse
import csv
import json
import os
import re
import sys
import time
import urllib.request
import wave

PUNCT = re.compile(r"[\s，。！？、；：「」『』（）《》〈〉“”‘’·…—,.!?;:'\"()\[\]{}<>-]")
LEAD = re.compile(r"^[毛妈啊某么]+")
KEYWORDS = ["毛毛", "彤彤", "簪花", "泉州", "方老师", "徐老师", "王老师",
            "万圣节", "气球", "文成公主", "写字课", "英语课", "跳舞课", "音乐课"]


def norm(s):
    return PUNCT.sub("", s or "").lower()


def core(s):
    return LEAD.sub("", norm(s))


def lev(a, b):
    if a == b:
        return 0
    prev = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        cur = [i]
        for j, cb in enumerate(b, 1):
            cur.append(min(prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (ca != cb)))
        prev = cur
    return prev[-1]


def read_wav_pcm(path):
    with wave.open(path, "rb") as w:
        rate, ch, width = w.getframerate(), w.getnchannels(), w.getsampwidth()
        frames = w.readframes(w.getnframes())
    if ch != 1 or width != 2:
        raise ValueError(f"{path}: 需要单声道 16-bit，实际 {ch} 声道 {width*8} bit")
    return frames[: len(frames) // 2 * 2], rate


def post_asr(gateway, token, pcm, rate):
    req = urllib.request.Request(
        gateway.rstrip("/") + "/asr",
        data=pcm,
        headers={
            "Authorization": f"Bearer {token}",
            "Content-Type": "application/octet-stream",
            "X-Sample-Rate": str(rate),
        },
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=30) as resp:
        return json.loads(resp.read().decode("utf-8"))


def score(name, pairs):
    """pairs: [(reference_core, hypothesis)]"""
    edits = chars = maomao = mama = kw_hit = kw_total = 0
    for ref, hyp in pairs:
        ref_n, hyp_n = norm(ref), norm(hyp)
        edits += lev(ref_n, core(hyp))
        chars += len(ref_n)
        maomao += "毛毛" in hyp_n
        mama += "妈妈" in hyp_n
        for kw in KEYWORDS:
            if kw in ref_n:
                kw_total += 1
                kw_hit += kw in hyp_n
    print(f"{name:<16}{edits / max(chars, 1):<12.1%}{maomao}/{len(pairs):<8}"
          f"{mama}/{len(pairs):<8}{kw_hit}/{kw_total}")


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    p = argparse.ArgumentParser()
    p.add_argument("--gateway", default="http://127.0.0.1:8766")
    p.add_argument("--token", default=os.environ.get("ASR_TOKEN", ""))
    p.add_argument("--phase0-dir", default=os.path.join(here, "..", "asr-phase0-20261217"))
    args = p.parse_args()
    if not args.token:
        sys.exit("需要 --token 或环境变量 ASR_TOKEN")
    d = args.phase0_dir
    refs = list(csv.DictReader(open(os.path.join(d, "reference-lite.tsv"), encoding="utf-8"),
                                delimiter="\t"))
    review = {r["file"]: r for r in csv.DictReader(
        open(os.path.join(d, "review.tsv"), encoding="utf-8"), delimiter="\t")}
    claude_fix = {}
    fix_path = os.path.join(d, "llm-corrected.tsv")
    if os.path.isfile(fix_path):
        claude_fix = {int(r["num"]): r["corrected"] for r in csv.DictReader(
            open(fix_path, encoding="utf-8"), delimiter="\t")}

    gw_pairs, raw_pairs, fix_pairs = [], [], []
    gw_rows = []
    total_ms = 0
    for r in refs:
        num, fname, ref = int(r["num"]), r["file"], r["reference_core"]
        pcm, rate = read_wav_pcm(os.path.join(d, "wav-all", fname))
        t0 = time.time()
        out = post_asr(args.gateway, args.token, pcm, rate)
        total_ms += (time.time() - t0) * 1000
        gw_pairs.append((ref, out["text"]))
        raw_pairs.append((ref, review[fname]["xasr"]))
        if num in claude_fix:
            fix_pairs.append((ref, claude_fix[num]))
        gw_rows.append((num, ref, out))
        print(f"#{num} gw={out['text']!r} raw={out['raw_text']!r} "
              f"asr_ms={out.get('asr_ms')}")

    print(f"\n评分条数 {len(gw_pairs)}，网关平均往返 {total_ms / len(gw_pairs):.0f}ms\n")
    print(f"{'系统':<16}{'核心错字率':<12}{'称呼毛毛':<10}{'误作妈妈':<10}{'关键词命中'}")
    score("网关(规则纠错)", gw_pairs)
    score("X-ASR 原文", raw_pairs)
    if fix_pairs:
        score("Muse 手动纠错", fix_pairs)

    print("\n网关剩余核心错误：")
    any_err = False
    for num, ref, out in gw_rows:
        if core(out["text"]) != norm(ref):
            any_err = True
            print(f"  #{num} 参考「{ref}」 网关「{out['text']}」 原文「{out['raw_text']}」")
    if not any_err:
        print("  无")


if __name__ == "__main__":
    main()
