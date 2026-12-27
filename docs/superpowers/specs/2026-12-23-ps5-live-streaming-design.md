# PS5 live streaming payload: design

Date: 2026-12-23. Status: approved by the owner 2026-12-23. Working name: **GoLive**.

Labels: **[the owner]** = decided by the owner. **[Call]** = my choice, open to change. **[Unproven]** = needs a real PS5 to confirm.

## Intent

Let someone with a jailbroken PS5 stream gameplay to Twitch, YouTube or Kick with no PC or capture card. They send one `.elf`, a tile appears on the home screen, they connect an account and go live. I assume this is meant for public release.

## Goals

- One `.elf`, sent like any other payload, which installs the home screen tile. [the owner]
- Twitch, YouTube and Kick. [the owner]
- Two ways to connect, QR code or manual stream key, as OBS offers. [the owner]
- No sign-in server. [the owner]
- No collection or transmission of console information. [the owner]

## Non-goals (first version) [Call]

- Streaming to several platforms at once
- Webcam, microphone, overlays, scenes, chat
- 1440p and 4K
- PS4
- Starting automatically after a reboot

## What would make this a failure

- Any console identifier leaving the console or landing in a file
- Closing or crashing the user's game when they open the app
- A stream key showing up on screen, in a log or in a public build

## Privacy rules

- The firmware version is used only in memory, to choose capture settings. It is never saved, logged, shown or sent. [the owner] The SDK also reads it at startup; that is unavoidable.
- Our code uses it in one source file only. A build check fails if the SDK's version call appears anywhere else, or if code reads the MAC address, serial number or other console IDs.
- An unsupported console gets "Capture isn't supported on this console", with no version shown.
- The PS5 browser may include the firmware version in the user-agent it sends. It only opens our page on the console itself; we never log or forward request headers.
- Outgoing requests use a fixed app name. Tests inspect every request the app builds.
- No analytics, update checks or crash uploads. Logs hold app events and error codes only.
- Platforms still see the user's public IP address, as with any streaming app.

## Approaches considered

1. **No server (chosen by the owner).** Account login by QR for Twitch and YouTube. Kick's QR opens a phone page for pasting the key. Nothing to host; Kick is not a true account login.
2. **Small sign-in server.** True login for all three, but it must be hosted and Kick logins pass through it.
3. **Users register their own developer apps.** Avoids shared limits, but too much setup for most people.

For the app itself, a tile that opens a page served by the payload was chosen over a native app, which would probably close the running game.

## What the user sees

```
 GoLive
 Twitch    Connected as sam      [Go live]  [Disconnect]
 YouTube   [Scan QR]  [Enter key]
 Kick      [Scan QR]  [Enter key]

 Quality   720p60 / 1080p60       Bitrate 6000 kbps
 Status    Live 00:12:41 · 0 dropped frames     [End stream]
```

- The page works with the controller, has clear focus outlines and readable text at TV distance.
- Closing the page does not stop the stream. Reopening it shows the current state.
- A console notification appears on install, going live, reconnecting, stopping and errors.
- Resending the payload while one is running leaves the running stream alone.
- After a reboot the tile stays, but the payload must be sent again.

## Connecting accounts

| Platform | QR code | Manual |
|---|---|---|
| Twitch | Device login; the app then fetches the stream key | Stream key |
| YouTube | Device login; the app creates the broadcast and stream | Stream key |
| Kick | Opens a phone page to paste server URL and key | Server URL and key |

- **Twitch:** public client, scope `channel:read:stream_key`, no secret. Refresh tokens are single use, so each new one is saved to disk as soon as it arrives.
- **YouTube:** scope `youtube`. Going live creates a broadcast and a reusable stream, links them, and uses YouTube's automatic start and stop. The page offers Public, Unlisted or Private, default Unlisted [Call], and a made-for-kids setting, default no [Call].
- **App registrations:** each person registers their own Twitch and YouTube apps and enters the IDs in GoLive, which encrypts everything it saves. No build contains IDs. Without them, manual keys still work. (Changed after the first release build, which took IDs at build time.)
- **Google secret:** Google's token step takes a client secret, and anything inside a public `.elf` can be extracted. Google's docs say apps of this kind cannot keep secrets.
- **YouTube limits:** in Testing, 100 users and logins that expire after 7 days. Going past that means publishing the app and probably Google's review.

## Security

- App controls answer only to the console itself. Requests are also checked for the right host, origin and a custom header, so another web page cannot trigger them.
- The home network can reach only the phone key page. Its link holds a random one-time code, works once and expires after 10 minutes.
- The phone page is plain HTTP. It warns the user to use a trusted Wi-Fi network.
- Keys and tokens are stored in `/data/golive/` with owner-only permissions. Other homebrew with full access could still read them; the README will say so.
- Saved keys are never shown again or logged. Disconnect deletes the local copy and, for account logins, revokes access.
- Streams use encrypted RTMPS with certificate checks. An unencrypted custom address is refused.

## How it is built

Two processes in one `.elf`:

1. **Main process:** installs the tile, serves the page, handles sign-in and holds the connection to the platform.
2. **Capture process:** captures already-encoded video and audio and passes it to the main process over a local connection.

Capture can become stuck when a game starts or exits, and only a fresh process recovers. With this split, the main process relaunches capture without dropping the platform connection. Viewers should see a pause of around 10 seconds. If the platform disconnects anyway, the app reconnects with increasing delays and stops with an error after 5 minutes. [Call] [Unproven]

Reused and new parts:

- **Capture, audio encoding, relaunch:** adapted from `ps5-web-stream`.
- **Capture settings per firmware:** adapted from `PBS-Payload`. That project captures by a different method, so combining the two is [Unproven].
- **Tile:** same install method as the Homebrew Launcher. It only writes to its own title ID and refuses to overwrite another app.
- **RTMP publishing:** new. The older code in `ps5-web-stream` was a server, which is the opposite role.
- **Encryption:** mbedTLS with a bundled set of trusted certificates, used for both sign-in and streaming.
- **QR codes:** the small Nayuki QR library, drawn on the console.
- **Licence:** GPLv3, because of the reused code.

## Quality settings

| Platform | Default | Limit in the app |
|---|---|---|
| Twitch | 1080p60, 6000 kbps | 6000 kbps [Call; official page could not be read] |
| YouTube | 1080p60, 8000 kbps | 17000 kbps |
| Kick | 1080p60, 8000 kbps | 8000 kbps |

Keyframes every 2 seconds, stereo AAC at 48 kHz. If the upload can't keep up, the app drops video up to the next keyframe, keeps audio, and shows a dropped-frame count. It does not change bitrate mid-stream.

## Errors the user should understand

- Login code expired: offer a new one.
- Login revoked or expired: ask to reconnect, keep other settings.
- Wrong key or refused stream: say the platform refused it.
- YouTube live streaming not enabled on the channel: explain where to enable it.
- Console clock wrong: say so, because secure connections will fail.
- ELF loader not reachable: explain that capture cannot restart.

## Pitfalls and unknowns

| Risk | Plan |
|---|---|
| Opening the tile disturbs the game | First console test; if it fails, revisit the design before going on |
| Capture settings wrong for a firmware | Refuse unknown versions; list tested versions separately from expected ones |
| Capture layouts differ between firmware families | Use the layout measured for each family, never a guess |
| HDR, VRR and 120 Hz output untested | Tell users to use SDR at 60 Hz until tested |
| Protected scenes may be black | Leave the system's protection alone |
| Long sessions untested | Two-hour console test before release |

## Testing

**On the Mac:** sign-in flows against fake platform servers, RTMP publishing into a local server with the result decoded by ffmpeg, slow and dropped connections, capture restarts, storage, access rules and privacy checks. The real `.elf` is also compiled.

**On the owner's PS5, in this order:**

1. Tile installs and opens while a game keeps running.
2. Capture works in that game.
3. Capture recovers after switching games.
4. A private YouTube stream, then Twitch and Kick, with picture and sound checked.
5. Two-hour stream.

Until these pass, the app is described as built but not proven on a console.

## Left to the builder

File layout, internal message format, page styling, retry timings, port numbers and the final title ID.
