# 单词卡片新增衣物 + 动作两组（2026-12-20 定版）

> 分支 `feat/wordcards-clothes-actions-20261220`，基点 main `c2387d3`
> （1.6c 重发版）。词源：牛津译林版一年级上册 U8「Put on your coat」
> 与 U7「I can dance」。设计由用户 2026-12-20 逐张确认
> （设计稿 `~/workspace/wordcards-clothes-actions-v11.png` +
> `wordcards-dance-ballerina.png`，不入库）。版本号未改，发版由用户定。

## 定版内容

| 组 | 词 | 中文 | 颜色 | art 索引 | 美术来源 |
|---|---|---|---|---|---|
| 衣物 · Clothes（set 9） | coat | 外套 | `0x8ec9ff` | 20 | ARASAAC 2242 |
| | scarf | 围巾 | `0xff5c5c` | 21 | MingCute scarf-fill |
| | beanie | 小便帽 | `0xf6cb4b` | 22 | game-icons winter-hat |
| | sweater | 毛衣 | `0xff8fb3` | 23 | ARASAAC 2436 |
| 动作 · Actions（set 10） | dance | 跳舞 | `0xff8fb3` | 24 | ARASAAC 2653 芭蕾女孩（粉，用户选定） |
| | sing | 唱歌 | `0x6aa8ff` | 25 | ARASAAC 28657 |
| | draw | 画画 | `0xf6cb4b` | 26 | ARASAAC 11238 |
| | cook | 做饭 | `0xff8c42` | 27 | ARASAAC 6985 |

定版过程要点：先试了 game-icons 剪影（coat/sweater 认不出）、
ARASAAC 彩色白卡（与旧卡风格不搭），最后定为「ARASAAC 彩图转单色
遮罩」——保留填充形状、深色描边挖空成负空间，与旧 20 张同一管线
（A8 128×128 母版、运行时换色）。dance 先后试过火柴人、双人舞、
佛朗明哥，用户选了芭蕾女孩并要求去掉镜子与把杆背景、粉色。
正面图标尺寸按设计稿 84px，`MUSE_WORDCARDS_PIC_PX` 72→84 全组统一
（卡面 116 放得下）；分类页图标 80px 不动。

水果组 apple 是否换成课本词 grape，用户尚未决定，本次未动。

## 来源与授权

- ARASAAC 象形图（coat/sweater/dance/sing/draw/cook）：
  **CC BY-NC-SA 4.0**，作者 Sergio Palao（for ARASAAC, Gobierno de
  Aragón）。非商用 + 相同方式共享；归因已写进
  `muse_wordcards_art.h` 与各 art .c 文件头，发版说明里也要保留。
- scarf：MingCute `scarf-fill`，Apache-2.0。
- beanie：game-icons `delapouite/winter-hat`，CC BY 3.0（同旧 20 张）。

生成脚本 `esp32/tools/muse/wordcards_art_gen_clothes_actions.py`
运行时从 ARASAAC / Iconify 下载原图重跑（原图二进制不入库），
生成未压缩 A8 数组后用 `esp32/tools/muse/rle_art.py` 压缩，
与现有 20 张同格式（`LV_IMAGE_FLAGS_COMPRESSED`）。
注意 1.6c 评审 B-1：RLE 只在 1.85B overlay 开启，其他板/模拟器
可能空白——新 8 张与旧 20 张同病，未另搞一套，修 B-1 时一并覆盖。
8 张压缩后合计约 44.7 KB（未压缩 128 KB）。

## TTS 预缓存（腾讯云 muse-tts）

`tts-server/gen_word_audio.py` 的 `WORDS` 已追加 8 词
（coat/scarf/beanie/sweater/dance/sing/draw/cook），与固件词表同步。
固件发版前在腾讯云主机上预生成，避免第一次翻面等 Azure：

```sh
# 本机把新版脚本拷到腾讯云主机（主机地址/路径不入库，按现有部署）
scp tts-server/gen_word_audio.py <腾讯云主机>:<muse-tts 部署目录>/
# 主机上进容器预生成（已缓存的词自动跳过，重跑安全）
docker exec muse-tts python gen_word_audio.py
# 期望输出：8 个新词各一行 "<词>: <bytes> bytes -> <path>"，
# 最后一行 "done: 8 generated, ... 0 failed"（旧词为 already cached）
```

验证命中（任选一新词，带现有 token 的 word=1 请求）：

```sh
curl -sI "https://<TTS 主机>/?k=<token>&text=coat&word=1" | grep -i x-tts
# 期望 X-TTS-Cache: hit、X-TTS-Word: 1；容器日志有
# word 'coat' from disk <bytes> bytes 一行
```

即使漏预缓存也不会坏：服务端未命中时合成一次并存盘
（`_word_reply`），只是第一次翻面慢一点。

**2026-12-20 部署实测（yilong）**：新版 `gen_word_audio.py` 已 scp 到腾讯云主机制
`/opt/muse-tts/` 并 `docker cp` 进 `muse-tts:/app/`，容器内执行结果
`done: 8 generated, 39 already cached, 0 failed`（新 8 词各 11232 字节）。
公网 `https://<TTS 主机>/?k=…&text=coat&word=1` 与 `text=dance` 均返回
`HTTP 200`、`X-TTS-Cache: hit`、`X-TTS-Word: 1`，容器日志有
`word 'coat' from disk 11232 bytes` / `word 'dance' from disk 11232 bytes`。

## 听力练习同步

`muse_quiz` 词池 20→28：`MUSE_QUIZ_POOL_WORDS=28`，`k_pool` 追加
`{9,0..3}`（衣物）与 `{10,0..3}`（动作）。出题/干扰项逻辑不变，
新词自动进池；host 测试 `quiz_harness.c` 已钉 28 词顺序。

## 真机验收清单

- [ ] 分类页横滑到末尾出现「衣物 · Clothes」「动作 · Actions」两列，
      图标分别为 coat（浅蓝）与 dance（粉色芭蕾女孩），标题两行完整。
- [ ] 衣物组四张正面可认（大衣/围巾/小便帽/毛衣），翻面英文金字 +
      中文 + 喇叭，颜色与上表一致；旧组图标变大到 84px 无裁切。
- [ ] 动作组四张正面可认（芭蕾女孩/唱歌脸/画纸/小厨师），翻面同上。
- [ ] 八个新词翻面即出声（预缓存命中），点喇叭可重播；
      断网进组翻面不卡死（无声但能翻）。
- [ ] 听力练习多开几局，能出到新词（如 coat/dance），
      选项图与读音对应，答对计分正常。
- [ ] app 分区余量：构建后看 check_sizes，8 张新图约 +44.7 KB。
