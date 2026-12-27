<p align="center">
  <img src="banner.png" alt="GoLive for PS5 banner" width="100%">
</p>

# GoLive for PS5

**Stream from your jailbroken PS5 to Twitch, YouTube and Kick, with no capture card and no PC.**

GoLive is an ELF payload that adds a home screen tile to your PS5. Once your accounts are connected, you can go live from the console in a few clicks.

> **Early build.** Streaming, remote control, the webcam and its frame, and the microphone have worked on one PS5. These haven't been confirmed on a console yet: other firmware versions, games in 120 Hz, switching games while live, long streams and account login.

## Features

- Streams to **Twitch**, **YouTube** and **Kick**.
- Puts a **USB webcam** over your game, in any corner and three sizes, with a frame in ten colors.
- Adds your **microphone**, including an XLR mic on a USB mixer that the PS5 supports.
- **Remote control** from a computer, phone or tablet on the same network.
- Adds its own **home screen tile**, and opens by itself after the payload is loaded.
- Connects accounts by **QR code**, so you enter your keys on your phone and not with the console keyboard.
- Encrypts the keys and logins it saves.

## Quick start

1. Send the GoLive `.elf` payload to your jailbroken PS5. The app opens automatically.
2. Choose **Scan QR** next to a platform and scan the code with your phone.
3. Enter your **stream key**. For Kick, enter the **stream key and URL**. Then save it.
4. Press **Go live** and open a game.

Once your keys are saved, you only need to press **Go live** on later runs. [What changed in each version](CHANGELOG.md)

## Roadmap

- [x] Built-in **overlays**: a webcam frame
- [x] Support for **third-party webcams** (tested with an Elgato Facecam 4K)
- [x] Support for **XLR mics** (tested with a SteelSeries Alias Pro mixer)
- [ ] Built-in **chat** features
- [ ] An option to change the stream latency setting

## You need

- A jailbroken PS5 with an ELF loader that stays running on port 9021. GoLive uses it again each time it starts capture.
- An account that is allowed to stream. YouTube can take 24 hours to turn on live streaming for a channel.

## Install

Send `golive.elf` to the console:

```bash
python3 tools/deploy.py <PS5 address> 9021 golive.elf
```

GoLive opens its page in the PS5's browser, with the steps to follow, and adds a tile to the home screen. After a restart the tile stays, but send the `.elf` again before opening it.

## Connect an account

| | Scan QR | Enter key |
|---|---|---|
| Twitch | Account login, or a phone page for the key | Stream key |
| YouTube | Account login, or a phone page for the key | Stream key |
| Kick | Phone page for the server URL and key | Server URL and stream key |

Account login needs an app ID that you register yourself, once (see [Turn on account login](#turn-on-account-login)). Kick has no login made for TVs, so its QR code opens a page on your phone where you paste the key. That page comes from the PS5 itself, works once, and ends after 10 minutes. The key isn't encrypted on its way across your home network, so use a Wi-Fi network you trust.

Then choose **Go live**. GoLive keeps running in the background. If no game is open, it waits and starts streaming when you open one. If a game is already open, go back to it within about 45 seconds.

If you close the game, GoLive ends the stream after about 2 minutes without a picture and starts a new one when the next game opens. Choose **Stop** to end this.

Broadcasts made through YouTube account login are unlisted unless you change it. With a pasted YouTube key, set the visibility in YouTube Studio.

## Turn on account login

Stream keys work without this. To connect by scanning a QR code instead, register your own free app, then choose **Twitch QR login: Set up** or **YouTube QR login: Set up** in GoLive. You can type the details on the PS5 or paste them on your phone.

**Twitch**
1. In the [Twitch developer console](https://dev.twitch.tv/console/apps), register an application. The redirect URL isn't used; `http://localhost` is fine.
2. Choose the client type **Public**, so no secret is needed.
3. Enter the client ID in GoLive.

**YouTube**
1. In the [Google Cloud console](https://console.cloud.google.com/), create a project and enable **YouTube Data API v3**.
2. Set up the OAuth consent screen with the scope `https://www.googleapis.com/auth/youtube`, and add yourself as a test user.
3. Create an OAuth client ID of the type **TVs and Limited Input devices**.
4. Enter the client ID and client secret in GoLive.

While your Google app is in testing, logins end after 7 days and you connect again.

## Webcam, overlay and microphone

Next to **Remote control** are three switches: **Mic**, **Webcam** and **Webcam frame**. Green is on, red is off, and amber is on but needs attention, with the reason below. They work while you stream, and also from a paired device.

- **Webcam:** a USB webcam plugged straight into the PS5, shown over your game. It needs to follow the USB Video Class, as most webcams do. **Webcam position** moves it to any corner, and **Webcam size** makes it small, medium or large.
- **Webcam frame:** a border around the webcam. **Frame color** changes its color.
- **Mic:** the microphone chosen in the PS5's settings, including a USB mixer, added to the game's sound. It's only listened to while you stream.

You see the webcam and its frame on your own screen too, because GoLive streams a copy of it. They start a few seconds after a game opens.

They're drawn by a small program loaded into the PS5's own interface. If that interface restarts, GoLive tries another way, then leaves it alone. Don't use another overlay, such as an FPS counter, at the same time. System software 14 and later isn't supported for these three.

## Control it from another device

1. On the PS5, open GoLive and choose **Remote control**. It shows a web address and a code.
2. On a computer, phone or tablet on the same network, open that address in a browser and enter the code. Leave **Remember this device** on to skip this next time.

That device then has the same controls as the PS5. Each code works once and ends after 10 minutes or 5 wrong tries. Up to 4 devices can be paired, and a fifth replaces the oldest. **Remote control**, then **Disconnect all devices**, removes them all.

A remembered device reconnects by itself after the PS5 or GoLive restarts, until it goes unused for 90 days. GoLive saves only a hash of its pairing. The PS5 has to keep the same address on your network, so reserve one in your router if it changes. A device you don't remember is paired until GoLive restarts.

The connection isn't encrypted. Someone able to watch your network's traffic could take over the controls or see a key you type, so use it only on a network you trust.

## Quit GoLive

Choose **Quit GoLive** and press it again to confirm. It ends the stream, turns off the webcam, its frame and the microphone, and closes GoLive. Your settings are kept. To use GoLive again, send the same `.elf`; the PS5 doesn't need a restart.

A small, idle part stays in the PS5's interface until you restart it, because removing it could crash the interface. It draws and listens to nothing.

## Good to know

- One platform at a time, in 720p60 or 1080p60. No chat.
- Highest bitrates: Twitch 6000 kbps, Kick 8000, YouTube 17000.
- Starting or closing a game can stop the PS5's capture. GoLive restarts it, and viewers should see a pause of about 10 seconds.
- If the internet drops while you are live, GoLive keeps trying for 5 minutes.
- The PS5 blocks capture of some scenes and apps.
- Capture settings are included for many firmware versions from 3.20 to 14.23. Older ones are the least certain. An unknown version gets a clear message instead of a stream.

## Privacy

- GoLive never reads the MAC address, serial number or other console IDs.
- It looks at the firmware version in memory, only to choose the capture settings. It doesn't save, log, show or send it.
- It checks whether the open app is a game or one of the PS5's own apps, only to know when to start. It doesn't save, log, show or send which one.
- It connects only to the platform you choose. There is no GoLive server, and no analytics.
- The webcam is on only while its switch is on and a game is open, and the microphone only while you stream. Neither is recorded or saved.
- Only the PS5 itself can use the app page, unless you pair another device with a code from the PS5's screen. Unpaired devices can open only a one-time key page. Saved keys and logins are never shown on any page.
- Every connection to a platform is encrypted, and its certificate is checked.
- The `.elf` holds no accounts, keys or app IDs. Everyone enters their own.
- Stream keys, logins and app IDs are saved in `/data/golive/` on the console. They're encrypted (AES-256-GCM) with a random key made on your console the first time it saves something, and kept in `/data/golive.key`. A copy of the `golive` folder can't be read without that key. Other homebrew running on the same console can read both files, so this doesn't protect you from software you don't trust. **Disconnect** deletes that platform's key or login. **Remove app ID**, under its QR login setting, deletes the app ID.

## Build

On an Apple silicon Mac with Homebrew:

```bash
brew install llvm lld ffmpeg
```

```bash
make -j6 test
```

```bash
make
```

The first build downloads the PS5 SDK, mbedTLS and a certificate list, and checks each against a known checksum. ffmpeg is used only by the tests.

## Contributing

Issues and pull requests are welcome. For a bug, please include your console's firmware version and the steps to reproduce it. Never post your stream keys.

## Credits and licence

GPL-3.0-or-later; see `LICENSE`.

- The program in the PS5's interface is adapted from [Common FPS for PS5](https://github.com/porhe911/Common-FPS-for-PS5) by porhe911, with changes from [SimpleFPS](https://github.com/khalifa007/SimpleFPS) by khalifa007 and [ps5-hud-dualsense-overlay](https://github.com/erickdavestech/ps5-hud-dualsense-overlay) by erickdavestech. Making pictures from memory follows [ps5-mono-overlay](https://github.com/xCENTx/ps5-mono-overlay) by xCENTx. `third_party/shsrv` is from [shsrv](https://github.com/ps5-payload-dev/shsrv) by John Törnblom. All GPL-3.0-or-later.
- How to read the microphone comes from findings shared by Booskazed in [ps5-discord](https://github.com/abhi245y/ps5-discord) and by the [ps5upload](https://github.com/phantomptr/ps5upload) project.
- [stb_image](https://github.com/nothings/stb) by Sean Barrett (public domain or MIT).
- Capture, sound and H.264 packaging adapted from [ps5-web-stream](https://github.com/heydemoura/ps5-web-stream) by heydemoura (GPL-3.0).
- Capture settings for each firmware from [PBS-Payload](https://github.com/seregonwar/PBS-Payload) by seregonwar (GPL-3.0).
- Tile installation follows the [Homebrew Launcher](https://github.com/ps5-payload-dev/websrv), built with the [PS5 payload SDK](https://github.com/ps5-payload-dev/sdk), both by John Törnblom and contributors (GPL-3.0-or-later).
- [mbedTLS](https://github.com/Mbed-TLS/mbedtls) (Apache-2.0 or GPL-2.0-or-later), [QR Code generator](https://www.nayuki.io/page/qr-code-generator-library) by Project Nayuki (MIT) and Mozilla's certificate list from [curl](https://curl.se/docs/caextract.html) (MPL-2.0).

This is an independent community project. It isn't affiliated with or endorsed by Sony, Twitch, YouTube or Kick.
