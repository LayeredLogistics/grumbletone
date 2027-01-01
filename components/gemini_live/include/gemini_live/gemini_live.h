#pragma once

// Board-agnostic, UI-agnostic Gemini Live client.
// Talks BidiGenerateContent over WSS. No display, button, or board headers.
//
// Audio contract:
//   uplink   16 kHz, 16-bit signed PCM, mono, little-endian
//   downlink 24 kHz, 16-bit signed PCM, mono, little-endian
//
// The API key is supplied at runtime. This component never stores a key in
// flash and never logs the key or a URL that contains it.

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace gemini_live {

enum class State {
    kIdle,
    kConnecting,
    kListening,
    kThinking,
    kSpeaking,
    kError,
};

enum class InputMode {
    kPushToTalk,  // manual activityStart / activityEnd
    kOpenMic,     // server VAD; used by bench mode and wake-word gating
};

struct Tool {
    std::string name;
    std::string description;
    // JSON Schema object, e.g. {"type":"object","properties":{...}}
    std::string parameters_json;
    // Called off the WebSocket task. Return a JSON object for the tool response.
    std::function<std::string(const std::string& args_json)> handler;
};

struct Persona {
    std::string system_prompt;
    std::string voice_name;
    std::vector<Tool> tools;
};

struct Config {
    std::string api_key;
    std::string model = "gemini-live-1";
    InputMode input_mode = InputMode::kPushToTalk;
};

struct Callbacks {
    std::function<void(State)> on_state;
    // Downlink PCM. Called from the receive path; copy and return quickly.
    std::function<void(const int16_t* samples, size_t count)> on_audio;
    std::function<void(const std::string& text)> on_output_transcript;
    std::function<void(const std::string& text)> on_input_transcript;
    std::function<void(const std::string& message)> on_error;
    // Fired around a persona reconnect so the UI can animate.
    std::function<void()> on_reconnect_begin;
    std::function<void()> on_reconnect_end;
    // Local playback should stop immediately (barge-in or server interrupt).
    std::function<void()> on_interrupt_playback;
};

class Client {
public:
    Client();
    ~Client();

    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    void SetConfig(const Config& config);
    void SetCallbacks(Callbacks callbacks);

    // Other layers register tools here. Safe before or between sessions.
    void RegisterTool(Tool tool);
    void ClearTools();

    // Swaps prompt, voice, and persona tools. If a session is open, reconnects
    // on a fresh session (resumption handles are persona-specific).
    void SetPersona(const Persona& persona);

    // Text placed in the system instruction for the next setup, and also sent
    // as a non-spoken context note once the session is ready.
    void SetSessionContext(const std::string& text);

    void SetInputMode(InputMode mode);

    // Opens the socket if needed. context is appended to the session context.
    bool EnsureSession(const std::string& extra_context = "");
    void CloseSession();

    // Push-to-talk. BeginTalk while speaking barges in.
    void BeginTalk();
    void EndTalk();

    // Uplink. Ignored unless the session is listening (PTT) or open-mic.
    void PushMic(const int16_t* samples, size_t count);

    // Wake-word gate for open-mic mode. When armed is false, mic audio is not
    // forwarded. Push-to-talk ignores this flag.
    void SetMicForwarding(bool enabled);

    void InjectText(const std::string& text);

    State state() const { return state_.load(); }
    float output_level() const { return output_level_.load(); }
    bool session_open() const { return session_open_.load(); }
    const std::string& last_error() const { return last_error_; }

    // Board playback calls this when the speaker actually starts the reply.
    bool NotePlaybackStarted();
    // Compact timings for the last turn: release, activity end, first server
    // message, first audio chunk, playback start. Empty until a turn finishes
    // the first-audio step.
    std::string LatencyLine() const;

private:
    struct Impl;
    Impl* impl_;

    std::atomic<State> state_{State::kIdle};
    std::atomic<float> output_level_{0.f};
    std::atomic<bool> session_open_{false};
    std::string last_error_;
};

const char* StateName(State state);

// Opens the Live socket, sends setup, and closes. Empty string means the
// socket and the model both worked. Does not log the key.
std::string ProbeLiveSocket(const std::string& api_key, const std::string& model);

// Resolves generativelanguage.googleapis.com, opens TCP 443, and finishes a
// TLS handshake with the certificate bundle. Empty string means DNS, TCP, and
// TLS all worked. The returned text names the step that failed. Does not send
// the API key.
std::string ProbeGeminiLink();

// Unix time and whether it is late enough for certificate date checks.
std::string ClockStatusLine();

}  // namespace gemini_live
