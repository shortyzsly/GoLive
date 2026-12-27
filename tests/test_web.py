"""The app page's server: who may use it, the phone key page, and what it keeps secret."""
import hashlib
import http.client
import json
import os
import re
import socket
import subprocess
import tempfile
import time
import unittest
from urllib.parse import urlencode, urlsplit

from tests.servers import ROOT, free_port, saved_text

CLI = ROOT / "build/host/web_cli"
KEY = "live_KEY-SECRET"
AGENT = "Mozilla/5.0 (PlayStation 5 99.99) SECRET-AGENT"


def lan_address():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect(("192.0.2.1", 9))
        return s.getsockname()[0]


class Web(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = self.tmp.name + "/golive"
        self.start()

    def start(self, **env):
        self.port = free_port()
        self.app = subprocess.Popen([str(CLI), str(self.port), self.dir], stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True, env=dict(os.environ, **env))
        while (line := self.app.stdout.readline()) != "ready\n":
            self.assertRegex(line, r"\Aeffects [01] [01] [01] at \d size \d color \w{6}\n\Z")
        self.addCleanup(self.stop)

    def stop(self):
        if self.app.returncode is None:
            self.app.terminate()
            self.output = self.app.communicate(timeout=5)[0]
        return self.output

    def ask(self, method, path, form=None, host="127.0.0.1", **headers):
        c = http.client.HTTPConnection(host, self.port, timeout=30)  # a firewall may inspect a new build first
        headers = {"User-Agent": AGENT, **{k.replace("_", "-"): v for k, v in headers.items()}}
        if method == "POST":
            headers.setdefault("X-GoLive", "1")
            headers.setdefault("Content-Type", "application/x-www-form-urlencoded")
        c.request(method, path, urlencode(form or {}) if method == "POST" else None, headers)
        r = c.getresponse()
        body = r.read().decode()
        c.close()
        self.last = r
        return r.status, body

    def status(self):
        code, body = self.ask("GET", "/api/status")
        self.assertEqual(code, 200)
        return json.loads(body)

    def post(self, path, want=200, **form):
        code, body = self.ask("POST", path, form)
        self.assertEqual(code, want, body)
        return body

    # Who may use it

    def test_only_the_console_can_use_the_controls(self):
        lan = lan_address()
        self.assertNotEqual(lan, "127.0.0.1", "needs a network connection")
        for path in ("/", "/api/status", "/qr.svg"):
            self.assertEqual(self.ask("GET", path)[0], 404 if path == "/qr.svg" else 200)
            self.assertEqual(self.ask("GET", path, host=lan)[0], 403)
            self.assertEqual(self.ask("GET", path, host=lan, Host=f"127.0.0.1:{self.port}")[0], 403)
        for path in ("live", "stop", "settings", "key", "login", "login/cancel", "disconnect", "app", "app/remove",
                     "remote/start", "remote/cancel", "remote/stop", "quit"):
            self.assertEqual(self.ask("POST", "/api/" + path, host=lan, Host=f"127.0.0.1:{self.port}")[0], 403)

    def test_other_web_pages_cannot_use_the_controls(self):
        self.assertEqual(self.ask("GET", "/api/status", Host="evil.example")[0], 403)
        self.assertEqual(self.ask("GET", "/api/status", Host=f"evil.example:{self.port}")[0], 403)
        self.assertEqual(self.ask("POST", "/api/stop", X_GoLive="")[0], 403)
        self.assertEqual(self.ask("POST", "/api/stop", Origin="http://evil.example")[0], 403)
        self.assertEqual(self.ask("POST", "/api/stop", Origin="null")[0], 403)
        self.assertEqual(self.ask("POST", "/api/stop", Origin=f"http://127.0.0.1:{self.port}")[0], 200)

    # Remote control

    def pair(self, **form):
        """Pairs a device and returns its cookie."""
        self.post("/api/remote/start")
        code = self.status()["remote"]["code"]
        self.assertEqual(self.ask("POST", "/pair", dict(form, code=code), host=lan_address(), X_GoLive="")[0], 303)
        return self.last.getheader("Set-Cookie").split(";")[0]

    def test_remote_control_is_off_until_paired(self):
        lan = lan_address()
        code, page = self.ask("GET", "/", host=lan)
        self.assertEqual(code, 403)
        self.assertIn("Remote control is off", page)
        self.assertEqual(self.ask("POST", "/pair", {"code": ""}, host=lan)[0], 403)
        self.post("/api/remote/start")
        r = self.status()["remote"]
        self.assertEqual((r["here"], r["paired"], r["url"]), (False, 0, f"http://{lan}:{self.port}"))
        self.assertRegex(r["code"], r"\A[a-z2-7]{8}\Z")
        code, page = self.ask("GET", "/", host=lan)
        self.assertEqual(code, 200)
        self.assertIn('name="code"', page)
        self.assertNotIn(r["code"], page)
        self.assertEqual(self.ask("GET", "/", host=lan, Host=f"evil.example:{self.port}")[0], 403)
        self.assertEqual(self.ask("GET", "/api/status", host=lan)[0], 403)
        code, page = self.ask("POST", "/pair", {"code": "wrong"}, host=lan, X_GoLive="")
        self.assertEqual(code, 400)
        self.assertIn('role="alert"', page)
        typed = r["code"][:4].upper() + " " + r["code"][4:]
        self.assertEqual(self.ask("POST", "/pair", {"code": typed}, host=lan, X_GoLive="")[0], 303)
        cookie = self.last.getheader("Set-Cookie")
        self.assertRegex(cookie, r"\Agolive=[a-z2-7]{32}; ")
        self.assertTrue("HttpOnly" in cookie and "SameSite=Strict" in cookie)
        self.assertEqual(self.ask("POST", "/pair", {"code": r["code"]}, host=lan, X_GoLive="")[0], 403, "a code works once")
        r = self.status()["remote"]
        self.assertEqual((r["code"], r["paired"]), ("", 1))
        self.assertNotIn(cookie[7:39], self.stop())

    def test_paired_device_has_the_controls(self):
        lan, cookie = lan_address(), self.pair()
        remote = lambda method, path, form=None, **h: self.ask(method, path, form, host=lan, **{"Cookie": "other=1; " + cookie, **h})
        self.assertIn("How to stream", remote("GET", "/")[1])
        self.assertEqual(remote("POST", "/api/key", {"platform": "twitch", "key": KEY}, Origin=f"http://{lan}:{self.port}")[0], 200)
        self.assertEqual(remote("POST", "/api/live", {"platform": "twitch"})[0], 200)
        self.post("/api/remote/start")
        code, body = remote("GET", "/api/status")
        s = json.loads(body)
        self.assertEqual((code, s["state"]), (200, "live"))
        self.assertEqual((s["remote"]["here"], s["remote"]["code"], s["remote"]["url"]), (True, "", ""), "only the PS5 shows codes")
        self.assertNotIn("SECRET", body)
        # Not for other web pages, and it can't let more devices in.
        self.assertEqual(remote("POST", "/api/stop", Origin="http://evil.example")[0], 403)
        self.assertEqual(remote("POST", "/api/stop", Origin=f"http://{lan}:8080")[0], 403)
        self.assertEqual(remote("POST", "/api/stop", X_GoLive="")[0], 403)
        self.assertEqual(remote("GET", "/api/status", Host=f"evil.example:{self.port}")[0], 403)
        for path in ("start", "cancel", "stop"):
            self.assertEqual(remote("POST", "/api/remote/" + path)[0], 403)
        for fake in ("golive=", "golive", "golive=" + "a" * 32, cookie[:-1], cookie + "a", "x" + cookie):
            self.assertEqual(remote("GET", "/api/status", Cookie=fake)[0], 403, fake)
        # Cancelling a code keeps paired devices. Disconnecting ends them all.
        self.post("/api/remote/cancel")
        self.assertEqual(remote("GET", "/api/status")[0], 200)
        self.post("/api/remote/stop")
        self.assertEqual(remote("GET", "/api/status")[0], 403)
        self.assertEqual(self.status()["remote"]["paired"], 0)

    def test_pairing_codes_end(self):
        lan = lan_address()
        used = lambda code: self.ask("POST", "/pair", {"code": code}, host=lan, X_GoLive="")[0]
        self.post("/api/remote/start")
        code = self.status()["remote"]["code"]
        self.assertEqual([used("aaaaaaaa") for _ in range(5)], [400] * 4 + [403], "five tries")
        self.assertEqual(used(code), 403)
        self.assertEqual(self.status()["remote"]["code"], "")
        for end in ("cancel", "stop"):
            self.post("/api/remote/start")
            code = self.status()["remote"]["code"]
            self.post("/api/remote/" + end)
            self.assertEqual(used(code), 403)
        cookie = self.pair()
        self.stop()
        self.start(GOLIVE_TEST_CODE_SECONDS="1")
        self.assertEqual(self.ask("GET", "/api/status", host=lan, Cookie=cookie)[0], 403, "a restart forgets devices that aren't remembered")
        self.post("/api/remote/start")
        code = self.status()["remote"]["code"]
        time.sleep(1.2)
        self.assertEqual((used(code), self.status()["remote"]["code"]), (403, ""))

    def test_only_the_newest_devices_stay_paired(self):
        cookies = [self.pair() for _ in range(5)]
        self.assertEqual([self.ask("GET", "/api/status", host=lan_address(), Cookie=c)[0] for c in cookies], [403] + [200] * 4)

    def pairs(self, cookies):
        return [self.ask("GET", "/api/status", host=lan_address(), Cookie=c)[0] == 200 for c in cookies]

    def test_remembered_devices(self):
        self.post("/api/remote/start")
        page = self.ask("GET", "/", host=lan_address())[1]
        self.assertRegex(page, r'name="remember"[^>]* checked>')
        page = self.ask("POST", "/pair", {"code": "wrong"}, host=lan_address(), X_GoLive="")[1]
        self.assertRegex(page, r'name="remember"[^>]*value="1">', "a mistyped code keeps the choice")
        mine = self.pair(remember=1)
        self.assertIn("Max-Age=34560000", self.last.getheader("Set-Cookie"))
        guest = self.pair()
        self.assertNotIn("Max-Age", self.last.getheader("Set-Cookie"))
        self.assertEqual(self.pairs([mine, guest]), [True, True])
        saved = saved_text(self.dir)
        self.assertEqual(saved.count("device="), 1)
        self.assertNotIn(mine[7:], saved, "only a hash is kept")
        self.assertIn("device=" + hashlib.sha256(mine[7:].encode()).hexdigest(), saved)
        for _ in range(2):
            self.stop()
            self.start()
            self.assertEqual(self.pairs([mine, guest]), [True, False])
            self.assertEqual(self.status()["remote"]["paired"], 1)
        # The saved hash is no way in.
        self.assertEqual(self.pairs(["golive=" + saved.split("device=")[1][:32]]), [False])
        self.post("/api/remote/stop")
        self.assertNotIn("device=", saved_text(self.dir))
        self.stop()
        self.start()
        self.assertEqual(self.pairs([mine]), [False], "disconnecting lasts")

    def test_disconnecting_when_it_cannot_be_saved(self):
        cookie = self.pair(remember=1)
        os.chmod(self.dir, 0o500)
        try:
            self.assertIn("couldn't save", self.post("/api/remote/stop", 500))
            self.assertEqual(self.pairs([cookie]), [False], "off at once all the same")
        finally:
            os.chmod(self.dir, 0o700)

    def test_remembered_devices_are_replaced_and_forgotten(self):
        cookies = [self.pair(remember=1) for _ in range(5)]
        self.assertEqual(self.pairs(cookies), [False] + [True] * 4)
        self.pair()  # a guest takes the oldest one's place, for good
        self.stop()
        self.start()
        self.assertEqual(self.pairs(cookies), [False, False] + [True] * 3)
        self.stop()
        self.start(GOLIVE_TEST_DAYS="80")
        self.assertEqual(self.pairs(cookies[4:]), [True])  # used, so its 90 days start again
        self.stop()
        self.start(GOLIVE_TEST_DAYS="100")
        self.assertEqual(self.pairs(cookies), [False] * 4 + [True])
        self.assertEqual(saved_text(self.dir).count("device="), 1)
        self.stop()
        self.start(GOLIVE_TEST_DAYS="-20000")
        self.assertEqual(self.pairs(cookies[4:]), [True], "a console with the wrong date keeps them")

    def raw(self, data, wait=0):
        with socket.create_connection(("127.0.0.1", self.port), timeout=10) as s:
            s.sendall(data)
            time.sleep(wait)
            out = b""
            while (d := s.recv(4096)):
                out += d
            return out

    def test_broken_requests(self):
        host = b"Host: 127.0.0.1:%d\r\n" % self.port
        self.assertIn(b" 413 ", self.raw(b"POST /api/stop HTTP/1.1\r\nX-GoLive: 1\r\n" + host + b"Content-Length: 8193\r\n\r\n"))
        try:
            self.assertIn(b" 413 ", self.raw(b"GET / HTTP/1.1\r\nA: " + b"a" * 9000))
        except ConnectionResetError:
            pass  # refused before all of it was read
        for bad in (b"\r\n\r\n", b"GET\r\n\r\n", b"GET / HTTP/1.1\r\nContent-Length: -5\r\n" + host + b"\r\n"):
            self.assertIn(b" 400 ", self.raw(bad))
        self.assertIn(b" 405 ", self.raw(b"DELETE / HTTP/1.1\r\n" + host + b"\r\n"))
        self.assertEqual(self.ask("GET", "/nope")[0], 404)
        self.assertEqual(self.ask("GET", "/k/" + "a" * 32)[0], 404)
        for form in ({}, {"platform": "myspace"}, {"platform": "twitch\0"}):
            self.assertEqual(self.ask("POST", "/api/live", form)[0], 400)

    def test_slow_requests_end_and_do_not_block_others(self):
        t = time.time()
        with socket.create_connection(("127.0.0.1", self.port)) as s:
            s.sendall(b"GET / HT")
            self.status()
            self.assertLess(time.time() - t, 2)
            s.settimeout(10)
            self.assertEqual(s.recv(100), b"")
        self.assertTrue(4 < time.time() - t < 7)

    def test_second_copy_notices_the_first(self):
        r = subprocess.run([str(CLI), str(self.port), self.dir], capture_output=True, text=True, timeout=5)
        self.assertEqual((r.returncode, r.stdout), (3, "busy\n"))

    def test_page_loads_nothing_from_elsewhere(self):
        _, page = self.ask("GET", "/")
        self.assertIn("default-src 'none'", self.last.getheader("Content-Security-Policy"))
        self.assertEqual(self.last.getheader("Cache-Control"), "no-store")
        self.assertFalse(re.search(r"https?://\w", page))

    # Keys and settings

    def test_enter_key_go_live_stop(self):
        s = self.status()
        self.assertEqual((s["state"], s["accounts"]["twitch"]["kind"], s["height"], s["privacy"]), ("idle", "", 1080, 0))
        self.post("/api/live", 409, platform="twitch")
        self.post("/api/key", 400, platform="twitch", key="has space")
        self.post("/api/key", 400, platform="kick", key="k", url="rtmp://plain/app")
        self.post("/api/key", platform="twitch", key=KEY + "\n")
        self.post("/api/settings", height=720, privacy=2, kids=1, twitch=3000, kick=99999)
        s = self.status()
        self.assertEqual((s["height"], s["privacy"], s["kids"]), (720, 2, True))
        self.assertEqual((s["accounts"]["twitch"]["kind"], s["accounts"]["twitch"]["kbps"], s["accounts"]["kick"]["kbps"]),
                         ("key", 3000, 8000))
        self.post("/api/live", platform="twitch")
        s = self.status()
        self.assertEqual((s["state"], s["platform"], s["seconds"], s["dropped"]), ("live", "twitch", 61, 7))
        self.post("/api/live", 409, platform="twitch")
        self.post("/api/disconnect", 409, platform="twitch")
        self.post("/api/stop")
        s = self.status()
        self.assertEqual((s["state"], s["message"]), ("failed", 'It "broke"'))
        self.post("/api/disconnect", platform="twitch")
        self.assertEqual(self.status()["accounts"]["twitch"]["kind"], "")
        self.assertIn("start twitch 720 3000", self.stop())
        saved = saved_text(self.dir)
        self.assertNotIn(KEY, saved)
        self.assertIn("twitch.kbps=3000", saved)

    def test_effects_switches(self):
        effects = lambda: {k: v["state"] for k, v in self.status()["effects"].items()}
        self.assertEqual(effects(), {"overlay": "off", "webcam": "off", "mic": "off"})
        self.post("/api/settings", webcam=1)
        self.assertEqual(effects(), {"overlay": "off", "webcam": "working", "mic": "off"})
        self.post("/api/key", platform="twitch", key=KEY)
        self.post("/api/live", platform="twitch")
        self.post("/api/settings", overlay=1, mic=1)  # also while live
        self.assertEqual(effects(), {"overlay": "waiting", "webcam": "working", "mic": "problem"})
        self.assertEqual(self.status()["effects"]["mic"]["text"], 'It "broke"')
        self.post("/api/settings", webcam=0)
        self.post("/api/settings", height=720)
        self.assertIn("effects 1 0 1", self.stop())
        self.start()
        self.assertEqual(effects(), {"overlay": "waiting", "webcam": "off", "mic": "problem"}, "kept after a restart")

    def test_frame_color_and_webcam_place(self):
        look = lambda: self.status()["look"]
        first = {"corner": 2, "size": 2, "color": "ffb547"}
        self.assertEqual(look(), first)
        for bad in ({"corner": 4}, {"corner": -1}, {"size": 3}, {"color": "red"}, {"color": "12345g"}, {"color": "1234567"}):
            self.post("/api/settings", **bad)
            self.assertEqual(look(), first, bad)
        self.post("/api/settings", corner=1, size=0, color="3D7BFF")
        want = {"corner": 1, "size": 0, "color": "3d7bff"}
        self.assertEqual(look(), want)
        self.assertIn("at 1 size 0 color 3d7bff", self.stop())
        self.start()
        self.assertEqual(look(), want, "kept after a restart")

    def test_quit(self):
        self.post("/api/settings", webcam=1, overlay=1)
        self.post("/api/key", platform="twitch", key=KEY)
        self.post("/api/live", platform="twitch")
        self.post("/api/quit")
        self.assertEqual(self.status()["state"], "failed", "the stream was stopped")
        self.post("/api/live", 409, platform="twitch")
        self.post("/api/settings", mic=1)
        self.output = self.app.communicate(timeout=5)[0]
        self.assertEqual(self.app.returncode, 0)
        self.assertEqual([l[:13] for l in self.output.splitlines() if l.startswith("effects")][-1], "effects 0 0 0", "and stays off")
        self.start()
        self.assertEqual({k: v["state"] != "off" for k, v in self.status()["effects"].items()}, {"overlay": True, "webcam": True, "mic": True}, "as they were set")

    def test_saved_key_survives_a_restart(self):
        self.post("/api/key", platform="kick", key=KEY, url="rtmps://live.example")
        self.stop()
        self.start()
        self.assertEqual(self.status()["accounts"]["kick"]["kind"], "key")
        self.assertIn("kick.url=rtmps://live.example/app\n", saved_text(self.dir))

    # Phone page

    def phone(self, platform="kick", way="phone"):
        self.post("/api/login", platform=platform, way=way)
        login = self.status()["login"]
        self.assertEqual((login["kind"], login["state"], login["platform"]), (way, "waiting", platform))
        url = urlsplit(login["url"])
        self.assertEqual((url.hostname, url.port), (lan_address(), self.port))
        self.assertRegex(url.path, r"\A/k/[0-9a-z]{32}\Z")
        return url.path

    def test_phone_page(self):
        path = self.phone()
        lan = lan_address()
        self.assertIn("<svg", self.ask("GET", "/qr.svg")[1])
        code, page = self.ask("GET", path, host=lan)
        self.assertEqual(code, 200)
        self.assertIn("Kick", page)
        self.assertIn("Wi-Fi", page)
        self.assertIn('name="url"', page)
        self.assertNotIn("{{", page)
        code, page = self.ask("POST", path, {"key": "k k", "url": "rtmps://live.example/app"}, host=lan, X_GoLive="")
        self.assertEqual(code, 400)
        self.assertIn('role="alert"', page)
        code, page = self.ask("POST", path, {"key": KEY, "url": "rtmps://live.example/app"}, host=lan, X_GoLive="")
        self.assertEqual(code, 200)
        self.assertNotIn(KEY, page)
        s = self.status()
        self.assertEqual((s["login"]["state"], s["accounts"]["kick"]["kind"]), ("done", "key"))
        for method in ("GET", "POST"):
            self.assertEqual(self.ask(method, path, {"key": "other", "url": "rtmps://x/app"}, host=lan)[0], 404)
        # Disconnect clears that result, or the next Scan QR would look finished already,
        # and removes every copy of the key.
        open(self.dir + "/settings.bad", "w").write("kick.key=" + KEY)
        self.post("/api/disconnect", platform="kick")
        self.assertEqual(self.status()["login"]["state"], "none")
        self.assertFalse(os.path.exists(self.dir + "/settings.bad"))
        other = self.phone()
        self.assertNotEqual(path, other)
        self.assertEqual(self.ask("GET", path)[0], 404)
        self.post("/api/login/cancel")
        self.assertEqual(self.ask("GET", other)[0], 404)

    def test_phone_page_knows_the_other_addresses(self):
        for platform, url in (("twitch", "rtmps://ingest.global-contribute.live-video.net/app"),
                              ("youtube", "rtmps://a.rtmps.youtube.com:443/live2")):
            path = self.phone(platform)
            self.assertNotIn('name="url"', self.ask("GET", path)[1])
            self.assertEqual(self.ask("POST", path, {"key": KEY})[0], 200)
            self.assertIn(f"{platform}.url={url}\n", saved_text(self.dir))

    def test_phone_page_expires(self):
        self.stop()
        self.start(GOLIVE_TEST_CODE_SECONDS="1")
        path = self.phone()
        time.sleep(2.1)
        self.assertEqual(self.ask("GET", path)[0], 404)
        self.assertEqual(self.ask("POST", path, {"key": KEY, "url": "rtmps://x/app"})[0], 404)
        self.assertEqual(self.status()["login"]["state"], "expired")

    # Account login

    def app_ids(self, platform):
        self.post("/api/app", platform=platform, id=platform + "-ID-SECRET", secret="" if platform == "twitch" else "GOOGLE-SECRET")

    def test_everyone_enters_their_own_app_ids(self):
        accounts = lambda: self.status()["accounts"]
        self.assertFalse(accounts()["twitch"]["login"] or accounts()["youtube"]["login"])
        self.post("/api/login", 400, platform="twitch", way="account")
        for bad in ({"platform": "twitch", "id": ""}, {"platform": "twitch", "id": "a b"}, {"platform": "kick", "id": "x"},
                    {"platform": "youtube", "id": "x"}, {"platform": "youtube", "id": "x", "secret": ""}):
            self.post("/api/app", 400, **bad)
        self.app_ids("twitch")
        self.app_ids("youtube")
        self.assertTrue(accounts()["twitch"]["login"] and accounts()["youtube"]["login"])
        raw = open(self.dir + "/settings", "rb").read()
        self.assertFalse(b"SECRET" in raw or b"youtube" in raw)
        self.assertIn("youtube.app_secret=GOOGLE-SECRET\n", saved_text(self.dir))
        self.stop()
        self.start()
        self.assertTrue(accounts()["youtube"]["login"])
        self.post("/api/app/remove", platform="youtube")
        self.assertFalse(accounts()["youtube"]["login"])
        self.assertNotIn("GOOGLE-SECRET", saved_text(self.dir))
        self.assertNotIn("SECRET", self.stop())

    def test_app_ids_from_a_phone(self):
        self.post("/api/login", 400, platform="kick", way="app")
        path = self.phone("youtube", "app")
        page = self.ask("GET", path)[1]
        self.assertTrue('name="id"' in page and 'name="secret"' in page and "console.cloud.google.com" in page)
        self.assertEqual(self.ask("POST", path, {"id": "x"})[0], 400)
        code, page = self.ask("POST", path, {"id": "ID-SECRET", "secret": "GOOGLE-SECRET"}, host=lan_address(), X_GoLive="")
        self.assertEqual(code, 200)
        self.assertNotIn("SECRET", page)
        s = self.status()
        self.assertEqual((s["login"]["state"], s["accounts"]["youtube"]["login"], s["accounts"]["youtube"]["kind"]), ("done", True, ""))
        self.assertEqual(self.ask("GET", path)[0], 404)
        self.assertNotIn('name="secret"', self.ask("GET", self.phone("twitch", "app"))[1])

    def test_account_login(self):
        self.app_ids("twitch")
        self.post("/api/login", platform="twitch", way="account")
        for _ in range(100):
            login = self.status()["login"]
            if login["state"] == "waiting" and login["code"]:
                break
            time.sleep(0.02)
        self.assertEqual((login["code"], login["url"]), ("WXYZ-1234", "https://www.twitch.tv/activate"))
        self.assertIn("<svg", self.ask("GET", "/qr.svg")[1])
        for _ in range(100):
            if self.status()["login"]["state"] == "done":
                break
            time.sleep(0.05)
        a = self.status()["accounts"]["twitch"]
        self.assertEqual((a["kind"], a["name"], a["login"]), ("account", "Sam <b>", True))
        # Its logins only work with the app they were made with.
        self.post("/api/app", 409, platform="twitch", id="other")
        self.post("/api/app/remove", 409, platform="twitch")
        # Tokens the session renews are kept.
        self.post("/api/live", platform="twitch")
        self.assertIn("twitch.refresh=refresh-SECRET-2\n", saved_text(self.dir))
        self.post("/api/stop")
        self.post("/api/disconnect", platform="twitch")
        time.sleep(0.3)
        self.assertIn("revoke twitch ok", self.stop())
        self.assertNotIn("refresh-SECRET", saved_text(self.dir))
        self.assertTrue("twitch.app_id=twitch-ID-SECRET" in saved_text(self.dir), "disconnecting keeps the app ID")

    def test_account_login_that_cannot_start(self):
        self.app_ids("youtube")
        self.post("/api/login", platform="youtube", way="account")
        for _ in range(100):
            login = self.status()["login"]
            if login["state"] == "failed":
                break
            time.sleep(0.02)
        self.assertEqual(login["state"], "failed")
        self.post("/api/login", 400, platform="kick", way="account")

    # Secrets

    def test_nothing_gives_a_secret_away(self):
        self.post("/api/key", platform="twitch", key=KEY)
        self.post("/api/key", platform="kick", key=KEY, url="rtmps://hidden.example/app")
        self.app_ids("youtube")
        self.post("/api/live", platform="kick")
        replies = [self.ask("GET", p)[1] for p in ("/", "/api/status", "/nope")]
        path = self.phone("twitch")
        replies += [self.ask("GET", path)[1], self.ask("GET", "/api/status")[1]]
        log = self.stop()
        for text in replies + [log]:
            self.assertNotIn(KEY, text)
            self.assertNotIn("SECRET", text)
            self.assertNotIn("hidden.example", text)
        self.assertNotIn("PlayStation", log)
        self.assertNotIn(path[3:], log)


if __name__ == "__main__":
    unittest.main()
