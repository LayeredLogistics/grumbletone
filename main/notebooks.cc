#include "notebooks.h"

#include <cJSON.h>
#include <esp_log.h>
#include <esp_random.h>
#include <sys/stat.h>

#include <strings.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#define TAG "notebooks"

namespace {

constexpr const char* kRoot = "/store";
constexpr const char* kLedger = "/store/ledger.json";
constexpr size_t kMaxTopics = 24;
constexpr size_t kMaxNote = 8000;
constexpr size_t kMaxTopicLen = 32;
constexpr int64_t kGraceSec = 24 * 60 * 60;

std::string g_active;

std::string SafeName(const std::string& topic) {
    std::string out;
    for (char c : topic) {
        if (out.size() >= kMaxTopicLen) {
            break;
        }
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            out.push_back(c);
        } else if (c == ' ' || c == '-' || c == '_') {
            out.push_back('_');
        }
    }
    if (out.empty()) {
        out = "topic";
    }
    return out;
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
        if (out.size() > kMaxNote + 512) {
            break;
        }
    }
    fclose(f);
    return out;
}

bool WriteFile(const std::string& path, const std::string& data) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) {
        return false;
    }
    size_t n = fwrite(data.data(), 1, data.size(), f);
    fclose(f);
    return n == data.size();
}

cJSON* LoadLedger() {
    std::string raw = ReadFile(kLedger);
    if (raw.empty()) {
        cJSON* root = cJSON_CreateObject();
        cJSON_AddArrayToObject(root, "topics");
        return root;
    }
    cJSON* root = cJSON_Parse(raw.c_str());
    if (!root) {
        root = cJSON_CreateObject();
        cJSON_AddArrayToObject(root, "topics");
    }
    if (!cJSON_GetObjectItem(root, "topics")) {
        cJSON_AddArrayToObject(root, "topics");
    }
    return root;
}

void SaveLedger(cJSON* root) {
    char* printed = cJSON_PrintUnformatted(root);
    if (printed) {
        WriteFile(kLedger, printed);
        cJSON_free(printed);
    }
}

cJSON* FindTopic(cJSON* root, const std::string& name) {
    cJSON* topics = cJSON_GetObjectItem(root, "topics");
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, topics) {
        const cJSON* n = cJSON_GetObjectItem(item, "name");
        if (cJSON_IsString(n) && strcasecmp(n->valuestring, name.c_str()) == 0) {
            return item;
        }
    }
    return nullptr;
}

std::string NotePath(const std::string& topic) {
    return std::string(kRoot) + "/n_" + SafeName(topic) + ".md";
}

std::string ReadingPath(const std::string& topic) {
    return std::string(kRoot) + "/r_" + SafeName(topic) + ".json";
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

bool SameDay(const std::string& stamp) {
    if (stamp.size() < 10) {
        return false;
    }
    std::string today = StampNow();
    return today.size() >= 10 && stamp.compare(0, 10, today, 0, 10) == 0;
}

CharacterCard GenerateCharacter(const std::string& topic);

void EnsureTopic(const std::string& topic) {
    cJSON* root = LoadLedger();
    cJSON* topics = cJSON_GetObjectItem(root, "topics");
    cJSON* item = FindTopic(root, topic);
    if (!item && cJSON_GetArraySize(topics) < static_cast<int>(kMaxTopics)) {
        item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "name", topic.c_str());
        cJSON_AddItemToArray(topics, item);
        GenerateCharacter(topic);
        SaveLedger(root);
    }
    cJSON_Delete(root);
}

void AppendNoteLine(const std::string& topic, const std::string& text) {
    std::string path = NotePath(topic);
    std::string body = ReadFile(path);
    if (!body.empty() && body.back() != '\n') {
        body.push_back('\n');
    }
    body += "- ";
    body += StampNow();
    body += " ";
    body += text;
    body += "\n";
    if (body.size() > kMaxNote) {
        body = body.substr(body.size() - kMaxNote);
    }
    WriteFile(path, body);
}

std::string CharPath(const std::string& topic) {
    return std::string(kRoot) + "/c_" + SafeName(topic) + ".json";
}

const char* kVoices[] = {"Charon", "Fenrir", "Orus", "Puck", "Kore", "Aoede", "Gacrux", "Algenib"};
const char* kNames[] = {"Bramble", "Pip", "Solder", "Mainspring", "Lumen", "Rivet", "Hearth", "Quill"};
const char* kTraits[] = {
    "patient and exact",
    "brisk and practical",
    "curious and chatty",
    "dry and careful",
    "warm and steady",
};

CharacterCard ParseCharacter(const std::string& raw, const std::string& fallback_name) {
    CharacterCard c;
    c.name = fallback_name;
    c.personality = "a practical bench helper";
    c.voice = "Charon";
    c.face = "guest";
    cJSON* root = cJSON_Parse(raw.c_str());
    if (!root) {
        return c;
    }
    auto take = [&](const char* key, std::string& dst) {
        const cJSON* item = cJSON_GetObjectItem(root, key);
        if (cJSON_IsString(item)) {
            dst = item->valuestring;
        }
    };
    take("name", c.name);
    take("personality", c.personality);
    take("voice", c.voice);
    take("face", c.face);
    const cJSON* hue = cJSON_GetObjectItem(root, "hue");
    if (cJSON_IsNumber(hue)) {
        c.hue = static_cast<uint8_t>(hue->valueint);
    }
    cJSON_Delete(root);
    return c;
}

void SaveCharacter(const std::string& topic, const CharacterCard& c) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", c.name.c_str());
    cJSON_AddStringToObject(root, "personality", c.personality.c_str());
    cJSON_AddStringToObject(root, "voice", c.voice.c_str());
    cJSON_AddStringToObject(root, "face", c.face.c_str());
    cJSON_AddNumberToObject(root, "hue", c.hue);
    char* printed = cJSON_PrintUnformatted(root);
    if (printed) {
        WriteFile(CharPath(topic), printed);
        cJSON_free(printed);
    }
    cJSON_Delete(root);
}

CharacterCard GenerateCharacter(const std::string& topic) {
    CharacterCard c;
    c.name = kNames[esp_random() % 8];
    c.personality = kTraits[esp_random() % 5];
    c.voice = kVoices[esp_random() % 8];
    c.face = "guest";
    c.hue = static_cast<uint8_t>(esp_random() % 180);
    SaveCharacter(topic, c);
    return c;
}

}  // namespace

void NotebooksInit() {
    mkdir(kRoot, 0775);
}

CharacterCard HomeCharacter() {
    CharacterCard c;
    c.name = "Grumbletone";
    c.personality = "crotchety 1930s tube radio, helpful once warm";
    c.voice = "Algenib";
    c.face = "radio";
    c.hue = 20;
    return c;
}

void NotebooksPurgeExpired() {
    time_t now = time(nullptr);
    if (now < 1700000000) {
        return;  // clock not set yet
    }
    cJSON* root = LoadLedger();
    cJSON* topics = cJSON_GetObjectItem(root, "topics");
    bool changed = false;
    for (int i = cJSON_GetArraySize(topics) - 1; i >= 0; --i) {
        cJSON* item = cJSON_GetArrayItem(topics, i);
        const cJSON* forget = cJSON_GetObjectItem(item, "forget_at");
        const cJSON* name = cJSON_GetObjectItem(item, "name");
        if (cJSON_IsNumber(forget) && forget->valuedouble > 0 &&
            now > static_cast<time_t>(forget->valuedouble) && cJSON_IsString(name)) {
            remove(NotePath(name->valuestring).c_str());
            remove(CharPath(name->valuestring).c_str());
            cJSON_DeleteItemFromArray(topics, i);
            changed = true;
            ESP_LOGI(TAG, "purged forgotten topic");
        }
    }
    if (changed) {
        SaveLedger(root);
    }
    cJSON_Delete(root);
}

std::string NotebookSave(const std::string& topic, const std::string& text) {
    if (topic.empty() || text.empty()) {
        return "{\"error\":\"topic and text required\"}";
    }
    cJSON* root = LoadLedger();
    cJSON* topics = cJSON_GetObjectItem(root, "topics");
    cJSON* item = FindTopic(root, topic);
    if (!item) {
        if (cJSON_GetArraySize(topics) >= static_cast<int>(kMaxTopics)) {
            cJSON_Delete(root);
            return "{\"error\":\"ledger full\"}";
        }
        item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "name", topic.c_str());
        cJSON_AddItemToArray(topics, item);
        GenerateCharacter(topic);
    }
    cJSON_DeleteItemFromObject(item, "forget_at");

    AppendNoteLine(topic, text);

    std::string summary = text;
    if (summary.size() > 80) {
        summary.resize(80);
    }
    cJSON_DeleteItemFromObject(item, "summary");
    cJSON_AddStringToObject(item, "summary", summary.c_str());
    SaveLedger(root);
    cJSON_Delete(root);
    g_active = topic;
    return "{\"ok\":true}";
}

std::string NotebookLogReading(const std::string& topic, const std::string& label,
                               const std::string& value, const std::string& unit) {
    std::string use = topic.empty() ? (g_active.empty() ? "bench" : g_active) : topic;
    if (label.empty() || value.empty()) {
        return "{\"error\":\"label and value required\"}";
    }
    EnsureTopic(use);
    std::string raw = ReadFile(ReadingPath(use));
    cJSON* arr = raw.empty() ? cJSON_CreateArray() : cJSON_Parse(raw.c_str());
    if (!arr || !cJSON_IsArray(arr)) {
        if (arr) cJSON_Delete(arr);
        arr = cJSON_CreateArray();
    }
    cJSON* item = cJSON_CreateObject();
    std::string stamp = StampNow();
    cJSON_AddStringToObject(item, "ts", stamp.c_str());
    cJSON_AddStringToObject(item, "label", label.c_str());
    cJSON_AddStringToObject(item, "value", value.c_str());
    cJSON_AddStringToObject(item, "unit", unit.c_str());
    cJSON_AddItemToArray(arr, item);
    while (cJSON_GetArraySize(arr) > 40) {
        cJSON_DeleteItemFromArray(arr, 0);
    }
    char* printed = cJSON_PrintUnformatted(arr);
    if (printed) {
        WriteFile(ReadingPath(use), printed);
        cJSON_free(printed);
    }
    cJSON_Delete(arr);

    std::string line = label + " " + value;
    if (!unit.empty()) {
        line += " ";
        line += unit;
    }
    AppendNoteLine(use, line);
    g_active = use;

    cJSON* out = cJSON_CreateObject();
    cJSON_AddTrueToObject(out, "ok");
    cJSON_AddStringToObject(out, "topic", use.c_str());
    cJSON_AddStringToObject(out, "ts", stamp.c_str());
    printed = cJSON_PrintUnformatted(out);
    std::string result = printed ? printed : "{\"ok\":true}";
    if (printed) cJSON_free(printed);
    cJSON_Delete(out);
    return result;
}

std::string NotebookRecallReading(const std::string& topic, const std::string& label) {
    std::string use = topic.empty() ? g_active : topic;
    if (use.empty()) {
        return "{\"error\":\"no topic\"}";
    }
    std::string raw = ReadFile(ReadingPath(use));
    cJSON* arr = raw.empty() ? nullptr : cJSON_Parse(raw.c_str());
    cJSON* out = cJSON_CreateObject();
    cJSON* hits = cJSON_AddArrayToObject(out, "readings");
    if (arr && cJSON_IsArray(arr)) {
        for (int i = cJSON_GetArraySize(arr) - 1; i >= 0; --i) {
            cJSON* item = cJSON_GetArrayItem(arr, i);
            const cJSON* lab = cJSON_GetObjectItem(item, "label");
            if (!label.empty() && (!cJSON_IsString(lab) || strcasecmp(lab->valuestring, label.c_str()) != 0)) {
                continue;
            }
            cJSON_AddItemToArray(hits, cJSON_Duplicate(item, 1));
            if (cJSON_GetArraySize(hits) >= 8) {
                break;
            }
        }
    }
    if (arr) cJSON_Delete(arr);
    char* printed = cJSON_PrintUnformatted(out);
    std::string result = printed ? printed : "{\"readings\":[]}";
    if (printed) cJSON_free(printed);
    cJSON_Delete(out);
    return result;
}

std::string NotebookCompareReading(const std::string& topic, const std::string& label) {
    std::string use = topic.empty() ? g_active : topic;
    if (use.empty() || label.empty()) {
        return "{\"error\":\"topic and label required\"}";
    }
    std::string raw = ReadFile(ReadingPath(use));
    cJSON* arr = raw.empty() ? nullptr : cJSON_Parse(raw.c_str());
    cJSON* first = nullptr;
    cJSON* last = nullptr;
    int count = 0;
    if (arr && cJSON_IsArray(arr)) {
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, arr) {
            const cJSON* lab = cJSON_GetObjectItem(item, "label");
            if (cJSON_IsString(lab) && strcasecmp(lab->valuestring, label.c_str()) == 0) {
                if (!first) first = item;
                last = item;
                count++;
            }
        }
    }
    cJSON* out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "count", count);
    if (first && last) {
        cJSON_AddItemToObject(out, "first", cJSON_Duplicate(first, 1));
        cJSON_AddItemToObject(out, "last", cJSON_Duplicate(last, 1));
        const cJSON* a = cJSON_GetObjectItem(first, "value");
        const cJSON* b = cJSON_GetObjectItem(last, "value");
        if (cJSON_IsString(a) && cJSON_IsString(b)) {
            char* end_a = nullptr;
            char* end_b = nullptr;
            double va = strtod(a->valuestring, &end_a);
            double vb = strtod(b->valuestring, &end_b);
            if (end_a != a->valuestring && end_b != b->valuestring) {
                cJSON_AddNumberToObject(out, "delta", vb - va);
            }
        }
    }
    if (arr) cJSON_Delete(arr);
    char* printed = cJSON_PrintUnformatted(out);
    std::string result = printed ? printed : "{\"count\":0}";
    if (printed) cJSON_free(printed);
    cJSON_Delete(out);
    return result;
}

std::string NotebookTodayText() {
    std::string out;
    for (const auto& topic : NotebookTopics()) {
        std::string notes = ReadFile(NotePath(topic.name));
        std::string keep;
        size_t start = 0;
        while (start < notes.size()) {
            size_t end = notes.find('\n', start);
            if (end == std::string::npos) end = notes.size();
            std::string line = notes.substr(start, end - start);
            // Lines look like "- YYYY-MM-DD HH:MM text"
            if (line.size() > 12 && line[0] == '-' && SameDay(line.substr(2))) {
                keep += topic.name;
                keep += ": ";
                keep += line;
                keep += "\n";
            }
            start = end + 1;
        }
        out += keep;
        if (out.size() > 1400) {
            out.resize(1400);
            break;
        }
    }
    if (out.empty()) {
        out = "No timestamped notebook lines for today.";
    }
    return out;
}

std::string NotebookDailyRecap() {
    std::string out = "Today ";
    out += StampNow();
    out += "\nLedger:\n";
    auto topics = NotebookTopics();
    if (topics.empty()) {
        out += "- none\n";
    }
    for (const auto& topic : topics) {
        out += "- ";
        out += topic.name;
        if (!topic.summary.empty()) {
            out += ": ";
            out += topic.summary;
        }
        out += "\n";
    }
    out += "Notebook and readings:\n";
    out += NotebookTodayText();
    if (out.size() > 1800) {
        out.resize(1800);
    }
    return out;
}

std::string NotebookLoad(const std::string& topic) {
    cJSON* root = LoadLedger();
    cJSON* item = FindTopic(root, topic);
    if (!item) {
        cJSON_Delete(root);
        return "{\"error\":\"unknown topic\"}";
    }
    // Loading a topic cancels a pending forget.
    cJSON_DeleteItemFromObject(item, "forget_at");
    SaveLedger(root);
    const cJSON* name = cJSON_GetObjectItem(item, "name");
    std::string real = cJSON_IsString(name) ? name->valuestring : topic;
    cJSON_Delete(root);

    g_active = real;
    std::string notes = ReadFile(NotePath(real));
    if (notes.size() > 1200) {
        notes = notes.substr(notes.size() - 1200);
    }
    CharacterCard character = CharacterForTopic(real);
    cJSON* out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "topic", real.c_str());
    cJSON_AddStringToObject(out, "notes", notes.c_str());
    cJSON_AddStringToObject(out, "character", character.name.c_str());
    cJSON_AddStringToObject(out, "voice", character.voice.c_str());
    cJSON_AddStringToObject(out, "personality", character.personality.c_str());
    char* printed = cJSON_PrintUnformatted(out);
    std::string result = printed ? printed : "{}";
    if (printed) {
        cJSON_free(printed);
    }
    cJSON_Delete(out);
    return result;
}

std::string NotebookListJson() {
    cJSON* root = LoadLedger();
    char* printed = cJSON_PrintUnformatted(root);
    std::string result = printed ? printed : "{\"topics\":[]}";
    if (printed) {
        cJSON_free(printed);
    }
    cJSON_Delete(root);
    return result;
}

std::string NotebookForget(const std::string& topic) {
    cJSON* root = LoadLedger();
    cJSON* item = FindTopic(root, topic);
    if (!item) {
        cJSON_Delete(root);
        return "{\"error\":\"unknown topic\"}";
    }
    time_t now = time(nullptr);
    if (now < 1700000000) {
        now = 1700000000;  // purge waits until the clock is real
    }
    cJSON_DeleteItemFromObject(item, "forget_at");
    cJSON_AddNumberToObject(item, "forget_at", static_cast<double>(now + kGraceSec));
    SaveLedger(root);
    cJSON_Delete(root);
    return "{\"ok\":true,\"grace_hours\":24,\"undo\":\"undo_forget or load_topic\"}";
}

std::string NotebookUndoForget(const std::string& topic) {
    cJSON* root = LoadLedger();
    cJSON* item = FindTopic(root, topic);
    if (!item) {
        cJSON_Delete(root);
        return "{\"error\":\"unknown topic\"}";
    }
    cJSON_DeleteItemFromObject(item, "forget_at");
    SaveLedger(root);
    cJSON_Delete(root);
    return "{\"ok\":true}";
}

std::vector<TopicInfo> NotebookTopics() {
    std::vector<TopicInfo> out;
    cJSON* root = LoadLedger();
    cJSON* topics = cJSON_GetObjectItem(root, "topics");
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, topics) {
        TopicInfo info;
        const cJSON* name = cJSON_GetObjectItem(item, "name");
        const cJSON* summary = cJSON_GetObjectItem(item, "summary");
        const cJSON* forget = cJSON_GetObjectItem(item, "forget_at");
        if (cJSON_IsString(name)) {
            info.name = name->valuestring;
        }
        if (cJSON_IsString(summary)) {
            info.summary = summary->valuestring;
        }
        info.pending_forget = cJSON_IsNumber(forget);
        out.push_back(info);
    }
    cJSON_Delete(root);
    return out;
}

std::string NotebookActiveTopic() { return g_active; }

std::string NotebookSessionSummary() {
    std::string out = "Ledger topics:";
    auto topics = NotebookTopics();
    if (topics.empty()) {
        out += " none yet.";
    }
    for (const auto& topic : topics) {
        out += "\n- ";
        out += topic.name;
        if (!topic.summary.empty()) {
            out += ": ";
            out += topic.summary;
        }
        if (topic.pending_forget) {
            out += " (forget pending)";
        }
    }
    if (!g_active.empty()) {
        out += "\nActive topic: ";
        out += g_active;
        std::string notes = ReadFile(NotePath(g_active));
        if (notes.size() > 600) {
            notes = notes.substr(notes.size() - 600);
        }
        if (!notes.empty()) {
            out += "\nActive notes:\n";
            out += notes;
        }
    }
    FILE* queued = fopen("/store/offline_notes.txt", "r");
    if (queued) {
        out += "\nQueued offline notes to check now:\n";
        char buf[80];
        while (fgets(buf, sizeof(buf), queued)) {
            out += "- ";
            out += buf;
        }
        fclose(queued);
    }
    if (out.size() > 1600) {
        out.resize(1600);
    }
    return out;
}

CharacterCard CharacterForTopic(const std::string& topic) {
    if (topic.empty() || strcasecmp(topic.c_str(), "home") == 0 ||
        strcasecmp(topic.c_str(), "grumbletone") == 0) {
        return HomeCharacter();
    }
    std::string raw = ReadFile(CharPath(topic));
    if (raw.empty()) {
        return GenerateCharacter(topic);
    }
    return ParseCharacter(raw, topic);
}

std::vector<CharacterCard> CharacterList() {
    std::vector<CharacterCard> out;
    out.push_back(HomeCharacter());
    for (const auto& topic : NotebookTopics()) {
        out.push_back(CharacterForTopic(topic.name));
    }
    return out;
}
