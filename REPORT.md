# Build report

ESP-IDF 6.1, target ESP32-S3. The merged image is `release/grumbletone-aipi-lite-merged.bin`, flash at `0x0`.

The firmware talks to Gemini Live over Wi-Fi, stores the owner's API key in NVS, and can sync notebooks to Google Drive with the owner's own OAuth client. No API key, Wi-Fi password, or OAuth secret is compiled into the image.

This build was compiled and previewed on a host. It has not been run on the AIPI Lite.

## Test first

Back up the stock 16 MB flash, flash the merged image at `0x0`, complete the setup page with your own Wi-Fi and Gemini key, then tap the right button and ask a short question.
