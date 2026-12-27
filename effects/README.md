# Effects: webcam, overlay and microphone

GoLive starts `helper.elf` as a process of its own when one of the three is switched on, so a fault here can't end a stream.

- `helper.c` runs the webcam, loads the renderer once a game is open, and passes pictures and sound on.
- `webcam/` is the USB webcam driver. `make webcam-test` builds a page that only shows a webcam.
- `shellui/` loads `renderer.cpp` into the PS5's interface (SceShellUI), where it draws and reads the microphone.
- `wire.h` lists the messages between them, all on the console's loopback address.

`make test-uvc test-effects` runs the real driver, helper and renderer on a Mac against a pretend camera and interface. Credits are in the main README.
