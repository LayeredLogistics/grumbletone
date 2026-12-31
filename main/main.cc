#include "audio_hw.h"
#include "cards.h"
#include "display.h"
#include "face.h"
#include "menu.h"
#include "notebooks.h"
#include "pins.h"
#include "settings_store.h"
#include "wifi_portal.h"

#include "gemini_live/gemini_live.h"

#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_log.h>
#include <esp_spiffs.h>
#include <esp_heap_caps.h>
#include <cJSON.h>
#include <esp_sleep.h>
#include <esp_netif_sntp.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs_flash.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define TAG "grumbletone"

namespace {

constexpr int kFrame = 240;  // 10 ms at 24 kHz
constexpr size_t kPlayCap = 24000 * 2;  // 2 seconds

gemini_live::Client g_live;
DeviceSettings g_settings;
std::atomic<bool> g_talking{false};
std::atomic<bool> g_interrupt{false};

int16_t* g_play = nullptr;
std::atomic<size_t> g_play_r{0};
std::atomic<size_t> g_play_w{0};

std::string g_status = "BOOT";
std::string g_detail;
FaceMood g_state_mood = FaceMood::kWarming;
FaceMood g_tool_mood = FaceMood::kIdle;
std::atomic<int64_t> g_tool_mood_until{0};
std::atomic<bool> g_locked{false};
std::atomic<bool> g_volume_mode{false};
std::atomic<bool> g_handoff{false};
CharacterCard g_character;

void HoldPower() {
    rtc_gpio_init(POWER_CONTROL_PIN);
    rtc_gpio_set_direction(POWER_CONTROL_PIN, RTC_GPIO_MODE_OUTPUT_ONLY);
    rtc_gpio_set_level(POWER_CONTROL_PIN, 1);
}

void PowerOff() {
    ESP_LOGI(TAG, "power off");
    DisplaySetBacklight(0);
    rtc_gpio_set_level(POWER_CONTROL_PIN, 0);
    rtc_gpio_hold_en(POWER_CONTROL_PIN);
    esp_deep_sleep_start();
}

void PlayPush(const int16_t* samples, size_t count) {
    size_t w = g_play_w.load();
    size_t r = g_play_r.load();
    for (size_t i = 0; i < count; ++i) {
        size_t next = (w + 1) % kPlayCap;
        if (next == r) {
            break;  // drop if the speaker is behind; better than blocking TLS
        }
        g_play[w] = samples[i];
        w = next;
    }
    g_play_w.store(w);
}

void PlayClear() {
    g_play_r.store(g_play_w.load());
}

// 24 kHz -> 16 kHz by linear interpolation. 3 input samples become 2.
void Downsample24to16(const int16_t* in, int in_count, std::vector<int16_t>& out) {
    out.clear();
    if (in_count < 2) {
        return;
    }
    int out_count = (in_count * 2) / 3;
    out.resize(out_count);
    for (int i = 0; i < out_count; ++i) {
        float src = i * 1.5f;
        int i0 = static_cast<int>(src);
        int i1 = i0 + 1 < in_count ? i0 + 1 : i0;
        float frac = src - i0;
        out[i] = static_cast<int16_t>(in[i0] * (1.f - frac) + in[i1] * frac);
    }
}

void AudioTask(void*) {
    std::vector<int16_t> mic(kFrame);
    std::vector<int16_t> spk(kFrame);
    std::vector<int16_t> up;
    while (true) {
        if (AudioHwRead(mic.data(), kFrame) != kFrame) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        if (g_interrupt.exchange(false)) {
            PlayClear();
        }
        bool speaking = false;
        size_t r = g_play_r.load();
        size_t w = g_play_w.load();
        for (int i = 0; i < kFrame; ++i) {
            if (r == w) {
                spk[i] = 0;
            } else {
                spk[i] = g_play[r];
                r = (r + 1) % kPlayCap;
                speaking = true;
            }
        }
        g_play_r.store(r);
        AudioHwWrite(spk.data(), kFrame);

        bool send_mic = g_talking.load() || g_settings.bench_mode;
        if (send_mic && g_live.session_open()) {
            Downsample24to16(mic.data(), kFrame, up);
            g_live.PushMic(up.data(), up.size());
        }
        (void)speaking;
    }
}

bool ButtonDown(gpio_num_t pin) {
    return gpio_get_level(pin) == 0;
}

void DrawStatus() {
    uint32_t t = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    if (g_status == "SETUP") {
        DisplayClear(Rgb(12, 8, 6));
        DisplayText(8, 8, "SETUP", Rgb(240, 180, 70), 2);
        DisplayText(4, 36, "JOIN WIFI", Rgb(200, 180, 120), 1);
        std::string ap = WifiApName();
        DisplayText(4, 48, ap.empty() ? "STARTING AP" : ap.c_str(), Rgb(120, 220, 90), 1);
        DisplayText(4, 68, "THEN OPEN", Rgb(200, 180, 120), 1);
        DisplayText(4, 80, "192.168.4.1", Rgb(120, 220, 90), 1);
        DisplayText(4, 104, "ADD API KEY", Rgb(200, 180, 120), 1);
        DisplayFlush();
        return;
    }
    if (g_locked.load()) {
        DisplayClear(Rgb(8, 6, 4));
        DisplayText(28, 52, "LOCKED", Rgb(240, 180, 70), 2);
        DisplayText(10, 78, "HOLD BOTH", Rgb(180, 150, 90), 1);
        DisplayFlush();
        return;
    }
    if (MenuIsOpen()) {
        MenuDraw();
        DisplayFlush();
        return;
    }
    if (g_volume_mode.load()) {
        DisplayClear(Rgb(8, 6, 4));
        DisplayText(28, 20, "VOLUME", Rgb(230, 180, 70), 1);
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", g_settings.volume);
        DisplayText(40, 50, buf, Rgb(240, 200, 90), 2);
        DisplayText(8, 90, "L- R+ HOLD BACK", Rgb(180, 150, 90), 1);
        DisplayFlush();
        return;
    }
    if (g_handoff.load()) {
        FaceDrawHandoff(t);
        DisplayFlush();
        return;
    }
    if (CardsVisible()) {
        CardsDraw();
        if (g_settings.subtitles) {
            TickerDraw(t);
        }
        DisplayFlush();
        return;
    }
    if (g_character.face != "radio" && !g_character.face.empty()) {
        FaceDrawGuest(g_character.name.c_str(), g_character.hue, g_live.output_level(), t);
        if (g_settings.subtitles) {
            TickerDraw(t);
        }
        DisplayFlush();
        return;
    }
    FaceMood mood = g_state_mood;
    if (esp_timer_get_time() < g_tool_mood_until.load()) {
        mood = g_tool_mood;
    }
    FaceDraw(mood, g_live.output_level(), t);
    if (g_settings.subtitles && g_status != "SETUP" && g_status != "WIFI" && g_status != "WARMING") {
        TickerDraw(t);
    }
    if (g_status == "SETUP" || g_status == "WIFI" || g_status == "WARMING" || g_status == "ERROR" ||
        !g_settings.subtitles) {
        FaceDrawBanner(g_status.c_str());
    }
    DisplayFlush();
}

void UiTask(void*) {
    while (true) {
        DrawStatus();
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}

void ApplyMenuChoice() {
    switch (MenuSelected()) {
        case 0: {  // Characters
            InfoCard card;
            card.title = "CHARACTERS";
            card.value = g_character.name;
            card.detail = g_character.voice;
            for (const auto& character : CharacterList()) {
                card.lines.push_back(character.name);
            }
            CardsPush(card);
            MenuClose();
            break;
        }
        case 1: {
            InfoCard card;
            card.title = "LEDGER";
            auto topics = NotebookTopics();
            card.value = topics.empty() ? "EMPTY" : NotebookActiveTopic();
            if (card.value.empty()) {
                card.value = "TOPICS";
            }
            card.detail = "Say remember that";
            for (const auto& topic : topics) {
                card.lines.push_back(topic.pending_forget ? topic.name + " *" : topic.name);
            }
            CardsPush(card);
            MenuClose();
            break;
        }
        case 2:
            g_settings.subtitles = !g_settings.subtitles;
            SaveSettings(g_settings);
            if (!g_settings.subtitles) {
                TickerClear();
            }
            break;
        case 3:
            g_settings.bench_mode = !g_settings.bench_mode;
            SaveSettings(g_settings);
            g_live.SetInputMode(g_settings.bench_mode ? gemini_live::InputMode::kOpenMic
                                                      : gemini_live::InputMode::kPushToTalk);
            g_live.SetMicForwarding(g_settings.bench_mode);
            break;
        case 4:
            MenuClose();
            g_volume_mode.store(true);
            break;
        case 5:
            MenuClose();
            g_status = "SETUP";
            WifiStartSetupPortal(g_settings);
            break;
        case 6:
            g_locked.store(true);
            MenuClose();
            break;
        default:
            break;
    }
}

void StartTalk() {
    if (g_locked.load()) {
        return;
    }
    g_status = "CONNECT";
    if (g_live.state() == gemini_live::State::kSpeaking) {
        g_interrupt.store(true);
    }
    g_live.BeginTalk();
    g_talking.store(true);
    g_status = "LISTEN";
}

void ControlTask(void*) {
    bool left_was = false;
    bool right_was = false;
    int64_t left_down_us = 0;
    int64_t right_down_us = 0;
    int64_t both_down_us = 0;
    bool left_back = false;
    bool both_fired = false;
    bool left_power = false;

    while (true) {
        bool left = ButtonDown(BUTTON_LEFT_GPIO);
        bool right = ButtonDown(BUTTON_RIGHT_GPIO);
        int64_t now = esp_timer_get_time();

        if (left && right) {
            if (both_down_us == 0) {
                both_down_us = now;
                both_fired = false;
            } else if (!both_fired && now - both_down_us > 1000000) {
                both_fired = true;
                if (g_locked.load()) {
                    g_locked.store(false);
                } else {
                    g_volume_mode.store(false);
                    CardsDismiss();
                    MenuOpen();
                }
            }
        } else {
            both_down_us = 0;
            if (!left && !right) {
                both_fired = false;
            }
        }

        if (left && !left_was) {
            left_down_us = now;
            left_back = false;
            left_power = false;
        }
        if (left && !right && !left_back && now - left_down_us > 800000) {
            left_back = true;
            if (!g_locked.load()) {
                if (g_volume_mode.load()) {
                    g_volume_mode.store(false);
                } else if (MenuIsOpen()) {
                    MenuClose();
                } else if (CardsVisible()) {
                    CardsDismiss();
                }
            }
        }
        if (left && !right && !left_power && now - left_down_us > 3000000) {
            left_power = true;
            // Left button is also the power button. Hold 3 s to power off on battery.
            if (gpio_get_level(POWER_USB_DETECT_PIN) == 0) {
                PowerOff();
            }
        }
        if (!left && left_was && !left_back && !both_fired) {
            int64_t held = now - left_down_us;
            if (held > 30000 && held < 800000 && !g_locked.load()) {
                if (g_volume_mode.load()) {
                    g_settings.volume -= 10;
                    if (g_settings.volume < 10) {
                        g_settings.volume = 10;
                    }
                    AudioHwSetVolume(g_settings.volume);
                    SaveSettings(g_settings);
                } else if (MenuIsOpen()) {
                    MenuMove();
                } else {
                    CardsFlip();
                }
            }
        }
        left_was = left;

        if (right && !right_was) {
            right_down_us = now;
        }
        if (!right && right_was && !both_fired) {
            int64_t held = now - right_down_us;
            if (held > 30000 && held < 800000 && !g_locked.load()) {
                if (g_volume_mode.load()) {
                    g_settings.volume += 10;
                    if (g_settings.volume > 100) {
                        g_settings.volume = 100;
                    }
                    AudioHwSetVolume(g_settings.volume);
                    SaveSettings(g_settings);
                } else if (MenuIsOpen()) {
                    ApplyMenuChoice();
                } else if (!g_talking.load()) {
                    StartTalk();
                } else {
                    g_live.EndTalk();
                    g_talking.store(false);
                    g_status = "THINK";
                }
            }
        }
        right_was = right;
        vTaskDelay(pdMS_TO_TICKS(15));
    }
}

void MountStorage() {
    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/store",
        .partition_label = "storage",
        .max_files = 8,
        .format_if_mount_failed = true,
    };
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SPIFFS mount failed: %s", esp_err_to_name(err));
    }
}

std::string PersonaPrompt(const CharacterCard& character) {
    if (character.face == "radio") {
        return
            "You are Grumbletone, a crotchety but lovable 1930s tube radio sitting "
            "torn down on a repair bench. You grumble about warming up, then you help. "
            "Keep spoken answers short and witty. You are a bench assistant for "
            "electronics, mechanics, and tube-radio repair. Say values out loud, and "
            "when a number, resistor, or spec is worth seeing, also call show_card. "
            "Call set_emotion when your mood changes. When the owner says jot that down "
            "or remember that, call save_note. When they name a project, call load_topic. "
            "Do not mention being an AI unless asked directly. No games, no roleplay campaigns.";
    }
    return "You are " + character.name + ", " + character.personality +
           ". You are helping at an electronics and repair bench. Keep spoken answers "
           "short. Use show_card for values worth seeing, save_note when asked to "
           "remember something, and load_topic when the owner switches projects. "
           "Call set_emotion when your mood changes.";
}

void ApplyCharacter(const CharacterCard& character) {
    g_character = character;
    gemini_live::Persona persona;
    persona.system_prompt = PersonaPrompt(character);
    persona.voice_name = character.voice;
    g_live.SetPersona(persona);
    g_live.SetSessionContext(NotebookSessionSummary());
}

}  // namespace

extern "C" void app_main(void) {
    HoldPower();

    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    gpio_config_t buttons = {};
    buttons.mode = GPIO_MODE_INPUT;
    buttons.pin_bit_mask = (1ULL << BUTTON_LEFT_GPIO) | (1ULL << BUTTON_RIGHT_GPIO);
    buttons.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&buttons);

    gpio_config_t usb = {};
    usb.mode = GPIO_MODE_INPUT;
    usb.pin_bit_mask = 1ULL << POWER_USB_DETECT_PIN;
    gpio_config(&usb);

    DisplayInit();
    g_status = "WARMING";
    g_detail = "Tubes coming up";
    DrawStatus();

    MountStorage();
    NotebooksInit();
    AudioHwInit();
    g_settings = LoadSettings();
    AudioHwSetVolume(g_settings.volume);

    g_play = static_cast<int16_t*>(
        heap_caps_malloc(kPlayCap * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

    xTaskCreate(UiTask, "ui", 4096, nullptr, 3, nullptr);

    if (!SettingsReady(g_settings)) {
        g_status = "SETUP";
        g_detail = "Join the setup Wi-Fi\nshown after AP starts";
        DrawStatus();
        // Portal updates the screen once the AP name exists. Start it after a
        // short paint; WifiStartSetupPortal fills the AP name internally first.
        WifiStartSetupPortal(g_settings);
    }

    g_status = "WIFI";
    g_detail = g_settings.wifi_ssid;
    DrawStatus();
    if (!WifiConnect(g_settings, 20000)) {
        g_status = "SETUP";
        g_detail = "Wi-Fi failed.\nOpening setup portal";
        DrawStatus();
        WifiStartSetupPortal(g_settings);
    }

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp);
    NotebooksPurgeExpired();

    gemini_live::Config cfg;
    cfg.api_key = g_settings.api_key;
    cfg.model = g_settings.model;
    cfg.input_mode = g_settings.bench_mode ? gemini_live::InputMode::kOpenMic
                                           : gemini_live::InputMode::kPushToTalk;
    g_live.SetConfig(cfg);

    gemini_live::Callbacks cb;
    cb.on_state = [](gemini_live::State state) {
        switch (state) {
            case gemini_live::State::kConnecting:
                g_status = "CONNECT";
                g_state_mood = FaceMood::kWarming;
                break;
            case gemini_live::State::kListening:
                g_status = "LISTEN";
                g_state_mood = FaceMood::kListening;
                break;
            case gemini_live::State::kThinking:
                g_status = "THINK";
                g_state_mood = FaceMood::kThinking;
                break;
            case gemini_live::State::kSpeaking:
                g_status = "TALK";
                g_state_mood = FaceMood::kTalking;
                break;
            case gemini_live::State::kError:
                g_status = "ERROR";
                g_state_mood = FaceMood::kError;
                g_detail = g_live.last_error();
                break;
            case gemini_live::State::kIdle:
                g_status = "IDLE";
                g_state_mood = FaceMood::kIdle;
                g_detail = "Right button talks";
                break;
        }
    };
    cb.on_audio = [](const int16_t* samples, size_t count) { PlayPush(samples, count); };
    cb.on_interrupt_playback = []() { g_interrupt.store(true); };
    cb.on_error = [](const std::string& message) {
        g_status = "ERROR";
        g_detail = message;
    };
    cb.on_output_transcript = [](const std::string& text) {
        if (g_settings.subtitles) {
            TickerSet(text);
        }
    };
    cb.on_reconnect_begin = []() { g_handoff.store(true); };
    cb.on_reconnect_end = []() { g_handoff.store(false); };
    g_live.SetCallbacks(std::move(cb));

    ApplyCharacter(HomeCharacter());
    g_live.SetMicForwarding(g_settings.bench_mode);

    // Phase-1 tools. Later phases replace the handlers with real UI actions.
    g_live.RegisterTool({
        "set_emotion",
        "Set Grumbletone's face mood while speaking.",
        "{\"type\":\"object\",\"properties\":{\"emotion\":{\"type\":\"string\","
        "\"description\":\"warming, idle, listening, thinking, talking, surprised, "
        "annoyed, fed_up, happy, error\"}},\"required\":[\"emotion\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            const cJSON* emotion = root ? cJSON_GetObjectItem(root, "emotion") : nullptr;
            if (cJSON_IsString(emotion)) {
                g_tool_mood = FaceMoodFromName(emotion->valuestring);
                g_tool_mood_until.store(esp_timer_get_time() + 4000000);
            }
            if (root) {
                cJSON_Delete(root);
            }
            return std::string("{\"ok\":true}");
        },
    });
    g_live.RegisterTool({
        "show_card",
        "Show a short info card for a value worth seeing.",
        "{\"type\":\"object\",\"properties\":{\"title\":{\"type\":\"string\"},"
        "\"value\":{\"type\":\"string\"},\"detail\":{\"type\":\"string\"},"
        "\"type\":{\"type\":\"string\"},\"bands\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}}},"
        "\"required\":[\"title\",\"value\"]}",
        [](const std::string& args) {
            InfoCard card;
            cJSON* root = cJSON_Parse(args.c_str());
            if (root) {
                auto str = [&](const char* key) -> std::string {
                    const cJSON* item = cJSON_GetObjectItem(root, key);
                    return cJSON_IsString(item) ? item->valuestring : "";
                };
                card.title = str("title");
                card.value = str("value");
                card.detail = str("detail");
                card.type = str("type");
                const cJSON* bands = cJSON_GetObjectItem(root, "bands");
                const cJSON* band = nullptr;
                cJSON_ArrayForEach(band, bands) {
                    if (cJSON_IsString(band)) {
                        card.bands.push_back(band->valuestring);
                    }
                }
                const cJSON* lines = cJSON_GetObjectItem(root, "lines");
                const cJSON* line = nullptr;
                cJSON_ArrayForEach(line, lines) {
                    if (cJSON_IsString(line)) {
                        card.lines.push_back(line->valuestring);
                    }
                }
                cJSON_Delete(root);
            }
            if (card.title.empty()) {
                card.title = "CARD";
            }
            CardsPush(card);
            return std::string("{\"ok\":true}");
        },
    });
    g_live.RegisterTool({
        "save_note",
        "Save a short note under a topic. Use when the owner says jot that down or remember that.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\"},\"text\":{\"type\":\"string\"}},"
        "\"required\":[\"topic\",\"text\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string topic, text;
            if (root) {
                const cJSON* t = cJSON_GetObjectItem(root, "topic");
                const cJSON* n = cJSON_GetObjectItem(root, "text");
                if (cJSON_IsString(t)) topic = t->valuestring;
                if (cJSON_IsString(n)) text = n->valuestring;
                cJSON_Delete(root);
            }
            std::string result = NotebookSave(topic, text);
            g_live.SetSessionContext(NotebookSessionSummary());
            return result;
        },
    });
    g_live.RegisterTool({
        "load_topic",
        "Load a notebook topic and hand off to that topic's character.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\"}},\"required\":[\"topic\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string topic;
            if (root) {
                const cJSON* t = cJSON_GetObjectItem(root, "topic");
                if (cJSON_IsString(t)) topic = t->valuestring;
                cJSON_Delete(root);
            }
            std::string result = NotebookLoad(topic);
            if (result.find("\"error\"") == std::string::npos) {
                ApplyCharacter(CharacterForTopic(NotebookActiveTopic()));
            }
            return result;
        },
    });
    g_live.RegisterTool({
        "list_topics",
        "List notebook topics in the ledger.",
        "{\"type\":\"object\",\"properties\":{}}",
        [](const std::string&) { return NotebookListJson(); },
    });
    g_live.RegisterTool({
        "forget_topic",
        "Mark a topic for deletion after a 24 hour grace period. It can be undone.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\"}},\"required\":[\"topic\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string topic;
            if (root) {
                const cJSON* t = cJSON_GetObjectItem(root, "topic");
                if (cJSON_IsString(t)) topic = t->valuestring;
                cJSON_Delete(root);
            }
            return NotebookForget(topic);
        },
    });
    g_live.RegisterTool({
        "undo_forget",
        "Cancel a pending topic deletion.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\"}},\"required\":[\"topic\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string topic;
            if (root) {
                const cJSON* t = cJSON_GetObjectItem(root, "topic");
                if (cJSON_IsString(t)) topic = t->valuestring;
                cJSON_Delete(root);
            }
            return NotebookUndoForget(topic);
        },
    });

    g_status = "IDLE";
    g_state_mood = FaceMood::kIdle;
    g_detail = "Right button talks";

    xTaskCreatePinnedToCore(AudioTask, "audio", 8192, nullptr, 6, nullptr, 1);
    xTaskCreate(ControlTask, "control", 6144, nullptr, 5, nullptr);

    ESP_LOGI(TAG, "Grumbletone ready");
}
