"""Account login and going live, against stand-ins for Twitch and Google."""
import json
import pathlib
import subprocess
import tempfile
import time
import unittest
from urllib.parse import parse_qs, parse_qsl, urlsplit

from tests.servers import ROOT, TlsServer, client_env, saved_text

CLI = ROOT / "build/host/accounts_cli"
DONE, WAIT, SLOWER, EXPIRED, DENIED, ERROR = range(6)
READY, NEED_LOGIN, LIVE_NOT_ENABLED, NOT_READY = range(4)
UNLISTED, PUBLIC, PRIVATE = range(3)
TWITCH_CODE = {"device_code": "dev1", "user_code": "ABCDEFGH", "interval": 5, "expires_in": 1800,
               "verification_uri": "https://www.twitch.tv/activate?public=true&device-code=ABCDEFGH"}
GOOGLE_CODE = {"device_code": "dev2", "user_code": "GQVQ-JKEC", "interval": 5, "expires_in": 1800,
               "verification_url": "https://www.google.com/device"}


class Api:
    """Answers 'METHOD host/path' from a table; a list gives one answer per call."""

    def __init__(self, table):
        self.table, self.calls = table, []

    def __call__(self, conn):
        data = b""
        while b"\r\n\r\n" not in data:
            data += conn.recv(65536)
        head, _, body = data.partition(b"\r\n\r\n")
        lines = head.decode().split("\r\n")
        headers = dict(x.split(": ", 1) for x in lines[1:])
        while len(body) < int(headers.get("Content-Length", 0)):
            body += conn.recv(65536)
        method, target, _ = lines[0].split()
        url = urlsplit(target)
        name = f"{method} {headers['Host']}{url.path}"
        self.calls.append((name, dict(parse_qsl(url.query)), headers, body.decode()))
        answer = self.table.get(name, (404, {}))
        if isinstance(answer, list):
            answer = answer.pop(0)
        status, reply = answer
        reply = json.dumps(reply).encode()
        conn.sendall(b"HTTP/1.1 %d X\r\nContent-Length: %d\r\n\r\n" % (status, len(reply)) + reply)

    def named(self, part):
        return [c for c in self.calls if part in c[0]]


class Accounts(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = pathlib.Path(tmp.name) / "golive"
        self.dir.mkdir()
        self.save("twitch")

    def save(self, platform, **values):
        ids = "twitch.app_id=test-twitch\nyoutube.app_id=test-google\nyoutube.app_secret=test-secret\n"
        lines = ids + "".join(f"{platform}.{k}={v}\n" for k, v in values.items())
        (self.dir / "settings").write_text(f"golive 1\n{lines}end\n")

    def saved(self, platform):
        lines = saved_text(self.dir).splitlines()
        return {k.split(".")[1]: v for k, v in (x.split("=", 1) for x in lines if x.startswith(platform + "."))}

    def run_cli(self, table, *args):
        api = Api(table)
        with TlsServer(api) as server:
            r = subprocess.run([str(CLI), args[0], args[1], str(self.dir), *map(str, args[2:])],
                               capture_output=True, text=True, timeout=60, env=client_env(server))
        self.assertEqual((r.returncode, r.stderr), (0, ""))
        lines = r.stdout.splitlines()
        log = " ".join(x for x in lines if x.startswith("golive: "))
        for secret in ("acc", "ref", "dev1", "dev2", "yt-key", "live_42", "test-secret"):
            self.assertNotIn(secret, log.split())
        return [x for x in lines if not x.startswith("golive: ")], api

    # Twitch

    def test_twitch_login(self):
        out, api = self.run_cli({
            "POST id.twitch.tv/oauth2/device": (200, TWITCH_CODE),
            "POST id.twitch.tv/oauth2/token": [
                (400, {"status": 400, "message": "authorization_pending"}), (503, {}),
                (200, {"access_token": "acc", "refresh_token": "ref", "expires_in": 14400, "token_type": "bearer"})],
            "GET api.twitch.tv/helix/users": (200, {"data": [{"id": "42", "display_name": "Sam"}]}),
        }, "login", "twitch")
        self.assertEqual(out, [f"1 0 ABCDEFGH {TWITCH_CODE['verification_uri']} 5 1800", "wait 5", "wait 5", "0"])
        self.assertEqual(parse_qs(api.calls[0][3]), {"client_id": ["test-twitch"], "scopes": ["channel:read:stream_key"]})
        self.assertEqual(parse_qs(api.calls[1][3]), {
            "client_id": ["test-twitch"], "scopes": ["channel:read:stream_key"], "device_code": ["dev1"],
            "grant_type": ["urn:ietf:params:oauth:grant-type:device_code"]})
        self.assertFalse([c for c in api.calls if "secret" in c[3]])
        got = self.saved("twitch")
        self.assertEqual((got["access"], got["refresh"], got["name"]), ("acc", "ref", "Sam"))
        self.assertAlmostEqual(int(got["expires"]), time.time() + 14400, delta=30)

    def test_twitch_code_expires(self):
        out, _ = self.run_cli({"POST id.twitch.tv/oauth2/device": (200, TWITCH_CODE),
                               "POST id.twitch.tv/oauth2/token": (400, {"message": "invalid device code"})}, "login", "twitch")
        self.assertEqual(out[-1], str(EXPIRED))

    def test_login_cannot_start(self):
        for answer in ((500, {}), (200, {}), (200, dict(TWITCH_CODE, verification_uri="http://evil.example/"))):
            out, _ = self.run_cli({"POST id.twitch.tv/oauth2/device": answer}, "login", "twitch")
            self.assertEqual(out[-1], "-1")

    def twitch_ready(self, **more):
        return {"GET api.twitch.tv/helix/users": (200, {"data": [{"id": "42", "display_name": "Sam"}]}),
                "GET api.twitch.tv/helix/streams/key": (200, {"data": [{"stream_key": "live_42"}]}), **more}

    def test_twitch_prepare(self):
        self.save("twitch", access="acc", refresh="ref", expires=int(time.time()) + 9999)
        out, api = self.run_cli(self.twitch_ready(), "prepare", "twitch")
        self.assertEqual(out, [str(READY)])
        call = api.named("streams/key")[0]
        self.assertEqual(call[1], {"broadcaster_id": "42"})
        self.assertEqual((call[2]["Client-Id"], call[2]["Authorization"]), ("test-twitch", "Bearer acc"))
        got = self.saved("twitch")
        self.assertEqual((got["key"], got["url"]), ("live_42", "rtmps://ingest.global-contribute.live-video.net/app"))

    def test_twitch_refresh_is_saved_before_anything_else(self):
        self.save("twitch", access="old", refresh="once", expires=5)
        out, api = self.run_cli({
            "POST id.twitch.tv/oauth2/token": (200, {"access_token": "new", "refresh_token": "next", "expires_in": 14400}),
            "GET api.twitch.tv/helix/users": (500, {})}, "prepare", "twitch")
        self.assertEqual(out, [str(NOT_READY)])
        self.assertEqual(parse_qs(api.calls[0][3]), {"client_id": ["test-twitch"], "grant_type": ["refresh_token"],
                                                     "refresh_token": ["once"]})
        self.assertEqual((self.saved("twitch")["access"], self.saved("twitch")["refresh"]), ("new", "next"))

    def test_twitch_token_revoked_early_is_refreshed_once(self):
        self.save("twitch", access="old", refresh="once", expires=int(time.time()) + 9999)
        table = self.twitch_ready(**{"POST id.twitch.tv/oauth2/token": (
            200, {"access_token": "new", "refresh_token": "next", "expires_in": 14400})})
        table["GET api.twitch.tv/helix/users"] = [(401, {}), table["GET api.twitch.tv/helix/users"]]
        out, api = self.run_cli(table, "prepare", "twitch")
        self.assertEqual((out, len(api.named("oauth2/token"))), ([str(READY)], 1))

    def test_login_no_longer_valid(self):
        for platform, host, body in (("twitch", "id.twitch.tv/oauth2/token", {"message": "Invalid refresh token"}),
                                     ("youtube", "oauth2.googleapis.com/token", {"error": "invalid_grant"})):
            self.save(platform, access="old", refresh="gone", expires=5)
            out, _ = self.run_cli({"POST " + host: (400, body)}, "prepare", platform)
            self.assertEqual(out, [str(NEED_LOGIN)])

    def test_pasted_key_needs_no_network(self):
        self.save("kick", url="rtmps://live.example/app", key="k")
        out, api = self.run_cli({}, "prepare", "kick")
        self.assertEqual((out, api.calls), ([str(READY)], []))
        self.assertEqual(self.run_cli({}, "login", "kick")[0][0], "0 -1")

    # YouTube

    def test_youtube_login(self):
        out, api = self.run_cli({
            "POST oauth2.googleapis.com/device/code": (200, GOOGLE_CODE),
            "POST oauth2.googleapis.com/token": [
                (428, {"error": "authorization_pending"}), (403, {"error": "slow_down"}),
                (200, {"access_token": "acc", "refresh_token": "1//ref", "expires_in": 3599})],
            "GET youtube.googleapis.com/youtube/v3/channels": (200, {"items": [{"snippet": {"title": "Sam's channel"}}]}),
        }, "login", "youtube")
        self.assertEqual(out, ["1 0 GQVQ-JKEC https://www.google.com/device 5 1800", "wait 5", "wait 10", "0"])
        self.assertEqual(parse_qs(api.calls[0][3]), {"client_id": ["test-google"],
                                                     "scope": ["https://www.googleapis.com/auth/youtube"]})
        self.assertEqual(parse_qs(api.calls[1][3])["client_secret"], ["test-secret"])
        self.assertEqual(self.saved("youtube")["name"], "Sam's channel")

    def test_youtube_login_denied(self):
        out, _ = self.run_cli({"POST oauth2.googleapis.com/device/code": (200, GOOGLE_CODE),
                               "POST oauth2.googleapis.com/token": (403, {"error": "access_denied"})}, "login", "youtube")
        self.assertEqual(out[-1], str(DENIED))

    STREAM = {"id": "st1", "cdn": {"ingestionInfo": {"streamName": "yt-key", "ingestionAddress": "rtmp://plain/live2",
                                                     "rtmpsIngestionAddress": "rtmps://a.rtmps.youtube.com/live2"}}}

    def youtube_ready(self, **more):
        base = "youtube.googleapis.com/youtube/v3/"
        return {f"POST {base}liveStreams": (200, self.STREAM), f"GET {base}liveStreams": (200, {"items": [self.STREAM]}),
                f"POST {base}liveBroadcasts": (200, {"id": "br1"}), f"POST {base}liveBroadcasts/bind": (200, {"id": "br1"}),
                **more}

    def youtube_account(self, **more):
        self.save("youtube", access="acc", refresh="ref", expires=int(time.time()) + 3000, **more)

    def test_youtube_first_broadcast(self):
        self.youtube_account()
        out, api = self.run_cli(self.youtube_ready(), "prepare", "youtube", PRIVATE, 1)
        self.assertEqual(out, [str(READY)])
        self.assertEqual([c[0].rsplit("/", 1)[1] for c in api.calls], ["liveStreams", "liveBroadcasts", "bind"])
        self.assertEqual(json.loads(api.calls[0][3])["cdn"],
                         {"frameRate": "variable", "resolution": "variable", "ingestionType": "rtmp"})
        self.assertEqual(api.calls[0][1], {"part": "snippet,cdn"})
        sent = json.loads(api.calls[1][3])
        self.assertEqual(sent["status"], {"privacyStatus": "private", "selfDeclaredMadeForKids": True})
        self.assertEqual(sent["contentDetails"], {"enableAutoStart": True, "enableAutoStop": True})
        self.assertTrue(sent["snippet"]["title"])
        self.assertRegex(sent["snippet"]["scheduledStartTime"], r"\A\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ\Z")
        self.assertEqual(api.calls[2][1], {"id": "br1", "streamId": "st1", "part": "id"})
        got = self.saved("youtube")
        self.assertEqual((got["url"], got["key"], got["stream_id"]), ("rtmps://a.rtmps.youtube.com/live2", "yt-key", "st1"))

    def test_youtube_reuses_its_stream(self):
        self.youtube_account(stream_id="st1")
        out, api = self.run_cli(self.youtube_ready(), "prepare", "youtube", UNLISTED, 0)
        self.assertEqual(out, [str(READY)])
        self.assertEqual((api.calls[0][0][:3], api.calls[0][1]), ("GET", {"part": "cdn", "id": "st1"}))
        self.assertFalse([c for c in api.calls if c[0].startswith("POST") and c[0].endswith("liveStreams")])
        self.assertEqual(json.loads(api.calls[1][3])["status"],
                         {"privacyStatus": "unlisted", "selfDeclaredMadeForKids": False})

    def test_youtube_replaces_a_deleted_stream(self):
        self.youtube_account(stream_id="gone")
        table = self.youtube_ready(**{"GET youtube.googleapis.com/youtube/v3/liveStreams": (200, {"items": []})})
        out, _ = self.run_cli(table, "prepare", "youtube", PUBLIC, 0)
        self.assertEqual((out, self.saved("youtube")["stream_id"]), ([str(READY)], "st1"))

    def test_youtube_live_not_enabled(self):
        self.youtube_account()
        out, _ = self.run_cli(self.youtube_ready(**{"POST youtube.googleapis.com/youtube/v3/liveStreams": (
            403, {"error": {"code": 403, "errors": [{"reason": "liveStreamingNotEnabled"}]}})}), "prepare", "youtube")
        self.assertEqual(out, [str(LIVE_NOT_ENABLED)])

    def test_youtube_bind_failure_is_reported(self):
        self.youtube_account()
        out, _ = self.run_cli(self.youtube_ready(**{"POST youtube.googleapis.com/youtube/v3/liveBroadcasts/bind": (500, {})}),
                              "prepare", "youtube")
        self.assertEqual(out, [str(NOT_READY)])

    def test_google_refresh_keeps_the_same_refresh_token(self):
        self.save("youtube", access="old", refresh="keep", expires=5)
        out, _ = self.run_cli(self.youtube_ready(**{"POST oauth2.googleapis.com/token": (
            200, {"access_token": "new", "expires_in": 3599})}), "prepare", "youtube")
        self.assertEqual((out, self.saved("youtube")["refresh"]), ([str(READY)], "keep"))

    # Both

    def test_revoke(self):
        for platform, call, token in (("twitch", "POST id.twitch.tv/oauth2/revoke", "acc"),
                                      ("youtube", "POST oauth2.googleapis.com/revoke", "ref")):
            self.save(platform, access="acc", refresh="ref", expires=5)
            out, api = self.run_cli({call: (200, {})}, "revoke", platform)
            self.assertEqual((out, parse_qs(api.calls[0][3])["token"]), (["0"], [token]))


if __name__ == "__main__":
    unittest.main()
