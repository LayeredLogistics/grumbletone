# Grumbletone

Grumbletone is pocket firmware for the AIPI Lite. It turns the handheld into a crotchety 1930s tube-radio bench buddy that talks straight to Google's Gemini Live API over Wi-Fi. There is no PC relay and no vendor cloud.

You bring your own Gemini API key. Drive sync is optional, and it uses your own Google OAuth client. Neither secret is stored in this repository or compiled into the firmware.

## Preview

The face, cards, and sketches below are host renders of the same drawing code the radio uses.

| Idle | Talking | Surprised |
| --- | --- | --- |
| ![Idle face](preview/mood_idle.gif) | ![Talking face](preview/mood_talking.gif) | ![Surprised face](preview/mood_surprised.gif) |

| Listening | Thinking | Error |
| --- | --- | --- |
| ![Listening face](preview/mood_listening.gif) | ![Thinking face](preview/mood_thinking.gif) | ![Error face](preview/mood_error.gif) |

| Knob gag | Tube pop | Tuning handoff |
| --- | --- | --- |
| ![Knob pop and roll](preview/knob_gag.gif) | ![Tube pop](preview/tube_pop.gif) | ![Handoff static](preview/handoff.gif) |

| Resistor card | Divider sketch | Menu |
| --- | --- | --- |
| ![Resistor card](preview/card_resistor.gif) | ![Voltage divider sketch](preview/sketch_divider.gif) | ![Menu](preview/menu.gif) |

More frames are in [`preview/`](preview/).

## Hardware

The target board is the AIPI Lite:

- ESP32-S3-WROOM-1 N16R8, 16 MB flash, 8 MB PSRAM
- ES8311 codec, microphone, and speaker
- 128x128 SPI LCD
- Two buttons, left GPIO1 and right GPIO42
- LiPo battery, with the power latch on GPIO10

Pin numbers and the ES8311 bring-up sequence follow the MIT-licensed [xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) AIPI Lite board definition. This tree is a focused firmware, not a full xiaozhi fork. Grumbletone keeps that hardware map and talks Gemini Live directly.

## What you need

- An AIPI Lite
- A USB-C data cable
- 2.4 GHz Wi-Fi
- Your own Gemini API key from [Google AI Studio](https://aistudio.google.com/apikey)
- Optional: your own Google OAuth client if you want Drive sync

Use a dedicated Gemini key with a spending cap. Do not paste a key that also unlocks billing, mail, or other Google projects.

## Flash

Back up the stock flash before the first write. The merged image replaces the factory layout.

```bash
esptool.py --chip esp32s3 read_flash 0 0x1000000 aipi_factory.bin
```

Keep `aipi_factory.bin`. It is the whole 16 MB flash.

Flash `release/grumbletone-aipi-lite-merged.bin` at address `0x0`.

Browser:

1. Open [Espressif esptool-js](https://espressif.github.io/esptool-js/) in Chrome or Edge.
2. Connect and pick the ESP32-S3 serial port. A button hold is not normally required.
3. Set the flash address to `0x0`.
4. Choose `grumbletone-aipi-lite-merged.bin`.
5. Program, then reset or replug the board.

Command line:

```bash
esptool.py --chip esp32s3 --baud 460800 write_flash 0x0 release/grumbletone-aipi-lite-merged.bin
```

Restore the stock flash with:

```bash
esptool.py --chip esp32s3 write_flash 0x0 aipi_factory.bin
```

The first install of this dual-OTA layout needs that full merged image. Later updates can use an HTTPS URL and the Update menu item.

## First boot

1. After flashing, the screen shows `SETUP` and an open access point named `Grumbletone-XXXX`.
2. Join that network from a phone or laptop.
3. Android should open the sign-in page by itself. If it does not, open `http://192.168.4.1`.
4. Pick a 2.4 GHz network from the list, or type the name. The key fields are plain text, with Show/Hide, so a pasted key can be checked. Leave a field blank to keep the value already stored. Save, then confirm the masked first 4 and last 4 characters and the length. Test checks the clock, DNS, TCP, TLS, the Gemini key, the model id, and the Live socket once Wi-Fi is up. It reports the SNTP time, then `key OK`, `model OK`, and `Live socket OK`, or the step that failed. A DNS failure names the resolver. A TLS certificate failure names EXPIRED, FUTURE, or NOT_TRUSTED. A handshake failure prints the mbedTLS code and the `mbedtls_strerror` text. After a spoken turn, the setup page and serial log show a latency line: time from button release to activity end, first server message, first audio chunk, and playback start, plus underrun count and buffer fill. Reboot when the masks look right. The model field can stay `gemini-live-1`. Classic `AIza` keys and newer `AQ.` authorization keys are both accepted.
5. Drive client id and secret are optional. Leave them blank if you are not using Drive.
6. Quiet hours default to 22 and 7.
7. Save. The device reboots, plays a short boot chime, and joins Wi-Fi.
8. If the join fails, the screen shows the reason, such as `network not found` or `wrong password or auth fail`, and the setup network comes back.
9. Tap the right button, speak, then tap again. The speaker should already have chimed at boot, even before Wi-Fi is up.

The key and Wi-Fi password stay in NVS on the device. To change them later, open the menu and choose Wi-Fi setup. Leave the key field blank to keep the key already stored.

Anyone who can open the setup page while the device is in setup mode can replace the stored key, so do setup on a network you control and leave setup when you are done. The firmware never logs the key.

## Controls

| Action | What it does |
| --- | --- |
| Right tap | Start talking. Tap again to send. While it is speaking, tap to interrupt and listen. |
| Left tap | Flip through the last 20 info cards. In a walk-me-through, go to the next step. In the menu, move to the next item. |
| Left hold, about 1 s | Dismiss a card, leave the menu, or leave the volume screen. In a walk-me-through, go back one step. |
| Left hold, 3 s | Power off on battery. The left button is also the power button. |
| Both buttons, about 1 s | Open the menu. If pocket lock is on, this unlocks. Release both buttons before using the menu. |

Menu items: Characters, Ledger, Tools, Timers, Subtitles, Bench mode, Volume, Wi-Fi setup, Display, Link Drive, Sync Drive, Update, Pocket lock. Tools work with no Wi-Fi and no key.

Volume plays a short tone on each step. Display shows a 1-pixel border. Left tap cycles panel offsets, right tap saves the one where the border is complete, and left hold cancels.

The module BOOT button under the back cover is GPIO0 and is only for the ROM bootloader.

## What it does

- Push-to-talk Gemini Live audio: 16 kHz PCM up, 24 kHz PCM down.
- Default model `gemini-live-1`, editable on the setup page.
- Session resumption, context-window compression, and reconnect after `goAway`.
- Gemini Live extras for `gemini-live-1`: Google Search, input and output transcription, and proactive audio.
- Bitmap radio face with moods, plus `set_emotion`. Battery percent sits in amber digits at the top right.
- Info cards, resistor color bands, sketch diagrams, and an optional subtitle ticker.
- Bench timers, walk-me-through steps, a reading log, a parts drawer, and a daily recap.
- Session transcripts and a notebook ledger in flash.
- Optional Google Drive sync and a shared inbox for other assistants.
- Idle antics, quiet hours, and mood memory.
- Bench mode uses the free ESP-SR wake word "Hi ESP". Say "Hi ESP", then speak. The right button still starts push-to-talk.

## Google Drive

Drive sync is optional. The firmware never ships an OAuth client id or secret. Create your own:

1. In Google Cloud Console, create or pick a project and enable the Google Drive API.
2. Configure the OAuth consent screen. Add the scope `https://www.googleapis.com/auth/drive.file` only.
3. Create an OAuth client of type **TVs and Limited Input devices**.
4. Open the setup page and enter that client id and client secret. They stay in NVS.
5. Join Wi-Fi, open the menu, and choose Link Drive. The screen shows the verification URL and a user code.
6. On a phone, open the URL, sign in, and enter the code. The refresh token is stored in NVS.

The device asks only for `drive.file`, so it can see files it created. Other assistants can still read and edit those files in your Drive.

At link time the device creates `Grumbletone/INBOX.md` and `Grumbletone/OUTBOX.md`. Assistants append dated inbox entries with a `Project:` line. The radio files each entry in the matching notebook and moves it under `## Read`. A dictated message for one assistant goes to `Grumbletone/<topic>/OUTBOX.md`. At the end of a work session, or when a fix lands, Grumbletone writes a short wrap-up to the root `Grumbletone/OUTBOX.md`.

## Build

Needs ESP-IDF 6.1.

```bash
. /path/to/esp-idf/export.sh
idf.py set-target esp32s3
idf.py build
```

The merged image includes the bootloader, partition table, OTA data, the app at `0x20000`, and the wake model at `0xa20000`. Rebuild the checked-in flash image with the offsets in the ESP-IDF flash command printed by `idf.py build`.

Host previews are rebuilt with `/usr/bin/python3 preview/render_faces.py`. The firmware build converts `art/` PNGs to RGB565 arrays with `tools/png_to_rgb565.py`.

## If something fails

A missing Wi-Fi name or API key opens the setup portal. It does not reboot in a loop. If the join fails, the screen and the setup page show the last reason in plain words, and the setup network opens again. The radio stays usable offline, the boot chime and menu tools still work, and quiet hours stay off until the clock has synced.

Open the native USB serial port. The console is USB Serial/JTAG, so ESPWebTool and a normal terminal both see the app logs. A status line prints every 5 seconds with the Wi-Fi mode, AP address, DHCP clients, web server, station state, last disconnect reason, and free heap. If USB is plugged in at boot, the firmware waits 2 seconds so a terminal can attach. The menu has API KEY, which shows the masked secrets, and RESTART. Look for `wifi` join lines, `STA_DISCONNECTED reason=`, and `audio_hw` codec and amp-enable lines.

A failed Gemini connection, a rejected key, or a dropped link shows the popped-tube error face, a tube-pop sound, and the real failure: SNTP timeout and the current time, DNS with the resolver address, TCP errno, TLS certificate flags, the mbedTLS handshake code and strerror text, HTTP status with Google's message, or the websocket close code and reason. The same text is on the setup page. Tap the right button to try again. Local sounds do not need a Gemini session: boot chime, button clicks, error tube-pop, and idle tuning crackle.

This build was compiled and previewed on a host. It has not been run on the AIPI Lite. On first boot, check that the picture is upright, both buttons work, and the speaker and mic both work. The panel init follows xiaozhi's ST7789 setup. If the screen is noise, that init is the first thing to revisit.

## Layout

- `components/gemini_live/` — Gemini Live protocol. No board or UI headers.
- `main/` — AIPI Lite hardware, face, cards, sketches, menu, notebooks.
- `art/` — Direction A face frames.
- `preview/` — host GIFs of the face, cards, and sample sketches.
- `release/grumbletone-aipi-lite-merged.bin` — flash at `0x0`.

## License

MIT. See [LICENSE](LICENSE). Copyright 2026 Norman Henderson.
