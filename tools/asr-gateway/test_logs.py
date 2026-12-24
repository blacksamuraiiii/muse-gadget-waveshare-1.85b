#!/usr/bin/env python3
"""AsrLog 与 GET /logs 单元测试：python3 test_logs.py（不依赖 sherpa-onnx）"""
import json
import os
import shutil
import stat
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gateway


def _ts(year, month, day=15):
    return time.mktime((year, month, day, 12, 0, 0, 0, 0, -1))


class AsrLogTest(unittest.TestCase):
    def test_month_file_permissions_and_rotation(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = gateway.AsrLog(tmp, retention_months=2)
            log.record({"text": "十月"}, now=_ts(2026, 10))
            log.record({"text": "十一月"}, now=_ts(2026, 11))
            log.record({"text": "十二月"}, now=_ts(2026, 12))
            log.record({"text": "一月"}, now=_ts(2027, 1))
            names = sorted(os.listdir(tmp))
            # 2-month retention including the current month: Oct, Nov pruned
            self.assertEqual(names, ["asr-2026-12.jsonl", "asr-2027-01.jsonl"])
            path = os.path.join(tmp, "asr-2027-01.jsonl")
            self.assertEqual(stat.S_IMODE(os.stat(path).st_mode), 0o600)
            with open(path, encoding="utf-8") as f:
                lines = f.read().splitlines()
            self.assertEqual(len(lines), 1)
            self.assertEqual(json.loads(lines[0])["text"], "一月")
            # list newest first
            files = log.list_files()
            self.assertEqual([f["month"] for f in files], ["2027-01", "2026-12"])
            # read_month validates the month name
            data = log.read_month("2027-01")
            self.assertIn("一月".encode("utf-8"), data)
            self.assertIsNone(log.read_month("2027-1"))
            self.assertIsNone(log.read_month("../asr-2027-01"))
            self.assertIsNone(log.read_month("2025-01"))

    def test_disabled_dir(self):
        log = gateway.AsrLog("", retention_months=2)
        log.record({"text": "x"})
        self.assertEqual(log.list_files(), [])

    def test_disabled_dir_read_month_ignores_cwd_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            with open(os.path.join(tmp, "asr-2026-12.jsonl"), "w", encoding="utf-8") as f:
                f.write("{}\n")
            old = os.getcwd()
            os.chdir(tmp)
            try:
                log = gateway.AsrLog("", retention_months=2)
                self.assertIsNone(log.read_month("2026-12"))
            finally:
                os.chdir(old)

    def test_symlink_month_file_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            secret = os.path.join(tmp, "secret.txt")
            with open(secret, "w", encoding="utf-8") as f:
                f.write("secret\n")
            d = os.path.join(tmp, "logs")
            os.makedirs(d)
            os.symlink(secret, os.path.join(d, "asr-2026-12.jsonl"))
            log = gateway.AsrLog(d, retention_months=3)
            self.assertEqual(log.list_files(), [])
            self.assertIsNone(log.read_month("2026-12"))

    def test_dir_removed_while_running_is_recreated(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = os.path.join(tmp, "logs")
            log = gateway.AsrLog(d, retention_months=2)
            log.record({"text": "一"}, now=_ts(2026, 12))
            shutil.rmtree(d)
            log.record({"text": "二"}, now=_ts(2026, 12))
            self.assertTrue(os.path.isdir(d))
            self.assertEqual(stat.S_IMODE(os.stat(d).st_mode), 0o700)
            self.assertIn("二".encode("utf-8"), log.read_month("2026-12"))

    def test_future_month_files_pruned(self):
        with tempfile.TemporaryDirectory() as tmp:
            fut = os.path.join(tmp, "asr-2027-03.jsonl")
            with open(fut, "w", encoding="utf-8") as f:
                f.write("{}\n")
            log = gateway.AsrLog(tmp, retention_months=2)
            log.record({"text": "十二月"}, now=_ts(2026, 12))
            self.assertFalse(os.path.exists(fut))

    def test_month_over_limit_is_reported(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = gateway.AsrLog(tmp, retention_months=2, max_month_bytes=8)
            log.record({"text": "x" * 8}, now=_ts(2026, 12))
            with self.assertRaises(gateway.MonthLogTooLarge):
                log.read_month("2026-12")

    def test_http_logs_endpoint(self):
        with tempfile.TemporaryDirectory() as tmp:
            old_log = gateway.LOG
            old_token = gateway.ASR_TOKEN
            gateway.LOG = gateway.AsrLog(tmp, retention_months=3)
            gateway.ASR_TOKEN = "testtoken"
            gateway.LOG.record({"time": "2026-12-23 10:00:00",
                                "raw_text": "r", "text": "t",
                                "asr_ms": 12, "audio_s": 1.5,
                                "truncated": False}, now=_ts(2026, 12))
            server = ThreadingHTTPServer(("127.0.0.1", 0), gateway.Handler)
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            base = f"http://127.0.0.1:{server.server_address[1]}"
            try:
                with self.assertRaises(urllib.error.HTTPError) as cm:
                    urllib.request.urlopen(base + "/logs")
                self.assertEqual(cm.exception.code, 401)
                req = urllib.request.Request(
                    base + "/logs",
                    headers={"Authorization": "Bearer testtoken"})
                with urllib.request.urlopen(req) as resp:
                    body = json.loads(resp.read())
                self.assertEqual(body["files"][0]["month"], "2026-12")
                req = urllib.request.Request(
                    base + "/logs?month=2026-12",
                    headers={"Authorization": "Bearer testtoken"})
                with urllib.request.urlopen(req) as resp:
                    data = resp.read().decode("utf-8")
                self.assertTrue(data.strip())
                self.assertEqual(json.loads(data.splitlines()[0])["text"], "t")
                req = urllib.request.Request(
                    base + "/logs?month=../etc",
                    headers={"Authorization": "Bearer testtoken"})
                with self.assertRaises(urllib.error.HTTPError) as cm:
                    urllib.request.urlopen(req)
                self.assertEqual(cm.exception.code, 404)
                gateway.LOG = gateway.AsrLog(os.path.join(tmp, "big"), 3, max_month_bytes=8)
                gateway.LOG.record({"text": "x" * 16}, now=_ts(2026, 12))
                req = urllib.request.Request(
                    base + "/logs?month=2026-12",
                    headers={"Authorization": "Bearer testtoken"})
                with self.assertRaises(urllib.error.HTTPError) as cm:
                    urllib.request.urlopen(req)
                self.assertEqual(cm.exception.code, 413)
            finally:
                server.shutdown()
                server.server_close()
                gateway.LOG = old_log
                gateway.ASR_TOKEN = old_token


if __name__ == "__main__":
    unittest.main()
