# Build report

ESP-IDF 6.1, target ESP32-S3. The merged image is `release/grumbletone-aipi-lite-merged.bin`, flash at `0x0`.

This build fixes Gemini Live auth for `AQ.` keys, the PSRAM display strip corruption, and silent audio after the boot beep. Live now sends the key in the `x-goog-api-key` header. The setup Test button reports key, model, and Live socket. The screen and portal show the real DNS, TLS, HTTP, or websocket close error. Display strips wait for SPI DMA and sync the PSRAM framebuffer. Speaker writes no longer stop when a mic read fails, GPIO9 stays high, and local SFX play without a Gemini session.

No API key, Wi-Fi password, or OAuth secret is compiled into the image.

## Test first

Back up the stock 16 MB flash, flash the merged image at `0x0`, and listen for the boot chime. Complete the setup page with your own Wi-Fi and Gemini key. If Wi-Fi fails, read the reason on the screen and on `192.168.4.1`.
