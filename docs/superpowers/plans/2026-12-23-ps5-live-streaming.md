# GoLive (PS5 live streaming payload) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** One `.elf` that adds a home screen tile and streams PS5 gameplay to Twitch, YouTube or Kick, connected by QR code or stream key.

**Architecture:** `golive.elf` (main process) installs the tile, serves the app page, signs in and holds the RTMPS connection. It embeds `capture.elf`, launched through the ELF loader on `127.0.0.1:9021`, which sends encoded H.264/AAC over loopback. If capture gets stuck, main launches a new capture process and keeps the platform connection open.

**Tech Stack:** C11, ps5-payload-dev SDK, mbedTLS, Nayuki qrcodegen, plain HTML/CSS/JS, Python 3.9 standard library and ffmpeg for tests.

**Spec:** `docs/superpowers/specs/2026-12-23-ps5-live-streaming-design.md`

## Global Constraints

- The firmware version is used only in memory, only in `src/layout.c`. Never saved, logged, shown or sent.
- No code reads the MAC address, serial number or other console IDs.
- Request headers from the browser are never logged or forwarded.
- Outgoing HTTP uses `User-Agent: GoLive`. RTMP `flashVer` is `GoLive`.
- Keys, tokens and login codes never appear in logs or in any API response, except the user code shown during login.
- RTMPS only, with certificate and host name checks. `rtmp://` is refused.
- Platform limits: Twitch 6000 kbps, YouTube 17000, Kick 8000. Defaults: 6000, 8000, 8000. Modes: 720p60 and 1080p60.
- Keyframe every 2 seconds. AAC-LC stereo, 48 kHz.
- Data lives in `/data/golive/`: directory mode 0700, files 0600.
- GPLv3-or-later. Reused files keep their original copyright notices.
- Host tests compile with `-Wall -Wextra -Werror -fsanitize=address,undefined`.
- Commits are local. Nothing is pushed or published.

## Downloads (approved together with this plan)

| Item | Source | Size | SHA-256 |
|---|---|---|---|
| PS5 payload SDK v0.50 | github.com/ps5-payload-dev/sdk release | 8.8 MB | `2993a69e52fea04a32bf1753318fc60b3f918ab635bdf946870e7d1849557bb2` |
| mbedTLS 3.6.8 | github.com/Mbed-TLS/mbedtls release | 5.6 MB | `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b` |
| `cacert.pem` (3 Dec 2026) | curl.se/ca | 0.2 MB | `e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12` |
| `qrcodegen.c`, `.h` v1.8.0 | github.com/nayuki/QR-Code-generator | 60 KB | recorded when vendored |
| `lld` 23 | Homebrew, installed on this Mac | shown by brew | checked by brew |

The SDK is unpacked in `build/sdk/`, not system-wide.

## Review Focus

1. A pasted key or URL with spaces, a line break or a trailing slash works; an empty one or one with control characters is refused (Task 4).
2. Pressing Go live twice, or resending the payload, never starts a second stream (Tasks 7, 9).
3. A game switch that changes the video settings mid-stream keeps timestamps increasing and sends the new video header (Tasks 3, 7).
4. Losing power while a token is being saved leaves either the old or the new file, never a broken one (Task 4).
5. Network loss or rest mode ends in a clean reconnect or a clear error, and End stream works while reconnecting (Task 7).

## Files

| File | Responsibility |
|---|---|
| `Makefile`, `tools/fetch.py`, `tools/embed.py`, `tools/deploy.py` | Verified downloads, builds, sending to a PS5 |
| `tools/check_privacy.py` | Fails the build on forbidden calls or strings |
| `src/layout.[ch]` | Capture settings per firmware |
| `src/avcap.[ch]`, `src/audio.[ch]`, `src/capture_main.c` | Capture process |
| `src/link.[ch]` | Message format between the processes |
| `src/flv.[ch]` | H.264/AAC packaging |
| `src/tls.[ch]`, `src/https.[ch]`, `src/json.[ch]` | Secure connections and API replies |
| `src/rtmp.[ch]` | Publishing client |
| `src/store.[ch]` | Saved settings, keys, tokens |
| `src/twitch.[ch]`, `src/youtube.[ch]` | Account login and stream setup |
| `src/session.[ch]` | Live state, reconnecting, dropped frames |
| `src/web.[ch]`, `web/app.html`, `web/key.html` | App page and phone key page |
| `src/install.[ch]`, `assets/param.json`, `assets/icon0.png` | Home screen tile |
| `src/main.c` | Start-up, single instance, capture relaunch |

---

### Task 1: Build setup and a payload that compiles

**Files:** Create `Makefile`, `tools/fetch.py`, `tools/embed.py`, `tools/deploy.py`, `tools/check_privacy.py`, `src/main.c`, `src/log.h`, `credentials.example.mk`, `.gitignore`, `LICENSE`; test `tests/test_privacy_check.py`

**Interfaces:** Produces `make`, `make test`, `make deploy PS5_HOST=<ip>`; `LOG(fmt, ...)`; build values `GOLIVE_TWITCH_ID`, `GOLIVE_GOOGLE_ID`, `GOLIVE_GOOGLE_SECRET`, empty by default.

- [ ] **Step 1:** `git init`. Ignore `build/`, `credentials.mk`, `*.elf`.
- [ ] **Step 2:** Write failing tests for `check_privacy.py <src-dir>`: exit 1 for `kernel_get_fw_version` in `src/web.c`; exit 0 for it in `src/layout.c`; exit 1 anywhere for `sceNetGetMacAddress`, `SIOCGIFHWADDR`, `AF_LINK`, `sceKernelGetOpenPsId`, `sceKernelGetProsperoSystemSwVersion`, `kern.sdk_version`, `kern.version`, `hw.model`.
- [ ] **Step 3:** Run `python3 -m unittest tests.test_privacy_check`. Expected: FAIL.
- [ ] **Step 4:** Implement it; `make` and `make test` both run it first. Run again. Expected: PASS.
- [ ] **Step 5:** Fetch the pinned downloads, build mbedTLS once for the Mac and once for the PS5, and build a `main.c` that shows one notification.
- [ ] **Step 6:** Run `make && file golive.elf`. Expected: `ELF 64-bit ... x86-64`.
- [ ] **Step 7:** Commit.

### Task 2: Capture settings per firmware

**Files:** Create `src/layout.c`, `src/layout.h`; test `tests/test_layout.c`

**Interfaces:** Produces
`typedef struct { uint16_t offset; uint8_t size; uint8_t bytes[16]; } layout_init;`
`typedef struct { uint32_t request_size; uint32_t mode_offset; uint32_t color_offset; const layout_init *init; size_t init_count; uint8_t mode_720, mode_1080; } capture_layout;`
`const capture_layout *layout_for(uint32_t version);`
`const capture_layout *layout_current(void);`

- [ ] **Step 1:** Write failing tests: `0x11600005` gives size `0x2e0`; `0x04510001` gives `0x230`; `0x09200005` gives `0x2b0`; `0x14230000` gives `0x2e8`; `0x09000000`, `0x14000000` and `0` give NULL; every initializer of every layout fits inside `request_size`.
- [ ] **Step 2:** Run `make test-layout`. Expected: FAIL.
- [ ] **Step 3:** Port the measured tables and version matching from PBS-Payload `offset/*.c` and `registry.c`, including its exact-only versions. `layout_current` passes the SDK version straight to `layout_for` and keeps no copy.
- [ ] **Step 4:** Run `make test-layout`. Expected: PASS. Commit.

### Task 3: Capture process and message format

**Files:** Create `src/link.[ch]`, `src/flv.[ch]`, `src/avcap.[ch]`, `src/audio.[ch]`, `src/capture_main.c`; test `tests/test_link.c`, `tests/test_flv.c`, `tests/test_avcap.c`

**Interfaces:** Consumes `layout_current`. Produces
`enum { LINK_START=1, LINK_STOP, LINK_VIDEO_CONFIG, LINK_AUDIO_CONFIG, LINK_VIDEO, LINK_AUDIO, LINK_ERROR };`
`typedef struct { uint8_t type, keyframe; uint32_t len; uint64_t pts_us, dts_us; } link_header;`
`int link_send(int fd, const link_header *h, const void *data);`
`int link_recv(int fd, link_header *h, uint8_t *buf, size_t cap);` (1 message, 0 closed, -1 invalid)
`LINK_START` data: `struct { uint32_t height, kbps; }`. Video is length-prefixed AVCC, audio is raw AAC. `LINK_PORT` is 9471, loopback only.

- [ ] **Step 1:** Write failing link tests: round trip; split reads; unknown type gives -1; length above 4 MiB gives -1 without reading the data.
- [ ] **Step 2:** Write failing FLV tests: Annex-B with SPS, PPS and IDR converts correctly; changed SPS yields a new config record; truncated input gives 0.
- [ ] **Step 3:** Write failing capture tests with mocked system calls: the request matches each layout's size and initializers; 720p and 1080p use that layout's mode values; a failed open releases the resource; after a capture that worked, two failed opens exit with code 3.
- [ ] **Step 4:** Run `make test-capture`. Expected: FAIL.
- [ ] **Step 5:** Port `avcap.c`, `audio.c` and the FLV helpers from ps5-web-stream, replacing its fixed `0x2e0` record with `capture_layout`. The process connects to `LINK_PORT`, waits for `LINK_START`, and exits when the link closes. With no layout it sends `LINK_ERROR` code `unsupported`; before exiting with code 3 it sends `LINK_ERROR` code `restart`, because main cannot read the exit code of a process the ELF loader started.
- [ ] **Step 6:** Run `make test-capture && make`. Expected: PASS, and `build/capture.elf` exists. Commit.

### Task 4: Saved settings and key checks

**Files:** Create `src/store.[ch]`; test `tests/test_store.c`

**Interfaces:** Produces
`typedef enum { TWITCH, YOUTUBE, KICK, PLATFORM_COUNT } platform;`
`typedef struct { char url[256], key[256], access[2048], refresh[2048], name[128], stream_id[128]; int64_t expires; int kbps; } account;`
`typedef struct { account accounts[PLATFORM_COUNT]; int height; int yt_privacy; int yt_kids; } settings;`
`int store_load(const char *dir, settings *s);` `int store_save(const char *dir, const settings *s);`
`int clean_key(const char *in, char *out, size_t cap);` `int clean_url(const char *in, char *out, size_t cap);` (0 on success)

- [ ] **Step 1:** Write failing tests: round trip; missing file gives defaults (1080, 6000/8000/8000, Unlisted, not for kids); damaged file gives defaults and is kept as `settings.bad`; saved file is mode 0600; a failed write leaves the old file unchanged.
- [ ] **Step 2:** Write failing cleaning tests: `"  live_abc\r\n"` becomes `live_abc`; empty, inner control characters and overlong keys are refused; `rtmps://host/app/` loses its slash; `rtmp://`, `https://` and URLs with a user name are refused.
- [ ] **Step 3:** Run `make test-store`. Expected: FAIL. Implement as `name=value` lines written to a temporary file, flushed, then renamed.
- [ ] **Step 4:** Run `make test-store`. Expected: PASS. Commit.

### Task 5: Secure connections and publishing

**Files:** Create `src/tls.[ch]`, `src/https.[ch]`, `src/json.[ch]`, `src/rtmp.[ch]`; test `tests/test_json.c`, `tests/test_rtmp.c`, `tests/test_net.py`

**Interfaces:** Produces
`tls *tls_connect(const char *host, int port, int timeout_ms, int *err);` `int tls_write(tls *, const void *, size_t);` `int tls_read(tls *, void *, size_t);` `void tls_close(tls *);` with errors `NET_DNS, NET_CONNECT, NET_CERT, NET_CLOCK, NET_IO`
`int https_request(const char *method, const char *url, const char *bearer, const char *type, const char *body, char *reply, size_t cap);` (HTTP status, or a negative `NET_` error)
`int json_get(const char *json, const char *path, char *out, size_t cap);` with paths such as `data.0.stream_key`
`rtmp *rtmp_open(const char *url, const char *key, int *err);` `int rtmp_send(rtmp *, const link_header *, const uint8_t *, uint32_t ts_ms);` `void rtmp_close(rtmp *);` with extra errors `RTMP_REFUSED, RTMP_PROTOCOL`

- [ ] **Step 1:** Write failing JSON tests: nested path, array index, escapes and `\u` pairs, missing path, truncated input, output too small.
- [ ] **Step 2:** Write failing RTMP tests on recorded bytes: chunk sizes, extended timestamps above `0xFFFFFF`, acknowledgements, ping replies, `NetStream.Publish.BadName` gives `RTMP_REFUSED`.
- [ ] **Step 3:** Write failing network tests with a local test certificate authority: valid certificate connects; wrong host, expired and untrusted certificates give `NET_CERT`; a console clock before the build date gives `NET_CLOCK`; chunked HTTP replies parse; every request header is on an allow list.
- [ ] **Step 4:** Write a failing end-to-end test: publish a 10-second generated clip through a TLS proxy into `ffmpeg -listen 1`; `ffprobe` finds H.264 at 1920x1080 and AAC at 48000 Hz, and decoding reports no errors.
- [ ] **Step 5:** Run `make test-net`. Expected: FAIL. Implement. Only test builds accept a different certificate authority.
- [ ] **Step 6:** Run `make test-net`. Expected: PASS. Commit.

### Task 6: Twitch and YouTube accounts

**Files:** Create `src/twitch.[ch]`, `src/youtube.[ch]`; test `tests/test_accounts.py`, `tests/accounts_cli.c`

**Interfaces:** Consumes `https_request`, `json_get`, `account`. Produces
`typedef struct { char device[256], user_code[32], url[256]; int interval, expires_in; } login;`
`int twitch_login_start(login *);` `int twitch_login_poll(login *, account *);` `int twitch_prepare(account *);` `int twitch_revoke(account *);` and the same four for `youtube_`, where `youtube_prepare(account *, int privacy, int kids)`.
Poll results: `LOGIN_DONE, LOGIN_WAIT, LOGIN_SLOWER, LOGIN_EXPIRED, LOGIN_DENIED, LOGIN_ERROR`. Prepare results add `NEED_LOGIN, LIVE_NOT_ENABLED`.
`typedef int (*account_saved)(const account *);` called as soon as new tokens arrive.

- [ ] **Step 1:** Re-read Google's `liveStreams` and `liveBroadcasts.bind` pages and confirm the accepted `cdn.resolution` and `cdn.frameRate` values and scopes.
- [ ] **Step 2:** Write failing Twitch tests against a fake server: scope `channel:read:stream_key`; no secret sent; waiting, success, expiry and denial; refresh replaces the single-use token and saves it before the next request; the key goes to `rtmps://ingest.global-contribute.live-video.net/app`.
- [ ] **Step 3:** Write failing YouTube tests: scope `https://www.googleapis.com/auth/youtube`; `slow_down` lengthens the interval; prepare reuses a saved stream, creates a broadcast with automatic start and stop, and binds it; the chosen privacy and kids settings are sent; `liveStreamingNotEnabled` gives `LIVE_NOT_ENABLED`; `invalid_grant` gives `NEED_LOGIN`.
- [ ] **Step 4:** Run `make test-accounts`. Expected: FAIL. Implement; run again. Expected: PASS. Commit.

### Task 7: Live session

**Files:** Create `src/session.[ch]`; test `tests/test_session.c`

**Interfaces:** Consumes the link, RTMP, store and account interfaces. Produces
`typedef enum { IDLE, STARTING, LIVE, CAPTURE_RESTART, RECONNECTING, STOPPING, FAILED } live_state;`
`typedef struct { live_state state; platform where; int64_t live_seconds; uint32_t dropped; char message[160]; } live_status;`
`int session_start(platform, const settings *);` (-1 if not idle or failed) `void session_stop(void);` `void session_status(live_status *);`

- [ ] **Step 1:** Write failing tests with fake capture, clock and publisher: a second start gives -1; capture code `restart`, or a link that closes unexpectedly, relaunches without closing RTMP; timestamps keep increasing across a relaunch; changed video config is sent before the next keyframe; a full queue drops video to the next keyframe, keeps audio and counts drops; retries wait 1, 2, 4, 8, 16, then 30 seconds and fail after 5 minutes; `RTMP_REFUSED` fails at once; stop works in every state within 2 seconds.
- [ ] **Step 2:** Run `make test-session`. Expected: FAIL.
- [ ] **Step 3:** Implement with one network thread and one capture reader thread. The queue holds at most 3 seconds or 8 MiB. Messages use the wording in the spec's error section.
- [ ] **Step 4:** Run `make test-session`. Expected: PASS. Commit.

### Task 8: App page and phone key page

**Files:** Create `src/web.[ch]`, `web/app.html`, `web/key.html`, vendored `third_party/qrcodegen/`; test `tests/test_web.py`

**Interfaces:** Consumes session, store and account interfaces. Produces `int web_start(int port);` on port 9470, and these routes:
console only: `GET /`, `GET /api/status`, `POST /api/live`, `/api/stop`, `/api/settings`, `/api/key`, `/api/login`, `/api/login/cancel`, `/api/disconnect`, `GET /qr.svg`; home network: `GET` and `POST /k/<code>`.

- [ ] **Step 1:** Write failing access tests: console-only routes give 403 from a non-loopback address, with a wrong `Host`, or on a POST without `X-GoLive: 1` or with a foreign `Origin`; request bodies above 8 KiB give 413; slow requests close after 5 seconds.
- [ ] **Step 2:** Write failing phone page tests: 32-character random code; works once; a second use, a wrong code and a code older than 10 minutes give 404; the page shows the trusted Wi-Fi warning.
- [ ] **Step 3:** Write failing secrecy tests: after saving a key and tokens, no route returns them and the log does not contain them or the browser's user-agent.
- [ ] **Step 4:** Run `make test-web`. Expected: FAIL. Implement the server and both pages with no outside assets. Account login buttons are hidden when the build has no app ID.
- [ ] **Step 5:** Run `make test-web`. Expected: PASS. Then check the page in a browser at 1920x1080 by arrow keys and Enter alone: every control reachable, focus visible, text at least 24 px, contrast at least 4.5:1. Commit.

### Task 9: Tile, start-up and the finished payload

**Files:** Create `src/install.[ch]`, `assets/param.json`, `assets/icon0.png`, `README.md`; modify `src/main.c`, `Makefile`; test `tests/test_install.c`, `tests/test_e2e.py`

**Interfaces:** Consumes everything above. Produces `int install_tile(const char *app_root, const char *meta_root);` with results `TILE_NEW, TILE_PRESENT, TILE_CONFLICT, TILE_ERROR`; title ID `FAKE09470`, link `http://127.0.0.1:9470`.

- [ ] **Step 1:** Write failing install tests: first run writes `param.json` and `icon0.png`; second run changes nothing; the same title ID with a different link gives `TILE_CONFLICT` and is untouched.
- [ ] **Step 2:** Write a failing end-to-end test with a fake capture process: save a key through the phone page, go live, kill capture once, stop; ffmpeg records one playable file from a single connection.
- [ ] **Step 3:** Write a failing single-instance test: starting main twice leaves the first running and the second exits with a notification.
- [ ] **Step 4:** Run `make test`. Expected: the new tests FAIL. Implement; `golive.elf` embeds `capture.elf`, both pages, the certificates and the tile files.
- [ ] **Step 5:** Run `make clean && make test && make`. Expected: all PASS and `golive.elf` is built. Check the ELF's strings for credentials: none in a build without `credentials.mk`.
- [ ] **Step 6:** Write the README: requirements, install, connecting each platform, registering the Twitch and Google apps, privacy, key storage, known limits, credits and licences. Mark console support as unproven. Commit.

### Task 10: Whole-code review and console tests

- [ ] **Step 1:** One fresh reviewer checks the whole code against the spec and this plan. Fix real problems, each with a test.
- [ ] **Step 2:** The owner sends `golive.elf` to the PS5 with a game running. Expected: the tile appears, opens, and the game keeps running. If not, stop and revisit the design.
- [ ] **Step 3:** Stream to a private YouTube broadcast by key. Expected: picture and sound, in sync.
- [ ] **Step 4:** Switch games while live. Expected: the stream resumes in about 10 seconds without a new broadcast.
- [ ] **Step 5:** Test Twitch and Kick, then QR login once the apps are registered.
- [ ] **Step 6:** Stream for two hours. Then update the README with what passed, without naming the firmware unless The owner chooses to.
