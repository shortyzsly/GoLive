"""The whole main process on this Mac, with a stand-in loader, capture process and platform."""
import http.client
import json
import os
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest
from urllib.parse import urlencode, urlsplit

from tests.servers import CERTS, ROOT, TlsServer, client_env, clip, free_port, relay

APP = ROOT / "build/host/golive"
KEY = "live_E2E-SECRET"
LINK_PORT = 19472  # as built by the Makefile
VIDEO_CONFIG, AUDIO_CONFIG, VIDEO, AUDIO = 3, 4, 5, 6


def flv_messages(path):
    """(link message type, keyframe, dts ms, pts ms, data) for each packet in an FLV file."""
    data, at = path.read_bytes(), 13
    while at + 11 <= len(data):
        kind, size = data[at], int.from_bytes(data[at + 1:at + 4], "big")
        ts = int.from_bytes(data[at + 4:at + 7], "big") | data[at + 7] << 24
        body = data[at + 11:at + 11 + size]
        at += size + 15
        if kind == 9 and body[1] < 2:
            shift = int.from_bytes(body[2:5], "big", signed=True)
            yield (VIDEO if body[1] else VIDEO_CONFIG, body[0] >> 4 == 1, ts, ts + shift, body[5:])
        elif kind == 8:
            yield (AUDIO if body[1] else AUDIO_CONFIG, False, ts, ts, body[2:])


class Console:
    """The ELF loader, starting a stand-in capture process for each ELF it gets."""

    def __init__(self):
        self.messages = list(flv_messages(clip()))
        self.elves, self.starts, self.links = [], [], []
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        threading.Thread(target=self.load, daemon=True).start()

    def load(self):
        while True:
            try:
                conn, _ = self.listener.accept()
            except OSError:
                return
            with conn:
                elf = b""
                while (d := conn.recv(65536)):
                    elf += d
            self.elves.append(elf)
            threading.Thread(target=self.capture, daemon=True).start()

    def capture(self):
        s = socket.create_connection(("127.0.0.1", LINK_PORT))
        self.links.append(s)
        self.starts.append(struct.unpack("=II", s.recv(24 + 8, socket.MSG_WAITALL)[24:]))
        began, boot = time.time(), 5_000_000 * len(self.links)  # every process has its own clock
        try:
            for kind, key, dts, pts, data in self.messages:
                time.sleep(max(0, began + dts / 1000 - time.time()))
                s.sendall(struct.pack("=BB2xIQQ", kind, key, len(data),
                                      boot + pts * 1000, boot + dts * 1000) + data)
        except OSError:
            pass

    def close(self):
        self.listener.close()
        for s in self.links:
            s.close()


class EndToEnd(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        for d in ("app", "appmeta"):
            os.mkdir(f"{self.dir}/{d}")
        self.console = Console()
        self.addCleanup(self.console.close)
        self.web = free_port()

    def env(self, server=None):
        return client_env(server, GOLIVE_TEST_ROOT=self.dir, GOLIVE_TEST_WEB=str(self.web),
                          GOLIVE_TEST_LOADER=str(self.console.port))

    def launch(self, server=None):
        self.log = open(f"{self.dir}/log", "w+")
        app = subprocess.Popen([str(APP)], stdout=self.log, stderr=subprocess.STDOUT, env=self.env(server))

        def stop():
            app.kill()
            app.wait()
            self.log.close()
        self.addCleanup(stop)
        self.until(lambda: "ready" in self.said(), 30)
        return app

    def said(self):
        with open(f"{self.dir}/log") as f:
            return f.read()

    def until(self, true, seconds=10):
        end = time.time() + seconds
        while not true():
            self.assertLess(time.time(), end, self.said())
            time.sleep(0.02)

    def ask(self, method, path, **form):
        c = http.client.HTTPConnection("127.0.0.1", self.web, timeout=10)
        c.request(method, path, urlencode(form) if form else None, {"X-GoLive": "1"})
        r = c.getresponse()
        body = r.read().decode()
        c.close()
        self.assertEqual(r.status, 200, body)
        return body

    def state(self):
        return json.loads(self.ask("GET", "/api/status"))["state"]

    def test_effects_helper(self):
        self.launch()
        effects = lambda: json.loads(self.ask("GET", "/api/status"))["effects"]
        self.ask("POST", "/api/settings", overlay=1)
        time.sleep(1)
        self.assertEqual(self.console.elves, [], "a frame alone needs nothing extra")
        self.assertEqual(effects()["overlay"], {"state": "waiting", "text": "Shows when the webcam is on."})
        self.ask("POST", "/api/settings", overlay=0)
        self.ask("POST", "/api/settings", webcam=1)
        self.until(lambda: len(self.console.elves) == 1)
        self.assertEqual(self.console.elves[0], (ROOT / "build/helper.elf").read_bytes())
        self.assertEqual(effects()["webcam"], {"state": "waiting", "text": "Getting ready."})
        helper = socket.create_connection(("127.0.0.1", 19492))
        self.addCleanup(helper.close)
        self.assertEqual(helper.recv(20, socket.MSG_WAITALL), struct.pack("<3I3B", 0x33584647, 1, 8, 0, 1, 0) + bytes([2, 2, 255, 181, 71]))
        text = b"No webcam was found.".ljust(120, b"\0")
        helper.sendall(struct.pack("<3I3B", 0x33584647, 2, 363, 0, 3, 0) + bytes(120) + text + bytes(120))
        self.until(lambda: effects()["webcam"] == {"state": "problem", "text": "No webcam was found."})
        self.ask("POST", "/api/settings", webcam=0, mic=1)
        self.assertEqual(helper.recv(20, socket.MSG_WAITALL)[12:15], bytes([0, 0, 1]))
        self.assertEqual(effects()["webcam"], {"state": "off", "text": ""})
        helper.close()
        self.until(lambda: len(self.console.elves) == 2, 15)  # started again

    def second(self):
        return subprocess.run([str(APP)], env=self.env(), capture_output=True, text=True, timeout=20)

    def test_started_twice(self):
        self.launch()
        r = self.second()
        self.assertEqual(r.returncode, 1)
        self.assertIn("already running", r.stdout)

    def test_a_stuck_copy_is_explained(self):
        with socket.create_server(("0.0.0.0", self.web)):  # has the port, never answers
            r = self.second()
        self.assertEqual(r.returncode, 1)
        self.assertIn("stuck", r.stdout)
        self.assertNotIn("browser:", r.stdout)

    def test_quit_then_start_again(self):
        for _ in range(3):
            app = self.launch()
            self.ask("POST", "/api/quit")
            self.assertEqual(app.wait(10), 0)

    def test_quit(self):
        app = self.launch()
        self.ask("POST", "/api/settings", webcam=1)
        self.until(lambda: len(self.console.elves) == 1)
        helper = socket.create_connection(("127.0.0.1", 19492))
        self.addCleanup(helper.close)
        self.assertEqual(helper.recv(20, socket.MSG_WAITALL)[12:15], bytes([0, 1, 0]))
        self.ask("POST", "/api/quit")
        self.assertEqual(helper.recv(20, socket.MSG_WAITALL)[12:15], bytes([0, 0, 0]), "the webcam goes off first")
        self.assertEqual(helper.recv(1), b"", "then the helper is let go")
        self.assertEqual(app.wait(10), 0)
        self.assertIn("GoLive has quit", self.said())

    def test_quit_while_live(self):
        port, out = free_port(), f"{self.dir}/out.flv"
        ffmpeg = subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-listen", "1", "-i", f"rtmp://127.0.0.1:{port}/app/{KEY}", "-c", "copy", out], stderr=subprocess.DEVNULL)
        self.addCleanup(ffmpeg.kill)
        with TlsServer(lambda conn: relay(conn, port)) as server:
            app = self.launch(server)
            self.ask("POST", "/api/key", platform="twitch", key=KEY)
            self.ask("POST", "/api/live", platform="twitch")
            self.until(lambda: self.state() == "live")
            time.sleep(2)
            self.ask("POST", "/api/quit")
            self.assertEqual(app.wait(25), 0)
            self.assertEqual(ffmpeg.wait(10), 0, "the platform saw a proper end")
        self.assertGreater(os.path.getsize(out), 10000)
        self.assertNotIn(KEY, self.said())

    def test_stream_survives_a_capture_restart(self):
        port, out, connections = free_port(), f"{self.dir}/out.flv", []
        ffmpeg = subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-listen", "1", "-i",
                                   f"rtmp://127.0.0.1:{port}/app/{KEY}", "-c", "copy", out],
                                  stderr=subprocess.DEVNULL)
        self.addCleanup(ffmpeg.kill)

        def platform(conn):
            connections.append(1)
            relay(conn, port)

        with TlsServer(platform) as server:
            self.launch(server)
            self.assertTrue(os.path.exists(f"{self.dir}/app/FAKE09470/sce_sys/param.json"))
            self.ask("POST", "/api/login", platform="twitch", way="phone")
            login = json.loads(self.ask("GET", "/api/status"))["login"]
            self.ask("POST", urlsplit(login["url"]).path, key=KEY)
            self.ask("POST", "/api/live", platform="twitch")
            self.until(lambda: self.state() == "live")
            time.sleep(3)
            self.console.links[0].shutdown(socket.SHUT_RDWR)
            self.until(lambda: len(self.console.starts) == 2 and self.state() == "live")
            time.sleep(3)
            self.ask("POST", "/api/stop")
            self.until(lambda: self.state() == "idle")
            ffmpeg.wait(20)
        self.assertEqual(len(connections), 1)
        self.assertEqual(self.console.starts, [(1080, 6000)] * 2)
        self.assertEqual(self.console.elves, [(ROOT / "build/capture.elf").read_bytes()] * 2)
        packets = json.loads(subprocess.check_output(["ffprobe", "-v", "error", "-show_entries", "packet=codec_type,dts_time",
                                                      "-of", "json", out]))["packets"]
        for kind in ("video", "audio"):
            times = [float(p["dts_time"]) for p in packets if p["codec_type"] == kind]
            self.assertEqual(times, sorted(times))
            self.assertGreater(times[-1] - times[0], 5)
            self.assertEqual(len(times), len(set(times)), "two packets share a time")
        decode = subprocess.run(["ffmpeg", "-v", "error", "-xerror", "-i", out, "-fps_mode", "passthrough",
                                 "-enc_time_base:v", "1:1000",  # or ffmpeg rounds two frames to one time
                                 "-f", "null", "-"], capture_output=True, text=True)
        self.assertEqual((decode.returncode, decode.stderr), (0, ""))
        self.until(lambda: "notify: The stream has ended" in self.said())
        log = self.said()
        self.assertIn("notify: Live on Twitch", log)
        self.assertNotIn(KEY, log)
        self.assertNotIn(urlsplit(login["url"]).path[3:], log)

    def test_no_loader(self):
        self.launch()
        self.console.listener.close()
        self.ask("POST", "/api/key", platform="twitch", key=KEY)
        self.ask("POST", "/api/live", platform="twitch")
        self.until(lambda: self.state() == "failed")
        self.until(lambda: "notify: GoLive couldn't reach the ELF loader" in self.said())

    def test_second_copy_leaves_the_first_alone(self):
        first = self.launch()
        second = subprocess.run([str(APP)], env=self.env(), capture_output=True, text=True, timeout=10)
        self.assertTrue(second.stdout.startswith("notify: GoLive is starting"))
        self.assertIn("notify: GoLive is already running", second.stdout)
        page = "browser: http://127.0.0.1:9470"
        self.assertIn(page, self.said())
        self.assertIn(page, second.stdout)
        self.assertIsNone(first.poll())
        self.assertEqual(self.state(), "idle")


if __name__ == "__main__":
    unittest.main()
