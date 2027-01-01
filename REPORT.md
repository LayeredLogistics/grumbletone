# Build report

ESP-IDF 6.1, target ESP32-S3. The merged image is `release/grumbletone-aipi-lite-merged.bin`, flash at `0x0`.

This build targets the slow, choppy Gemini Live reply. Push-to-talk already streamed 16 kHz mic audio and sent `activityEnd`, and the codec already runs at 24 kHz, matching the downlink. The reply still stalled because the websocket client used an 8 KB buffer, allocated that buffer on every receive, shared one lock between send and receive, and parsed every audio frame with cJSON on the websocket task. The speaker ring was 2 seconds and dropped samples when it filled, and playback started on the first chunk with no pre-roll. Tools were declared BLOCKING, so the model waited after each card or search-side call. `thinkingLevel` is now set to `MINIMAL`, tools are `NON_BLOCKING`, audio `data` fields are extracted without a JSON tree, the websocket buffer is 32 KB in PSRAM, send and receive use separate locks, and the speaker uses a 6 second PSRAM ring with a 250 ms pre-roll. Wi-Fi power save is held off for the session. Serial and the setup page print release-to-playback timings, underruns, and buffer fill.

This build fixes the Gemini TLS handshake failure `mbedtls=-0x3000`. In the mbedTLS shipped with ESP-IDF 6.1, `-0x3000` is `MBEDTLS_ERR_X509_FATAL_ERROR`: "X509 - A fatal error occurred, eg the chain is too long or the vrfy callback failed". It is a real X.509 code, not a PSA status and not an esp-tls wrapper. `MBEDTLS_ERR_SSL_ALLOC_FAILED` is PSA `-141`. After a failed verify callback, mbedTLS remaps `MBEDTLS_ERR_X509_CERT_VERIFY_FAILED` to `-0x3000` and sets the flag word to `0xFFFFFFFF`, which is why the Test page showed the handshake code and no usable cert flags.

The live chain from `generativelanguage.googleapis.com:443` is leaf `CN=upload.video.google.com`, intermediate WR2, then GTS Root R1 cross-signed by `CN=GlobalSign Root CA, OU=Root CA, O=GlobalSign nv-sa, C=BE`. The full ESP certificate bundle contains GTS Root R1, and that bundle key matches the presented root and verifies WR2. The bundle does not contain the classic GlobalSign Root CA that signed the presented GTS Root R1. Mozilla still ships GlobalSign R3, R4, R5, R6, R46, and E46.

With `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY` off, the bundle uses a dummy CA and a verify callback. mbedTLS walks the presented chain to the cross-signed GTS Root R1, the callback looks up that certificate's issuer, GlobalSign Root CA is missing, and the callback returns verify failed. That becomes handshake `-0x3000`. Clock, DNS, TCP, SNI, TLS 1.2, ECDHE-ECDSA, AES-GCM, secp256r1, X25519, and the 16 KB / 4 KB dynamic record buffers were already in place. PSA crypto is initialized at startup. Host TLS 1.2 to the same name negotiates `ECDHE-ECDSA-AES256-GCM-SHA384` and verifies.

Cross-signed bundle verification is now enabled. The CA callback trusts WR2 because its issuer GTS Root R1 is in the bundle, without needing the missing GlobalSign cross-sign. Test, Live, and serial print the mbedTLS code and `mbedtls_strerror` text if a handshake still fails. Heap free for internal RAM and PSRAM is logged before and after the TLS probe.

SNTP still runs before TLS. Station DNS and the default route stay in place while the setup access point is up. The same Test path runs with the phone on the device access point and after the portal is closed.

No API key, Wi-Fi password, or OAuth secret is compiled into the image.

## Test first

Back up the stock 16 MB flash, flash the merged image at `0x0`, and listen for the boot chime. Complete the setup page with your own Wi-Fi and Gemini key. If Wi-Fi fails, read the reason on the screen and on `192.168.4.1`. Press Test and read the SNTP line and the DNS, TCP, or TLS line. The same text is on the error face.
