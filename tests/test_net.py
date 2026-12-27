"""Secure connections and publishing, against real TLS servers on this Mac."""
import json
import subprocess
import time
import unittest

from tests.servers import CERTS, ROOT, TlsServer, client_env, clip, free_port, relay

CLI = ROOT / "build/host/net_cli"
NET_CONNECT, NET_CERT, NET_CLOCK, RTMP_REFUSED = -100, -99, -98, -95


def run(*args, server=None, **env):
    r = subprocess.run([str(CLI), *map(str, args)], capture_output=True, text=True, timeout=60,
                       env=client_env(server, **env))
    assert r.returncode == 0, r.stderr
    code, _, body = r.stdout.partition("\n")
    return int(code), body


def reply(body, extra=b""):
    return b"HTTP/1.1 200 OK\r\n" + extra + b"Content-Length: %d\r\n\r\n" % len(body) + body


class Https(unittest.TestCase):
    def once(self, response, cert="good", *args, **env):
        seen = []

        def handle(conn):
            data = b""
            while b"\r\n\r\n" not in data:
                data += conn.recv(4096)
            seen.append(data)
            for part in response if isinstance(response, list) else [response]:
                conn.sendall(part)
                time.sleep(0.01)

        with TlsServer(handle, cert) as s:
            code, body = run(*(args or ("get", "https://api.twitch.tv/helix/x?a=1")), server=s, **env)
        return code, body, seen

    def test_get(self):
        code, body, seen = self.once(reply(b'{"ok":1}'))
        self.assertEqual((code, body), (200, '{"ok":1}'))
        self.assertTrue(seen[0].startswith(b"GET /helix/x?a=1 HTTP/1.1\r\n"))

    def test_only_expected_headers_are_sent(self):
        _, _, seen = self.once(reply(b""), "good", "post", "https://id.twitch.tv/oauth2/token", "a=b")
        head, _, body = seen[0].partition(b"\r\n\r\n")
        headers = dict(line.split(": ", 1) for line in head.decode().split("\r\n")[1:])
        self.assertEqual(headers, {
            "Host": "id.twitch.tv", "User-Agent": "GoLive", "Accept": "application/json", "Connection": "close",
            "Authorization": "Bearer tok", "Client-Id": "cid",
            "Content-Type": "application/x-www-form-urlencoded", "Content-Length": "3"})
        self.assertEqual(body, b"a=b")

    def test_chunked(self):
        code, body, _ = self.once([b"HTTP/1.1 400 Bad\r\nTransfer-Encoding: ", b"chunked\r\n\r\n5;x=1\r\nhel",
                                   b"lo\r\n6\r\n world\r\n", b"0\r\n\r\n"])
        self.assertEqual((code, body), (400, "hello world"))

    def test_reply_cut_short_is_an_error(self):
        code, _, _ = self.once(b"HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\nhalf")
        self.assertLess(code, 0)

    def test_garbage_and_oversized_replies(self):
        self.assertLess(self.once(b"nonsense\r\n\r\n")[0], 0)
        self.assertLess(self.once(reply(b"x" * 200000))[0], 0)

    def test_bad_certificates_are_refused(self):
        for cert in ("wronghost", "expired", "untrusted"):
            with self.subTest(cert):
                code, _, seen = self.once(reply(b""), cert)
                self.assertEqual((code, seen), (NET_CERT, []))

    def test_wrong_clock(self):
        self.assertEqual(self.once(reply(b""), "good", GOLIVE_TEST_TIME="1000000000")[0], NET_CLOCK)

    def test_nobody_listening(self):
        class Nobody:
            port = free_port()
        self.assertEqual(run("get", "https://api.twitch.tv/", server=Nobody)[0], NET_CONNECT)


class Publish(unittest.TestCase):
    def test_ten_second_stream_arrives_whole(self):
        port = free_port()
        out = CERTS / "received.flv"
        ffmpeg = subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-listen", "1", "-i",
                                   f"rtmp://127.0.0.1:{port}/app/key", "-c", "copy", str(out)],
                                  stderr=subprocess.PIPE, text=True)

        with TlsServer(lambda conn: relay(conn, port)) as s:
            code, _ = run("publish", "rtmps://live.example/app", "key", clip(), server=s)
            self.assertEqual(code, 0)
            _, errors = ffmpeg.communicate(timeout=30)
        # ffmpeg's listener ends this way for ffmpeg's own publisher too.
        self.assertRegex(errors, r"\A(\[in#0/flv @ \w+\] Error during demuxing: Input/output error\n)?\Z")
        self.assertEqual(ffmpeg.returncode, 0)
        info = json.loads(subprocess.check_output(["ffprobe", "-v", "error", "-count_packets", "-show_streams",
                                                   "-of", "json", str(out)]))
        video, audio = sorted(info["streams"], key=lambda s: s["codec_type"], reverse=True)
        self.assertEqual((video["codec_name"], video["width"], video["height"]), ("h264", 1920, 1080))
        self.assertEqual((audio["codec_name"], audio["sample_rate"]), ("aac", "48000"))
        self.assertEqual((int(video["nb_read_packets"]), int(audio["nb_read_packets"])), (600, 470))
        decode = subprocess.run(["ffmpeg", "-v", "error", "-xerror", "-i", str(out), "-f", "null", "-"],
                                capture_output=True, text=True)
        self.assertEqual((decode.returncode, decode.stderr), (0, ""))


if __name__ == "__main__":
    unittest.main()
