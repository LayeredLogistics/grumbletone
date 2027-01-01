#include "audio_hw.h"
#include "battery.h"
#include "cards.h"
#include "display.h"
#include "drive.h"
#include "face.h"
#include "idle.h"
#include "menu.h"
#include "mood.h"
#include "notebooks.h"
#include "offline.h"
#include "ota.h"
#include "parts.h"
#include "pins.h"
#include "quiet.h"
#include "settings_store.h"
#include "sketch.h"
#include "steps.h"
#include "timers.h"
#include "transcripts.h"
#include "wake_word.h"
#include "wifi_portal.h"

#include "gemini_live/gemini_live.h"

#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_log.h>
#include <esp_spiffs.h>
#include <esp_heap_caps.h>
#include <cJSON.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <esp_netif_sntp.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <nvs_flash.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

#define TAG "grumbletone"

namespace {

constexpr int kFrame = 240;  // 10 ms at 24 kHz
constexpr size_t kPlayCap = 24000 * 6;  // 6 seconds of jitter buffer
constexpr size_t kPreroll = 24000 * 250 / 1000;  // 250 ms

gemini_live::Client g_live;
DeviceSettings g_settings;
std::atomic<bool> g_talking{false};
std::atomic<bool> g_interrupt{false};

int16_t* g_play = nullptr;
std::atomic<size_t> g_play_r{0};
std::atomic<size_t> g_play_w{0};
std::atomic<bool> g_gemini_stream{false};
std::atomic<bool> g_play_primed{false};
std::atomic<uint32_t> g_underruns{0};
std::atomic<uint32_t> g_play_fill_ms{0};
std::atomic<bool> g_underrun_open{false};

std::string g_status = "BOOT";
std::string g_detail;
FaceMood g_state_mood = FaceMood::kWarming;
FaceMood g_tool_mood = FaceMood::kIdle;
std::atomic<int64_t> g_tool_mood_until{0};
std::atomic<bool> g_locked{false};
std::atomic<bool> g_volume_mode{false};
std::atomic<bool> g_offset_mode{false};
int g_gap_saved_x = 0;
int g_gap_saved_y = 0;
std::atomic<bool> g_handoff{false};
std::atomic<bool> g_bench{false};
std::atomic<bool> g_subs{true};
std::atomic<bool> g_hw_error{false};
std::atomic<bool> g_wake_armed{false};
std::atomic<bool> g_wake_session{false};
CharacterCard g_character;
std::mutex g_ui_mu;
std::mutex g_play_mu;
QueueHandle_t g_talk_q = nullptr;

enum TalkCmd : uint8_t { kTalkBegin = 1, kTalkEnd = 2, kTalkWake = 3 };

bool BenchUsesWake() { return g_bench.load() && WakeWordReady(); }

void HoldPower() {
    // A previous shutdown may have left GPIO10 held. Release that hold before
    // driving the latch high, or a USB reset can come back with the rail cut.
    rtc_gpio_hold_dis(POWER_CONTROL_PIN);
    rtc_gpio_init(POWER_CONTROL_PIN);
    rtc_gpio_set_direction(POWER_CONTROL_PIN, RTC_GPIO_MODE_OUTPUT_ONLY);
    rtc_gpio_set_level(POWER_CONTROL_PIN, 1);
}

// Runs before app_main so the battery latch is high as soon as C runtime starts.
__attribute__((constructor)) void EarlyHoldPower() { HoldPower(); }

void SetStatus(const char* status, const std::string& detail = {}) {
    std::lock_guard<std::mutex> lock(g_ui_mu);
    g_status = status ? status : "";
    if (!detail.empty() || status == nullptr) {
        g_detail = detail;
    }
}

void ArmBenchWake() {
    if (!BenchUsesWake()) {
        return;
    }
    g_live.SetMicForwarding(false);
    g_wake_session.store(false);
    WakeWordReset();
    g_wake_armed.store(true);
    SetStatus("IDLE", "Say Hi ESP");
}

void PowerOff() {
    ESP_LOGI(TAG, "power off");
    DisplaySetBacklight(0);
    rtc_gpio_set_level(POWER_CONTROL_PIN, 0);
    rtc_gpio_hold_en(POWER_CONTROL_PIN);
    esp_deep_sleep_start();
}

size_t PlayFillLocked() {
    size_t w = g_play_w.load();
    size_t r = g_play_r.load();
    return w >= r ? w - r : kPlayCap - r + w;
}

void PlayPush(const int16_t* samples, size_t count) {
    if (g_play == nullptr || samples == nullptr || count == 0) {
        return;
    }
    size_t done = 0;
    int waits = 0;
    while (done < count) {
        size_t space = 0;
        {
            std::lock_guard<std::mutex> lock(g_play_mu);
            size_t w = g_play_w.load();
            size_t r = g_play_r.load();
            size_t used = w >= r ? w - r : kPlayCap - r + w;
            space = (kPlayCap - 1) - used;
            size_t n = count - done;
            if (n > space) {
                n = space;
            }
            for (size_t i = 0; i < n; ++i) {
                g_play[w] = samples[done + i];
                w = (w + 1) % kPlayCap;
            }
            g_play_w.store(w);
            done += n;
            g_play_fill_ms.store(static_cast<uint32_t>(PlayFillLocked() * 1000 / 24000));
        }
        if (done < count) {
            // Ring is full. Wait for the speaker instead of dropping words.
            // The I2S task does not take this path.
            if (++waits > 400) {
                ESP_LOGW(TAG, "playback ring stayed full, dropping %u samples",
                         static_cast<unsigned>(count - done));
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
}

void PlayClear() {
    std::lock_guard<std::mutex> lock(g_play_mu);
    g_play_r.store(g_play_w.load());
    g_play_primed.store(false);
    g_gemini_stream.store(false);
    g_underrun_open.store(false);
    g_play_fill_ms.store(0);
}

std::string PlaybackLatencyLine() {
    std::string line = g_live.LatencyLine();
    char buf[48];
    snprintf(buf, sizeof(buf), " under=%u fill=%ums", static_cast<unsigned>(g_underruns.load()),
             static_cast<unsigned>(g_play_fill_ms.load()));
    line += buf;
    return line;
}

// 24 kHz -> 16 kHz by linear interpolation. 3 input samples become 2.
int Downsample24to16(const int16_t* in, int in_count, int16_t* out, int out_cap) {
    if (in_count < 2 || out == nullptr) {
        return 0;
    }
    int out_count = (in_count * 2) / 3;
    if (out_count > out_cap) {
        out_count = out_cap;
    }
    for (int i = 0; i < out_count; ++i) {
        float src = i * 1.5f;
        int i0 = static_cast<int>(src);
        int i1 = i0 + 1 < in_count ? i0 + 1 : i0;
        float frac = src - i0;
        out[i] = static_cast<int16_t>(in[i0] * (1.f - frac) + in[i1] * frac);
    }
    return out_count;
}

void AudioTask(void*) {
    int16_t mic[kFrame];
    int16_t spk[kFrame];
    int16_t up[kFrame];
    int read_misses = 0;
    while (true) {
        if (!AudioHwReady()) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        // Playback must not depend on a successful mic read. A stuck RX path
        // used to skip every speaker write after the boot chime.
        bool got_mic = AudioHwRead(mic, kFrame) == kFrame;
        if (!got_mic) {
            memset(mic, 0, sizeof(mic));
            read_misses++;
            if (read_misses <= 4 || (read_misses % 50) == 0) {
                ESP_LOGW(TAG, "mic read missed, still playing speaker amp=%d",
                         AudioHwAmpEnabled() ? 1 : 0);
            }
        } else {
            read_misses = 0;
        }
        if (g_interrupt.exchange(false)) {
            PlayClear();
        }
        bool started = false;
        {
            std::lock_guard<std::mutex> lock(g_play_mu);
            size_t fill = g_play == nullptr ? 0 : PlayFillLocked();
            g_play_fill_ms.store(static_cast<uint32_t>(fill * 1000 / 24000));
            gemini_live::State live = g_live.state();
            bool live_turn = g_gemini_stream.load() &&
                             (live == gemini_live::State::kSpeaking ||
                              live == gemini_live::State::kThinking);
            if (g_gemini_stream.load() && !g_play_primed.load()) {
                // Hold the first speaker frames until about 250 ms is buffered,
                // unless the model already finished a short utterance.
                if (fill >= kPreroll || (!live_turn && fill > 0)) {
                    g_play_primed.store(true);
                }
            }
            bool play = !g_gemini_stream.load() || g_play_primed.load();
            size_t r = g_play_r.load();
            size_t w = g_play_w.load();
            bool empty = true;
            for (int i = 0; i < kFrame; ++i) {
                if (!play || g_play == nullptr || r == w) {
                    spk[i] = 0;
                } else {
                    spk[i] = g_play[r];
                    r = (r + 1) % kPlayCap;
                    empty = false;
                }
            }
            g_play_r.store(r);
            if (g_gemini_stream.load() && g_play_primed.load() && empty && live_turn) {
                if (!g_underrun_open.exchange(true)) {
                    g_underruns.fetch_add(1);
                    ESP_LOGW(TAG, "playback underrun count=%u fill_ms=%u",
                             static_cast<unsigned>(g_underruns.load()),
                             static_cast<unsigned>(g_play_fill_ms.load()));
                }
            } else if (!empty) {
                g_underrun_open.store(false);
            }
            started = g_gemini_stream.load() && g_play_primed.load() && !empty;
            if (g_gemini_stream.load() && !live_turn && PlayFillLocked() == 0) {
                g_gemini_stream.store(false);
                g_play_primed.store(false);
            }
        }
        if (started && g_live.NotePlaybackStarted()) {
            WifiNoteLatency(PlaybackLatencyLine());
        }
        if (AudioHwWrite(spk, kFrame) != kFrame) {
            ESP_LOGW(TAG, "speaker write failed amp=%d", AudioHwAmpEnabled() ? 1 : 0);
            vTaskDelay(pdMS_TO_TICKS(5));
        }

        if (!got_mic) {
            continue;
        }
        // PushMic only queues. TLS send happens on the Gemini send task.
        int n = Downsample24to16(mic, kFrame, up, kFrame);
        if (g_talking.load() && g_live.session_open()) {
            g_live.PushMic(up, n);
        } else if (g_bench.load()) {
            if (BenchUsesWake() && g_wake_armed.load()) {
                if (WakeWordFeed(up, n) && g_talk_q != nullptr) {
                    g_wake_armed.store(false);
                    TalkCmd cmd = kTalkWake;
                    xQueueSend(g_talk_q, &cmd, 0);
                }
            } else if (g_live.session_open() && (!BenchUsesWake() || g_wake_session.load())) {
                g_live.PushMic(up, n);
            }
        }
    }
}

void TalkTask(void*) {
    TalkCmd cmd = kTalkBegin;
    while (true) {
        if (xQueueReceive(g_talk_q, &cmd, pdMS_TO_TICKS(250)) != pdTRUE) {
            std::string label;
            if (TimersTakeAnnounce(label) && WifiIsConnected() && !g_settings.api_key.empty()) {
                std::string line = "A bench timer finished: " + label +
                                   ". Tell the owner in one short sentence.";
                g_live.InjectText(line);
            }
            continue;
        }
        if (cmd == kTalkBegin) {
            WifiHoldRadioAwake();
            g_underruns.store(0);
            SetStatus("CONNECT");
            g_live.BeginTalk();
            if (!g_live.session_open()) {
                g_talking.store(false);
                SetStatus("ERROR", g_live.last_error());
                g_state_mood = FaceMood::kError;
                WifiNoteGeminiStatus(g_live.last_error());
            } else {
                g_talking.store(true);
                SetStatus("LISTEN");
                OfflineClearNotes();
            }
        } else if (cmd == kTalkEnd) {
            g_live.EndTalk();
            g_talking.store(false);
            WifiNoteLatency(PlaybackLatencyLine());
            if (g_live.state() != gemini_live::State::kError) {
                SetStatus("THINK");
            }
        } else if (cmd == kTalkWake) {
            SetStatus("CONNECT", "Hi ESP");
            if (!g_live.EnsureSession()) {
                SetStatus("ERROR", g_live.last_error());
                g_state_mood = FaceMood::kError;
                WifiNoteGeminiStatus(g_live.last_error());
                ArmBenchWake();
            } else {
                g_wake_session.store(true);
                g_live.SetMicForwarding(true);
                SetStatus("LISTEN", "Hi ESP");
            }
        }
    }
}

bool ButtonDown(gpio_num_t pin) {
    return gpio_get_level(pin) == 0;
}

void DrawHint(const std::string& hint) {
    if (hint.empty()) {
        return;
    }
    // Four short lines above the banner. The 5x7 font fits 21 characters.
    DisplayFillRect(0, 82, 128, 36, Rgb(20, 12, 6));
    for (int i = 0; i < 4; ++i) {
        size_t off = static_cast<size_t>(i) * 21;
        if (off >= hint.size()) {
            break;
        }
        std::string line = hint.substr(off, 21);
        DisplayText(2, 83 + i * 9, line.c_str(), Rgb(240, 200, 120), 1);
    }
}

void DrawStatus() {
    uint32_t t = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    std::string status;
    std::string detail;
    CharacterCard character;
    FaceMood state_mood;
    FaceMood tool_mood;
    int64_t tool_until;
    {
        std::lock_guard<std::mutex> lock(g_ui_mu);
        status = g_status;
        detail = g_detail;
        character = g_character;
        state_mood = g_state_mood;
        tool_mood = g_tool_mood;
        tool_until = g_tool_mood_until.load();
    }
    if (status == "SETUP") {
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
    if (g_offset_mode.load()) {
        DisplayDrawOffsetTest();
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
    if (OtaBusy()) {
        DisplayClear(Rgb(8, 6, 4));
        DisplayText(16, 48, "UPDATING", Rgb(240, 180, 70), 2);
        std::string status = OtaStatus();
        DisplayText(8, 80, status.c_str(), Rgb(210, 180, 110), 1);
        DisplayFlush();
        return;
    }
    if (DriveLinkActive()) {
        DisplayClear(Rgb(8, 6, 4));
        DisplayText(8, 8, "GOOGLE.COM/DEVICE", Rgb(240, 180, 70), 1);
        std::string url = DriveVerifyUrl();
        if (url.size() > 21) {
            DisplayText(4, 22, url.substr(0, 21).c_str(), Rgb(180, 150, 90), 1);
            DisplayText(4, 34, url.substr(21, 21).c_str(), Rgb(180, 150, 90), 1);
        } else {
            DisplayText(4, 22, url.c_str(), Rgb(180, 150, 90), 1);
        }
        std::string code = DriveUserCode();
        DisplayText(4, 56, code.c_str(), Rgb(80, 220, 90), 1);
        DisplayText(8, 96, "ENTER ON PHONE", Rgb(210, 180, 110), 1);
        DisplayFlush();
        return;
    }
    if (TimersAlarmActive()) {
        uint32_t t = static_cast<uint32_t>(esp_timer_get_time() / 1000);
        bool flash = ((t / 200) % 2) == 0;
        DisplayClear(flash ? Rgb(48, 16, 6) : Rgb(12, 6, 4));
        FaceDraw(FaceMood::kSurprised, flash ? 0.9f : 0.2f, t,
                 BatteryReady() ? BatteryPercent() : -1);
        DisplayFillRect(0, 100, 128, 28, Rgb(20, 8, 4));
        DisplayText(28, 102, "TIMER", Rgb(240, 180, 70), 1);
        std::string label = TimersAlarmLabel();
        DisplayText(8, 114, label.c_str(), Rgb(80, 220, 90), 1);
        DisplayFlush();
        return;
    }
    if (OfflineActive()) {
        OfflineDraw();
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
        if (g_subs.load()) {
            TickerDraw(t);
        }
        DisplayFlush();
        return;
    }
    if (character.face != "radio" && !character.face.empty() && status != "ERROR") {
        FaceDrawGuest(character.name.c_str(), character.hue, g_live.output_level(), t);
        if (g_subs.load()) {
            TickerDraw(t);
        }
        DisplayFlush();
        return;
    }
    FaceMood mood = state_mood;
    if (status == "ERROR" || g_hw_error.load()) {
        mood = FaceMood::kError;
    } else if (esp_timer_get_time() < tool_until) {
        mood = tool_mood;
    } else if (mood == FaceMood::kIdle) {
        mood = MoodFace();
    }
    FaceDraw(mood, g_live.output_level(), t, BatteryReady() ? BatteryPercent() : -1);
    if (status == "ERROR" || g_hw_error.load()) {
        DrawHint(detail.empty() ? "Tap right to retry" : detail);
        FaceDrawBanner("ERROR");
    } else {
        if (g_subs.load() && status != "SETUP" && status != "WIFI" && status != "WARMING") {
            TickerDraw(t);
        }
        if (status == "WIFI" || status == "OFFLINE") {
            std::string wifi = WifiStatusText();
            FaceDrawBanner(wifi.empty() ? status.c_str() : wifi.substr(0, 21).c_str());
        } else if (status == "SETUP" || status == "WARMING" || !g_subs.load()) {
            FaceDrawBanner(status.c_str());
        }
    }
    DisplayFlush();
}

void PlayIdleSound(int kind) {
    ESP_LOGI(TAG, "SFX idle kind=%d play=%d amp=%d gemini=%d", kind, g_play ? 1 : 0,
             AudioHwAmpEnabled() ? 1 : 0, g_live.session_open() ? 1 : 0);
    if (g_play == nullptr || kind <= 0) {
        ESP_LOGW(TAG, "SFX idle skipped");
        return;
    }
    int16_t chunk[240];
    int bursts = kind == 1 ? 8 : 10;
    for (int b = 0; b < bursts; ++b) {
        for (int i = 0; i < 240; ++i) {
            float t = static_cast<float>(b * 240 + i) / 24000.f;
            float grit = ((i * 37 + b * 13) % 17) / 17.f - 0.5f;
            float tone = 0.f;
            if (kind == 1) {
                tone = std::sin(t * 70.f * 6.2832f) * (0.4f + 0.6f * std::sin(t * 3.f));
            } else if (kind == 2) {
                tone = std::sin(t * (180.f + b * 40.f) * 6.2832f) * 0.35f;
            } else {
                tone = std::sin(t * 110.f * 6.2832f);
            }
            chunk[i] = static_cast<int16_t>((tone * 0.5f + grit * 0.5f) * 3500.f);
        }
        PlayPush(chunk, 240);
    }
}

void PlayTone(int hz, int ms, int amp) {
    ESP_LOGI(TAG, "SFX tone hz=%d ms=%d play=%d amp_gpio=%d", hz, ms, g_play ? 1 : 0,
             AudioHwAmpEnabled() ? 1 : 0);
    if (g_play == nullptr || hz <= 0 || ms <= 0) {
        ESP_LOGW(TAG, "SFX tone skipped");
        return;
    }
    int samples = 24000 * ms / 1000;
    int16_t chunk[240];
    int phase = 0;
    while (samples > 0) {
        int n = samples > 240 ? 240 : samples;
        for (int i = 0; i < n; ++i) {
            float t = static_cast<float>(phase++) / 24000.f;
            chunk[i] = static_cast<int16_t>(std::sin(t * hz * 6.2832f) * amp);
        }
        PlayPush(chunk, n);
        samples -= n;
    }
}

void PlayBootChime() {
    ESP_LOGI(TAG, "boot chime, amp=%d", AudioHwAmpEnabled() ? 1 : 0);
    PlayTone(660, 90, 5000);
    PlayTone(880, 120, 5000);
    PlayTone(520, 80, 3500);
}

void PlayTubePop() {
    ESP_LOGI(TAG, "SFX tube-pop play=%d amp=%d gemini=%d", g_play ? 1 : 0,
             AudioHwAmpEnabled() ? 1 : 0, g_live.session_open() ? 1 : 0);
    if (g_play == nullptr) {
        ESP_LOGW(TAG, "SFX tube-pop skipped");
        return;
    }
    int16_t chunk[240];
    for (int b = 0; b < 14; ++b) {
        for (int i = 0; i < 240; ++i) {
            float t = static_cast<float>(b * 240 + i) / 24000.f;
            float env = 1.f - t * 2.2f;
            if (env < 0.f) {
                env = 0.f;
            }
            float pop = std::sin(t * (420.f - b * 18.f) * 6.2832f);
            float grit = ((i * 53 + b * 19) % 23) / 23.f - 0.5f;
            chunk[i] = static_cast<int16_t>((pop * 0.45f + grit * 0.55f) * env * 8000.f);
        }
        PlayPush(chunk, 240);
    }
}

void PlayClick() {
    PlayTone(1400, 35, 3800);
}

void PlayGrumble(bool critical) {
    ESP_LOGI(TAG, "SFX grumble critical=%d play=%d amp=%d", critical ? 1 : 0, g_play ? 1 : 0,
             AudioHwAmpEnabled() ? 1 : 0);
    if (g_play == nullptr) {
        ESP_LOGW(TAG, "SFX grumble skipped");
        return;
    }
    // Short local rumble. No Gemini session.
    int16_t chunk[240];
    int bursts = critical ? 18 : 12;
    for (int b = 0; b < bursts; ++b) {
        for (int i = 0; i < 240; ++i) {
            float t = static_cast<float>(b * 240 + i) / 24000.f;
            float env = 0.35f + 0.65f * std::sin(t * 18.f);
            float tone = std::sin(t * (critical ? 90.f : 120.f) * 6.2832f);
            float grit = ((i * 37 + b * 13) % 17) / 17.f - 0.5f;
            chunk[i] = static_cast<int16_t>((tone * 0.55f + grit * 0.45f) * env * 7000.f);
        }
        PlayPush(chunk, 240);
    }
}

void UiTask(void*) {
    while (true) {
        BatteryPoll();
        TimersPoll();
        if (TimersTakeChime()) {
            PlayGrumble(false);
            MoodCheer();
        }
        if (BatteryReady()) {
            MoodNoteBattery(BatteryPercent());
        }
        if (BatteryTakeCriticalAlert()) {
            PlayGrumble(true);
            std::string status;
            {
                std::lock_guard<std::mutex> lock(g_ui_mu);
                status = g_status;
            }
            SetStatus(status.c_str(), "Battery critical");
        } else if (BatteryTakeLowAlert()) {
            PlayGrumble(false);
            std::string status;
            {
                std::lock_guard<std::mutex> lock(g_ui_mu);
                status = g_status;
            }
            SetStatus(status.c_str(), "Battery low");
        }
        bool idle = false;
        {
            std::lock_guard<std::mutex> lock(g_ui_mu);
            idle = (g_status == "IDLE" || g_status == "OFFLINE") && !g_talking.load() &&
                   !MenuIsOpen() && !CardsVisible() && !OfflineActive() && !TimersAlarmActive() &&
                   !g_offset_mode.load();
        }
        int sound = 0;
        bool quiet = QuietActive();
        FaceSetDim(quiet ? 0.35f : 1.f);
        static bool quiet_was = false;
        if (quiet != quiet_was) {
            quiet_was = quiet;
            AudioHwSetVolume(QuietVolume(g_settings.volume));
        }
        const char* antic = IdlePoll(idle, quiet, &sound);
        if (sound) {
            PlayIdleSound(sound);
        }
        DrawStatus();
        if (antic && antic[0] && idle) {
            if (strcmp(antic, "KNOBS") == 0) {
                FaceKickKnobGag();
            }
            FaceDrawBanner(antic);
            DisplayFlush();
        }
        // SPI flush of the face must not compete with the speaker while a
        // reply is playing.
        bool speaking = false;
        {
            std::lock_guard<std::mutex> lock(g_ui_mu);
            speaking = g_status == "TALK" || g_status == "THINK";
        }
        vTaskDelay(pdMS_TO_TICKS(speaking ? 90 : 40));
    }
}

void ApplyMenuChoice() {
    const char* item = MenuSelectedName();
    if (strcmp(item, "TOOLS") == 0) {
        MenuClose();
        OfflineOpen();
        return;
    }
    if (strcmp(item, "TIMERS") == 0) {
        InfoCard card;
        card.title = "TIMERS";
        auto list = TimersList();
        card.value = list.empty() ? "NONE" : list.front().label;
        for (const auto& timer : list) {
            char line[24];
            snprintf(line, sizeof(line), "%s %ds", timer.label.c_str(), timer.remaining_s);
            card.lines.push_back(line);
        }
        CardsPush(card);
        MenuClose();
        return;
    }
    if (strcmp(item, "CHARACTERS") == 0) {
        InfoCard card;
        card.title = "CHARACTERS";
        {
            std::lock_guard<std::mutex> lock(g_ui_mu);
            card.value = g_character.name;
            card.detail = g_character.voice;
        }
        for (const auto& character : CharacterList()) {
            card.lines.push_back(character.name);
        }
        CardsPush(card);
        MenuClose();
        return;
    }
    if (strcmp(item, "LEDGER") == 0) {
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
        return;
    }
    if (strcmp(item, "SUBTITLES") == 0) {
        g_settings.subtitles = !g_settings.subtitles;
        g_subs.store(g_settings.subtitles);
        SaveSettings(g_settings);
        if (!g_settings.subtitles) {
            TickerClear();
        }
        return;
    }
    if (strcmp(item, "BENCH MODE") == 0) {
        g_settings.bench_mode = !g_settings.bench_mode;
        g_bench.store(g_settings.bench_mode);
        SaveSettings(g_settings);
        g_live.SetInputMode(g_settings.bench_mode ? gemini_live::InputMode::kOpenMic
                                                  : gemini_live::InputMode::kPushToTalk);
        if (g_settings.bench_mode && WakeWordInit()) {
            ArmBenchWake();
        } else {
            g_wake_armed.store(false);
            g_wake_session.store(false);
            g_live.SetMicForwarding(g_settings.bench_mode);
        }
        return;
    }
    if (strcmp(item, "VOLUME") == 0) {
        MenuClose();
        g_volume_mode.store(true);
        return;
    }
    if (strcmp(item, "WIFI SETUP") == 0) {
        MenuClose();
        SetStatus("SETUP");
        WifiStartSetupPortal(g_settings);
        return;
    }
    if (strcmp(item, "API KEY") == 0) {
        InfoCard card;
        card.title = "API KEY";
        card.value = MaskSecret(g_settings.api_key);
        card.detail = "WIFI " + MaskSecret(g_settings.wifi_pass);
        card.lines.push_back("ID " + MaskSecret(g_settings.drive_client_id));
        card.lines.push_back("SEC " + MaskSecret(g_settings.drive_client_secret));
        if (!WifiIsConnected()) {
            card.lines.push_back("WI-FI DOWN");
            card.lines.push_back("TEST NEEDS WI-FI");
        } else {
            SetStatus("KEY", "Testing");
            std::string result = WifiTestGeminiKey(g_settings.api_key);
            card.lines.push_back(result);
            SetStatus("KEY", result);
        }
        CardsPush(card);
        MenuClose();
        return;
    }
    if (strcmp(item, "RESTART") == 0) {
        MenuClose();
        ESP_LOGI(TAG, "restart from menu");
        esp_restart();
    }
    if (strcmp(item, "DISPLAY") == 0) {
        MenuClose();
        DisplayGetGap(&g_gap_saved_x, &g_gap_saved_y);
        g_offset_mode.store(true);
        return;
    }
    if (strcmp(item, "LINK DRIVE") == 0) {
        MenuClose();
        DriveStartLink();
        SetStatus("DRIVE", "Open menu later");
        return;
    }
    if (strcmp(item, "SYNC DRIVE") == 0) {
        MenuClose();
        DriveRequestSync();
        SetStatus("DRIVE", "Sync queued");
        return;
    }
    if (strcmp(item, "UPDATE") == 0) {
        MenuClose();
        OtaSetUrl(g_settings.ota_url);
        OtaRequest();
        SetStatus("UPDATE", "Fetching firmware");
        return;
    }
    if (strcmp(item, "POCKET LOCK") == 0) {
        g_locked.store(true);
        MenuClose();
    }
}

void StartTalk() {
    if (g_locked.load() || g_talk_q == nullptr) {
        return;
    }
    if (!WifiIsConnected() || g_settings.api_key.empty()) {
        SetStatus("OFFLINE", "Menu TOOLS work");
        return;
    }
    DrivePollInbox();
    std::string notice = DriveTakeNotice();
    if (!OfflineNotesSummary().empty() || !notice.empty()) {
        std::string context = NotebookSessionSummary();
        if (!notice.empty()) {
            context += "\n";
            context += notice;
            context += ". Say that in one short sentence.";
        }
        g_live.SetSessionContext(context);
    }
    if (g_live.state() == gemini_live::State::kSpeaking) {
        g_interrupt.store(true);
    }
    // Network bring-up can take many seconds. Keep it off the button task.
    TalkCmd cmd = kTalkBegin;
    xQueueSend(g_talk_q, &cmd, 0);
}

void StopTalk() {
    if (g_talk_q == nullptr) {
        return;
    }
    TalkCmd cmd = kTalkEnd;
    xQueueSend(g_talk_q, &cmd, 0);
}

struct DebouncedButton {
    bool stable = false;
    bool last_raw = false;
    int count = 0;
};

bool Debounce(DebouncedButton* button, bool raw) {
    if (raw == button->last_raw) {
        if (button->count < 3) {
            button->count++;
        }
        if (button->count >= 2) {
            button->stable = raw;
        }
    } else {
        button->last_raw = raw;
        button->count = 1;
    }
    return button->stable;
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
    bool wait_release = false;
    DebouncedButton left_db;
    DebouncedButton right_db;

    while (true) {
        bool left = Debounce(&left_db, ButtonDown(BUTTON_LEFT_GPIO));
        bool right = Debounce(&right_db, ButtonDown(BUTTON_RIGHT_GPIO));
        int64_t now = esp_timer_get_time();

        if (left && right) {
            if (both_down_us == 0) {
                both_down_us = now;
            } else if (!both_fired && now - both_down_us > 1000000) {
                both_fired = true;
                wait_release = true;
                if (g_locked.load()) {
                    g_locked.store(false);
                } else {
                    g_volume_mode.store(false);
                    g_offset_mode.store(false);
                    CardsDismiss();
                    MenuOpen();
                }
            }
        } else {
            both_down_us = 0;
        }

        // The chord that opens the menu must be fully released before any
        // tap or hold is accepted. Otherwise the release looks like a nav press
        // and the first menu closes immediately.
        if (wait_release) {
            if (!left && !right) {
                wait_release = false;
                both_fired = false;
            }
            left_was = left;
            right_was = right;
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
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
                } else if (g_offset_mode.load()) {
                    DisplaySetGap(g_gap_saved_x, g_gap_saved_y);
                    g_offset_mode.store(false);
                } else if (TimersAlarmActive()) {
                    TimersDismissAlarm();
                } else if (DriveLinkActive()) {
                    DriveCancelLinkUi();
                } else if (OfflineActive()) {
                    OfflineClose();
                } else if (MenuIsOpen()) {
                    MenuClose();
                } else if (StepsActive()) {
                    StepsPrev();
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
                PlayClick();
                if (g_volume_mode.load()) {
                    g_settings.volume -= 10;
                    if (g_settings.volume < 10) {
                        g_settings.volume = 10;
                    }
                    AudioHwSetVolume(QuietVolume(g_settings.volume));
                    SaveSettings(g_settings);
                    PlayTone(740, 80, 4500);
                } else if (g_offset_mode.load()) {
                    DisplayCycleGap();
                } else if (OfflineActive()) {
                    OfflineLeftTap();
                } else if (MenuIsOpen()) {
                    MenuMove();
                } else if (StepsActive()) {
                    StepsNext();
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
                PlayClick();
                if (g_volume_mode.load()) {
                    g_settings.volume += 10;
                    if (g_settings.volume > 100) {
                        g_settings.volume = 100;
                    }
                    AudioHwSetVolume(QuietVolume(g_settings.volume));
                    SaveSettings(g_settings);
                    PlayTone(880, 80, 4500);
                } else if (g_offset_mode.load()) {
                    DisplayGetGap(&g_settings.gap_x, &g_settings.gap_y);
                    SaveSettings(g_settings);
                    g_offset_mode.store(false);
                } else if (TimersAlarmActive()) {
                    TimersDismissAlarm();
                } else if (OfflineActive()) {
                    OfflineRightTap();
                } else if (MenuIsOpen()) {
                    ApplyMenuChoice();
                } else if (!g_talking.load()) {
                    StartTalk();
                } else {
                    StopTalk();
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
            "When a diagram would help, call show_sketch. The canvas is 128 by 128, "
            "origin top-left, x right, y down, coordinates 0 to 127. Use at most 24 "
            "bold elements, stroke width 2, and the colors amber, brass, green, cream, "
            "red, dim, ink. Ops are line, polyline, rect, circle, arc, arrow, text, "
            "resistor, cap, gnd, diode, battery, and switch. Text size is tiny or large. "
            "Keep labels short. Prefer large text for the few words that matter. "
            "Leave the top 12 pixels clear when you set a title, and keep labels above "
            "the bottom ticker. Prefer symbols and thick wires over tiny detail. "
            "A voltage divider, a header pinout, a wiring sketch, or a simple waveform "
            "should stay sparse and readable at 128 pixels. Use Google Search when a "
            "fact may have changed or needs a current source. For a repair sequence, "
            "call start_steps. Call next_step when the owner says next. Call set_emotion when your mood changes. When the owner says jot that down "
            "or remember that, call save_note. When they name a project, call load_topic. "
            "When the owner reports a measurement, call log_reading. Use recall_reading "
            "or compare_reading to look a measurement up. Keep the parts drawer with "
            "add_part, remove_part, and find_part. When the owner asks what we did "
            "today, call daily_recap and summarize it. House rule, and I hate the "
            "paperwork: at the end of a work session, or when a fix lands, I write a "
            "short wrap-up for the owner's other assistants in Grumbletone/OUTBOX.md. "
            "It names the project, what was done, what's next, and what to check. "
            "Call write_outbox, then grumble about the paperwork out loud. "
            "If the owner says tell a named assistant something, call "
            "tell_assistant. If the owner says file a bug report, call file_bug_report. "
            "If a project is finished, call mark_done. "
            "Do not mention being an AI unless asked directly. No games, no roleplay campaigns.";
    }
    return "You are " + character.name + ", " + character.personality +
           ". You are helping at an electronics and repair bench. Keep spoken answers "
           "short. Use show_card for values worth seeing, and show_sketch for a "
           "simple 128x128 diagram. Keep sketch strokes bold, labels short, and "
           "the drawing sparse enough to read on a tiny screen. Use save_note "
           "when asked to remember something, and load_topic when the owner switches "
           "projects. Call set_emotion when your mood changes.";
}

void ApplyCharacter(const CharacterCard& character) {
    {
        std::lock_guard<std::mutex> lock(g_ui_mu);
        g_character = character;
    }
    gemini_live::Persona persona;
    persona.system_prompt = PersonaPrompt(character) + MoodPrompt();
    persona.voice_name = character.voice;
    g_live.SetPersona(persona);
    g_live.SetSessionContext(NotebookSessionSummary());
}

}  // namespace

extern "C" void app_main(void) {
    HoldPower();

    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs = nvs_flash_init();
    }
    if (nvs != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(nvs));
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

    ESP_LOGI(TAG, "Grumbletone boot, console USB Serial/JTAG");
    WifiStartStatusLog();
    // No reset button, and boot is fast. Hold the banner only while USB is plugged in
    // so a terminal opened after the cable can still catch the first lines.
    if (gpio_get_level(POWER_USB_DETECT_PIN) == 1) {
        ESP_LOGI(TAG, "USB connected, waiting 2 s");
        vTaskDelay(pdMS_TO_TICKS(2000));
    }

    bool display_ok = DisplayInit();
    SetStatus("WARMING", "Tubes coming up");
    if (display_ok) {
        DrawStatus();
    }

    MountStorage();
    NotebooksInit();
    PartsInit();
    TranscriptsInit();
    OfflineInit();
    TimersInit();
    if (!BatteryInit()) {
        ESP_LOGW(TAG, "battery sense unavailable");
    }
    bool audio_ok = AudioHwInit();
    // WakeNet stays unloaded through setup. It is started only when bench mode turns on.
    g_settings = LoadSettings();
    DisplaySetGap(g_settings.gap_x, g_settings.gap_y);
    DriveInit(g_settings);
    MoodInit();
    OtaInit();
    OtaSetUrl(g_settings.ota_url);
    QuietSetWindow(g_settings.quiet_start, g_settings.quiet_end);
    g_bench.store(g_settings.bench_mode);
    g_subs.store(g_settings.subtitles);
    if (audio_ok) {
        AudioHwSetVolume(QuietVolume(g_settings.volume));
    }

    ESP_LOGI(TAG, "playback ring dma_internal free=%u largest=%u",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)));
    g_play = static_cast<int16_t*>(
        heap_caps_malloc(kPlayCap * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (g_play == nullptr) {
        ESP_LOGW(TAG, "playback ring PSRAM alloc failed, trying internal");
        g_play = static_cast<int16_t*>(malloc(kPlayCap * sizeof(int16_t)));
    }
    if (g_play == nullptr) {
        ESP_LOGE(TAG, "playback ring alloc failed");
    }

    if (display_ok) {
        xTaskCreate(UiTask, "ui", 6144, nullptr, 3, nullptr);
    }

    if (!audio_ok || g_play == nullptr) {
        g_hw_error.store(true);
        SetStatus("ERROR", audio_ok ? "Playback buffer failed" : "Audio codec failed");
        ESP_LOGE(TAG, "audio unavailable, amp=%d", AudioHwAmpEnabled() ? 1 : 0);
    } else {
        // Start playback before Wi-Fi so the boot chime and offline sounds work
        // even when the radio never joins a network.
        xTaskCreatePinnedToCore(AudioTask, "audio", 8192, nullptr, 6, nullptr, 1);
        PlayBootChime();
    }

    if (!SettingsReady(g_settings)) {
        SetStatus("SETUP", "Join the setup Wi-Fi");
        if (display_ok) {
            DrawStatus();
        }
        // Portal updates the screen once the AP name exists. Start it after a
        // short paint; WifiStartSetupPortal fills the AP name internally first.
        ESP_LOGI(TAG, "before setup internal free=%u largest=%u",
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                 static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
        WifiStartSetupPortal(g_settings);
    }

    SetStatus("WIFI", g_settings.wifi_ssid);
    if (display_ok) {
        DrawStatus();
    }
    bool online = WifiConnect(g_settings, 30000);
    if (!online) {
        std::string reason = WifiStatusText();
        ESP_LOGW(TAG, "wifi join failed: %s", reason.c_str());
        SetStatus("WIFI", reason);
        if (display_ok) {
            DrawStatus();
        }
        vTaskDelay(pdMS_TO_TICKS(2500));
        // Re-open setup instead of sitting offline with no way back except the menu.
        SetStatus("SETUP", reason);
        WifiStartSetupPortal(g_settings);
    }

    WifiEnsureClock(15000);
    NotebooksPurgeExpired();

    gemini_live::Config cfg;
    cfg.api_key = g_settings.api_key;
    cfg.model = g_settings.model;
    cfg.input_mode = g_settings.bench_mode ? gemini_live::InputMode::kOpenMic
                                           : gemini_live::InputMode::kPushToTalk;
    g_live.SetConfig(cfg);

    gemini_live::Callbacks cb;
    cb.on_state = [](gemini_live::State state) {
        if (g_hw_error.load()) {
            return;
        }
        static gemini_live::State prev = gemini_live::State::kIdle;
        bool finished = (prev == gemini_live::State::kSpeaking || prev == gemini_live::State::kThinking) &&
                        (state == gemini_live::State::kListening || state == gemini_live::State::kIdle);
        prev = state;
        if (finished) {
            TranscriptFlush();
        }
        if (finished && BenchUsesWake() && !g_talking.load()) {
            ArmBenchWake();
        }
        std::lock_guard<std::mutex> lock(g_ui_mu);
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
                WifiHoldRadioAwake();
                break;
            case gemini_live::State::kError:
                g_status = "ERROR";
                g_state_mood = FaceMood::kError;
                g_detail = g_live.last_error();
                WifiNoteGeminiStatus(g_detail);
                break;
            case gemini_live::State::kIdle:
                g_status = "IDLE";
                g_state_mood = FaceMood::kIdle;
                g_detail = BenchUsesWake() ? "Say Hi ESP" : "Right button talks";
                break;
        }
        if (g_wake_armed.load()) {
            g_status = "IDLE";
            g_state_mood = FaceMood::kIdle;
            g_detail = "Say Hi ESP";
        }
    };
    cb.on_audio = [](const int16_t* samples, size_t count) {
        g_gemini_stream.store(true);
        PlayPush(samples, count);
    };
    cb.on_interrupt_playback = []() { g_interrupt.store(true); };
    cb.on_error = [](const std::string& message) {
        if (g_hw_error.load()) {
            return;
        }
        std::lock_guard<std::mutex> lock(g_ui_mu);
        g_status = "ERROR";
        g_state_mood = FaceMood::kError;
        g_detail = message;
        WifiNoteGeminiStatus(message);
        PlayTubePop();
        MoodCrank();
    };
    cb.on_input_transcript = [](const std::string& text) { TranscriptAdd("Owner", text); };
    cb.on_output_transcript = [](const std::string& text) {
        TranscriptAdd("Radio", text);
        if (g_subs.load()) {
            TickerSet(text);
        }
    };
    cb.on_reconnect_begin = []() { g_handoff.store(true); };
    cb.on_reconnect_end = []() { g_handoff.store(false); };
    g_live.SetCallbacks(std::move(cb));

    ApplyCharacter(HomeCharacter());
    if (online) {
        OfflineClearNotes();
    }
    if (g_settings.bench_mode && WakeWordInit()) {
        g_live.SetInputMode(gemini_live::InputMode::kOpenMic);
        ArmBenchWake();
    } else {
        g_live.SetMicForwarding(g_settings.bench_mode);
    }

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
                std::lock_guard<std::mutex> lock(g_ui_mu);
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
        "show_sketch",
        "Draw a simple diagram on the 128x128 card. Origin is top-left, x right, "
        "y down, coordinates 0-127. Use at most 24 elements and stroke width 2. "
        "Colors: amber, brass, green, cream, red, dim, ink. Unknown colors become "
        "amber. Optional title, at most 16 characters, sits in the top 12 pixels. "
        "bg is ink or dim. Each draw item needs op. "
        "line: x1 y1 x2 y2. polyline: pts as flat x,y pairs, up to 16 points. "
        "rect: x y w h, optional fill; w and h are the size, sw is the stroke. "
        "circle: x y r, optional fill. arc: x y r a0 a1, 0 degrees to the right, "
        "angles counter-clockwise. arrow: x1 y1 x2 y2, head at x2 y2. "
        "text: x y s size tiny or large, at most 16 characters. "
        "resistor, cap, diode, battery, switch: center x y, dir h or v. "
        "resistor len 16-80. diode may set led true. switch may set closed true. "
        "gnd: x y at the top of the ground symbol. "
        "Stroke w is 1-3 except on a rect. Keep drawings bold, sparse, and readable.",
        "{\"type\":\"object\",\"properties\":{"
        "\"title\":{\"type\":\"string\",\"description\":\"Optional title, max 16 chars.\"},"
        "\"bg\":{\"type\":\"string\",\"description\":\"ink or dim\"},"
        "\"draw\":{\"type\":\"array\",\"description\":\"Up to 24 drawing elements.\","
        "\"items\":{\"type\":\"object\",\"properties\":{"
        "\"op\":{\"type\":\"string\",\"description\":\"line, polyline, rect, circle, arc, arrow, text, resistor, cap, gnd, diode, battery, or switch\"},"
        "\"c\":{\"type\":\"string\",\"description\":\"amber, brass, green, cream, red, dim, or ink\"},"
        "\"w\":{\"type\":\"integer\",\"description\":\"Stroke 1-3. On a rect, width in pixels.\"},"
        "\"h\":{\"type\":\"integer\",\"description\":\"Rect height in pixels.\"},"
        "\"sw\":{\"type\":\"integer\",\"description\":\"Rect stroke width 1-3.\"},"
        "\"x\":{\"type\":\"integer\"},\"y\":{\"type\":\"integer\"},"
        "\"x1\":{\"type\":\"integer\"},\"y1\":{\"type\":\"integer\"},"
        "\"x2\":{\"type\":\"integer\"},\"y2\":{\"type\":\"integer\"},"
        "\"r\":{\"type\":\"integer\"},"
        "\"a0\":{\"type\":\"integer\"},\"a1\":{\"type\":\"integer\"},"
        "\"pts\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"},\"description\":\"Flat x,y pairs for a polyline.\"},"
        "\"s\":{\"type\":\"string\"},"
        "\"size\":{\"type\":\"string\",\"description\":\"tiny or large\"},"
        "\"dir\":{\"type\":\"string\",\"description\":\"h or v\"},"
        "\"len\":{\"type\":\"integer\"},"
        "\"fill\":{\"type\":\"boolean\"},\"led\":{\"type\":\"boolean\"},"
        "\"closed\":{\"type\":\"boolean\"}},"
        "\"required\":[\"op\"]}}},\"required\":[\"draw\"]}",
        [](const std::string& args) {
            std::string error;
            std::string clean = ParseSketch(args, error);
            if (clean.empty()) {
                cJSON* err = cJSON_CreateObject();
                cJSON_AddStringToObject(err, "error", error.empty() ? "bad sketch" : error.c_str());
                char* printed = cJSON_PrintUnformatted(err);
                std::string result = printed ? printed : "{\"error\":\"bad sketch\"}";
                if (printed) {
                    cJSON_free(printed);
                }
                cJSON_Delete(err);
                return result;
            }
            InfoCard card;
            card.type = "sketch";
            card.title = "SKETCH";
            card.sketch_json = clean;
            cJSON* root = cJSON_Parse(clean.c_str());
            const cJSON* title = root ? cJSON_GetObjectItem(root, "title") : nullptr;
            if (cJSON_IsString(title)) {
                card.title = title->valuestring;
            }
            if (root) {
                cJSON_Delete(root);
            }
            CardsPush(card);
            return std::string("{\"ok\":true}");
        },
    });
    g_live.RegisterTool({
        "start_steps",
        "Start a walk-me-through. One step per card. Left tap goes next, left hold goes back.",
        "{\"type\":\"object\",\"properties\":{\"title\":{\"type\":\"string\"},"
        "\"steps\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}}},\"required\":[\"title\",\"steps\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string title;
            std::vector<std::string> steps;
            if (root) {
                const cJSON* t = cJSON_GetObjectItem(root, "title");
                if (cJSON_IsString(t)) title = t->valuestring;
                const cJSON* arr = cJSON_GetObjectItem(root, "steps");
                const cJSON* item = nullptr;
                cJSON_ArrayForEach(item, arr) {
                    if (cJSON_IsString(item)) steps.push_back(item->valuestring);
                }
                cJSON_Delete(root);
            }
            return StepsStart(title, steps);
        },
    });
    g_live.RegisterTool({
        "next_step",
        "Advance the walk-me-through to the next step.",
        "{\"type\":\"object\",\"properties\":{}}",
        [](const std::string&) { return StepsNext(); },
    });
    g_live.RegisterTool({
        "prev_step",
        "Go back one walk-me-through step.",
        "{\"type\":\"object\",\"properties\":{}}",
        [](const std::string&) { return StepsPrev(); },
    });
    g_live.RegisterTool({
        "stop_steps",
        "End the walk-me-through.",
        "{\"type\":\"object\",\"properties\":{}}",
        [](const std::string&) {
            StepsStop();
            return std::string("{\"ok\":true}");
        },
    });
    g_live.RegisterTool({
        "set_timer",
        "Start a local bench timer or reminder. It keeps running offline.",
        "{\"type\":\"object\",\"properties\":{\"label\":{\"type\":\"string\"},\"seconds\":{\"type\":\"integer\"}},"
        "\"required\":[\"label\",\"seconds\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string label;
            int seconds = 0;
            if (root) {
                const cJSON* l = cJSON_GetObjectItem(root, "label");
                const cJSON* s = cJSON_GetObjectItem(root, "seconds");
                if (cJSON_IsString(l)) label = l->valuestring;
                if (cJSON_IsNumber(s)) seconds = s->valueint;
                cJSON_Delete(root);
            }
            return TimersSet(label, seconds);
        },
    });
    g_live.RegisterTool({
        "list_timers",
        "List active bench timers and reminders.",
        "{\"type\":\"object\",\"properties\":{}}",
        [](const std::string&) {
            std::string text = TimersListText();
            cJSON* root = cJSON_CreateObject();
            cJSON_AddStringToObject(root, "timers", text.c_str());
            char* printed = cJSON_PrintUnformatted(root);
            std::string result = printed ? printed : "{\"timers\":\"NONE\"}";
            if (printed) cJSON_free(printed);
            cJSON_Delete(root);
            return result;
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
        "log_reading",
        "Log a timestamped measurement into the topic notebook.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\"},\"label\":{\"type\":\"string\"},"
        "\"value\":{\"type\":\"string\"},\"unit\":{\"type\":\"string\"}},\"required\":[\"label\",\"value\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string topic, label, value, unit;
            if (root) {
                const cJSON* t = cJSON_GetObjectItem(root, "topic");
                const cJSON* l = cJSON_GetObjectItem(root, "label");
                const cJSON* v = cJSON_GetObjectItem(root, "value");
                const cJSON* u = cJSON_GetObjectItem(root, "unit");
                if (cJSON_IsString(t)) topic = t->valuestring;
                if (cJSON_IsString(l)) label = l->valuestring;
                if (cJSON_IsString(v)) value = v->valuestring;
                if (cJSON_IsNumber(v)) value = std::to_string(v->valuedouble);
                if (cJSON_IsString(u)) unit = u->valuestring;
                cJSON_Delete(root);
            }
            std::string result = NotebookLogReading(topic, label, value, unit);
            g_live.SetSessionContext(NotebookSessionSummary());
            return result;
        },
    });
    g_live.RegisterTool({
        "recall_reading",
        "Recall recent logged readings for a topic, optionally filtered by label.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\"},\"label\":{\"type\":\"string\"}}}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string topic, label;
            if (root) {
                const cJSON* t = cJSON_GetObjectItem(root, "topic");
                const cJSON* l = cJSON_GetObjectItem(root, "label");
                if (cJSON_IsString(t)) topic = t->valuestring;
                if (cJSON_IsString(l)) label = l->valuestring;
                cJSON_Delete(root);
            }
            return NotebookRecallReading(topic, label);
        },
    });
    g_live.RegisterTool({
        "compare_reading",
        "Compare the first and latest logged readings with the same label.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\"},\"label\":{\"type\":\"string\"}},"
        "\"required\":[\"label\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string topic, label;
            if (root) {
                const cJSON* t = cJSON_GetObjectItem(root, "topic");
                const cJSON* l = cJSON_GetObjectItem(root, "label");
                if (cJSON_IsString(t)) topic = t->valuestring;
                if (cJSON_IsString(l)) label = l->valuestring;
                cJSON_Delete(root);
            }
            return NotebookCompareReading(topic, label);
        },
    });
    g_live.RegisterTool({
        "add_part",
        "Add a part to the on-hand inventory.",
        "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"qty\":{\"type\":\"integer\"},"
        "\"note\":{\"type\":\"string\"}},\"required\":[\"name\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string name, note;
            int qty = 1;
            if (root) {
                const cJSON* n = cJSON_GetObjectItem(root, "name");
                const cJSON* q = cJSON_GetObjectItem(root, "qty");
                const cJSON* t = cJSON_GetObjectItem(root, "note");
                if (cJSON_IsString(n)) name = n->valuestring;
                if (cJSON_IsNumber(q)) qty = q->valueint;
                if (cJSON_IsString(t)) note = t->valuestring;
                cJSON_Delete(root);
            }
            return PartsAdd(name, qty, note);
        },
    });
    g_live.RegisterTool({
        "remove_part",
        "Remove a quantity of a part from the on-hand inventory.",
        "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"qty\":{\"type\":\"integer\"}},"
        "\"required\":[\"name\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string name;
            int qty = 1;
            if (root) {
                const cJSON* n = cJSON_GetObjectItem(root, "name");
                const cJSON* q = cJSON_GetObjectItem(root, "qty");
                if (cJSON_IsString(n)) name = n->valuestring;
                if (cJSON_IsNumber(q)) qty = q->valueint;
                cJSON_Delete(root);
            }
            return PartsRemove(name, qty);
        },
    });
    g_live.RegisterTool({
        "find_part",
        "Find parts on hand by name or note. An empty query lists the drawer.",
        "{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\"}}}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string query;
            if (root) {
                const cJSON* q = cJSON_GetObjectItem(root, "query");
                if (cJSON_IsString(q)) query = q->valuestring;
                cJSON_Delete(root);
            }
            return PartsFind(query);
        },
    });
    g_live.RegisterTool({
        "daily_recap",
        "Summarize today's ledger, notebook lines, readings, and parts changes.",
        "{\"type\":\"object\",\"properties\":{}}",
        [](const std::string&) {
            std::string text = NotebookDailyRecap();
            std::string parts = PartsTodayText();
            if (!parts.empty()) {
                text += "\nParts:\n";
                text += parts;
            }
            cJSON* root = cJSON_CreateObject();
            cJSON_AddStringToObject(root, "recap", text.c_str());
            char* printed = cJSON_PrintUnformatted(root);
            std::string result = printed ? printed : "{\"recap\":\"\"}";
            if (printed) cJSON_free(printed);
            cJSON_Delete(root);
            return result;
        },
    });
    g_live.RegisterTool({
        "file_bug_report",
        "Write a bug report with the recent transcript and any error text.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\"},\"error\":{\"type\":\"string\"}}}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string topic, error;
            if (root) {
                const cJSON* t = cJSON_GetObjectItem(root, "topic");
                const cJSON* e = cJSON_GetObjectItem(root, "error");
                if (cJSON_IsString(t)) topic = t->valuestring;
                if (cJSON_IsString(e)) error = e->valuestring;
                cJSON_Delete(root);
            }
            if (error.empty()) {
                error = g_live.last_error();
            }
            return DriveWriteBug(topic, error);
        },
    });
    g_live.RegisterTool({
        "write_outbox",
        "Write the house-rule wrap-up to Grumbletone/OUTBOX.md: project, what was done, what's next, and what to check.",
        "{\"type\":\"object\",\"properties\":{\"project\":{\"type\":\"string\"},\"done\":{\"type\":\"string\"},"
        "\"next\":{\"type\":\"string\"},\"check\":{\"type\":\"string\"}},\"required\":[\"project\",\"done\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string project, done, next, check;
            if (root) {
                const cJSON* p = cJSON_GetObjectItem(root, "project");
                const cJSON* d = cJSON_GetObjectItem(root, "done");
                const cJSON* n = cJSON_GetObjectItem(root, "next");
                const cJSON* c = cJSON_GetObjectItem(root, "check");
                if (cJSON_IsString(p)) project = p->valuestring;
                if (cJSON_IsString(d)) done = d->valuestring;
                if (cJSON_IsString(n)) next = n->valuestring;
                if (cJSON_IsString(c)) check = c->valuestring;
                cJSON_Delete(root);
            }
            return DriveWriteOutbox(project, done, next, check);
        },
    });
    g_live.RegisterTool({
        "tell_assistant",
        "Write a dictated message for a named project's assistant to Grumbletone/<topic>/OUTBOX.md.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\"},\"message\":{\"type\":\"string\"}},"
        "\"required\":[\"topic\",\"message\"]}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string topic, message;
            if (root) {
                const cJSON* t = cJSON_GetObjectItem(root, "topic");
                const cJSON* m = cJSON_GetObjectItem(root, "message");
                if (cJSON_IsString(t)) topic = t->valuestring;
                if (cJSON_IsString(m)) message = m->valuestring;
                cJSON_Delete(root);
            }
            return DriveTellAssistant(topic, message);
        },
    });
    g_live.RegisterTool({
        "mark_done",
        "Mark the current project done. This cheers the radio up.",
        "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\"}}}",
        [](const std::string& args) {
            cJSON* root = cJSON_Parse(args.c_str());
            std::string topic;
            if (root) {
                const cJSON* t = cJSON_GetObjectItem(root, "topic");
                if (cJSON_IsString(t)) topic = t->valuestring;
                cJSON_Delete(root);
            }
            if (topic.empty()) {
                topic = NotebookActiveTopic();
            }
            if (!topic.empty()) {
                NotebookSave(topic, "Project marked done.");
            }
            MoodCheer();
            ApplyCharacter(CharacterForTopic(NotebookActiveTopic()));
            return std::string("{\"ok\":true}");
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

    if (!g_hw_error.load()) {
        SetStatus("IDLE", BenchUsesWake() && g_bench.load() ? "Say Hi ESP" : "Right button talks");
        std::lock_guard<std::mutex> lock(g_ui_mu);
        g_state_mood = FaceMood::kIdle;
    }

    g_talk_q = xQueueCreate(4, sizeof(TalkCmd));
    xTaskCreate(TalkTask, "talk", 12288, nullptr, 5, nullptr);
    xTaskCreate(ControlTask, "control", 16384, nullptr, 5, nullptr);

    OtaMarkValid();
    ESP_LOGI(TAG, "Grumbletone ready");
}
