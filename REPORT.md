# Build report

## What builds

ESP-IDF 6.1, target ESP32-S3. `idf.py build` completed cleanly. The merged image is `release/grumbletone-aipi-lite-merged.bin`, flash at `0x0`. A string scan of that image found no API key.

App size is about 1.14 MB in a 4 MB factory partition.

## Phases

1. Done. Gemini Live client, right-button push-to-talk, setup portal with API key stored in NVS, merged binary.
2. Done. Procedural radio face, moods from session state and downlink level, `set_emotion`.
3. Done. Cards, resistor bands, subtitle ticker, left-button history, menu, pocket lock.
4. Done. SPIFFS ledger and notebooks, character cards, generated characters, tuning handoff, session summary injected at setup.

Not in this build: Google Drive backup, and a trained wake-word model. Bench mode is continuous listening with server voice-activity detection.

## Hardware not verified

No board was attached for this run. Check on first boot:

- ST7789 init from xiaozhi (swap XY, mirror X, BGR, 20 MHz). If the panel is actually ST7735, the picture will be wrong.
- Button polarity is active-low with pull-ups, matching xiaozhi.
- ES8311 at I2C address 0x18, I2S pins from the AIPI Lite `config.h`.
- GPIO10 must stay high or battery power drops.
- Left button GPIO1 is also power. A 3 second hold powers off on battery.

## Test first

Back up the stock 16 MB flash, flash the merged image at `0x0`, complete the setup page, then tap the right button and ask a short question.
