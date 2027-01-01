idf_component_register(
    SRCS "gemini_live.cc"
    INCLUDE_DIRS "include"
    REQUIRES esp_websocket_client espressif__cjson mbedtls esp_timer freertos esp_http_client esp-tls lwip esp_hw_support
)
