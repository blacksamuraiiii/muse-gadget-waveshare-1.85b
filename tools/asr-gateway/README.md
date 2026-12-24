# 毛毛语音网关 ASR 服务

X-ASR int8 转写 + 纯规则纠错，单文件 `gateway.py`，只依赖
sherpa-onnx + Python 标准库。设计见 `muse-asr-phase2-design-20261217.md`。
纠错不用 LLM（用户 2026-12-17 定）：Phase 0 数据核心错字率
X-ASR 1.5% → 规则纠错 0.6%、称呼「毛毛」认对 13/36 → 33/36，
与 LLM 纠错版 0.4%/33/36 基本打平，规则版无 key、无额外延迟。

## 接口

- `POST /asr`：头 `Authorization: Bearer <ASR_TOKEN>`、
  `X-Sample-Rate: 24000`（板子现行采样率，默认 24000）；
  体为 PCM16 单声道原始音频，上限 60 秒超限截断。
  返回 `{ok, text, raw_text, asr_ms, truncated}`。
  板子只用 `text`；`raw_text` 供对照排障。
- `GET /health`：模型/纠错配置状态，免鉴权。
- `GET /recent`：Bearer 鉴权，最近 100 条识别记录（内存环形）。
- `GET /logs`：Bearer 鉴权，识别记录按 JSONL 落盘：不带参数列出
  可拉取月份（`{files:[{name,month,size}], retention_months}`），
  `?month=YYYY-MM` 下载整月原文件（`application/x-ndjson`）。

流水线：重采样到 16k → 首尾静音裁剪（低阈值、保留 400ms 垫，
防切孩子轻声起止音节）→ X-ASR（真热词开、权重默认 0.5，
超长按静音点分段）→ 规则纠错（剥句首语气词 →
句首称呼归一「毛毛，」→ 纠错表替换，长词优先）。

### 规则纠错与纠错表维护

- 句首语气词剥离：啊/嗯/呃 + 标点（如「啊，妈妈，…」→ 先剥「啊，」）。
- 句首称呼归一：妈妈/妈妈妈/马毛毛/毛毛毛毛等重复称呼串统一成
  「毛毛，」；后跟「的」时是领属内容（如「妈妈的饭」）不处理；
  句中妈妈保留。env `CORRECT_MAMA_TO_MAOMAO=0` 可关归一
  （真喊妈妈场景，关时只折叠毛的重复、不动妈妈）。
- 纠错表 `corrections.txt`：一行一条「错=对」，`#` 开头为注释，
  长词优先替换。初始两条：人成公主=文成公主、童童=彤彤。
  以后认错的名字/同音词往这里加一行即可；改完不用重启，
  网关按 mtime 热加载（与热词同机制）。维护入口就是这个文件，
  配合 `GET /recent` 看最近识别原文找认错词。
- 规则单测：`python3 test_rules.py`（不依赖 sherpa-onnx）。

## 部署到腾讯云 TTS 主机

### 1. 拿模型（二选一）

```bash
mkdir -p models && cd models
wget https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-x-asr-zipformer-transducer-zh-en-punct-int8-2026-06-03.tar.bz2
tar xvf sherpa-onnx-x-asr-zipformer-transducer-zh-en-punct-int8-2026-06-03.tar.bz2
```

或把本机 `asr-phase0-20261217/models/` 下同名目录整份传过去
（约 160MB）。GitHub 慢可走 ModelScope 镜像 `Gilgamesh-J/X-ASR-zh-en`
（注意 Git LFS 指针坑，须 `git lfs pull`）。

### 2. 配置

```bash
cp .env.example .env && chmod 600 .env
# 编辑 .env：只填 ASR_TOKEN，自己生成 openssl rand -hex 24
# （板子固件填同一个）。没有 LLM key 要填。
```

未设置 `ASR_TOKEN` 服务拒绝启动（fail closed）。

### 3a. Docker 部署

```bash
docker compose up -d --build
docker compose logs -f   # 看到 listening on ... 即起来
```

### 3b. systemd 部署（不用 Docker）

```bash
sudo mkdir -p /opt/asr-gateway
sudo cp gateway.py hotwords.txt corrections.txt .env /opt/asr-gateway/
sudo cp -r models /opt/asr-gateway/
cd /opt/asr-gateway && python3 -m venv .venv && .venv/bin/pip install sherpa-onnx==2.0.4
sudo cp asr-gateway.service /etc/systemd/system/
sudo systemctl daemon-reload && sudo systemctl enable --now asr-gateway
journalctl -u asr-gateway -f
```

### 4. 自测

```bash
curl -s http://127.0.0.1:8766/health
# 拿一条 wav 测（先剥掉 wav 头转裸 PCM，16k 示例）：
ffmpeg -i test.wav -f s16le -ac 1 -ar 16000 test.pcm
curl -s -X POST http://127.0.0.1:8766/asr \
  -H "Authorization: Bearer <ASR_TOKEN>" -H "X-Sample-Rate: 16000" \
  --data-binary @test.pcm
```

### 5. 36 条复测（定版验收）

把实测包目录（`asr-phase0-20261217`，含 reference-lite.tsv /
review.tsv / llm-corrected.tsv / wav-all/）放到能访问网关的机器上：

```bash
# 先 export 你 .env 里填的那个 token（不要写进脚本/仓库）
python3 retest36.py --gateway http://127.0.0.1:8766 --phase0-dir ../asr-phase0-20261217
```

输出网关（真热词+规则纠错）vs X-ASR 原文 vs Muse 手动纠错版
三方核心错字率/称呼/关键词，并列出网关剩余核心错误。
预期网关约 0.4–0.6% / 33/36 / 24/24，与 Muse 手动纠错版
0.4% / 33/36 / 24/24 基本打平即可定版。注意网关 raw 是真热词版，
与 Phase 0 的 hyp-xasr 略有不同（如 #11 已认对孩子、
句首重复撑长靠规则归一兜底），对比时注意口径。

## 与现有 TTS 桥同机注意事项

- 内存：模型约 0.5GB，确认主机余量（论坛帖已请 zhaoyang 判断）。
- 端口：默认 8766 且只绑 127.0.0.1（compose 里也是回环绑定），
  别和 TTS 桥端口冲突；改端口用 env `ASR_PORT`。
- 对外暴露：板子在家里、网关在腾讯云，中间要走反代/TLS，
  沿用现有反代域名与证书口径由用户定（建议反代到 127.0.0.1:8766，
  不要把 8766 直接开公网；token 是唯一鉴权）。
- 热词：改 `hotwords.txt`（一行一个 plain 词）后下一次请求自动
  热加载重建（约 3 秒，该请求会慢一点），不用重启。
  注意网关会自动把汉字热词转成模型 BPE piece 形式——直接喂
  plain 汉字给 sherpa-onnx 会编码失败被静默跳过，Phase 0 的
  「热词版」就是因此实际未生效，本网关已修。
  权重 `HOTWORDS_SCORE` 默认 0.5：36 条实测 1.5 会压坏重复短语
  （#27「你有没有你有没有」塌成「牛」），核心错字率 0.6%→2.0%；
  0.5 与不用热词同分，名字类主要靠纠错表兜底。
- 静音裁剪阈值别调高：旧参数（峰值 5%、垫 200ms）实测切掉
  孩子轻声起止音节，核心错字率 0.6%→2.4%；现参数峰值 2%、
  垫 400ms，与不裁剪同分。
- 纠错表：改 `corrections.txt` 同样热加载，不用重启。
- 日志：stdout（docker logs / journalctl）之外，每条识别记录追加一行
  JSON 到 `LOG_DIR/asr-YYYY-MM.jsonl`（默认 `/app/logs`，compose 挂
  `./logs`）：`time`/`raw_text`/`text`/`asr_ms`/`audio_s`/`truncated`。
  文件 0600、目录 0700（容器内 root 所有：宿主机非 root 读不了，要直接
  看文件得 `sudo`；正常拉取走下一行的 `/logs`），按月轮转，默认保留
  12 个月（`LOG_RETENTION_MONTHS`）；不存音频。落盘在响应发出之后，
  单月超过 `LOG_MAX_MONTH_BYTES`（默认 64 MiB）`/logs` 返回 413；
  写盘失败只打 stdout 警告，不影响 `/asr`。`/recent` 仍保留（内存环形
  100 条，重启即清）。
- 月度热词分析：`GET /logs`（Bearer token）列文件、`GET /logs?month=YYYY-MM`
  拉整月 JSONL；`/recent` 也可看最近 100 条。候选热词/纠错由参考
  `raw_text` 与 `text` 的差分和高频新词产生，人工过目后才进热词表。
