"""The real helper and renderer, against a pretend webcam and a pretend PS5 interface."""
import json
import os
import pathlib
import socket
import struct
import subprocess
import tempfile
import time
import unittest

HOST = pathlib.Path("build/host").resolve()
MAIN, MIC = 19482, 19484
MAGIC, WANT, REPORT = 0x33584647, 1, 2
OFF, WAITING, WORKING, PROBLEM = range(4)


def ffmpeg(*args, data=None):
    return subprocess.run(["ffmpeg", "-v", "error", *args], input=data, capture_output=True, check=True).stdout


class Effects(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.jpeg = ffmpeg("-f", "lavfi", "-i", "testsrc=s=960x540", "-frames:v", "1", "-pix_fmt", "yuvj422p", "-q:v", "2", "-f", "mjpeg", "-")
        cls.square = ffmpeg("-f", "lavfi", "-i", "testsrc=s=640x480", "-frames:v", "1", "-pix_fmt", "yuvj420p", "-q:v", "2", "-f", "mjpeg", "-")

    def start(self, usb="", interface="", ticks=60, picture=None, game=True, screen=1920):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = pathlib.Path(tmp.name)
        (self.dir / "usb.jpg").write_bytes(picture or self.jpeg)
        (self.dir / "pid").write_text("100")
        if game:
            (self.dir / "game").touch()
        self.env = dict(os.environ, FAKE_DIR=tmp.name, FAKE_FRAME=str(self.dir / "usb.jpg"), FAKE=usb + " " + interface, TICKS=str(ticks), SCREEN=str(screen),
                   FAKE_INTERFACE=str(HOST / "interface"))
        self.launch()

    def launch(self):
        listener = socket.socket()
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind(("127.0.0.1", MAIN))
        listener.listen(1)
        listener.settimeout(10)
        self.helper = subprocess.Popen([HOST / "helper"], env=self.env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.addCleanup(self.stop)
        self.main, _ = listener.accept()
        listener.close()
        self.main.settimeout(10)
        self.report, self.output = None, ""

    def stop(self):
        self.main.close()
        if self.helper.returncode is None:
            try:
                self.output = self.helper.communicate(timeout=15)[0]
            finally:
                self.helper.kill()
        return self.output

    def want(self, overlay=0, webcam=0, mic=0, corner=2, size=2, color="ffb547"):
        self.main.sendall(struct.pack("<3I5B", MAGIC, WANT, 8, overlay, webcam, mic, corner, size) + bytes.fromhex(color))

    def exactly(self, n):
        out = b""
        while len(out) < n:
            got = self.main.recv(n - len(out))
            self.assertTrue(got, "the helper ended")
            out += got
        return out

    def until(self, test, seconds=20):
        end = time.time() + seconds
        while time.time() < end:
            magic, kind, size = struct.unpack("<3I", self.exactly(12))
            self.assertEqual((magic, kind, size), (MAGIC, REPORT, 3 + 360))
            body = self.exactly(size)
            self.report = [(body[i], body[3 + 120 * i:3 + 120 * (i + 1)].split(b"\0")[0].decode()) for i in range(3)]
            if test(self.report):
                return self.report
        self.fail(self.report)

    def screen(self, test=lambda s: True, seconds=8):
        end = time.time() + seconds
        s = None
        while time.time() < end:
            time.sleep(0.25)
            try:
                s = json.loads((self.dir / "screen.json").read_text())
            except FileNotFoundError:
                continue
            if test(s):
                return s
        self.fail(s)

    def ids(self, s):
        return [w["id"] for w in s["widgets"]]

    def boxes(self, s):
        return [(w["x"], w["y"], w["w"], w["h"]) for w in s["widgets"]]

    def color(self, widget):
        self.assertEqual(widget["scale"], 1, "stretched to fill")
        pixels = ffmpeg("-i", widget["uri"][7:], "-f", "rawvideo", "-pix_fmt", "rgba", "-")
        self.assertEqual(pixels, pixels[:4] * 256)
        self.assertEqual(pixels[3], 255)
        return pixels[:3].hex()

    def test_places_sizes_and_colors(self):
        self.start()
        sizes = [(288, 162), (384, 216), (480, 270)]
        self.want(overlay=1, webcam=1)
        self.until(lambda r: r[0][0] == r[1][0] == WORKING)
        for corner in range(4):
            for size, (w, h) in enumerate(sizes):
                x, y = 1880 - w if corner % 2 else 40, 1040 - h if corner >= 2 else 40
                self.want(overlay=1, webcam=1, corner=corner, size=size)
                s = self.screen(lambda s: s["widgets"] and self.boxes(s)[0] == (x, y, w, h))
                self.assertEqual(self.boxes(s)[1:], [(x - 10, y - 10, w + 20, 10), (x - 10, y + h, w + 20, 10), (x - 10, y, 10, h), (x + w, y, 10, h)])
                self.assertTrue(all(0 <= a and 0 <= b and a + c <= 1920 and b + d <= 1080 for a, b, c, d in self.boxes(s)))
        for color in ("3d7bff", "101010", "ffffff", "ffb547"):
            self.want(overlay=1, webcam=1, color=color)
            s = self.screen(lambda s: len(s["widgets"]) == 5 and s["widgets"][1]["uri"].endswith(color + ".png"))
            self.assertEqual({self.color(w) for w in s["widgets"][1:]}, {color})
        self.until(lambda r: r[1][0] == WORKING)
        time.sleep(1)
        self.looks_right((self.dir / "picture").read_bytes())
        s = self.screen()
        self.assertEqual((s["textures"], s["exceptions"]), (2, 0), "nothing piles up")
        self.assertEqual((self.dir / "loads").read_text(), "100\n", "loaded once")

    def looks_right(self, raw):
        self.assertEqual(len(raw), 480 * 270 * 4)
        self.assertEqual(set(raw[3::4]), {255})
        want = ffmpeg("-i", "-", "-vf", "scale=480:270:flags=area", "-f", "rawvideo", "-pix_fmt", "rgba", "-", data=self.jpeg)
        self.assertLess(sum(abs(a - b) for a, b in zip(raw[::7], want[::7])) / len(raw[::7]), 4)

    def test_webcam_inside_its_frame(self):
        for ticks, held in ((60, 2), (120, 4)):
            with self.subTest(ticks=ticks):
                self.start(ticks=ticks)
                self.want(overlay=1, webcam=1)
                self.until(lambda r: r[0][0] == r[1][0] == WORKING)
                s = self.screen(lambda s: len(s["widgets"]) == 5 and s["held"])
                self.assertEqual(self.ids(s)[0], "id_golive_picture", "everything else is drawn over it")
                p = s["widgets"][0]
                self.assertEqual((p["x"], p["y"], p["w"], p["h"], p["scale"]), (40, 770, 480, 270, 1))
                self.assertEqual(self.boxes(s)[1:], [(30, 760, 500, 10), (30, 1040, 500, 10), (30, 770, 10, 270), (520, 770, 10, 270)])
                time.sleep(3)
                s = self.screen()
                self.assertGreaterEqual(s["held"], held - 0.6, s)
                self.assertLessEqual(s["held"], held + 2.5, s)
                self.assertEqual((s["textures"], s["exceptions"]), (2, 0), "updated in place")
                self.looks_right((self.dir / "picture").read_bytes())
                handles = s["handles"]
                time.sleep(1)
                self.assertLessEqual(self.screen()["handles"], handles + 1, "nothing piles up")
                self.stop()

    def test_4k_screen(self):
        self.start(screen=3840)
        self.want(overlay=1, webcam=1)
        s = self.screen(lambda s: len(s["widgets"]) == 5, 20)
        p = next(w for w in s["widgets"] if w["id"] == "id_golive_picture")
        self.assertEqual((p["x"], p["y"], p["w"], p["h"]), (80, 1540, 960, 540))

    def test_second_way_when_the_first_is_missing_or_fails(self):
        for fake in ("noinplace", "inplacethrows"):
            with self.subTest(fake=fake):
                self.start(interface=fake)
                self.want(webcam=1)
                self.until(lambda r: r[1][0] == WORKING)
                time.sleep(2)
                s = self.screen(lambda s: s["held"])
                self.assertLessEqual(s["textures"], 13, "old pictures are given back")
                png = (self.dir / "picture").read_bytes()
                self.looks_right(ffmpeg("-i", "-", "-f", "rawvideo", "-pix_fmt", "rgba", "-", data=png))
                self.stop()

    def test_neither_way_works(self):
        self.start(interface="noinplace decodethrows")
        self.want(overlay=1, webcam=1)
        r = self.until(lambda r: r[1][0] == PROBLEM and r[0][0] == WAITING)
        self.assertIn("moving picture", r[1][1])
        self.assertEqual(self.screen(lambda s: not s["widgets"])["widgets"], [], "no empty frame")

    def test_switching_on_and_off(self):
        self.start()
        self.want()
        time.sleep(3)
        self.assertFalse((self.dir / "loads").exists(), "nothing is loaded while everything is off")
        self.want(overlay=1)
        time.sleep(3)
        self.assertFalse((self.dir / "loads").exists(), "a frame alone needs nothing")
        for _ in range(3):
            self.want(webcam=1)
            self.until(lambda r: r[1][0] == WORKING and r[0][0] == OFF)
            self.assertEqual(self.ids(self.screen(lambda s: len(s["widgets"]) == 1)), ["id_golive_picture"])
            self.want(overlay=1, webcam=1)
            self.screen(lambda s: len(s["widgets"]) == 5)
            self.want()
            self.until(lambda r: r[1][0] == OFF)
            self.assertEqual(self.screen(lambda s: not s["widgets"])["widgets"], [])
        self.assertEqual((self.dir / "loads").read_text(), "100\n", "loaded once")

    def test_waits_for_a_game(self):
        self.start(game=False)
        self.want(overlay=1, webcam=1, mic=1)
        r = self.until(lambda r: r[0][0] == WAITING)
        self.assertEqual({t for _, t in r}, {"Starts when a game is open."})
        time.sleep(3)
        self.assertFalse((self.dir / "loads").exists())
        (self.dir / "game").touch()
        self.until(lambda r: r[0][0] == r[1][0] == WORKING)
        (self.dir / "game").unlink()
        self.until(lambda r: r[0][0] == r[1][0] == WAITING)
        self.assertEqual(self.screen(lambda s: not s["widgets"])["widgets"], [])

    def test_no_webcam(self):
        self.start(usb="none")
        self.want(overlay=1, webcam=1)
        r = self.until(lambda r: r[1][0] == PROBLEM and r[0][0] == WAITING)
        self.assertIn("No webcam was found", r[1][1])
        self.assertEqual(self.screen()["widgets"], [], "no empty frame")

    def hear(self, seconds):
        s = socket.create_connection(("127.0.0.1", MIC), timeout=5)
        self.addCleanup(s.close)
        return s

    def test_microphone_only_while_streaming(self):
        self.start()
        self.want(mic=1)
        self.until(lambda r: r[2] == (WAITING, "Starts when you go live."))
        self.assertEqual(self.screen()["mic"], 0)
        s = self.hear(5)
        self.until(lambda r: r[2][0] == WORKING)
        begin, got = time.time(), 0
        first = b""
        while time.time() - begin < 3:
            d = s.recv(65536)
            got += len(d)
            first += d if len(first) < 20000 else b""
        self.assertAlmostEqual(got / 2 / 3, 48000, delta=4000, msg="full speed")
        self.assertGreater(max(struct.unpack(f"<{len(first) // 2}h", first[:len(first) // 2 * 2])), 7000)
        self.want()
        self.screen(lambda s: s["mic"] == 0)
        self.want(mic=1)
        self.until(lambda r: r[2][0] == WORKING)
        s.close()
        self.until(lambda r: r[2][0] == WAITING)
        self.screen(lambda s: s["mic"] == 0)

    def test_microphone_problems(self):
        for fake, words in (("micfails", "error 0x809b0081"), ("muted", "muted"), ("nomic", "no microphone")):
            with self.subTest(fake=fake):
                self.start(interface=fake)
                self.want(mic=1)
                self.until(lambda r: r[2][1] == "Starts when you go live.")
                s = self.hear(5)
                self.assertIn(words, self.until(lambda r: r[2][0] == PROBLEM)[2][1])
                s.close()
                self.stop()

    def test_the_interface_restarts(self):
        self.start()
        self.want(overlay=1, webcam=1)
        self.until(lambda r: r[1][0] == WORKING)
        self.assertEqual(self.screen(lambda s: s["textures"])["textures"], 2)
        (self.dir / "pid").write_text("200")
        self.until(lambda r: r[1][0] != WORKING)
        self.until(lambda r: r[0][0] == r[1][0] == WORKING, 30)
        self.assertGreater(self.screen(lambda s: s["textures"] > 2)["textures"], 2, "the other way is tried")
        (self.dir / "pid").write_text("300")
        r = self.until(lambda r: "can't show" in r[1][1], 30)
        for _ in range(200):
            if len((self.dir / "loads").read_text().split()) == 3:
                break
            time.sleep(0.1)
        self.assertIn("can't show the webcam", r[1][1])
        (self.dir / "pid").write_text("400")
        r = self.until(lambda r: r[0][0] == PROBLEM, 30)
        self.assertIn("Restart the PS5", r[0][1])
        self.assertEqual((self.dir / "loads").read_text().split(), ["100", "200", "300"], "then it is left alone")

    def test_refused(self):
        self.start()
        (self.dir / "refuse").touch()
        self.want(webcam=1)
        self.assertIn("Step: patch -5", self.until(lambda r: r[1][0] == PROBLEM)[1][1])
        self.stop()
        self.start()
        (self.dir / "other").touch()
        self.want(webcam=1)
        self.assertIn("Another overlay", self.until(lambda r: r[1][0] == PROBLEM)[1][1])

    def test_nothing_drawn_is_left_behind(self):
        for fake in ("", "noremove"):
            with self.subTest(fake=fake):
                self.start(interface=fake)
                for _ in range(3):
                    self.want(overlay=1, webcam=1)
                    self.screen(lambda s: len(s["widgets"]) == 5, 20)
                    self.want(webcam=1)  # only the frame goes
                    self.assertEqual(self.ids(self.screen(lambda s: len(s["widgets"]) == 1)), ["id_golive_picture"])
                self.until(lambda r: r[1][0] == WORKING)
                (self.dir / "keep").touch()
                interface = int((self.dir / "marker").read_text())
                try:
                    self.main.close()  # GoLive is gone without a word
                    self.assertEqual(self.helper.wait(15), 0)
                    self.assertEqual(self.screen(lambda s: not s["widgets"])["widgets"], [])
                finally:
                    os.kill(interface, 9)

    def test_quit_and_send_again(self):
        self.start()
        self.want(overlay=1, webcam=1)
        self.until(lambda r: r[1][0] == WORKING)
        (self.dir / "keep").touch()  # the part in the interface outlives the helper
        self.addCleanup(os.kill, int((self.dir / "marker").read_text()), 9)
        self.want()
        self.assertEqual(self.screen(lambda s: not s["widgets"])["widgets"], [])
        self.main.close()
        self.assertEqual(self.helper.wait(15), 0)
        time.sleep(1)
        self.assertEqual(self.screen()["widgets"], [], "nothing is left on the screen")
        self.launch()
        self.want(overlay=1, webcam=1)
        self.until(lambda r: r[0][0] == r[1][0] == WORKING)
        self.assertEqual(len(self.screen(lambda s: len(s["widgets"]) == 5)["widgets"]), 5)
        self.assertEqual((self.dir / "loads").read_text(), "100\n", "nothing was loaded a second time")

    def test_ends_with_golive(self):
        self.start()
        self.want(overlay=1, webcam=1)
        self.until(lambda r: r[1][0] == WORKING)
        out = self.stop()
        self.assertEqual(self.helper.returncode, 0, out)
        self.assertIn("left open 0 claimed 0 setting 0 waiting 0", out)


if __name__ == "__main__":
    unittest.main()
