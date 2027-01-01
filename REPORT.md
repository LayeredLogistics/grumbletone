# Build report

ESP-IDF 6.1, target ESP32-S3. The merged image is `release/grumbletone-aipi-lite-merged.bin`, flash at `0x0`.

This build stops the setup boot loop. Face buffers and the display frame now live in PSRAM, Wi-Fi prefers PSRAM, and WakeNet stays unloaded during setup. The previous image ran out of internal RAM when the setup access point started. The previous image scanned every Wi-Fi channel inside the first page request, so `http://192.168.4.1` never answered. The scan now runs once before the setup network starts, and the page uses that cached list. Android should open the sign-in page by itself. App logs go to the native USB Serial/JTAG port, and a status line prints every 5 seconds. The setup page shows key fields in plain text, saves a masked confirmation, and can test the Gemini key.

No API key, Wi-Fi password, or OAuth secret is compiled into the image.

## Test first

Back up the stock 16 MB flash, flash the merged image at `0x0`, and listen for the boot chime. Complete the setup page with your own Wi-Fi and Gemini key. If Wi-Fi fails, read the reason on the screen and on `192.168.4.1`.
