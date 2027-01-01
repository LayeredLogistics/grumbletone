# Build report

ESP-IDF 6.1, target ESP32-S3. The merged image is `release/grumbletone-aipi-lite-merged.bin`, flash at `0x0`.

This build fixes the first hardware-test bugs: Wi-Fi join, the right-tube glow rectangle, the menu closing on first open, and silent local audio while offline.

No API key, Wi-Fi password, or OAuth secret is compiled into the image.

## Test first

Back up the stock 16 MB flash, flash the merged image at `0x0`, and listen for the boot chime. Complete the setup page with your own Wi-Fi and Gemini key. If Wi-Fi fails, read the reason on the screen and on `192.168.4.1`.
