# Build report

ESP-IDF 6.1, target ESP32-S3. The merged image is `release/grumbletone-aipi-lite-merged.bin`, flash at `0x0`.

This build fixes the Gemini Test failure on the previous image. The face banner `TLS CERT FAILED FLAGS=0x3FCC0BC0` was not a certificate result. That value is a DRAM address. The websocket client can post its ERROR event before it copies the TLS verify flags, and the firmware treated the leftover word as a cert failure.

Test, the face, and serial now report SNTP time, DNS (getaddrinfo code and the resolver), TCP errno, and TLS separately. Certificate flags are printed only when they are a real mbedTLS bitmask, with names such as EXPIRED, FUTURE, and NOT_TRUSTED. Certificate date checks are enabled. SNTP starts as soon as the station has an address, the random startup delay is off, and TLS waits until the clock is in 2026 or later. If SNTP times out, the page says so and shows the unix time.

The full certificate bundle is still in the image, including GTS Root R1, R2, R3, R4, GlobalSign Root CA, and GlobalSign ECC Root CA R4. The live chain for `generativelanguage.googleapis.com` is issued by GTS WR2 under GTS Root R1.

In setup mode the station DNS from the hotspot is saved and restored after the access point starts. The DHCP server offers `192.168.4.1` only to phones on the setup network. The captive DNS socket listens on `192.168.4.1` and ignores the radio's own queries. Outbound sockets use the station as the default route. If the hotspot resolver fails, lookup retries with `8.8.8.8` and `1.1.1.1`. The same Test path runs while the phone is on the device access point and after the portal is closed.

No API key, Wi-Fi password, or OAuth secret is compiled into the image.

## Test first

Back up the stock 16 MB flash, flash the merged image at `0x0`, and listen for the boot chime. Complete the setup page with your own Wi-Fi and Gemini key. If Wi-Fi fails, read the reason on the screen and on `192.168.4.1`. Press Test and read the SNTP line and the DNS, TCP, or TLS line. The same text is on the error face.
