set(FACE_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/face_gen")
set(FACE_ART_CC "${FACE_GEN_DIR}/face_art.cc")
file(MAKE_DIRECTORY "${FACE_GEN_DIR}")
execute_process(
    COMMAND /usr/bin/python3 "${CMAKE_CURRENT_LIST_DIR}/../tools/png_to_rgb565.py"
            "${CMAKE_CURRENT_LIST_DIR}/../art" "${FACE_GEN_DIR}"
    RESULT_VARIABLE FACE_ART_RESULT
)
if(NOT FACE_ART_RESULT EQUAL 0)
    message(FATAL_ERROR "face art conversion failed")
endif()

idf_component_register(
    SRCS
        "main.cc"
        "display.cc"
        "audio_hw.cc"
        "wifi_portal.cc"
        "settings_store.cc"
        "face.cc"
        "${FACE_ART_CC}"
        "cards.cc"
        "menu.cc"
        "notebooks.cc"
        "wake_word.cc"
        "sketch.cc"
        "battery.cc"
        "offline.cc"
        "timers.cc"
        "steps.cc"
        "parts.cc"
        "transcripts.cc"
        "drive.cc"
        "idle.cc"
        "quiet.cc"
        "mood.cc"
        "ota.cc"
    INCLUDE_DIRS "." "${CMAKE_CURRENT_BINARY_DIR}/face_gen"
    REQUIRES
        gemini_live
        espressif__esp-sr
        driver
        esp_lcd
        esp_wifi
        esp_http_server
        esp_http_client
        esp_https_ota
        app_update
        nvs_flash
        spiffs
        espressif__cjson
        mbedtls
        esp_event
        esp_netif
        esp_timer
        esp_adc
        esp_driver_i2s
        esp_driver_i2c
        esp_driver_spi
        esp_driver_gpio
        esp_driver_ledc
        esp_hw_support
        esp_mm
        esp_netif
        lwip
)
