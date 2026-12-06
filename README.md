# Muse Gadgets 中文操作指南（本仓库主 README）
### 目标硬件：微雪 Waveshare ESP32-S3-Touch-LCD-1.85B

> 本文件是本仓库的主 README（中文），由原 `README_zh.md` 更名而来；上游英文原文见
> [facebookincubator/muse-gadget-sdk](https://github.com/facebookincubator/muse-gadget-sdk)，
> 板级文档见 [`esp32/README.md`](esp32/README.md) 与 `esp32/AGENTS.md`。
> 内容以**面向 Windows 用户**的分步操作为主（上游文档只写了 macOS / Linux）。
>
> 正式版 **1.5.5**（当前版，`esp32/version.txt`）；发布件见
> [Releases](https://github.com/blacksamuraiiii/muse-gadget-waveshare-1.85b/releases)。
>
> **风险提示**：本项目由「黑客为黑客」而写，纯属好玩。刷入自定义固件可能导致开发板变砖、
> 保修失效。一切后果自负。请务必先完成[第 4 步：备份原厂固件](#第-4-步备份原厂固件)。

---

## 目录

- [更新记录](#更新记录)
1. [这是什么](#1-这是什么)
2. [你的开发板](#2-你的开发板)
3. [准备清单](#3-准备清单)
4. [分步操作](#4-分步操作)
   - [第 1 步：获取 SDK Token](#第-1-步获取-sdk-token)
   - [第 2 步：安装 ESP-IDF v6.0.3](#第-2-步安装-esp-idf-v603)
   - [第 3 步：填写 SDK Token 并构建](#第-3-步填写-sdk-token-并构建)
   - [第 4 步：备份原厂固件](#第-4-步备份原厂固件)
   - [第 5 步：擦除并刷入](#第-5-步擦除并刷入)
   - [第 6 步：在手机 Muse App 中配对](#第-6-步在手机-muse-app-中配对)
5. [日常使用](#5-日常使用)
6. [命令速查](#6-命令速查)
7. [故障排查](#7-故障排查)
8. [已知限制与注意事项](#8-已知限制与注意事项)
9. [恢复微雪原厂固件](#9-恢复微雪原厂固件)
10. [TTS 服务端：Azure Speech 注册 + Docker 搭建](#10-tts-服务端azure-speech-注册--docker-搭建)
11. [自建中继（可选，进阶）](#11-自建中继可选进阶)
12. [许可证](#12-许可证)

---

## 更新记录

只保留正式版与最新测试版；逐条改动见各版本的 Release 说明与 git 历史。

### v1.5.5（2026-12-06，正式版）

**正式版 1.5.5：1.5.5a–e 测试周期收口——语文练习二三期、内存配方、会话缓冲预留、时钟页整页、倒计时 NVS 持久化。**

- **语文练习**：二、三期共 30 字落地（二期保留云雨虫等，三期力男土心尺王午下个去）；描红笔画表与 48 px 霞鹜文楷虚影同源，30 字素描覆盖率实测 100%；期号卡字体与拼音修复。
- **内存与连接**：静态缓冲入 PSRAM（实测省 8.5 KB）、SLEEPING 提示；Muse 会话缓冲开机预留，重连不再向碎片化 PSRAM 要 6×64 KB。
- **时钟页**：2×2 卡片首页（Material 图标、圆屏安全区）、表盘 60 刻度与三针、闹钟 v2（48 px 大时间 + 启用/重复两行）、倒计时拆两级（48 px 时长 + 开始/重置，点时长进滚轮设置页）、秒表页、RTC 槽位仲裁。
- **交互**：滚轮页禁长按返回（滑到顶不再被误判为退出）；长按页面与 BOOT 键返回。
- **倒计时持久化**：目标 epoch 存 NVS，深睡醒来继续走、到点继续响；F-A1 闹钟戳持久化，当天闹钟已响过时倒计时不再先响成闹钟。
- **稳定性**：UI 卡死看门狗（清醒状态 20 s 无新帧打印任务回溯，30 s 自动重启）。
- **上游借鉴移植**：TLS 会话恢复、VM API 加固、WS 控制帧、Wi-Fi 解钉、语音条重发 v2、DMA 保留池记账。

状态：编译 `exit=0`，bin `0x3e2000`（4,067,328 B，含 4 KB Secure Boot 签名块），app 槽余 `0x1f000` = 124 KB（3%）；镜像内含版本串 `1.5.5`；host 受影响模块 `test_muse_alarm_stop` / `test_muse_countdown` / `test_watcher_sleep_contract` 全过。公开镜像不含 Wi-Fi、静态地址、SDK token 与自建中继地址。

### v1.5.4（2026-11-22，正式版）

**正式版 1.5.4：1.5.4a–f 测试周期收口——四条开发分支（内存优化、连接恢复、闹钟 v1、打砖块）+ 两轮评审修补（1.5.4b/1.5.4f）+ 五合一批（1.5.4c：评审修补、图标彩色、体积精简、描红写字、大转盘）+ 实机反馈批（1.5.4d）+ 全面审查修复批（1.5.4e：字库精简、TTS）+ 学习页卡片换图；逐段详见下方 v1.5.4c / v1.5.4b 小节与 Release 正文。**

- **R-3 闹钟当天改时间要响**：响铃戳改为「日期 + 时:分」成对——当天把闹钟改晚，新时间今天照响（原来被「同日已响」整日跳过）；`>alarm.test` 试响不盖戳（原来一次试响吞掉当天真闹钟）。host 四场景断言钉死（试响不盖戳 / 改时当天重 arm / 不改时保 F-A1 / 回拨不重响）。
- **描红三修**：E-1 回执驱动计分——「写得真棒！」先裸显，PET_OK 回执落账才补「+2 分」，同字当天重复描不再误标；E-2 静置不再每 50 ms 全量重判（点数不变即跳过）；E-4 描错红闪清墨后轨迹恢复白色。
- **词卡/听力（M-17/E-3）**：单取重试在内存门失败（未触网）时退回重试位，可再点；词卡集页滑到末尾贴边。
- **转盘死代码清除（M-3）**：1.5.4d 取消每日上限后的残留全删（上限提示框、limit_reached、luckywheel_today、DAILY_MAX、模拟器桩；账本字段保留）。
- **六游戏页陈旧提示（M-19）**：打地鼠/毛毛跳跃/金币雨/打砖块/OX 棋进出页清「金币不够」陈旧回执（贪吃蛇本来就有）。
- **TTS（M-15/M-16）**：拒绝语义注释 -2；perform 失败清状态码，陈旧 429 不再误导重试延迟。
- **文档口径（E-5～E-9、M-1/2/4/5/6/8/9/11/12/13/14/21/22/23）**：数独口径统一「摘出编译、文件保留」；fonts/notes 按实测重写（CJK 7,243 字形、全角 224/240）；「英语口语」活文档 29 处清理（历史记录 7 处保留）；sdkconfig 签名密钥注释改「已泄露勿复用」；.gitignore 加 *.pem；COMPRESSSION 拼写；模拟器 stub 配色改真实主题色。
- **学习页卡片换图（2026-11-22 用户选型）**：数学练习换七档中式算盘（game-icons 无中式算盘，按用户规格自绘——外框外扩、7 档、上下算珠同尺寸、默认落下归零：上珠落梁、下珠落底框）；英语单词换红苹果（复用词卡 `muse_wordcards_art_apple` 母版，零新增体积）；连带语文朱红→竹青 `#7bcf9e`、单词浅蓝→苹果红 `#ff4136`；计算器与翻开的书母版删除，模拟器色表同步。
- **模拟器补桩**：`muse_tracing_ui_reward_settled`（E-1 新调用在模拟器侧缺桩，评审机无工具链未编译，本机合并前构建发现并补上）。

状态：正式版发布（tag `v1.5.4`，资产 bin 4,067,328 B、sha256 `f442c878…4bcc669`，与 v1.5.3 同为 64 KB 对齐桶）。dist 公开镜像编译 exit=0（不含本机 Wi-Fi、静态 IP、SDK token、TTS 密钥与中继地址；发版全量字符串扫零泄露——裸 `mgst_` 前缀为 SDK 令牌格式常量，v1.5.3 公开镜像同样含）；板侧测试镜像（本机配置）编译 exit=0 已刷开发板（`App version: 1.5.4f`、`UI up: 360x360`、无 panic）。host 定向验收——触及模块（alarm_stop/tracing/wordcards/quiz/pet_economy/luckywheel）全过、全量 link 家族 FAIL 15 + ERROR 3（test_link_* 模块：9 个方法 + sensecap/reterminal/discovery 3 个 setUpClass）与 main 基线逐条一致零新增；`esp32/notes/20261122-1.5.4e评审修补说明.md` 留 9 项实机复核。遗留：R-1 闹钟 7 秒自停待台架复现；M-1 chmod 与 E-5 数独真删须本地操作。

### v1.5.4c（2026-11-21，测试版）

**1.5.4b 之后按序合入五条分支：1.5.4b 评审修补、首页图标彩色、体积精简、描红写字、幸运大转盘。**

- **评审修补**：1.5.4b 的 19 项评审结论（修补分支落地 18 项，R-1/R-3 待定；含响铃停止宽限与机身按键沿、`video_wifi` 泄漏、闹钟契约测试）。
- **首页互动图标彩色**：每张卡片按自己的颜色上色（紫/粉/浅蓝/绿），零新资源。
- **体积精简（保守版）**：删数独代码（文件保留在本机、只不编译，可从 `59f7d3b` 取回）、美术资源转 RGB565A8 / 精简，约省 185 KB。
- **描红写字（语文练习）**：田字格 + 虚影字，10 字（天地人日月山川木水火），描对 +2 金币、同字同日一次；账本 v6 → 7。
- **幸运大转盘（今日运势第三卡）**：12 格、每次 −2 金币、每天 9 次、「再来一次」免费再转；账本 7 → 8。两账本同为 2026-11-20 的新增，合并时把转盘抬到 v8 并补 `pet_state_v7_t` 与 `migrate_v7`，v6 存档直跳当前版（两账本清空），v7 存档带过描红掩码。
- **CJK 字库再生**（再省约 176 KB）不在本次合入范围，随后单独推 main。

状态：host harness 三项全过（`test_pet_economy` / `test_tracing_logic` / `test_luckywheel_logic`）；编译通过（`exit=0`，bin `0x3f1000` = 4,136,960 B，4 MB app 槽余 `0xf000` = 60 KB，约 1%；唯一警告 `muse_goldrain_ui.c:377 on_pause defined but not used` 为基线 `59f7d3b` 既有）；已刷入开发板并确认启动（`App version: 1.5.4c`、`UI up: 360x360, 40 ms frames`、Wi-Fi/WSS 通、心跳正常、无 panic/assert）；账本迁移真机实测：NVS 中 pet blob 由 68 B（version 6）变为 84 B（version 8），即 v6 → v8 直跳跑通；v7 → v8 路径本次无 v7 存档可跑，仅代码审查。实机版面与玩法验收（描红判分、转盘动画与次数、首页图标配色、数独已消失）待用户确认。

### v1.5.4b（2026-11-19，测试版）

**在 1.5.4a 之上做一轮评审修补（26 项）+ ota 检查任务的删除配对，含 1.5.4a 全部内容（四条开发分支合入：内存优化第一批、连接恢复、闹钟 v1、打砖块）。**

- **1.5.4a 评审修补**：① 闹钟 F-A1——响闹时记下本地日期，SNTP 往回校时不再同日重响（正向跳过目标仍丢当天那一响，无中生有补不了）；② PSRAM 栈任务删除配对——TTS 预热/自检、词卡取词/播放四条退出路径改用 `vTaskDeleteWithCaps`（原来普通 `vTaskDelete` 会漏掉 PSRAM 里的栈与 TCB），音频播放任务补 `MALLOC_CAP_8BIT`；③ 闹钟时间一次提交 NVS（两个 key 一次 commit，原来两次）；④ 响闹页返回回调取出即清，防页面释放后二次调用；⑤ 契约测试：新增 `test_link_helper_task_contract`（helper 任务创建/删除必须配对），`test_link_transport_contract` 的 upgrade 断言补上中继 `k=` 令牌参数（旧断言停在加令牌之前）；⑥ 打砖块与游戏经济的注释、计划文档口径订正（10 金币入场、20 枚上限、一条命、场地与图标无外框、挡板反弹会加速）；⑦ PSRAM 任务创建失败的日志补上 PSRAM 余量。
- **ota 检查任务（`ota_github.c`）**：`check_task` 用 `xTaskCreateWithCaps()` 创建却用普通 `vTaskDelete()` 删除，PSRAM 栈永远漏；改为由 `arg` 携带创建方式，按闭包决定 `vTaskDeleteWithCaps()` 还是 `vTaskDelete()`（纯内部分配的 fallback 路径走普通删除，否则崩）。
- **TTS 服务端**：`5~10℃` 这类数值区间改读「5到10摄氏度」（原来波浪号被读成「大约」或被吞），与设备插件侧规则一致（基线提交 `0e77338`，1.5.4b 评审范围的起点）。
- **设置页与响铃页（2026-11-19 用户实机反馈）**：设置首页 **Alarm 提到第一行**（原来排在 Sleep 之后、Battery 之前）；**响铃页整体放大一圈**——时间改用 48px 原生数字字体 ×1.25（字形高约 42px，原来是 28 号放大 1.71 倍、约 34px），停止按钮 160×48 → 208×60、圆角 18 → 22、按钮文字 ×1.25，副标题与底部提示 16 → 18px，时间与按钮上移，副标题与提示微调拉开间距。新增 `muse_font_clock_48`（Montserrat 数字与冒号十一个字形的子集，约 4.8 KB；完整 48 号字体约 128 KB（未核实），塞不进 4 MB app 槽，链接会报 all app partitions are too small），生成脚本 `tools/muse/gen_clock_font.sh`。停止按钮恢复 6 秒面板稳定宽限：宽限内点按被拒并显示提示，宽限后点按立即停；机身按键路径只认响铃开始后新按下的上升沿。

- **内存优化（R1+R2+R4）**：音频播放任务与三个 setup 任务（Muse VM 查找、凭据刷新、扫描刷新）的栈改走 PSRAM（新增 `main/helper_task.h`，板级开关 `CONFIG_HOMEHUB_SETUP_TASKS_IN_PSRAM`，前提是本板代码与 rodata 已在 PSRAM）；LCD 分带 chunk 4 行 → 2 行，并同步修正 `ptest_lcd` 黑清循环步长（原来按 8 行读 2 行的缓冲，越界）。
- **连接恢复（上游 `481743f`）**：半开连接 150 s 无入站即重连；隧道 keepalive 65 s 超时按「未答复的 ping 之后有没有入站」分流（重连 vs 只重开隧道），并补一个 WS ping 给活连接自证的机会；隧道外发/DMA 门控卡住 30 s 拆会话；本地标死隧道流后重开前先发 Reset（治服务端的 "duplicate id" 死循环）；静默断开时打一次 TCP 探针（1.1.1.1 / 8.8.8.8:443）。新增连接历史环：`device.health` 带最新 40 条 `connectivity_events`，`bug.report` 带全部 128 条且超 32 KiB 时从最旧事件丢起；`bug.report` 顶层 `tunnel` 对象移进 `device_health`。
- **闹钟 v1**：Alarm 子页的 Hour/Minute 合并成 Time 一行，点进双滚轮设时页（离页一次性写 NVS + 重 arm，分钟不再只能 ±10）；响闹改全屏响闹页（大字时间 + 只留「停止」，无小睡、无试响），响闹音单列 `MUSE_SFX_ALARM`（4000 Hz 双声蜂鸣、每 250 ms 一遍，换音色只改 `muse_audio.h` 一处），自动停 60 s → 30 s；SNTP 校时成功后重 arm，修「校时跳过目标当天漏响」。
- **打砖块（第七个小游戏）**：24 块砖 6×4、球速 120 px/s、挡板 260 px/s 上限（按 vx 220 最坏情形推导）、**一条命：接不住直接结束**（用户 2026-11-18 定，无复活）、倾斜主控 + 手指拖动备用 + 长按暂停、砖碎 +1 分、结算只写实得（`min(分, 20)`）、入场费 10。
- **实机看过后按用户口径改的五处**：打砖块游戏页去掉场地外框、列表图标去掉外框并放大、闹钟滚轮去掉外框、生命 3 → 1、响闹页「停止」按钮恢复 6 秒面板宽限（宽限内点按被拒并显示提示，宽限后立即停；1.5.4a 的“立刻生效”已作废，见上）。

状态：编译通过（`exit=0`，bin 约 4,140,000–4,144,000 B（估算：1.5.4a 的 4,132,864 B + 新字体约 4.8 KB + 约 180 行净增代码，待用户编译后以实测重填），4 MB app 槽余约 50–54 KB（约 1%））；已刷入开发板并确认启动（`App version: 1.5.4b`、`UI up: 360x360`、Wi-Fi/WSS/raw 三层全通、隧道流 stream 2 已开、心跳 `tun rx+0 tx+0 drop+0`、内部最大块 7–10 KB、无 panic/assert）；台架 `>alarm.test` 与 `>alarm.stop` 通过（响闹页正常出现与停止；报出的 `lcd_panel.io.i2c … i2c transaction failed` 是面板唤醒瞬间的既有瞬态，2026-10-22 已定性，见 `notes/20261022进展记录.md` §4）。host harness：新增 `test_link_helper_task_contract` 4 项全过，`test_link_transport_contract` 7 项全过；`test_link_ota` 5 项失败与 main 基线（`41d51cf`）逐条相同（宿主侧缺 `freertos/idf_additions.h`，属既有，零新增）。实机手感与观感验收待做（打砖块倾斜手感、滚轮页与响闹页版面、闹钟 SNTP 回拨不重响、中继断网自愈）。刷机：`tools/muse/board.sh flash lcd185b`。

### v1.5.3（2026-11-17，正式版）

**单词分类页与小游戏页改横向卡片 + 词卡取词两处修补（评审 S1/S2）**，含 1.5.3d 全部内容（掷筊翻面一圈、1.5.3c 评审修补、词卡「重启后首次点按静默」修复）。

- **单词分类页改横向卡片**：四个分类由竖向滚动列表改为喂饭页式的横向卡片条（100×100 卡、左右 22 px 边距、8 px 间距、贴靠吸附、无滚动条、去弹性），卡内是该类首词的图片，卡下两行名字（中文 Noto 16 / 英文 Montserrat 14）；「限时免费」固定在 y=84，新增金币行固定在 y=302（只显示余额，单词练习仍免费）。
- **小游戏列表改横向卡片**：六个游戏由竖向列表改为同款横向条，图标直接用各游戏自己的原画（一只布手、直排方块蛇、鼹鼠头、抱发财麻将的毛毛、飞天毛毛、迷你三子棋盘；蛇与棋盘是 LVGL 现画，不新增图片资源）；「每局 10 金币」固定在 y=84，金币行固定在 y=302。
- **取词两处修补（评审 S1/S2）**：S1——预取被播放打断而放弃时，单取与整组两种模式都跑收尾循环，被悬空的词标成 FAILED、可点按重试（原来点按无反应，只能离页重进）；S2——点按重试的单词/听力取词不再打断正在跑的整组预取（原来每打断一次就丢掉温连接，下次单取要重新冷握手），改为排队等它跑完后走温连接。

状态：编译通过；正式镜像（本机配置，非公开资产）已刷入开发板并确认启动，Wi-Fi 与自建中继已通，实机验收待做（四卡与六卡横排观感、露一角可左滑、金币行位置、快速连点重试后最后一张出声、被覆盖的词再点可重试）。公开镜像不含本机 Wi-Fi、静态地址、SDK token 与自建中继地址；中继功能代码保留，配置留空。

### 本版已含的 1.5.3d 内容（掷筊翻面一圈 + 1.5.3c 评审修补 + 词卡首次点按静音修复）

**掷筊翻面改一圈 + 1.5.3c 评审修补 + 词卡「重启后首次点按静默」修复**，含 1.5.3c 全部内容（今日运势子页、掷筊小游戏、卡死治理、数学与口语计分，以及更早的 1.5.3b/1.5.3a）。

- **掷筊翻面改一圈**：两枚筊由「原地转三圈」改为「原地翻一圈」（仍是 1 秒）。三圈在 50 ms 刷新下每帧跳 54°，筊面缩放序列必然混叠（单帧最高跳 79%→95%，换面能看见）；一圈每帧 18°，每四分之一圈内缩放单调，换面与换镜像都落在筊面侧立（宽度为 0）的那一帧上，翻面过程看不见换面。
- **数学与掷筊的账目修正**：数学一局答对 20 题实得 40 枚（原来被中间一层夹到 20，删掉上限只在界面生效）；测试版一天掷超 9 次后刷回正式版，不再因此判整个宠物状态非法（原来会把喂食、摸摸、抽签、掷筊、小游戏奖励一起停掉，且正式版无法恢复）。
- **界面卡顿与串口取证隐患**：屏幕带发送的超时调用改为「每个调用自带函数与参数」，超时后不再执行别的调用者的函数、也不再读调用方已经退栈的局部变量；摇一摇遇到一次慢读（I2C 卡住）立即停轮询，不再连吃三次各约 1 秒；数独页开着小键盘弹窗按返回，弹窗随页关闭。
- **单词卡片 / 英语口语「重启后首次点按无声」**：预取失败的词在点按时单取一次（每次点按最多一次重试，预取仍是主路径，不改回「现取现播」）。代价是首次点按要等一次取词：冷连接约 1–4 秒，连接已热时约零点几秒。
- **杂项**：筊面 8 张贴图改在开机建页时一次画好（首翻不再中途现画）、音效任务栈 3072 → 4096、`>pet.coins=` 改 `strtol` 并夹到钱包上限、若干注释与文档口径对齐。

### v1.5.2（2026-11-11，正式版）

**单词练习**改造 + 一次崩溃修复。

- **不限时**：取消每组 2 分钟，去掉卡片页下方「已翻 n 张 · 剩余 s 秒」与「时间到 / 本次学了 X 张 / 再来一局」结算层；退出只靠左上角返回。分类页滚动列表最后一项写「限时免费」。
- **动物合并成一组 8 词**：动物1 + 动物2 → 「动物 · Animal」，卡片页左右滑翻页（每页 2×2 四张，尺寸与位置不变），4 词的老组只有一页。
- **词音更短更稳**：服务端补齐 7 个新词（共 39 个词音）；播放侧裁掉尾部静音，1.872 秒的词音约 0.6 秒放完；上一张还在播时点下一张不再阻塞界面线程（原来最多等 1 秒）。
- **修复整机崩溃**：圆角绘制取不到遮罩缓冲时写空指针（`Guru Meditation, StoreProhibited` @ `lv_draw_sw_mask`）。词音预取改为跳过已缓存词、取完就关连接，并在内部堆低于 16 KB 时跳过预取（宁可卡片静音，不把渲染器饿死）。
- **设置 → MUSE**：去掉 Muse proxy 开关，Server 行右侧直接显示当前链路（`官方直连` / `<域名>代理`），点开是缩进的三行选项；新增第二组中转的配置项 `CONFIG_MUSE_PROXY2_*`。

状态：已刷机实机验收（翻面即时、词音正常、两页滑动正常、MUSE Server 切换正常）。
公开镜像不含本机 Wi-Fi、静态地址、SDK token 与自建中继地址；中继功能代码保留，配置留空。

### v1.5.1（2026-11-08，正式版）

1.5.1 系列的收口版本：语音链路、互动页与稳定性三条线在 1.5.1a–1.5.1i 逐版落地，本版是 1.5.1 系列第一个正式版。公开镜像不带机器本地配置（Wi-Fi、静态 IP、SDK token 均不编入）。

- **语音**：设置页独立 **TTS** 标签（只填主机、音色、鉴权、语速），带**连接测试**（用当前模板实测合成一小段，显示 Testing / Connected / Can't connect）；回复按句流式播放、句间预取、插话中止；会话路由回 502/503 时按「VM 忙碌」退避（单次等 30 秒、连续 3 次停 2 分钟，重连上限 300 s），按下报 `MUSE IS BUSY` 而不是「不可达」。
- **互动页**：三行主列表（喂饭 / 小游戏 / 今日运势），六款小游戏：**加减练习、石头剪刀布、贪吃蛇、打地鼠、金币雨、毛毛跳跃**；金币经济 v4（每局 5 金币门票、1 分 = 1 金币，单局上限 10；加减练习一局 3 分钟、上限 20）。数独临时归档（圆屏看不清 6×6 棋盘），代码保留，恢复办法写在 `muse_interact_ui.c` 的 `build_minigame()` 注释。
- **加减练习**：一款游戏两类题型——个位数相加（凑十法）与十几减个位（借十法），随机各约一半；`>` `<` `=` 三个彩色按钮判断等式成立与否，点完立即提示「正确，+1 分」或「错误，不得分」（答错时给正确按钮加白边），0.6 秒后出下一题；原「凑十法练习」已并入本游戏并删除该页。
- **字体**：全链路统一 16 px Noto Sans SC + 符号尾链（LVGL 图标取自 Montserrat 16）；算式与大字标题用 `transform_scale` 放大，不新增字库。
- **稳定性**：滑动「不跟手」判为 CST816S 报点迟滞并归档（保留 6 px 滚动门槛与息屏触点硬读跳过）；修毛毛跳跃暂停后倾斜失效（IMU 唤醒不对称）；喂食日账改本地零点翻新；毛毛跳跃加 60 秒时限；所有游戏「已暂停」统一到标题位。
- **上游同步**：隧道连接 `TCP_NODELAY`、回复播放中循环保持亮屏、Noto 字库重生成脚本。

实机状态：公开镜像（`build_151_dist`，不含机器本地配置）构建 exit=0，`muse-gadget.bin` 3,543,040 B（app 分区余 16%），已扫描确认镜像内无 Wi-Fi SSID、局域网地址、SDK token 与 TTS 主机地址；台架镜像（1.5.1i，含本地配置、不发布）已刷 COM3 并验证启动、Wi-Fi/隧道/会话与触摸采样。

> 从 1.5 及更早版本升级：第一次跨大版本仍建议走 USB；设备在「设置 > Update」里读 `releases/latest/download/latest.json` 做 OTA。

### v1.5（2026-11-05，正式版）

1.5 系列的收口版本：互动页、语音、网络三条线在 1.5a–1.5h 逐版落地，本版是第一个正式版。

- 互动页重做：主页面三行列表（喂饭 / 小游戏 / 今日运势），四个小游戏（石头剪刀布 / 数独 / 贪吃蛇 / 打地鼠）各自结算，金币经济 v4（每局 5 金币门票，1 分 = 1 金币，单局兑付上限 10）。
- 语音：设置页独立 **TTS** 标签（服务器只填主机、音色、鉴权、语速），回复按句流式播放，句间预取；插话中止改用请求代次。
- 网络：端点开关开机直读 NVS，第一次账号查询不再白等 15 秒；自建中继支持 `k=` 令牌校验。
- 互动修复：喂饭日账改为本地零点翻新（原为北京 08:00，早晨点击总被判「今天已经喂过」）；四种食物各自每日 +10；互动子页锁横滑，只能左上角返回，BOOT 键在任何页面回对话页并开始录音。
- 电量计：学习周期提示与记录（BATTERY 页 `Gauge learn` 行，充满→放到 10%→再充满记一次）；CEDV 未标定导致的低读问题在完成一个周期后自校正。
- 语音链路：`/chat/stream` 失败自动重连重发一次；开轮前丢弃超两拍心跳的旧连接；麦克风缓冲补齐整采样（上游 300），避免语音变噪；语音回合带 `device: mcu-wearable`，Muse 回短句（上游 314）。
- 上游同步：隧道连接 `TCP_NODELAY`（上游 7312797）；回复播放中循环 poke 保持亮屏（上游 f36273d，部分取）；Noto 字库重生成脚本（上游 322ee61，仅脚本）。

更早的版本（1.4 及以前）不再在本文件逐条保留，见各版本 Release 说明与 git 历史。

---

## 1. 这是什么

Muse Gadgets 是 Meta 开源的一套**自建设备（DIY Gadget）**方案：

- **ESP32 设备 SDK**（[`esp32/`](esp32)）——把一块现成的 ESP32 开发板变成能连上 Muse 的智能终端：
  屏幕显示、按键、麦克风与扬声器、以及传感器。
- **Linux 设备 SDK**（[`linux/`](linux)）——把闲置的树莓派 / Linux 主机变成 Muse 设备，
  可以替你跑系统运维任务或接管 Home Assistant。

| | |
|---|---|
| [**ESP32 Device SDK**](esp32) | Connect your ESP32 board to Muse through our open source SDK. Throw in a screen to show images, add audio in and out, or wire up other sensors. |
| [**Linux Device SDK**](linux) | Turn that spare Raspberry Pi or Linux box into a Muse gadget. Hack in your own commands to let Muse handle sysadmin chores or your Home Assistant setup. |
| [**Muse Gadgets Test**](android/musegadgetstest) ([iPhone](ios/musegadgetstest)) | Stream your phone's camera, or a clip, to an ESP32 gadget's screen over Wi-Fi: H.264 or VP8 decoded on the board, 30 fps on the round 466 px boards. [`protocols/VIDEO.md`](protocols/VIDEO.md) explains how. |

刷入固件后，设备会通过网络与 **Muse**（Meta 的个人 AI 助理）建立**加密会话**。
带「家庭网络隧道」的板子，Muse 可以进一步访问你家里已有的设备，
以及任何暴露了本地 HTTP API 的东西。

**说人话**：刷完之后，你手上这块 1.85 寸圆屏手表/徽章就变成一个可以按住说话、
Muse 用文字（字幕）回答、还能显示图片的语音小助手。

本项目（`blacksamuraiiii/muse-gadget-waveshare-1.85b`，2026-11-22 由 `muse-esp32-s3-touch-lcd-1.85b` 更名而来，旧链接自动重定向）在 Meta 官方 SDK 基础上，
**新增了对微雪 ESP32-S3-Touch-LCD-1.85B 这块板子的移植支持**。

---

## 2. 你的开发板

| 项目 | 参数 |
|---|---|
| 主控 | ESP32-S3R8，Xtensa 双核 LX7，最高 240 MHz |
| 内存 | 512 KB SRAM + **8 MB Octal PSRAM**（片上堆叠） |
| 存储 | **16 MB NOR Flash**（外挂） |
| 屏幕 | 1.85 英寸 **360 × 360** 圆屏 TFT，262K 色，亮度 450 cd/m²，对比度 1200:1 |
| 屏幕驱动 | **ST77916**，**QSPI**（80 MHz），出厂混装两个面板修订版（靠寄存器 `0x04` 区分） |
| 触摸 | **CST816S** 电容触摸，I2C（7 位地址 `0x15`） |
| 音频输出 | **ES8311** 编解码器（`0x18`）+ 功放使能引脚（`PA_CTRL`） |
| 音频输入 | **ES7210** 双麦克风阵列（`0x40`）+ 回声消除 |
| 姿态传感器 | **QMI8658A** 六轴 IMU（`0x6B`）——**1.4 起固件不再接入**（手势/敲击/翻面判定已全部移除） |
| 电量计 | **BQ27220**（`0x55`） |
| RTC | **PCF85063**（`0x51`），1.4 起用于顶栏时钟与闹钟 |
| 按键 | **BOOT**（可编程，按住说话）、**PWR**（纯硬件电源键，固件读不到） |
| 接口 | Type-C（含 USB Serial/JTAG）、SH1.0 4PIN 串口、SH1.0 4PIN GPIO、MX1.25 2PIN 锂电池 |
| 外壳 | CNC 铝合金 |

**引脚定义**（来自[微雪官方文档](https://docs.waveshare.com/ESP32-S3-Touch-LCD-1.85B)，
已写入 `esp32/devices/sdkconfig.muse-waveshare-s3-touch-lcd-185b` 与
`esp32/components/muse/boards/board_waveshare_s3_touch_lcd_185b.c`）：

| 功能 | 引脚 |
|---|---|
| LCD QSPI | `CS=21`、`PCLK=40`、`D0=46`、`D1=45`、`D2=42`、`D3=41`、`RST=3`、`BL=5` |
| 触摸 CST816S | `SCL=10`、`SDA=11`、`RST=1`、`INT=4` |
| I2S 音频 | `MCLK=2`、`BCLK=48`、`LRCK=38`、`DOUT=47`、`DIN=39`、功放使能 `PA=9` |
| 板载 I2C 总线（共用） | `SCL=10`、`SDA=11`；挂 CST816S `0x15`、ES8311 `0x18`、ES7210 `0x40`、BQ27220 `0x55`、QMI8658A `0x6B`（1.4 起未驱动）、PCF85063 `0x51` |
| IMU 中断 | `QMI8658A INT1 = GPIO8`（经 R51 0R）；`INT2` 未接。1.4 起**不作为唤醒线**，板子只剩 BOOT 一个唤醒源 |
| 按键 | `BOOT=GPIO0` |

> 注意：`GPIO45 / GPIO46` 同时是芯片的 strapping 引脚（`GPIO45` 在复位时决定 `VDD_SPI` 电压），
> 它们同时是 LCD 的 `DATA1 / DATA0`，这是微雪原厂设计，属于已知取舍，无需处理。

---

## 3. 准备清单

必须准备好的东西：

- [ ] **一块 ESP32-S3-Touch-LCD-1.85B**（本仓库的移植目标）
- [ ] **一根能传数据的 USB-C 线**（不能是「只供电」的线，这是最常见的踩坑点）
- [ ] **一台电脑**（本指南针对 **Windows**；macOS / Linux 步骤见上游 README）
- [ ] **一个 SDK Token** —— 从 <https://gadgets.muse.ai/settings/sdk-tokens> 获取
      （Account > SDK tokens）。**每台设备都需要一个 Token 才能配对**，
      自己给自己做的设备也一样。使用前请先阅读
      [Gadget SDK Terms](https://gadgets.muse.ai/sdk-terms)
- [ ] **手机上的 Muse App**（iOS / Android），用于首次配置设备
- [ ] **网络环境**：构建时需要从 Espressif 组件仓库下载依赖

---

## 4. 分步操作

### 第 1 步：获取 SDK Token

1. 打开 <https://gadgets.muse.ai/settings/sdk-tokens> 并登录。
2. 生成一个 SDK Token。它的格式固定为：`mgst_` + 43 个 base64url 字符，**总长 48 字符**。
3. 把 Token 复制到安全的地方暂存，第 3 步要用。

> ⚠️ 构建脚本 `esp32/cmake/validate_config.cmake` 会**强校验 Token 格式**：
> 如果 Token 非空但长度不是 48 或前缀不对，**构建会直接报错终止**。
> 如果完全留空，构建只会**警告**，固件能刷进去，但**无法配对**。

---

### 第 2 步：安装 ESP-IDF v6.0.3

本固件**只支持 ESP-IDF v6.0.3**，其他版本不受支持。

#### 方式 A（推荐）：官方 Windows 安装器

1. 打开 <https://dl.espressif.com/dl/esp-idf/>，选择 **v6.0.3** 对应的 Windows 安装器。
2. 安装时勾选目标芯片 **esp32s3**。
3. 安装完成后，开始菜单里会出现 **「ESP-IDF v6.0.3 PowerShell」**（或 CMD），
   **以后每次构建都从这个快捷方式启动终端**。

#### 方式 B：Git 手动安装

前提：已安装 [Git for Windows](https://git-scm.com/download/win) 与 Python 3。

```sh
git clone -b v6.0.3 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf-v6
cd ~/esp/esp-idf-v6
./install.bat esp32s3
./export.bat          # 每个新终端都要执行一次
```

> 在 Git Bash 中对应使用 `./install.sh esp32s3` 与 `. ./export.sh`。
> 本仓库的便利脚本 `esp32/tools/muse/board.sh` 会自动按以下路径寻找 ESP-IDF：
> `~/.espressif/esp-idf-v6.0.3` → 环境变量 `IDF_PATH` → `~/esp/esp-idf-v6.0.3` →
> `~/esp/esp-idf-v6` → `~/esp/esp-idf`。装在别处就设 `IDF_EXPORT=<export 脚本路径>`。

验证安装：

```sh
idf.py --version     # 应输出 ESP-IDF v6.0.3
```

---

### 第 3 步：填写 SDK Token 并构建

#### 3.1 填写 Token

```sh
cd esp32
idf.py menuconfig
```

在菜单中找到 **ESP32 Device SDK** → **Muse Gadgets SDK token**，把第 1 步的 Token 粘进去，
保存退出（`Q` → `Y`）。

> 也可以直接改对应构建目录下的 `sdkconfig` 里的 `CONFIG_GADGET_SDK_TOKEN`，
> 但**首次构建必须先生成 sdkconfig**，所以推荐用 menuconfig。

#### 3.2 构建

**方式 A：用便利脚本（推荐）**

```sh
cd esp32
tools/muse/board.sh build lcd185b
```

这个脚本会自动：
- 使用 `build-muse-waveshare-s3-touch-lcd-185b/` 作为独立构建目录；
- 按顺序加载三个配置文件 `sdkconfig.defaults` → `devices/sdkconfig.muse` → `devices/sdkconfig.muse-waveshare-s3-touch-lcd-185b`；
- 把日志写到 `/tmp/muse_build_lcd185b.log`；
- 构建前后清理 `managed_components/`，避免与其他板子的依赖冲突。

**方式 B：直接用 idf.py（便于排查问题）**

```sh
cd esp32
idf.py -B build-muse-waveshare-s3-touch-lcd-185b -DIDF_TARGET=esp32s3 \
  -DSDKCONFIG=build-muse-waveshare-s3-touch-lcd-185b/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-waveshare-s3-touch-lcd-185b" \
  build
```

首次构建会从 Espressif 组件仓库下载 LVGL、`esp_codec_dev`、`esp_lvgl_adapter`、
`esp_lcd_st77916`、`esp_lcd_touch_cst816s`、`espressif/bq27220` 等依赖到 `managed_components/`，需要联网。

> ### 🇨🇳 国内网络：组件仓库加速（重要）
>
> 组件包文件托管在 CloudFront（`components-file.espressif.com`），**国内网络下常常无法访问或极慢**，
> 典型报错：
>
> ```
> CMake Error ... ERROR: Cannot establish a connection to the component registry.
>   URL: https://components-file.espressif.com/components/espressif/cjson.json
> ```
>
> 解决办法：把文件源指向 Espressif 中国镜像。**在同一个终端里、执行 `idf.py` 之前**设置环境变量：
>
> - PowerShell：
>   ```powershell
>   $env:IDF_COMPONENT_STORAGE_URL = "https://components-file.espressif.cn/"
>   ```
> - CMD：
>   ```bat
>   set IDF_COMPONENT_STORAGE_URL=https://components-file.espressif.cn/
>   ```
> - Git Bash / macOS / Linux：
>   ```sh
>   export IDF_COMPONENT_STORAGE_URL=https://components-file.espressif.cn/
>   ```
>
> 注意这是**临时环境变量**，每次新开终端都要重新设置；想长期生效就写进系统环境变量。
> 该镜像只影响组件包下载，版本解析仍走官方 API（可正常访问）。

产出的固件位于 `build-muse-waveshare-s3-touch-lcd-185b/muse-gadget.bin`。

> 💡 **改了配置文件后必须删掉构建目录**：生成出来的 `sdkconfig` 会覆盖后来对
> `sdkconfig.defaults` 或 overlay 的修改。改完配置就 `rm -rf build-muse-waveshare-s3-touch-lcd-185b` 重新构建。
>
> 💡 **本机私有配置放 `esp32/devices/sdkconfig.local`**（已 gitignore）：TTS 地址、Wi-Fi 凭据、
> 静态 IP 这类「只属于这台机器」的东西写这里，`tools/muse/board.sh` 会最后加载它。
> 好处是删构建目录不会丢，也不会被提交上去——只写进 `build-…/sdkconfig` 的话，删一次就没了。

#### 3.3 预置 Wi-Fi 与静态 IP（可选）

如果不想每次刷完都走蓝牙配网，可以把 Wi-Fi 凭据直接编进固件。在
`idf.py menuconfig` 的 **Home Hub** 菜单里填，或写进 `esp32/devices/sdkconfig.local`
（推荐，已 gitignore，删构建目录不丢）：

| 配置项 | 作用 |
|---|---|
| `CONFIG_HOMEHUB_WIFI_SSID` | 非空即启用覆盖：开机直接连这个网络，不等蓝牙配网 |
| `CONFIG_HOMEHUB_WIFI_PASSWORD` | 上面那个网络的密码 |
| `CONFIG_HOMEHUB_STATIC_IP` | 静态 IPv4 地址；留空则走 DHCP |
| `CONFIG_HOMEHUB_STATIC_NETMASK` | 子网掩码 |
| `CONFIG_HOMEHUB_STATIC_GATEWAY` | 网关 |
| `CONFIG_HOMEHUB_STATIC_DNS` | 主 DNS（旁路由场景填旁路由地址） |

静态地址是**新增支持**（`main/wifi_mgr.c` 的 `apply_static_ip()`）：在
`WIFI_EVENT_STA_START` 里停掉 DHCP 客户端再套用地址——这个时机是刻意的，IDF 的
Wi-Fi glue 注册的 `STA_START` 处理函数在前，此时 netif 和它的 DHCP 客户端都已经起来，
正是 `esp_netif_dhcpc_stop()` 需要的状态；之后也不会有别的路径把 DHCP 重新拉起来。
地址解析失败会自动退回 DHCP，不会把设备卡死在没网的状态。

> 运行期改地址用 `>net.set ip=… mask=… gw=… [dns=…]`（写 NVS 后重启），`>net` 查当前生效值
> 与来源（nvs / build / dhcp），`>net.clear` 交回 DHCP。地址存 NVS 是为了**OTA 升级后不丢**。

> ⚠️ 把密码写进 `sdkconfig` 就等于写进固件镜像，任何人拿到板子都能读出来。
> 仅适合自己调试用的板子。

#### 3.4 让 Muse 说话（语音播报）

**Muse SDK 默认不会出声。** 这不是故障：它是"瘦客户端"设计，录音上传云端转文字，
回复只回文字（`voice.h` / `muse_chat.h` 都写明了），官方留了一个 TTS 接口让你自己接。
所以默认行为是**用静音按阅读速度走字幕**——你看到字、听不到声，属正常。

本仓库补上了这条链路（`esp32/components/muse/muse_tts.c`）。设备侧只做一件事：
把回复文本填进一个 URL 模板、GET 回 MP3、交给 SDK 自带的 minimp3 + 重采样器播放。
换个语音服务＝**改一行 URL**，不用碰固件：

```
CONFIG_MUSE_TTS_URL="http://<tts-host>:5050/tts?voice=zh-CN-XiaoxiaoNeural&text={text}"
```

留空（默认值）就只显示字幕。长回复会按标点切成 **180 字符**一段、分多次请求，
所以 URL 长度可控、播放也能早于全部合成完成就开始。

> **本仓库的实际部署**是局域网 `tts-server/` + **Azure Speech（eastasia）**，
> 音色 `zh-CN-XiaoxiaoNeural`，首音 0.47–0.58 s；服务端注册与 Docker 搭建见
> [第 10 节](#10-tts-服务端azure-speech-注册--docker-搭建)。
>
> `CONFIG_MUSE_TTS_URL` **默认留空**：固件里不烧任何厂商端点，新克隆的仓库构建出来
> 就是"只有字幕、没有声音"——这是设计，不是 bug。
>
> **填在哪里**：写进 `esp32/devices/sdkconfig.local`（已 gitignore，`tools/muse/board.sh`
> 最后加载它，优先级最高），而不是只写进 `build-…/sdkconfig`——后者删构建目录就没了：
>
> ```
> CONFIG_MUSE_TTS_URL="http://<tts-host>:5050/tts?voice=zh-CN-XiaoxiaoNeural&text={text}"
> ```

**不要在设备端直连 Edge TTS**：`speech.platform.bing.com` 的 readaloud 端点现在要
`Sec-MS-GEC` v2 令牌（内含一套刻意混淆的自定义 SHA-256），设备端算不动、算错即 403，
且微软随 Chromium 版本推进会改。令牌算法交给服务端的 `edge-tts` 包维护，设备只收 MP3。

> **注意**：目前只有**语音回合**（按住按钮说话）会朗读回复。串口/App 里**打字**的回合
> 是"只显示文字"的设计（`muse_chat_session.cpp` 的 `message_done()` 在文字分支提前返回），
> 所以**没法用串口命令触发一次朗读来做验证**，只能按住按钮说话。

成功时的串口标志（可作回归的验收行）：

```
I muse_chat_session: speaking message assistant-msg-… (N chars)
I muse_chat_session: reply audio: 24000 Hz, 1 ch, 48 kbps
I muse.tts: TTS got NNNNN bytes
I muse_voice: muse reply: X.XXs of audio, N.NNs total
```

---

### 第 4 步：备份原厂固件 ⚠️ **务必执行**

这块板出厂预装的是微雪的 LVGL 演示固件。**在第一次刷入 Muse 之前必须完整备份**，
否则刷完就回不去了。

**先确认串口号**：插上 USB，在 Windows「设备管理器 → 端口 (COM 和 LPT)」里
找到形如 `USB 串行设备 (COMx)` 的条目，记下 `COMx`。

```sh
python -m esptool --chip esp32s3 -p COM5 read-flash 0 0x1000000 esp32-s3-touch-lcd-1.85b-backup.bin
```

- `0x1000000` = 16 MB，对应本板的 Flash 容量。
- 请把备份文件**保存到仓库之外**（仓库的 `.gitignore` 已排除构建产物，
  但备份属于个人数据，不要提交）。

---

### 第 5 步：擦除并刷入

#### 5.1 擦除 Flash（首次刷入必须做）

微雪原厂固件的 NVS / 数据分区布局与 Muse 不同，**不擦除会导致固件起不来**。
Muse 分区表没有 `factory` 分区（只有 `ota_0` / `ota_1`），所以 `erase-flash` 之后
**原厂固件在片上就没了**——第 4 步那份备份是唯一的回退途径。

```sh
python -m esptool --chip esp32s3 -p COM5 erase-flash
```

#### 5.2 刷入 Muse 固件

**方式 A：便利脚本**

```sh
cd esp32
tools/muse/board.sh flash lcd185b COM5
```

> 不带串口参数时，脚本会通过 `tools/muse/ports.py` 按 USB 设备类型自动寻找端口。
> 如果同时插了多块同类板子，需要传入**设备 USB 序列号**（原生 USB 上是芯片 MAC）
> 来区分。用 `python tools/muse/ports.py --list` 列出当前所有板子。
>
> ⚠️ Windows 上若同时接了多块板，请传 MAC 序列号而**不要传 `COMx`**——
> 脚本对 `COM` 形式的参数不会做端口识别。

**方式 B：直接用 idf.py**

```sh
cd esp32
idf.py -B build-muse-waveshare-s3-touch-lcd-185b -DIDF_TARGET=esp32s3 \
  -DSDKCONFIG=build-muse-waveshare-s3-touch-lcd-185b/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-waveshare-s3-touch-lcd-185b" \
  -p COM5 flash monitor
```

`monitor` 会打开串口日志，退出按 `Ctrl + ]`。

**如果连不上芯片**：按住 **BOOT** 键 → 重新插拔 USB（或按一下 **PWR** 开机）→ 松开 **BOOT**，
设备即进入下载模式，再重试刷写。

> 重新刷写会**保留**配对信息与 Wi-Fi 凭据。想完全从头开始，先执行 `erase-flash`。

---

### 第 6 步：在手机 Muse App 中配对

这块板**没有状态指示灯**，所有状态都显示在圆形屏幕上。

1. 打开手机 **Muse App** → **Settings（设置）> Devices（设备）**，打开 **Developer mode（开发者模式）**。
2. 点击右上角 **+** → **Add Device**。
3. 设备名会以 `MuseGadget-XXXXXX` 开头，选中它。
4. 屏幕提示需要确认时，**按一下板子上的 BOOT 键**确认。
5. 配对成功后设备会加入你的 Wi-Fi 并连上 Muse。

**状态对照表**（屏幕显示）：

| 状态 | 含义 |
|---|---|
| 呼吸橙色 | 已就绪，等待配置 |
| 呼吸蓝色 | 请按 BOOT 键确认配对 |
| 蓝色 | 正在加入 Wi-Fi 并连接 Muse |
| 绿色 | 已连接 |
| 黄色闪烁 | 正在重连 |
| 紫色 | 尚未配对 |
| 红色闪烁 | 出错了，去看串口日志 |

**重新配对**：触摸屏进 **设置页 → Reset pairing**（要连点两次确认），确认后设备会
忘掉 Wi-Fi 与 Muse 配对并重启。想只换 Wi-Fi 就在设置页的 Wi-Fi 列表里双击那条记录（"Tap to forget"）。

> 每次配置都会建立一条全新的加密会话。由于这是社区设备，
> **配对没有厂商验证，无法主动防御中间人攻击**——请在可信的网络上配置。

---

## 5. 日常使用

| 操作 | 方式 |
|---|---|
| **按住说话（PTT）** | 按住 **BOOT** 键说话，松开结束；亮屏时也可以**按住头像 0.5 秒**说话 |
| **确认配对** | 按一下 **BOOT** 键 |
| **亮屏** | 按一下 **BOOT**，或点设置页的电源图标（1.4 起触摸/敲击不再唤醒） |
| **熄屏** | 无操作自动熄屏（设置页 **AUTO-SLEEP**：从不 / 30 秒 / 1 分钟 / 2 分钟 / 5 分钟 / 10 分钟，出厂默认 **2 分钟**）；也可在设置页点 **Sleep now** 立刻熄 |
| **菜单 / 设置** | 在**触摸屏**上操作（主界面左滑进入设置） |
| **关机** | 点设置页的**电源图标**（或菜单里的关机）→ 进入 **deep sleep**；按 **BOOT** 键唤醒 |
| **硬件断电** | 按 **PWR** 键（约 2 秒），这是纯硬件电源开关，固件读不到它 |

> 1.4 起唤醒源只有 **BOOT** 一个：触摸唤醒（`GPIO4`）与 IMU 的唤醒线（`GPIO8`）都已删除，
> 理由与代价见[第 8 节](#8-已知限制与注意事项)。

### 熄屏（sleep）与关机的区别

三档状态容易混，区分清楚：

| 状态 | 屏幕 | CPU / 无线 | 怎么回来 | 日志 |
|---|---|---|---|---|
| **亮屏** | 亮 | 全速 | — | `full power` |
| **熄屏（asleep）** | 背光 0 + 面板 `SLPIN` + 黑遮罩 | **电池供电**：CPU 降到晶振时钟、在按键轮询之间 light sleep，两分钟无网后 Wi-Fi 也 nap；**插 USB**：CPU 仍全速，只关显示 | 按 BOOT / 点电源图标 | `sleeping (auto-sleep)` |
| **关机（deep sleep）** | 灭 | 仅 RTC 域 | 按 **BOOT** | `power off` |

所以「自动熄屏」= `muse_state_set_asleep(true)`，**不是** deep sleep，也**不等于**一定进 light sleep：
`update_power()` 里进低功耗的前提是 `muse_state_on_battery()`——插着 USB 调试时只会关屏，
CPU 不会降频（日志会写 `display paused (USB host: CPU at full speed)`）。想在 USB 上复现电池态的低功耗，
用 `>pmlow=1`。

自动熄屏只发生在**空闲（`MUSE_MODE_IDLE`）**且无操作超时的时刻；配对提示（passkey / 等待确认）期间
会强制保持亮屏，说话与思考过程中也不会熄。设置 30 秒后，日志应出现 `sleeping (auto-sleep)`。

**关于语音交互的一个重要设计**：

本固件**没有常开语音检测（no always-on VAD），也不支持全双工**。
Muse **只在你按住 BOOT 键时才录音**，所以扬声器的声音永远不会像
「常开监听」类固件那样把录音提前打断。

如果**在 Muse 还在说话时**按下 BOOT（打断式插话 / barge-in），
固件会先丢弃 `CONFIG_MUSE_BARGE_IN_SETTLE_MS`（**默认 200 ms**）的采集音频，
这段正是扬声器自己的尾音。如果发现插话录到的开头是 Muse 自己的声音，
就在 `menuconfig` 的 **Muse** 菜单下把这个值调大；如果发现开头被削掉了，就调小。
设为 `0` 表示不丢弃。

**电池与功耗**：电量由 BQ27220 电量计读出（CEDV 模型按本板 500 mAh 电池写回，
百分比以电量计为准）。屏幕关闭时，CPU 会降频并在按键/触摸轮询之间进入 light sleep；
插着 USB 时芯片保持全速运行。接上 3.7 V 锂电池后电量与充电状态才有真实数据。

---

## 6. 命令速查

所有命令都从 `esp32/` 目录、在已加载 ESP-IDF 环境的终端中执行。

| 目的 | 命令 |
|---|---|
| 配置（填写 Token、调 barge-in 等） | `idf.py menuconfig` |
| 构建 | `tools/muse/board.sh build lcd185b` |
| 刷写 | `tools/muse/board.sh flash lcd185b COM5` |
| 刷写 + 看日志 | `idf.py -B build-muse-waveshare-s3-touch-lcd-185b -p COM5 flash monitor` |
| 备份原厂固件 | `python -m esptool --chip esp32s3 -p COM5 read-flash 0 0x1000000 backup.bin` |
| 擦除 Flash | `python -m esptool --chip esp32s3 -p COM5 erase-flash` |
| 列出已接入的板子 | `python tools/muse/ports.py --list` |
| 跑主机端单元测试 | `python -m unittest discover -s tests -p 'test_*.py'` |

板子自己的控制台命令（串口连上后输入，前面带 `>`）：

| 命令 | 作用 |
|---|---|
| `>status` | 一行 JSON：版本、电量、Wi-Fi、Muse 会话状态 |
| `>net` | 打印实际 IP/掩码/网关/DNS、DHCP 状态与地址来源（nvs / build / dhcp） |
| `>net.set ip=10.0.0.5 mask=255.255.255.0 gw=10.0.0.1 dns=10.0.0.1` | 写入 NVS 并重启；发布件里不内置地址，靠它给板子定地址 |
| `>net.clear` | 删除 NVS 地址，重启后回到 DHCP |
| `>tp` | 唤醒线电平/武装状态、light-sleep 计数（`sleeps` / `wgpio` / `wtimer` / `btn`） |
| `>i2c` / `>i2c.reset` | 总线失败计数与 SDA/SCL 电平 / 立刻复位总线并重设上拉 |
| `>batt` | BQ27220 全量读数转储（组件 getter：电压/电流/容量/SoC/SoH/温度/TTE/TTF…） |
| `>power` / `>power.reset` | 电池计时统计（睡眠占比等）/ 归零重新计 |
| `>pmlow=1` / `>pmlow=0` | 带 USB 也强制进 / 退出 light sleep（复现电池态用；进入后 USB 串口会断） |
| `>ota` | 手动触发一次 GitHub OTA |

---

## 7. 故障排查

| 现象 | 排查方向 |
|---|---|
| 构建报错 `No SDK token` / Token 非法 | Token 必须为空（仅警告）或严格为 `mgst_` + 43 个 base64url 字符 |
| 构建报错 `Cannot establish a connection to the component registry`（URL 指向 `components-file.espressif.com`） | 国内网络访问不了 CloudFront 文件源。设置 `IDF_COMPONENT_STORAGE_URL=https://components-file.espressif.cn/` 后重新构建，详见[第 3 步的国内加速说明](#32-构建) |
| 构建报错 TCP buffer / cJSON nesting | 生成的 `sdkconfig` 过期，删除整个构建目录后重新构建 |
| 构建反复出现 `Direct dependencies have changed` / `Deleting N unused components` 后失败 | `dependencies.lock` 被截断（正常应有约 19 条 `dependencies:` 映射，只剩 4 条即异常）。把 `managed_components/` 与 `dependencies.lock` **一起删掉**再重建（`tools/muse/board.sh` 每次构建前就会这么做） |
| `esptool` 找不到串口 | 换一根**能传数据**的 USB 线；检查设备管理器里的 COM 口；按住 BOOT 再重插 USB 进入下载模式 |
| 刷完起不来 / 反复重启 | 首次刷入前**没有执行 `erase-flash`**，执行后重刷 |
| 屏幕有竖条纹 / 边缘色带 | ST77916 面板初始化表选错。板级文件已按寄存器 `0x04` 自动选表（v1 / v2 两张），日志应打印 `ST77916 reg 0x04 = … -> init table vN`；探测失败会 WARN 并重试一次 |
| 屏幕红蓝反了 | 把板级文件里 `rgb_ele_order` 从 `LCD_RGB_ELEMENT_ORDER_RGB` 改成 `BGR` |
| 触摸无反应 | overlay 已设 `CONFIG_ESP_LCD_TOUCH_CST816S_DISABLE_READ_ID=y`（部分 CST816S 变体读 ID 会失败）；若仍无反应，用 `>tp` 看 INT 电平与武装状态，并检查触摸排线与 `TP_RST=GPIO1 / TP_INT=GPIO4` |
| 亮屏后 UI 冻住、触摸和按键都像失效 | 电池态首次睡醒后 I2C 总线可能卡死（日志 `probe device timeout`、`BQ27220 not answering`）。1.3 已加自愈：连续 2 次失败自动 `i2c_master_bus_reset()`；手动用 `>i2c` 看计数、`>i2c.reset` 立刻复位 |
| 熄屏后屏幕每隔半分钟左右自己亮一下 | 熄屏瞬间触摸控制器自抖的中断被当成触摸。1.3 已修（睡前 drain + `last_slept_ms≈0` 判为"睡眠被拒绝"）；1.4 起触摸线不再是唤醒源，若仍复现贴 `>tp` 的输出 |
| 敲/摸屏幕唤不醒 | **1.4 起是预期行为**：触摸唤醒已删除（常驻约 2 mA，占待机第一大户），只剩 BOOT 键唤醒。想恢复见板级 `display_start()` 里那段注释 |
| 电量显示明显不对（如恒 33% / 0%） | 电量计电池模型不对：`>batt` 看 `DesignCapacity` / `FullChargeCapacity`（本板电池是 **500 mAh**）；读回 0 mV / 0% 会被判为总线故障并保留上次值。`>power.reset` 归零统计后重启 |
| 一直显示「紫色（未配对）」 | SDK Token 未填或已失效，去 gadgets.muse.ai 重新签发并重新构建 |
| 日志里报 `BQ27220 not answering` | 未接电池时属正常现象；接了电池仍报错则检查 I2C（`>i2c`） |
| 只有字幕、没有声音 | 先看 `CONFIG_MUSE_TTS_URL` 是否还停在占位端点（[3.4](#34-让-muse-说话语音播报)）；再确认服务端 `/health` 正常、`reply audio: 24000 Hz` 这行是否出现 |
| 连不上 Wi-Fi | 确认路由器是 **2.4 GHz**（ESP32-S3 不支持 5 GHz） |

---

## 8. 已知限制与注意事项

- **无常开语音唤醒**：必须按住 BOOT（或按住头像）说话，不支持「小爱同学式」的随时唤醒。
- **无全双工**：Muse 说话时无法同时录音（有 barge-in 机制，见第 5 节）。
- **PWR 键固件不可读**：纯硬件电源开关；菜单/设置里的关机走 deep sleep，靠 BOOT 唤醒。
- **IMU 不再接入**：1.4 删掉了 QMI8658A 的全部用途（抬腕亮屏、翻面静音、敲击引擎）。
  实测电池态下 tap 引擎配置全对却零事件，抬腕的误触发率又压不下去，收益抵不过复杂度。
  QMI8658A 仍在板上（`0x6B`），固件不初始化它，也不再占用 `GPIO8` 作唤醒线。
- **触摸不再唤醒**：唤醒源只剩 BOOT。触摸唤醒要求控制器常驻动态扫描（1.6~2.5 mA），
  是待机第一大户；1.4 起控制器随屏幕 auto-sleep，代价是息屏后第一次触摸只唤醒芯片不报坐标。
- **RTC 已接入**：板载 PCF85063（`0x51`）用于顶栏时钟，断网时靠它保持时间，联网后 SNTP 回写。
  日志里的「RTC 日记」指的是芯片的 RTC 慢速内存（掉电不丢），与 PCF85063 无关。
- **电量计未做 GPCCEDV 标定**：CEDV 模型用的是参考电芯参数，容量项已按本板 500 mAh 写回；
  充电状态由 `BatteryStatus` 的 `DSG` 位反推，没有做充放电电流积分。
- **无板载状态指示灯**：状态信息全部通过圆屏呈现。
- **安全建议**：强烈建议开启 NVS 加密——NVS 里存着 Wi-Fi 凭据和设备 Token，
  不加密时任何拿到板子实物的人都能读出来。在 `idf.py menuconfig` 的
  **ESP32 Device SDK** 下打开 `CONFIG_HOMEHUB_NVS_ENCRYPTION` 即可，
  密钥由 eFuse 中的 HMAC 密钥派生，首次启动时自动生成。
- **SDK Token 会被编进固件**：请把它当作**标识符**而非密码。一旦泄露，
  到 gadgets.muse.ai 吊销并重新签发，然后重新构建。
- **OTA 更新默认开启**（全 UI 板卡）；本分支版本号现为 `1.4`（`esp32/version.txt`）。
  ⚠️ 版本门禁认数值：上游占位版本是 `999.0.0`，`1.x` **不比**它新，所以**从原厂固件过来的第一次必须 USB 刷入**
  （或走一次 `force` 的 OTA），此后同一分支内的 `1.0` → `1.3` 才能正常自更新。
  也可用 `idf.py -DPROJECT_VER=1.4.1 build` 覆盖本次构建的版本。
- **构建使用仓库内的开发密钥签名，不启用 Secure Boot**，因此可以随意重复刷写。

---

## 9. 恢复微雪原厂固件

如需回退，把第 4 步的备份写回即可：

```sh
python -m esptool --chip esp32s3 -p COM5 write-flash 0 esp32-s3-touch-lcd-1.85b-backup.bin
```

---

## 10. TTS 服务端：Azure Speech 注册 + Docker 搭建

### 10.1 注册 Azure Speech（拿 key 与 region）

1. 打开 <https://portal.azure.com> 注册并登录（个人免费账号可用；F0 层不产生费用）。
2. 搜索 **Speech services（语音服务）** → **创建**：
   - **区域**选 **East Asia（`eastasia`）**——与本固件已验通的调用一致；
   - **定价层**选 **Free F0**：语音合成每月 50 万字符（以[定价页](https://azure.microsoft.com/zh-cn/pricing/details/speech/)为准），
     单板日常够用；超额会返回 429，届时在定价页升级到 S0。
3. 资源创建完成后进入该资源 → **密钥和终结点（Keys and Endpoint）**：
   - 复制 **KEY 1** → 这就是 `AZURE_SPEECH_KEY`；
   - 记下 **位置/区域**（如 `eastasia`）→ 这就是 `AZURE_SPEECH_REGION`。
4. 选音色（可选）：音色列表见
   <https://learn.microsoft.com/azure/ai-services/speech-service/language-support>。
   服务端默认 `zh-CN-XiaoxiaoNeural`，也可用 `zh-CN-XiaoyiNeural` 等；
   改音色**不必重编固件**（服务端 `TTS_FORCE_VOICE` 覆盖板子 URL 里的 `voice=`）。
5. 看用量：资源页的「指标（Metrics）」里可查当月合成字符数。

> 服务端封装的请求形态：`POST https://<region>.tts.speech.microsoft.com/cognitiveservices/v1`，
> 头带 `Ocp-Apim-Subscription-Key` 与 `X-Microsoft-OutputFormat: audio-24khz-48kbitrate-mono-mp3`
> （与固件验通的 `reply audio: 24000 Hz, 1 ch, 48 kbps` 一致），正文是 SSML。

### 10.2 用 Docker 跑 tts-server

```sh
cd tts-server
cat > .env <<'EOF'
AZURE_SPEECH_KEY=<KEY 1>
AZURE_SPEECH_REGION=eastasia
TTS_VOICE=zh-CN-XiaoxiaoNeural
EOF
docker build -t muse-tts:1.5 .
docker run -d --name muse-tts --restart unless-stopped -p 5050:5050 --env-file .env muse-tts:1.5
curl -s http://127.0.0.1:5050/health
curl -s -o /tmp/t.mp3 "http://127.0.0.1:5050/tts?text=你好&voice=zh-CN-XiaoxiaoNeural"
head -c 4 /tmp/t.mp3 | od -An -tx1     # ff f3 或 49 44 33 = MP3
```

- 一键部署到局域网主机（上传 → 写 `.env` → 建镜像 → 重启容器 → 主机自测）：
  `~/.venv/bin/python3 deploy.py <host>`。默认用 SSH key `~/.ssh/muse-16827_rsa`，
  没有 key 时才回退到环境变量 `MUSE_HOST_PASSWORD`（口令走环境变量，不进 `argv`）。
- 密钥只放宿主机 `/opt/muse-tts/.env`（权限 600）：**不进镜像、不进 `docker run -e`**，用 `--env-file` 传。
- 关键环境变量：

| 变量 | 默认 | 作用 |
|---|---|---|
| `AZURE_SPEECH_KEY` / `AZURE_SPEECH_REGION` | 空 / `eastasia` | Azure 凭据 |
| `TTS_BACKEND` | `azure` | 后端选择（`edge` 是回退路线，实测已 403，别指望） |
| `TTS_VOICE` / `TTS_FORCE_VOICE` | `zh-CN-XiaoxiaoNeural` / 空 | 默认音色 / 强制压掉板子 URL 里的音色 |
| `TTS_RATE` / `TTS_PITCH` | `+8%` / `+4%` | 语速、音高（Azure 用百分比；edge-tts 只认 `Hz`） |
| `TTS_AZURE_POOL` | `6` | Azure 连接池大小，复用 TLS 是首音 1.2–1.8 s → 0.47–0.58 s 的关键 |
| `TTS_SERVER` | `waitress` | **必须 waitress**：Flask 开发服务器会把给板子的长响应截断在约 1440 字节（只出字幕不出声） |
| `TTS_PORT` | `5050` | 监听端口 |
| `TTS_STREAM_HEAD` / `TTS_SEND_BYTES` | `512` / `512` | 首包阈值与分片字节数 |
| `TTS_MAX_CHARS` | `180` | 单次请求最大字符数（固件按标点分块） |
| `TTS_TEST_HOOKS` / `TTS_FORCE_BAD` | 关 | 坏包丢弃的测试钩子，验完关掉 |

- 板子侧只改一行 URL（写进构建目录的 `sdkconfig`，不入库）：

```
CONFIG_MUSE_TTS_URL="http://<tts-host>:5050/tts?voice=zh-CN-XiaoxiaoNeural&text={text}"
```

- 验收：`/health` 里 `azure_pool_idle=1`、`stream_head=512`；板子串口出现
  `muse_chat_session: reply audio: 24000 Hz, 1 ch, 48 kbps` 与 `muse.tts: TTS got N bytes`。
  排查见 [`tts-server/README.md`](tts-server/README.md)。

---

## 11. 自建中继（可选，进阶）

直连 `api.muse.ai` 与 VM 主机在部分网络下会握手失败或超时。做法是拿一台有公网
IP 的机器（VPS、家里有公网地址的服务器都行）做反向代理，设备改连你的域名。

### 11.1 三条通道

| 用途 | 代理到 | 说明 |
|---|---|---|
| 账号 API（`/fetch_vms`、令牌换取） | `api.muse.ai` | 普通 HTTPS |
| VM 会话（`/v1/noise` WebSocket） | VM 边缘主机 | 必须转发 `Upgrade` / `Connection` |
| TTS（可选） | 你自己的 `tts-server` | 见第 10 节 |

### 11.2 必须校验令牌

代理一旦上线，域名就是公开入口：**任何知道它的人都能用你的带宽和配额**，所以每个
vhost 都要一枚共享令牌，设备以 `k=<token>` 形式带在查询串里。

```
location / {
    # 令牌不对直接挡在门外，请求不会走到上游。
    if ($arg_k != "<your-token>") {
        return 403;
    }
    proxy_pass https://<upstream>;
    proxy_http_version 1.1;
    proxy_set_header Host <upstream-host>;
    # WebSocket 通道需要这两行
    proxy_set_header Upgrade $http_upgrade;
    proxy_set_header Connection $connection_upgrade;
    proxy_request_buffering off;   # 音频/会话要流式
    proxy_buffering off;
    proxy_read_timeout 300s;
}
```

三条通道可以共用同一枚令牌。令牌只是「不让人白用」，不是强身份认证：它不进公开
仓库、不贴机身，抓空口也拿不到。

> 用 MAC 地址做鉴权不可行：MAC 是二层地址，出公网进不了 IP 包，代理端看不到；
> 让设备自报 MAC 再比对，安全性还不如这枚随机令牌，且换板子就要改白名单。

### 11.3 固件侧

三项都写进 **不入库** 的 `esp32/devices/sdkconfig.local`（模板见同目录
`sdkconfig.local.example`）：

```
CONFIG_MUSE_PROXY_API_URL="https://api-relay.example.com"
CONFIG_MUSE_PROXY_VM_HOST="vm-relay.example.com"
CONFIG_MUSE_PROXY_TOKEN="<your-token>"
# 第二组中转（可选）：设备 MUSE 页的 Server 下拉里多一行
CONFIG_MUSE_PROXY2_API_URL="https://api-relay2.example.com"
CONFIG_MUSE_PROXY2_VM_HOST="vm-relay2.example.com"
```

设备侧只填主机名，不带 `https://` 也可（固件自动补 scheme）；TTS 的服务器/音色/
密钥可以在设备 **设置 → TTS** 页里填，不必编进固件。

两组中转在设备上靠 **设置 → MUSE → Server** 选择，不手输：一行「官方直连」＋每组
配齐的一行「中转 · <域名>」。Server 行右侧直接显示当前链路（`官方直连` 或
`<域名>代理`），点开后是缩进的三行选项，选中转即启用中转、选官方即直连——
2026-11-11 起取消了单独的 Muse proxy 开关。哪一组没配齐，那一行就不出现
（公开构建只有官方一行）。

### 11.4 验收

```
# 代理端：不带令牌应当 403，带了应当走到上游（4xx/200 都算过了闸门）
curl -o /dev/null -w '%{http_code}\n' https://api-relay.example.com/
curl -o /dev/null -w '%{http_code}\n' "https://api-relay.example.com/?k=<your-token>"
```

板子串口应当看到：`muse endpoints: relay 1`（或 `relay 2`）→ `link.vm_api: HTTP 200 … (attempt 1)`
→ `WebSocket upgraded to /v1/noise` → `connected to VM … in N ms`，全程无 403。

---

## 12. 许可证

本项目采用 **Apache License 2.0**（见 [`LICENSE`](LICENSE)），但以下第三方文件保留其上游许可证：

| 路径 | 上游 | 许可证 |
|---|---|---|
| [`esp32/components/minimp3/include/minimp3.h`](esp32/components/minimp3) | [lieff/minimp3](https://github.com/lieff/minimp3) | CC0-1.0, see [`LICENSE`](esp32/components/minimp3/LICENSE) |
| [`esp32/components/muse/boards/ostb_echoear_display_init.h`](esp32/components/muse/boards/ostb_echoear_display_init.h) | [78/xiaozhi-esp32 ESP-VoCat panel sequence](https://github.com/78/xiaozhi-esp32/blob/0d576d3d4c049c6f55eaf879725dc23e516511b4/main/boards/espressif/esp-vocat/esp_vocat.cc) | MIT, retained in the file header |
| [`esp32/main/pixel_font.c`](esp32/main/pixel_font.c) | Adafruit GFX `glcdfont.c` | BSD-2-Clause, in the file header |
| [`esp32/main/epd_ssd1677.c`](esp32/main/epd_ssd1677.c) | Seeed-reTerminal-E10xx-Firmware's SSD1677 refresh sequence | MIT, retained in the file header |
| [`esp32/components/tinyh264/src`](esp32/components/tinyh264) | the Android Open Source Project's H.264 decoder, via [udevbe/tinyh264](https://github.com/udevbe/tinyh264) | Apache-2.0, AOSP's copyright, see [`LICENSE`](esp32/components/tinyh264/LICENSE) |
| [`esp32/components/libvpx_vp8/src`](esp32/components/libvpx_vp8) | [libvpx](https://chromium.googlesource.com/webm/libvpx) v1.16.0's VP8 decoder, trimmed | BSD-3-Clause, the WebM Project authors' copyright, see [`LICENSE`](esp32/components/libvpx_vp8/LICENSE), with Google's patent grant in [`PATENTS`](esp32/components/libvpx_vp8/PATENTS) |

构建时下载的依赖（ESP-IDF 组件、LVGL、SDL 等）遵循各自的许可证。
Apache 许可证**不覆盖** [Jollybot 头像](esp32/avatar)。

Muse Gadgets Test's sample clips aren't in this repository: the app fetches a few
seconds of the Blender Foundation's open movies (CC BY 3.0) when one is
played, and shows their credits.

Muse Gadgets Test can use x264 (GPL-2.0) on the phone; this repository carries none
of its code. An APK or iPhone app you build with it is under the GPL
([`android/musegadgetstest/README.md`](android/musegadgetstest/README.md),
[`ios/musegadgetstest/README.md`](ios/musegadgetstest/README.md)).

**社区**：欢迎加入 [Discord](https://discord.gg/3bhjCkZdd6) 与其他玩家交流。
