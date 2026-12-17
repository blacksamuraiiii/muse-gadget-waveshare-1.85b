#!/usr/bin/env python3
"""rule_correct 单元测试：python3 test_rules.py（不依赖 sherpa-onnx）"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gateway import rule_correct

PAIRS = [("人成公主", "文成公主"), ("童童", "孩子")]

CASES = [
    # (输入, correct_mama, 期望)
    ("啊，妈妈，我们准备什么时候去泉州旅游？", True, "毛毛，我们准备什么时候去泉州旅游？"),
    ("啊妈妈，文成公主长什么样呀？", True, "毛毛，文成公主长什么样呀？"),
    ("妈妈，嗯那个人成公主长什么样呀？", True, "毛毛，嗯那个文成公主长什么样呀？"),
    ("马毛毛，万圣节有什么糖果事，有什么玩具玩呀？", True,
     "毛毛，万圣节有什么糖果事，有什么玩具玩呀？"),
    ("毛毛毛毛毛毛，我我害怕，我害怕去上学。", True, "毛毛，我我害怕，我害怕去上学。"),
    ("妈妈妈，我害怕今天的那个徐老师。", True, "毛毛，我害怕今天的那个徐老师。"),
    ("妈妈妈妈，我想跟你一起练习英语。", True, "毛毛，我想跟你一起练习英语。"),
    ("妈妈你好，我从泉州旅游回来了。", True, "毛毛，你好，我从泉州旅游回来了。"),
    ("妈妈我想跟你做游戏", True, "毛毛，我想跟你做游戏"),
    ("毛毛你是不是一个机器人呀", True, "毛毛，你是不是一个机器人呀"),
    ("毛毛，童童在跟你说英语。", True, "毛毛，孩子在跟你说英语。"),
    ("不是你的问题，你听错了，我害怕英语课。", True, "不是你的问题，你听错了，我害怕英语课。"),
    ("妈妈的饭做好了", True, "妈妈的饭做好了"),          # 领属不当称呼
    ("毛毛，妈妈在吗？", True, "毛毛，妈妈在吗？"),        # 句中妈妈保留
    ("妈妈，我我拍照片发给爸爸，然后爸爸再发给你。", True,
     "毛毛，我我拍照片发给爸爸，然后爸爸再发给你。"),
    ("妈妈", True, "毛毛"),
    ("", True, ""),
    # CORRECT_MAMA=0：只折叠毛的重复，妈妈/马毛毛不动
    ("妈妈，我害怕英语课。", False, "妈妈，我害怕英语课。"),
    ("啊，妈妈，我们准备什么时候去泉州旅游？", False, "妈妈，我们准备什么时候去泉州旅游？"),
    ("毛毛毛毛，我我害怕。", False, "毛毛，我我害怕。"),
    ("马毛毛，万圣节有什么糖果事？", False, "马毛毛，万圣节有什么糖果事？"),
    ("毛毛，童童在跟你说英语。", False, "毛毛，孩子在跟你说英语。"),
]


def main():
    failed = 0
    for text, correct_mama, expected in CASES:
        got = rule_correct(text, PAIRS, correct_mama)
        if got != expected:
            failed += 1
            print(f"FAIL correct_mama={correct_mama} in={text!r}\n"
                  f"     got={got!r} expected={expected!r}")
    print(f"{len(CASES) - failed}/{len(CASES)} passed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
