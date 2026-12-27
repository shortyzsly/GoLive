"""The webcam driver and its page, against a pretend USB camera."""
import http.client
import json
import os
import pathlib
import socket
import subprocess
import tempfile
import time
import unittest

APP = pathlib.Path("build/host/webcam").resolve()


def ffmpeg(*args, data=None):
    return subprocess.run(["ffmpeg", "-v", "error", *args], input=data, capture_output=True, check=True).stdout


def pixels(picture, size=(96, 54)):
    out = ffmpeg("-i", "-", "-vf", f"scale={size[0]}:{size[1]}", "-f", "rawvideo", "-pix_fmt", "rgb24", "-", data=picture)
    assert len(out) == size[0] * size[1] * 3
    return out


class Webcam(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        source = ["-f", "lavfi", "-i", "testsrc=s=960x540", "-frames:v", "1"]
        cls.jpeg = ffmpeg(*source, "-pix_fmt", "yuvj422p", "-huffman", "default", "-q:v", "3", "-f", "mjpeg", "-")
        cls.yuy2 = ffmpeg("-f", "lavfi", "-i", "testsrc=s=640x360", "-frames:v", "1", "-pix_fmt", "yuyv422", "-f", "rawvideo", "-")

    @staticmethod
    def without_tables(jpeg):
        at, out = 2, jpeg[:2]
        while jpeg[at + 1] != 0xDA:
            n = 2 + int.from_bytes(jpeg[at + 2:at + 4], "big")
            if jpeg[at + 1] != 0xC4:
                out += jpeg[at:at + n]
            at += n
        return out + jpeg[at:]

    def start(self, fake="", frame=None, idle=60):
        path = pathlib.Path(self.tmp.name) / f"{self.id()}.bin"
        path.write_bytes(self.jpeg if frame is None else frame)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        self.app = subprocess.Popen([APP, str(self.port)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                    env=dict(os.environ, FAKE=fake, FAKE_FRAME=str(path), WEBCAM_TEST_IDLE=str(idle)))
        self.addCleanup(lambda: (self.app.kill(), self.app.communicate()) if self.app.returncode is None else None)
        for _ in range(100):
            try:
                return self.status()
            except ConnectionError:
                time.sleep(0.05)
        self.fail("did not start")

    def ask(self, method, path, **headers):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        c.request(method, path, headers=headers or ({"X-GoLive": "1"} if method == "POST" else {}))
        r = c.getresponse()
        body = r.read()
        c.close()
        return r.status, body

    def status(self):
        return json.loads(self.ask("GET", "/status")[1])

    def until(self, test, seconds=8):
        end = time.time() + seconds
        while time.time() < end:
            s = self.status()
            if test(s):
                return s
            time.sleep(0.05)
        self.fail(s)

    def finish(self):
        self.assertEqual(self.ask("POST", "/finish")[0], 200)
        out = self.app.communicate(timeout=10)[0]
        self.assertEqual(self.app.returncode, 0, out)
        self.assertIn("left open 0 claimed 0 setting 0 waiting 0", out)
        self.assertIn("The webcam is off", out)
        return out

    def close_to(self, a, b, limit):
        a, b = pixels(a), pixels(b)
        self.assertLess(sum(abs(x - y) for x, y in zip(a, b)) / len(a), limit)

    def test_live_picture(self):
        for fake, transfer in (("", "32 x 3072"), ("old", "32 x 3072"), ("usb3", "16 x 16384"), ("bulk", "0 x 20000"), ("few", "8 x 3072"), ("noend", "32 x 3072")):
            with self.subTest(fake=fake):
                self.start(fake)
                s = self.until(lambda s: s["pictures"] > 5)
                self.assertEqual((s["width"], s["height"], s["kind"], s["errors"]), (960, 540, "MJPEG", 0))
                self.assertEqual(s["devices"], [{"camera": False, "microphone": 1, "name": "Mixer"},
                                                {"camera": True, "microphone": 0, "name": "Pretend Webcam <1>"}])
                code, picture = self.ask("GET", "/picture?1")
                self.assertEqual((code, picture), (200, self.jpeg), "every byte arrives")
                out = self.finish()
                self.assertIn("commit format 1 frame 2 interval 333333\n", out)
                self.assertIn("transfer " + transfer, out)

    def test_pictures_without_tables_are_completed(self):
        bare = self.without_tables(self.jpeg)
        self.assertLess(len(bare), len(self.jpeg) - 400)
        self.start(frame=bare)
        self.until(lambda s: s["pictures"] > 2)
        picture = self.ask("GET", "/picture")[1]
        self.assertEqual(len(picture), len(bare) + 420)
        self.assertEqual(pixels(picture), pixels(self.jpeg))

    def test_uncompressed(self):
        self.start("uncompressed", self.yuy2)
        s = self.until(lambda s: s["pictures"] > 2)
        self.assertEqual((s["width"], s["height"], s["kind"]), (640, 360, "YUY2"), "what USB 2 can carry")
        picture = self.ask("GET", "/picture")[1]
        self.assertEqual(picture[:2], b"BM")
        self.close_to(picture, self.jpeg, 6)
        self.finish()

    def test_damaged_pictures_are_dropped(self):
        self.start("errors")
        self.until(lambda s: s["pictures"] > 5 and s["errors"] > 5)
        for _ in range(20):
            picture = self.ask("GET", "/picture")[1]
            self.assertEqual(picture[:2], b"\xff\xd8")
        self.finish()

    def test_problems_are_explained(self):
        for fake, words in (("none", "No webcam was found"), ("garbage", "No webcam was found"), ("busy", "step claim, error 0x80240006"),
                            ("refuse", "step agree, error 0x80240009")):
            with self.subTest(fake=fake):
                s = self.start(fake)
                self.assertIn(words, s["message"])
                self.assertEqual((s["running"], s["pictures"], self.ask("GET", "/picture")[0]), (False, 0, 404))
                self.ask("POST", "/finish")
                out = self.app.communicate(timeout=10)[0]
                self.assertEqual(self.app.returncode, 0, out)
        self.start("silent")
        s = self.until(lambda s: s["empty"] > 100)
        self.assertEqual((s["running"], s["pictures"]), (True, 0))
        self.finish()

    def test_unplug_and_look_again(self):
        self.start("unplug")
        self.until(lambda s: "unplugged" in s["message"])
        self.assertEqual(self.ask("POST", "/scan")[0], 200)
        self.assertEqual(self.ask("POST", "/finish")[0], 200)
        self.assertEqual(self.app.wait(10), 0)

    def test_look_again_restarts_the_picture(self):
        for fake in ("", "bulk", "bulk usb3"):
            with self.subTest(fake=fake):
                self.start(fake)
                for _ in range(5):
                    self.until(lambda s: s["pictures"] > 2)
                    self.assertEqual(self.ask("POST", "/restart")[0], 200)
                s = self.until(lambda s: s["pictures"] > 2)
                self.assertEqual((s["errors"], s["resets"]), (0, 0))
                self.assertIn("resets 0", self.finish())

    def test_look_again_leaves_a_working_picture_alone(self):
        self.start("bulk")
        before = self.until(lambda s: s["pictures"] > 5)["pictures"]
        self.assertEqual(self.ask("POST", "/scan")[0], 200)
        self.assertGreaterEqual(self.status()["pictures"], before)
        self.assertEqual(self.finish().count("commit"), 1)

    def test_a_silent_camera_is_reset(self):
        for fake in ("bulk deaf", "deaf"):
            with self.subTest(fake=fake):
                self.start(fake)
                s = self.until(lambda s: s["pictures"] > 5, 15)
                self.assertEqual(s["resets"], 1)
                self.assertIn("resets 1", self.finish())

    def test_a_dead_camera_is_not_tried_forever(self):
        self.start("bulk dead")
        s = self.until(lambda s: "Unplug" in s["message"], 20)
        self.assertEqual((s["resets"], s["pictures"], s["failure"]), (2, 0, 4))
        self.assertLess(s["errors"], 500)
        time.sleep(1.5)
        self.assertEqual(self.status()["resets"], 2)
        self.finish()

    def test_camera_turns_off_when_nobody_looks(self):
        self.start(idle=1)
        out = self.app.communicate(timeout=6)[0]
        self.assertEqual(self.app.returncode, 0)
        self.assertIn("left open 0 claimed 0 setting 0", out)

    def test_only_the_page_can_use_it(self):
        self.start()
        self.assertEqual(self.ask("GET", "/picture", Host="evil.example")[0], 403)
        self.assertEqual(self.ask("GET", "/", Host=f"evil.example:{self.port}")[0], 403)
        self.assertEqual(self.ask("POST", "/finish", **{"X-Other": "1"})[0], 403)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("192.0.2.1", 9))
            lan = s.getsockname()[0]
        with self.assertRaises(OSError):
            socket.create_connection((lan, self.port), timeout=2)
        self.assertNotIn(b"http://", self.ask("GET", "/")[1])


if __name__ == "__main__":
    unittest.main()
