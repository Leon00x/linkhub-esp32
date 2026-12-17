#!/usr/bin/env python3
"""Offline Agent configuration contract and documented HTTP probe."""
import json
import os
from pathlib import Path
import re
import subprocess
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = Path(__file__).resolve().parents[1]
SKILL = (ROOT / "skills/esp32-sms-forwarder/SKILL.md").read_text()
SOURCE = (ROOT / "src/http/controllers/agent_config.cpp").read_text()
SCOPE = (ROOT / "src/auth/api_key_store.h").read_text()
UI = (ROOT / "data/agents.html").read_text()


class SyntheticBoard(BaseHTTPRequestHandler):
    def reply(self):
        path = self.path
        self.server.requests.append((self.command, path, self.headers.get("Authorization")))
        if self.server.redirect_status:
            self.send_response(302)
            # No automatic follow for a request carrying an Agent Key.
            self.send_header("Location", "/redirect-target")
            self.end_headers()
            return
        body = None
        if self.command == "POST":
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(json.dumps({"ok": True, "body": body}).encode())

    do_GET = reply
    do_POST = reply

    def log_message(self, _format, *_args):
        return


class AgentConfig(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = ThreadingHTTPServer(("127.0.0.1", 0), SyntheticBoard)
        cls.server.requests = []
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join()

    def run_probe(self, redirect=False):
        self.server.redirect_status = redirect
        env = os.environ.copy()
        env["LINKHUB_URL"] = "http://127.0.0.1:%d" % self.server.server_port
        env["SMS_FORWARDER_API_KEY"] = "synthetic-key"
        example = re.search(r"```sh\n(curl .*?)\n```", SKILL, re.S).group(1)
        return subprocess.run(["sh", "-c", example], env=env,
                              text=True, capture_output=True, check=False, timeout=5)

    def test_scope_bits_and_default_opt_in(self):
        actual = dict(re.findall(r"(API_SCOPE_[A-Z_]+)\s*=\s*1 << (\d+)", SCOPE))
        self.assertEqual(actual, {"API_SCOPE_DEVICE_READ": "0", "API_SCOPE_SMS_READ": "1",
                                 "API_SCOPE_SMS_SEND": "2", "API_SCOPE_CONFIG_READ": "3",
                                 "API_SCOPE_CONFIG_WRITE": "4", "API_SCOPE_CONFIG_NOTIFY": "5"})
        for checkbox in ("scConfigRead", "scConfigWrite", "scConfigNotify"):
            self.assertRegex(UI, r'type="checkbox" id="' + checkbox + '"\s*/>')
        self.assertIn('setSelectedScopes(["device.read", "sms.read"])', UI)
        self.assertIn("authorize(req, API_SCOPE_CONFIG_READ)", SOURCE)
        self.assertIn("authorize(req, writeScope)", SOURCE)
        self.assertIn("scopesFor(req) & writeScope", SOURCE)

    def test_explicit_routes_no_password_or_authority_forwarding(self):
        routes = set(re.findall(r'route\(server, "(/api/v1/config/[^"]+)"', SOURCE))
        self.assertEqual(routes, {"/api/v1/config/" + part for part in (
            "general", "reboot", "push", "push/bark", "push/telegram",
            "blacklist", "wifi", "wifi/trial", "mobile",
        )})
        for reserved in ("webPass", "webUser", "adminPhone", "configImportController",
                         "configExportController", "saveController", "atBridgeEnabled"):
            self.assertNotIn(reserved, SOURCE)
        self.assertIn('doc["action"] = "save"', SOURCE)
        self.assertIn('{"index","name","enabled","retryOnFail","barkGroup","barkTtl"}', SOURCE)
        self.assertNotIn('["url"]', SOURCE)
        for route in ("bark", "telegram"):
            self.assertRegex(SOURCE, rf'"/api/v1/config/push/{route}", nullptr, [^,]+, API_SCOPE_CONFIG_NOTIFY')

    def test_bark_secret_not_returned_or_routed_globally(self):
        page = (ROOT / "src/http/controllers/config.cpp").read_text()
        store = (ROOT / "src/config/config.cpp").read_text()
        adapter = (ROOT / "src/push/push_channels.cpp").read_text()
        submit = (ROOT / "src/http/controllers/push_test.cpp").read_text()
        self.assertNotIn('["barkDeviceKey"]', page + SOURCE + store)
        self.assertNotIn('putString("barkDeviceKey"', store)
        self.assertIn('prefs.putBytes(kPushKey', store)
        self.assertIn('publish(*copy);', store)
        self.assertIn('prefs.isKey(kPushKey) || prefs.getBool(kPushSeen, false)', store)
        self.assertIn('doc["device_key"] = ch.barkDeviceKey', adapter)
        self.assertNotIn('prefs->getString("barkDeviceKey"', adapter)
        self.assertIn('snapshotPushChannel(index, job->channel, revision)', submit)
        self.assertIn('if (officialPresent && !exact) return false;', page)

    def test_documented_probe_direct_bearer_and_no_redirect_follow(self):
        result = self.run_probe()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.server.requests[-1], ("GET", "/api/v1/status", "Bearer synthetic-key"))
        self.assertTrue(json.loads(result.stdout)["ok"])
        self.assertNotIn("synthetic-key", result.stdout)
        before = len(self.server.requests)
        self.run_probe(redirect=True)
        self.assertEqual(len(self.server.requests), before + 1)
        self.assertEqual(self.server.requests[-1][1], "/api/v1/status")

    def test_public_packaging_and_exact_routes(self):
        routes = (ROOT / "src/http/http_server.cpp").read_text()
        auth = (ROOT / "src/http/web_auth.cpp").read_text()
        folder = ROOT / "skills/esp32-sms-forwarder"
        self.assertEqual({p.name for p in folder.iterdir()}, {"SKILL.md"})
        for source in (routes, auth):
            self.assertEqual(re.findall(r'/skills/esp32-sms-forwarder/[^"]+', source),
                             ["/skills/esp32-sms-forwarder/SKILL.md"] * (2 if source == routes else 1))
        self.assertNotRegex(SKILL, r'(?i)sms_api[.]py|install[.]sh|\|\s*sh\b')


if __name__ == "__main__":
    unittest.main()
