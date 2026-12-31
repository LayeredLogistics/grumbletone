# Grumbletone

Pocket bench-buddy firmware for the AIPI Lite. Grumbletone is a crotchety tube radio that talks straight to Google's Gemini Live API over Wi-Fi. There is no PC relay and no vendor cloud.

The board is an ESP32-S3-WROOM-1 N16R8 with an ES8311 codec, a 128x128 SPI LCD, two buttons, and a LiPo. Pin numbers and the ES8311 bring-up sequence follow the MIT-licensed [xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) AIPI Lite board definition.

This tree is a focused firmware rather than a full xiaozhi fork. Current xiaozhi is a multi-board cloud client: Opus to a relay, OTA activation, and an emoji UI. Grumbletone keeps the proven hardware map and replaces the server protocol with a board-agnostic Gemini Live component.

## What it does

- Push-to-talk Gemini Live audio: 16 kHz PCM up, 24 kHz PCM down.
- Default model `gemini-live-1`, editable on the setup page.
- Session resumption, context-window compression, and reconnect after `goAway`.
- Gemini Live extras enabled for `gemini-live-1`: Google Search beside the function tools, input and output transcription, and proactive audio. Code execution and affective dialog are not supported on this Live model, so they stay off.
- Barge-in: tap the right button while it is talking to interrupt and listen.
- Bitmap radio face from the approved Direction A art, with moods, plus `set_emotion`. Idle, listening, thinking, and warming use the neutral face with overlays. Talking uses the happy talking frame. Surprised, fed up, and error use their own frames. The magic eye is a green fan with a moving shadow wedge. Battery percent sits in small amber digits at the top right, updated at most every 30 seconds. Tubes dim below about 30%, and the radio grumbles once when low and again when critical.
- Info cards, including resistor color bands, sketch diagrams, and an optional subtitle ticker.
- Bench timers and reminders with `set_timer`. They keep running offline, chime when done, and show in the menu.
- Walk-me-through mode with `start_steps`. One step per card. Left tap goes next, left hold goes back, and voice can advance or end the steps.
- Reading log with `log_reading`. Measurements are timestamped into the topic notebook. `recall_reading` and `compare_reading` look them up.
- Parts on hand with `add_part`, `remove_part`, and `find_part`.
- Daily recap: ask what we did today. The radio reads the ledger, notebooks, and readings.
- Session transcripts: each talk saves the input and output text as Markdown under the active topic, with a size cap.
- Notebook ledger in a 4 MB SPIFFS partition.
- Optional Google Drive sync with the `drive.file` scope only. Notebooks, readings, parts, the ledger, and transcripts go to a `Grumbletone` folder. A bug report writes `BUG-<date>-<topic>.md`.
- Shared Drive mail: the main channel is `Grumbletone/INBOX.md`. Assistants append dated entries with a `Project:` line, and the radio files each one in that topic notebook. Wrap-ups go to `Grumbletone/OUTBOX.md`. A dictated message for one assistant goes to `Grumbletone/<topic>/OUTBOX.md`.
- Idle antics: when left alone he sometimes dozes, tunes, fiddles the knobs, or mutters. The sounds are local. He does not open a Gemini session on his own.
- Quiet hours, default 10 PM to 7 AM America/New_York, set on the setup page. Volume drops, tubes dim, and idle antics stay silent.
- Mood memory: early morning, errors, and a low battery make him crankier. A finished timer or `mark_done` cheers him up. The mood feeds the prompt and the idle face.
- OTA updates over Wi-Fi from an HTTPS URL on the setup page or the Update menu item. A bad image rolls back on the next boot.
- Per-topic character cards. An unknown topic gets a generated character and a tuning handoff.

Bench mode uses the free ESP-SR wake word "Hi ESP" (`wn9_hiesp`). Say "Hi ESP", then speak. After the reply, the radio listens for the wake word again. The right button still starts push-to-talk. Turn `CONFIG_GRUMBLE_WAKE_WORD` off at build time to keep continuous hands-free listening. If the wake model fails to start, bench mode falls back to hands-free listening.

## Controls

| Action | What it does |
| --- | --- |
| Right tap | Start talking. Tap again to send. While it is speaking, tap to interrupt and listen. |
| Left tap | Flip through the last 20 info cards. In a walk-me-through, go to the next step. In the menu, move to the next item. |
| Left hold, about 1 s | Dismiss a card, leave the menu, or leave the volume screen. In a walk-me-through, go back one step. |
| Left hold, 3 s | Power off on battery. The left button is also the power button. |
| Both buttons, about 1 s | Open the menu. If pocket lock is on, this unlocks. |

Menu items: Characters, Ledger, Tools, Timers, Subtitles, Bench mode, Volume, Wi-Fi setup, Link Drive, Sync Drive, Update, Pocket lock. Tools work with no Wi-Fi and no key: resistor bands, Ohm's law, unit conversion, capacitor codes, and a queued note for the next online session. Timers lists the reminders that are still running. Link Drive shows a code for google.com/device. Left hold hides that code screen while linking continues.

Right button is GPIO42. Left button is GPIO1. The module BOOT button under the back cover is GPIO0 and is only for the ROM bootloader. Holding the side buttons does not matter for flashing.

## First boot

1. Back up the stock flash first. See [Flashing](#flashing).
2. Flash `release/grumbletone-aipi-lite-merged.bin` at address `0x0`.
3. The screen shows `SETUP` and an access point named `Grumbletone-XXXX`.
4. Join that open network from a phone or laptop.
5. Open `http://192.168.4.1`.
6. Enter the Wi-Fi name, Wi-Fi password, and a Gemini API key. The model field can stay `gemini-live-1`. Drive client id and secret are optional. Quiet hours default to 22 and 7.
7. Save. The device reboots, joins Wi-Fi, and waits on the radio face.
8. Tap the right button, speak, tap again.

The key and Wi-Fi password are stored in NVS on the device. They are not compiled into the firmware.

To change Wi-Fi or the key later, open the menu and choose Wi-Fi setup. Leave the key field blank to keep the key already stored.

## Key safety

Use a dedicated Gemini API key with a spending cap. Do not paste a key that also unlocks billing, mail, or other Google projects. Anyone who can open the setup page while the device is in setup mode can replace the stored key, so do setup on a network you control and leave setup when you are done.

The firmware never logs the key.

## Build

Needs ESP-IDF 6.1.

```bash
. /path/to/esp-idf/export.sh
idf.py set-target esp32s3
idf.py build
idf.py merge-bin -o release/grumbletone-aipi-lite-merged.bin
```

The merged image includes the bootloader, partition table, OTA data, the app at `0x20000`, and the wake model at `0xa20000`.

The app fits either 3 MB OTA slot. Notebooks use the 4 MB `storage` partition. The Hi ESP model sits in the 1 MB `model` partition and is included in the merged image. This layout replaces the earlier factory partition, so the first flash of this build must be the full merged image at `0x0`.

Host previews of the face, cards, and sample sketches are in `preview/`. The face GIFs, including the knob gag, tube pop, and handoff, are rendered by the firmware face code. Rebuild them with `/usr/bin/python3 preview/render_faces.py`. The build converts `art/` PNGs to RGB565 arrays with `tools/png_to_rgb565.py`.

## Flashing

Use Chrome or Edge and a data USB-C cable. The AIPI Lite shows up as the ESP32-S3 native USB serial device. A button hold is not normally required.

### Back up the stock flash first

```bash
esptool.py --chip esp32s3 read_flash 0 0x1000000 aipi_factory.bin
```

Keep `aipi_factory.bin` somewhere safe. It is the whole 16 MB flash.

### Browser flasher

1. Open [Espressif esptool-js](https://espressif.github.io/esptool-js/) in Chrome.
2. Click Connect and pick the serial port.
3. Set flash address to `0x0`.
4. Choose `grumbletone-aipi-lite-merged.bin`.
5. Click Program and wait for the write to finish.
6. Reset or replug the board.

### esptool

```bash
esptool.py --chip esp32s3 --baud 460800 write_flash 0x0 release/grumbletone-aipi-lite-merged.bin
```

### Restore the stock flash

```bash
esptool.py --chip esp32s3 write_flash 0x0 aipi_factory.bin
```

## If something fails

A missing Wi-Fi name or API key opens the setup portal. It does not reboot in a loop. If the saved network is down, the radio stays usable offline and the menu Tools still work.

A failed Gemini connection, a rejected key, or a dropped link shows the popped-tube error face and a short hint. Tap the right button to try again.

A codec or display init failure stays on that error face. The firmware does not abort and restart.

## First hardware checks

This build was compiled, not run on the board. On first boot, check:

- The picture is upright and the colors are not swapped. The panel init follows xiaozhi's ST7789 setup: swap XY, mirror X, BGR. One community dump called the panel ST7735. If the screen is noise, that init is the first thing to revisit.
- Right button talks, left button flips cards.
- Speaker and mic both work. The codec runs at 24 kHz; mic audio is resampled to 16 kHz for Gemini.
- On battery, the unit stays on. GPIO10 is the power-hold latch and is driven high before `app_main`.
- GPIO8 reports USB present. Battery percent comes from GPIO2 ADC, using the AIPI Lite divider curve. Treat it as an estimate until checked on the board.
- If the face shows ERROR, read the hint under the tubes. A bad key or model id should say so, then wait for a right-button tap.

## First-boot checklist

Use this list on the board. The firmware was compiled here and has not been run on hardware.

## Test first

1. Setup portal, then a short spoken question.
2. Ask for a resistor value and confirm a card appears. Left tap flips cards, left hold dismisses.
3. Ask for a voltage divider sketch and confirm a bold diagram card appears.
4. Both buttons open the menu. Toggle subtitles and pocket lock.
5. Say "jot that down" on a named topic, then "let's work on" that topic and watch for the tuning handoff.
6. Ask for a one-minute timer, then confirm the alarm screen and chime. Dismiss it with a tap.
7. Ask for a three-step walk-me-through. Left tap advances, left hold goes back.
8. Log a measurement, then ask what the last reading was.
9. Add a part, then ask whether it is on hand.
10. Ask what we did today and confirm the recap mentions the note or reading.
11. After a short talk, the topic transcript should contain the spoken text once the turn ends.
12. If Drive is linked, say "file a bug report" and confirm a `BUG-` file appears in the `Grumbletone` folder after the next sync. Say "tell the Tankard bot" a short message and confirm `Grumbletone/Tankard/OUTBOX.md` gets the entry.
13. Confirm the dial shows a battery number, and that Tools still work with Wi-Fi down.
14. After this layout change, flash the merged image at `0x0`. A later update can use the HTTPS URL and the Update menu item.

## Layout

- `components/gemini_live/` — Gemini Live protocol. No board or UI headers.
- `main/` — AIPI Lite hardware, face, cards, sketches, menu, notebooks.
- `preview/` — host GIFs of the face, cards, and sample sketches.
- `release/grumbletone-aipi-lite-merged.bin` — flash at `0x0`.

## Google Drive

Drive sync is optional. The firmware never ships an OAuth client id or secret.

1. In Google Cloud Console, create or pick a project and enable the Google Drive API.
2. Configure the OAuth consent screen. Add the scope `https://www.googleapis.com/auth/drive.file` only.
3. Create an OAuth client of type **TVs and Limited Input devices**.
4. Open the setup page and enter that client id and client secret. They stay in NVS.
5. Join Wi-Fi, open the menu, and choose Link Drive. The screen shows the verification URL and a user code.
6. On a phone, open the URL, sign in, and enter the code. The refresh token is stored in NVS.

The device asks only for `drive.file`, so it can see files it created. Sync runs in the background, retries with backoff, and does not block talking.

At link time the device creates one shared inbox, `Grumbletone/INBOX.md`, and the wrap-up file `Grumbletone/OUTBOX.md`. The top of `INBOX.md` states the house rule: at the end of a work session, or when a fix lands, Grumbletone writes a short wrap-up to `Grumbletone/OUTBOX.md` for the owner's other assistants. When a topic folder is created, the device also creates `Grumbletone/<topic>/OUTBOX.md` for dictated messages. Each topic folder also holds `notes.md`, `readings.json`, and `transcript.md`.

The device can only see files it created, because it uses the `drive.file` scope. Other assistants can still read and edit those files in the owner's Drive.

The shared inbox is the main channel. Every assistant appends a dated entry at the end of `Grumbletone/INBOX.md`, below `## New`, and tags it with a `Project:` line. The radio routes that entry to the matching topic notebook.

```
## 2026-12-31 20:10
Project: Tankard
From: Tankard bot
The left tread motor is stalling.
```

The radio polls the inbox about every two minutes while online, and again at session start. It imports new entries into the matching notebook and moves them under `## Read`. The next session mentions the note, for example "Tankard's bot left you a note."

A dictated message, such as "tell the Tankard bot the left tread motor is stalling", is written to `Grumbletone/Tankard/OUTBOX.md`:

```
## 2026-12-31 20:15
To: Tankard bot
The left tread motor is stalling.
```

House rule: at the end of a work session, or when a fix lands, Grumbletone writes a short wrap-up to the root `Grumbletone/OUTBOX.md`, tagged by project, and grumbles about the paperwork:

```
## 2026-12-31 20:40
Project: Tankard
Done: replaced the left tread fuse
Next: retest the motor under load
Check: fuse holder tension
```

## OTA updates

Put an HTTPS URL for `grumbletone.bin` on the setup page. The menu item Update downloads it into the spare OTA slot, checks the image, and reboots. If the new image fails before it marks itself valid, the bootloader returns to the previous slot.

The first install of this dual-OTA layout still needs a USB flash of the merged image. Later updates can use the URL and do not need a PC.

## Sketch cards

`show_sketch` draws on the 128x128 card. Origin is top-left, x right, y down, coordinates 0 to 127. A sketch may have a title, a background of `ink` or `dim`, and up to 24 elements. Stroke width is 1 to 3, and 2 is the readable default. Colors are `amber`, `brass`, `green`, `cream`, `red`, `dim`, and `ink`. Unknown colors become amber. Bad JSON or a sketch with nothing drawable is rejected and no card is stored. Out-of-range numbers are clamped. Unknown ops are dropped.

| Op | Fields |
| --- | --- |
| `line` | `x1 y1 x2 y2` |
| `polyline` | `pts` as flat x,y pairs, up to 16 points |
| `rect` | `x y w h`, optional `fill`. `w` and `h` are the size. `sw` is the stroke. |
| `circle` | `x y r`, optional `fill` |
| `arc` | `x y r a0 a1`. 0 degrees points right. Angles run counter-clockwise. |
| `arrow` | `x1 y1 x2 y2`, head at `x2 y2` |
| `text` | `x y s`, `size` `tiny` or `large`, at most 16 characters |
| `resistor` | center `x y`, `dir` `h` or `v`, `len` 16 to 80 |
| `cap`, `diode`, `battery`, `switch` | center `x y`, `dir` `h` or `v`. `diode` may set `led`. `switch` may set `closed`. |
| `gnd` | `x y` at the top of the ground symbol |

Keep drawings bold and sparse. Leave the top 12 pixels clear when a title is set, and keep labels above the subtitle ticker. Sketch cards stay in the same 20-card history as the other cards.
