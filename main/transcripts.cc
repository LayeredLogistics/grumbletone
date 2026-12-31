#include "transcripts.h"

#include "notebooks.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>

namespace {

constexpr size_t kFileCap = 16000;
constexpr size_t kSessionCap = 4000;
constexpr size_t kRecentCap = 1200;

std::mutex g_mu;
std::string g_session;
std::string g_who;
std::string g_line;
std::string g_recent;
bool g_open = false;

std::string SafeName(const std::string& topic) {
    std::string out;
    for (char c : topic) {
        if (out.size() >= 32) {
            break;
        }
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            out.push_back(c);
        } else if (c == ' ' || c == '-' || c == '_') {
            out.push_back('_');
        }
    }
    if (out.empty()) {
        out = "home";
    }
    return out;
}

std::string StampNow() {
    time_t now = time(nullptr);
    if (now < 1700000000) {
        return "clock unset";
    }
    struct tm local {};
    localtime_r(&now, &local);
    char buf[24];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &local);
    return buf;
}

std::string PathFor(const std::string& topic) {
    return std::string("/store/t_") + SafeName(topic) + ".md";
}

std::string ReadFile(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        return {};
    }
    std::string out;
    char buf[256];
    while (true) {
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (n == 0) {
            break;
        }
        out.append(buf, n);
        if (out.size() > kFileCap + 512) {
            break;
        }
    }
    fclose(f);
    return out;
}

void WriteFile(const std::string& path, const std::string& data) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) {
        return;
    }
    fwrite(data.data(), 1, data.size(), f);
    fclose(f);
}

void Remember(const std::string& text) {
    g_recent += text;
    if (g_recent.size() > kRecentCap) {
        g_recent = g_recent.substr(g_recent.size() - kRecentCap);
    }
}

void CloseLineLocked() {
    if (g_line.empty()) {
        return;
    }
    std::string row = g_who;
    row += ": ";
    row += g_line;
    row += "\n";
    g_session += row;
    Remember(row);
    g_line.clear();
    if (g_session.size() > kSessionCap) {
        g_session = g_session.substr(g_session.size() - kSessionCap);
    }
}

}  // namespace

void TranscriptsInit() {}

void TranscriptAdd(const char* who, const std::string& text) {
    if (text.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_open) {
        g_open = true;
        g_session = "\n## ";
        g_session += StampNow();
        g_session += "\n";
    }
    std::string speaker = who ? who : "Radio";
    if (!g_who.empty() && g_who != speaker) {
        CloseLineLocked();
    }
    g_who = speaker;
    if (!g_line.empty() && g_line.back() != ' ' && text.front() != ' ') {
        g_line.push_back(' ');
    }
    g_line += text;
    if (g_line.size() > 240) {
        CloseLineLocked();
    }
}

void TranscriptFlush() {
    std::string topic;
    std::string body;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        CloseLineLocked();
        if (!g_open || g_session.size() < 8) {
            g_open = false;
            g_session.clear();
            g_who.clear();
            return;
        }
        body = g_session;
        g_session.clear();
        g_who.clear();
        g_open = false;
        topic = NotebookActiveTopic();
    }
    if (topic.empty()) {
        topic = "home";
    }
    std::string path = PathFor(topic);
    std::string file = ReadFile(path);
    if (file.empty()) {
        file = "# ";
        file += topic;
        file += "\n";
    }
    file += body;
    if (file.size() > kFileCap) {
        file = file.substr(file.size() - kFileCap);
        size_t nl = file.find('\n');
        if (nl != std::string::npos && nl + 1 < file.size()) {
            file = file.substr(nl + 1);
        }
    }
    WriteFile(path, file);
}

std::string TranscriptRecent() {
    std::lock_guard<std::mutex> lock(g_mu);
    std::string out = g_recent;
    if (!g_line.empty()) {
        out += g_who;
        out += ": ";
        out += g_line;
        out += "\n";
    }
    return out;
}
