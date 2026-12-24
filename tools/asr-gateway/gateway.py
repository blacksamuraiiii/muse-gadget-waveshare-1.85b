#!/usr/bin/env python3
"""毛毛语音网关 ASR 服务：X-ASR int8 转写 + 纯规则纠错。

单文件，只依赖 sherpa-onnx + Python 标准库。设计见
~/workspace/muse-asr-phase2-design-20261217.md。
纠错不用 LLM（用户 2026-12-17 定）：36 条历史童音上规则纠错
（句首归一+纠错表）核心错字率 0.6%、称呼 32/36，与 LLM 纠错版
0.4%/33/36 基本打平，规则版无 key、无额外延迟、行为可预测。

接口：
  POST /asr     Bearer token 鉴权；头 X-Sample-Rate（默认 24000）；
                体为 PCM16 单声道原始音频，上限 60 秒超限截断。
                返回 {text, raw_text, asr_ms, truncated}
  GET  /health  模型与纠错配置状态，免鉴权
  GET  /recent  Bearer token 鉴权；内存环形最近 100 条识别记录
  GET  /logs    Bearer token 鉴权；按月落盘的 JSONL 识别记录
                ?month=YYYY-MM 下载整月；不带参数列出可拉取月份

环境变量：
  ASR_TOKEN               必填，未设置拒绝启动（fail closed）
  ASR_HOST / ASR_PORT     默认 127.0.0.1 / 8766
  MODEL_DIR               X-ASR 模型目录（encoder/decoder/joiner/tokens）
  HOTWORDS_FILE           热词文件，一行一个；不存在则不用热词。
                          文件 mtime 变化时懒重建 recognizer，热加载不重启
  HOTWORDS_SCORE          默认 0.5（36 条实测 1.5 会压坏重复短语，
                          核心错字率 0.6%→2.0%；0.5 与不用热词同分）
  CORRECTIONS_FILE        纠错表，一行一条「错=对」；不存在则不用。
                          mtime 变化时热加载，不重启
  CORRECT_MAMA_TO_MAOMAO  句首妈妈归一毛毛开关，默认 1；
                          0 时只折叠毛的重复、不动妈妈（真喊妈妈场景）
  NUM_THREADS             默认 2
  MAX_AUDIO_S             默认 60
  LOG_DIR                 按月 JSONL 记录目录，默认 /app/logs；
                         设为空串关闭落盘
  LOG_RETENTION_MONTHS    保留月数（含当月），默认 12
  LOG_MAX_MONTH_BYTES     单月文件经 /logs 下载的上限（字节），
                         默认 64 MiB；超过返回 413，请到宿主机上取

stdout 打运行日志；识别记录按 JSONL 落盘到 LOG_DIR（不进仓库、
不存音频），权限 0600，按月轮转并按保留月数清理。
"""
import array
import collections
import glob
import json
import math
import os
import re
import stat
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

# ---------- 配置 ----------
_HERE = os.path.dirname(os.path.abspath(__file__))
ASR_TOKEN = os.environ.get("ASR_TOKEN", "")
ASR_HOST = os.environ.get("ASR_HOST", "127.0.0.1")
ASR_PORT = int(os.environ.get("ASR_PORT", "8766"))
MODEL_DIR = os.environ.get(
    "MODEL_DIR",
    os.path.join(_HERE, "models",
                 "sherpa-onnx-x-asr-zipformer-transducer-zh-en-punct-int8-2026-06-03"),
)
HOTWORDS_FILE = os.environ.get("HOTWORDS_FILE", os.path.join(_HERE, "hotwords.txt"))
HOTWORDS_SCORE = float(os.environ.get("HOTWORDS_SCORE", "0.5"))
CORRECTIONS_FILE = os.environ.get("CORRECTIONS_FILE", os.path.join(_HERE, "corrections.txt"))
CORRECT_MAMA = os.environ.get("CORRECT_MAMA_TO_MAOMAO", "1") not in ("0", "false", "False", "")
NUM_THREADS = int(os.environ.get("NUM_THREADS", "2"))
MAX_AUDIO_S = float(os.environ.get("MAX_AUDIO_S", "60"))
LOG_DIR = os.environ.get("LOG_DIR", os.path.join(_HERE, "logs"))
_LOG_RETENTION_RAW = os.environ.get("LOG_RETENTION_MONTHS", "12")
try:
    LOG_RETENTION_MONTHS = max(1, int(_LOG_RETENTION_RAW))
except ValueError:
    LOG_RETENTION_MONTHS = 12
try:
    LOG_MAX_MONTH_BYTES = max(1, int(os.environ.get("LOG_MAX_MONTH_BYTES", str(64 * 1024 * 1024))))
except ValueError:
    LOG_MAX_MONTH_BYTES = 64 * 1024 * 1024

RECENT = collections.deque(maxlen=100)
RECENT_LOCK = threading.Lock()


def log(msg):
    print(f"[{time.strftime('%Y-%m-%d %H:%M:%S')}] {msg}", flush=True)


class MonthLogTooLarge(Exception):
    """read_month 遇到超过 max_month_bytes 的月文件：/logs 返回 413。"""

    def __init__(self, size, limit):
        super().__init__(f"month log {size} bytes > {limit}")
        self.size = size
        self.limit = limit


# ---------- 识别记录落盘（按月轮转） ----------
class AsrLog:
    """每条识别记录一行 JSON 追加到 asr-YYYY-MM.jsonl。

    只记文本、耗时和音频时长，不存音频（童音不长期留云）。文件 0600、
    目录 0700（与 .env token 同级）；按月轮转，只保留最近
    retention_months 个月（含当月）。写失败由调用方兜住，不能影响 /asr。
    """

    _NAME_RE = re.compile(r"^asr-(\d{4})-(\d{2})\.jsonl$")
    _MONTH_RE = re.compile(r"^(\d{4})-(0[1-9]|1[0-2])$")

    def __init__(self, directory, retention_months=12, max_month_bytes=64 * 1024 * 1024):
        self.directory = directory or ""
        self.retention_months = max(1, int(retention_months))
        self.max_month_bytes = max(1, int(max_month_bytes))
        self.lock = threading.Lock()
        self._pruned_month = None

    def _ensure_dir(self):
        # 每次落盘都确认目录在：容器运行中目录被删时自愈，不留「ready」死状态。
        if not self.directory:
            return False
        try:
            os.makedirs(self.directory, mode=0o700, exist_ok=True)
            if stat.S_IMODE(os.stat(self.directory).st_mode) != 0o700:
                os.chmod(self.directory, 0o700)
        except OSError:
            return False
        return True

    def _paths(self):
        # 只认普通月文件：目录里被放进的软链不列出也不经 /logs 读出。
        if not self.directory or not os.path.isdir(self.directory):
            return []
        try:
            entries = list(os.scandir(self.directory))
        except OSError:
            return []
        out = []
        for e in entries:
            if not self._NAME_RE.match(e.name):
                continue
            try:
                if e.is_symlink() or not e.is_file(follow_symlinks=False):
                    continue
            except OSError:
                continue
            out.append(e.path)
        return out

    def _prune(self, lt):
        cur = lt.tm_year * 12 + (lt.tm_mon - 1)
        for path in self._paths():
            m = self._NAME_RE.match(os.path.basename(path))
            if not m:
                continue
            idx = int(m.group(1)) * 12 + (int(m.group(2)) - 1)
            # 过期月份以外，时钟回拨留下的「未来月份」文件也清掉。
            if idx <= cur - self.retention_months or idx > cur:
                try:
                    os.remove(path)
                except OSError:
                    pass

    def record(self, entry, now=None):
        if not self.directory:
            return
        now = time.time() if now is None else now
        lt = time.localtime(now)
        name = f"asr-{lt.tm_year:04d}-{lt.tm_mon:02d}.jsonl"
        path = os.path.join(self.directory, name)
        line = (json.dumps(entry, ensure_ascii=False) + "\n").encode("utf-8")
        with self.lock:
            if not self._ensure_dir():
                return
            fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600)
            try:
                os.fchmod(fd, 0o600)
                os.write(fd, line)
            finally:
                os.close(fd)
            month = (lt.tm_year, lt.tm_mon)
            if self._pruned_month != month:
                self._prune(lt)
                self._pruned_month = month

    def list_files(self):
        with self.lock:
            out = []
            for path in self._paths():
                m = self._NAME_RE.match(os.path.basename(path))
                if not m:
                    continue
                try:
                    size = os.path.getsize(path)
                except OSError:
                    continue
                out.append({
                    "name": os.path.basename(path),
                    "month": f"{m.group(1)}-{m.group(2)}",
                    "size": size,
                })
            out.sort(key=lambda f: f["month"], reverse=True)
            return out

    def read_month(self, month):
        if not self.directory or not self._MONTH_RE.match(month or ""):
            return None
        path = os.path.join(self.directory, f"asr-{month}.jsonl")
        try:
            fd = os.open(path, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
        except OSError:
            return None
        try:
            st = os.fstat(fd)
            if not stat.S_ISREG(st.st_mode):
                return None
            if st.st_size > self.max_month_bytes:
                raise MonthLogTooLarge(st.st_size, self.max_month_bytes)
            with os.fdopen(fd, "rb") as f:
                fd = -1
                return f.read()
        except OSError:
            return None
        finally:
            if fd >= 0:
                os.close(fd)


LOG = AsrLog(LOG_DIR, LOG_RETENTION_MONTHS, LOG_MAX_MONTH_BYTES)


# ---------- ASR ----------
class AsrEngine:
    """X-ASR recognizer，热词文件变化时懒重建。decode 串行化。"""

    def __init__(self, model_dir, hotwords_file):
        self.model_dir = model_dir
        self.hotwords_file = hotwords_file
        self.lock = threading.Lock()
        self.recognizer = None
        self.hotwords_mtime = None
        self.hotwords_used = False

    def _pick(self, pattern):
        hits = sorted(glob.glob(os.path.join(self.model_dir, pattern)))
        if not hits:
            raise FileNotFoundError(f"{self.model_dir} 里没有 {pattern}")
        return hits[0]

    def _hotwords_for_recognizer(self):
        """把 plain 热词转成 recognizer 能编码的形式。

        X-ASR 是 BPE 词表，每个汉字只有一个 ▁字 piece；直接喂
        「毛毛」会编码失败被静默跳过（Phase 0 热词版即因此未生效）。
        全汉字词逐字转 ▁字；含其他字符的原样保留（编码不了会被跳过并打日志）。
        返回临时文件路径。
        """
        tokens = set()
        with open(self._pick("tokens.txt"), encoding="utf-8") as f:
            for line in f:
                parts = line.rsplit(None, 1)
                if len(parts) == 2:
                    tokens.add(parts[0])
        lines = []
        with open(self.hotwords_file, encoding="utf-8") as f:
            for raw in f:
                word = raw.strip()
                if not word:
                    continue
                pieces = [f"▁{c}" for c in word]
                if all(p in tokens for p in pieces):
                    lines.append(" ".join(pieces))
                else:
                    lines.append(word)
        fd, path = tempfile.mkstemp(prefix="asr-hotwords-", suffix=".txt")
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        return path

    def _build(self):
        import sherpa_onnx

        kwargs = dict(
            encoder=self._pick("encoder*.onnx"),
            decoder=self._pick("decoder*.onnx"),
            joiner=self._pick("joiner*.onnx"),
            tokens=self._pick("tokens.txt"),
            num_threads=NUM_THREADS,
        )
        self.hotwords_used = bool(self.hotwords_file and os.path.isfile(self.hotwords_file))
        if self.hotwords_used:
            kwargs["decoding_method"] = "modified_beam_search"
            kwargs["hotwords_file"] = self._hotwords_for_recognizer()
            kwargs["hotwords_score"] = HOTWORDS_SCORE
            self.hotwords_mtime = os.path.getmtime(self.hotwords_file)
        else:
            self.hotwords_mtime = None
        self.recognizer = sherpa_onnx.OfflineRecognizer.from_transducer(**kwargs)
        log(f"recognizer built: model={self.model_dir} hotwords={self.hotwords_used}")

    def ensure(self):
        with self.lock:
            if self.recognizer is None:
                self._build()
                return
            # 热词文件 mtime 变化（或新出现/被删）→ 重建
            cur = None
            if self.hotwords_file and os.path.isfile(self.hotwords_file):
                cur = os.path.getmtime(self.hotwords_file)
            if cur != self.hotwords_mtime:
                log("hotwords file changed, rebuilding recognizer")
                self._build()

    def transcribe(self, samples16k):
        """samples16k: list[float]，16kHz。返回文本。

        X-ASR 编码器对超长整段会 reshape 崩溃，>20 秒按静音点分段解码拼接。
        """
        self.ensure()
        chunks = split_long(samples16k)
        texts = []
        with self.lock:
            for chunk in chunks:
                stream = self.recognizer.create_stream()
                stream.accept_waveform(16000, chunk)
                self.recognizer.decode_stream(stream)
                t = stream.result.text.strip()
                if t:
                    texts.append(t)
        return "".join(texts)


ENGINE = AsrEngine(MODEL_DIR, HOTWORDS_FILE)


# ---------- 音频处理 ----------
def pcm16_to_float(body):
    body = body[: len(body) // 2 * 2]
    a = array.array("h")
    a.frombytes(body)
    if sys.byteorder == "big":
        a.byteswap()
    return [x / 32768.0 for x in a]


def resample_linear(samples, src_rate, dst_rate=16000):
    if src_rate == dst_rate or not samples:
        return samples
    ratio = src_rate / dst_rate
    out_len = int(len(samples) / ratio)
    out = [0.0] * out_len
    for i in range(out_len):
        pos = i * ratio
        lo = int(pos)
        hi = min(lo + 1, len(samples) - 1)
        frac = pos - lo
        out[i] = samples[lo] * (1.0 - frac) + samples[hi] * frac
    return out


def trim_silence(samples, rate=16000, pad_ms=400):
    """首尾静音裁剪：20ms 帧 RMS 能量阈值，保留 pad。句中停顿不动。
    全静音返回空列表。

    阈值要低（峰值 2%）、垫要长（400ms）：36 条童音实测旧参数
    （峰值 5%、垫 200ms）会切掉孩子轻声的起止音节（#27 句首
    「你有没有你有没有」被切成「牛」、#3 句尾「游戏」变「谣言」），
    核心错字率 0.6%→2.4%。现参数与不裁剪同分，只去真静音。
    """
    if not samples:
        return samples
    frame = rate // 50  # 20ms
    n_frames = len(samples) // frame
    if n_frames == 0:
        return samples
    rms = []
    for i in range(n_frames):
        seg = samples[i * frame:(i + 1) * frame]
        rms.append(math.sqrt(sum(x * x for x in seg) / frame))
    peak = max(rms)
    threshold = max(0.002, peak * 0.02)
    first = next((i for i, r in enumerate(rms) if r > threshold), None)
    if first is None:
        return []
    last = max(i for i, r in enumerate(rms) if r > threshold)
    pad = int(rate * pad_ms / 1000)
    start = max(0, first * frame - pad)
    end = min(len(samples), (last + 1) * frame + pad)
    return samples[start:end]


def split_long(samples, rate=16000, max_s=20.0):
    """超长音频分段：在目标边界 ±2 秒内找最安静的 100ms 处切。"""
    max_len = int(max_s * rate)
    if len(samples) <= max_len:
        return [samples]
    chunks = []
    start = 0
    while len(samples) - start > max_len:
        target = start + max_len
        lo = max(start + rate, target - 2 * rate)
        hi = min(len(samples) - rate, target + 2 * rate)
        win = rate // 10
        best, best_energy = target, None
        pos = lo
        while pos < hi:
            seg = samples[pos:pos + win]
            energy = sum(x * x for x in seg)
            if best_energy is None or energy < best_energy:
                best, best_energy = pos, energy
            pos += win
        chunks.append(samples[start:best])
        start = best
    chunks.append(samples[start:])
    return chunks


# ---------- 规则纠错 ----------
# 句首语气词：啊/嗯/呃 + 标点，如「啊，妈妈，…」
_LEAD_INTERJECTION = re.compile(r"^[啊嗯呃]+[，,、\s]*")
# 句首称呼串：毛/妈/马 组成的 ≥2 字重复串（妈妈/妈妈妈/马毛毛/毛毛毛毛…）。
# 后跟「的」时是领属内容（如「妈妈的饭」），不当称呼。
_LEAD_CALL = re.compile(r"^[毛妈马]{2,}(?!的)[，,、]?\s*")
# CORRECT_MAMA=0 时只折叠毛的重复，不动妈妈/马毛毛
_LEAD_MAO_ONLY = re.compile(r"^毛{2,}(?!的)[，,、]?\s*")


class Corrections:
    """纠错表 corrections.txt：一行一条「错=对」，# 开头为注释。
    mtime 变化时热加载（与热词同机制），长词优先替换。"""

    def __init__(self, path):
        self.path = path
        self.lock = threading.Lock()
        self.mtime = None
        self.pairs = []

    def _cur_mtime(self):
        if self.path and os.path.isfile(self.path):
            return os.path.getmtime(self.path)
        return None

    def ensure(self):
        """返回当前纠错表 [(错, 对), ...]，已按错词长度降序。"""
        with self.lock:
            cur = self._cur_mtime()
            if cur != self.mtime:
                pairs = []
                if cur is not None:
                    with open(self.path, encoding="utf-8") as f:
                        for raw in f:
                            line = raw.strip()
                            if not line or line.startswith("#") or "=" not in line:
                                continue
                            wrong, right = line.split("=", 1)
                            wrong, right = wrong.strip(), right.strip()
                            if wrong:
                                pairs.append((wrong, right))
                pairs.sort(key=lambda p: len(p[0]), reverse=True)
                self.pairs = pairs
                self.mtime = cur
                log(f"corrections loaded: {len(pairs)} entries from {self.path}")
            return self.pairs


CORRECTIONS = Corrections(CORRECTIONS_FILE)


def rule_correct(text, corrections, correct_mama=True):
    """纯规则纠错：剥句首语气词 → 句首称呼归一 → 纠错表替换。

    corrections: [(错, 对), ...]，长词优先（Corrections.ensure 已排序）。
    correct_mama=False 时只折叠毛的重复，妈妈保留（真喊妈妈场景）。
    句中妈妈不处理（如「发给爸爸」类、句中「妈妈」原样保留）。
    """
    if not text:
        return text
    t = text.strip()
    # 1. 剥句首语气词（剥完还有内容才算，避免整句只剩语气词被剥空）
    while True:
        m = _LEAD_INTERJECTION.match(t)
        if m and m.end() < len(t):
            t = t[m.end():]
        else:
            break
    # 2. 句首称呼归一成「毛毛，」
    pat = _LEAD_CALL if correct_mama else _LEAD_MAO_ONLY
    m = pat.match(t)
    if m:
        rest = t[m.end():]
        t = "毛毛，" + rest if rest else "毛毛"
    # 3. 纠错表替换（长词优先）
    for wrong, right in corrections:
        if wrong in t:
            t = t.replace(wrong, right)
    return t


# ---------- HTTP ----------
class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):  # 用自己的 log，不打默认访问日志
        pass

    def _send_json(self, code, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _authed(self):
        return self.headers.get("Authorization", "") == f"Bearer {ASR_TOKEN}"

    def _send_bytes(self, code, body, content_type):
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        parsed = urlparse(self.path)
        path = parsed.path
        if path == "/health":
            self._send_json(200, {
                "ok": True,
                "model_dir": MODEL_DIR,
                "model_loaded": ENGINE.recognizer is not None,
                "hotwords": ENGINE.hotwords_used,
                "corrections": len(CORRECTIONS.ensure()),
                "correct_mama_to_maomao": CORRECT_MAMA,
            })
        elif path == "/recent":
            if not self._authed():
                return self._send_json(401, {"error": "unauthorized"})
            with RECENT_LOCK:
                items = list(RECENT)
            self._send_json(200, {"items": items})
        elif path == "/logs":
            if not self._authed():
                return self._send_json(401, {"error": "unauthorized"})
            params = parse_qs(parsed.query)
            month = (params.get("month") or [None])[0]
            if month is None:
                return self._send_json(200, {
                    "files": LOG.list_files(),
                    "retention_months": LOG.retention_months,
                })
            data = None
            try:
                data = LOG.read_month(month)
            except MonthLogTooLarge as e:
                return self._send_json(413, {
                    "error": "log month too large; fetch it on the host",
                    "size": e.size,
                    "limit": e.limit,
                })
            if data is None:
                return self._send_json(404, {"error": "log month not found"})
            return self._send_bytes(200, data, "application/x-ndjson; charset=utf-8")
        else:
            self._send_json(404, {"error": "not found"})

    def do_POST(self):
        if urlparse(self.path).path != "/asr":
            return self._send_json(404, {"error": "not found"})
        if not self._authed():
            return self._send_json(401, {"error": "unauthorized"})
        try:
            length = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            length = 0
        body = self.rfile.read(length) if length > 0 else b""
        try:
            sample_rate = int(self.headers.get("X-Sample-Rate") or 24000)
        except ValueError:
            return self._send_json(400, {"error": "bad X-Sample-Rate"})
        if sample_rate <= 0:
            return self._send_json(400, {"error": "bad X-Sample-Rate"})

        samples = pcm16_to_float(body)
        audio_s = len(samples) / sample_rate
        truncated = False
        max_samples = int(MAX_AUDIO_S * sample_rate)
        if len(samples) > max_samples:
            samples = samples[:max_samples]
            truncated = True

        t0 = time.time()
        try:
            samples16k = trim_silence(resample_linear(samples, sample_rate))
            raw_text = ENGINE.transcribe(samples16k) if samples16k else ""
        except Exception as e:
            log(f"asr failed: {type(e).__name__}: {e}")
            return self._send_json(500, {"error": f"asr failed: {type(e).__name__}"})
        asr_ms = int((time.time() - t0) * 1000)

        text = rule_correct(raw_text, CORRECTIONS.ensure(), CORRECT_MAMA)

        result = {
            "ok": True,
            "text": text,
            "raw_text": raw_text,
            "asr_ms": asr_ms,
            "truncated": truncated,
        }
        entry = {
            "time": time.strftime("%Y-%m-%d %H:%M:%S"),
            "raw_text": raw_text,
            "text": text,
            "asr_ms": asr_ms,
            "audio_s": round(audio_s, 2),
            "truncated": truncated,
        }
        with RECENT_LOCK:
            RECENT.append(entry)
        log(f"asr audio={audio_s:.1f}s asr_ms={asr_ms} "
            f"truncated={truncated} text={text!r}")
        self._send_json(200, result)
        # 落盘放在响应之后：磁盘慢或满不拉长 /asr 时延（失败只记日志）。
        # 捕获 Exception 而非 OSError：json/encode 等异常也不能让 /asr 500。
        try:
            LOG.record(entry)
        except Exception as e:
            log(f"log record failed: {type(e).__name__}: {e}")


def main():
    if not ASR_TOKEN:
        print("错误：未设置 ASR_TOKEN，拒绝启动。请生成一个随机 token 后再启动，"
              "例如 ASR_TOKEN=$(openssl rand -hex 24)", file=sys.stderr)
        sys.exit(2)
    log(f"loading model from {MODEL_DIR} ...")
    ENGINE.ensure()  # 启动即加载，模型缺失立刻报错而不是首请求才挂
    log(f"corrections={len(CORRECTIONS.ensure())} entries "
        f"correct_mama={CORRECT_MAMA}")
    server = ThreadingHTTPServer((ASR_HOST, ASR_PORT), Handler)
    log(f"listening on {ASR_HOST}:{ASR_PORT}")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
