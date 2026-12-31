#include "parts.h"

#include <cJSON.h>

#include <strings.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

namespace {

constexpr const char* kPath = "/store/parts.json";
constexpr const char* kLog = "/store/parts_log.txt";
constexpr int kMaxParts = 64;

std::string ReadFile(const char* path) {
    FILE* f = fopen(path, "rb");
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
        if (out.size() > 12000) {
            break;
        }
    }
    fclose(f);
    return out;
}

bool WriteFile(const char* path, const std::string& data) {
    FILE* f = fopen(path, "wb");
    if (!f) {
        return false;
    }
    size_t n = fwrite(data.data(), 1, data.size(), f);
    fclose(f);
    return n == data.size();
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

void LogChange(const std::string& line) {
    std::string body = ReadFile(kLog);
    body += StampNow();
    body += " ";
    body += line;
    body += "\n";
    if (body.size() > 4000) {
        body = body.substr(body.size() - 4000);
    }
    WriteFile(kLog, body);
}

cJSON* LoadParts() {
    std::string raw = ReadFile(kPath);
    cJSON* root = raw.empty() ? nullptr : cJSON_Parse(raw.c_str());
    if (!root || !cJSON_IsArray(root)) {
        if (root) {
            cJSON_Delete(root);
        }
        root = cJSON_CreateArray();
    }
    return root;
}

void SaveParts(cJSON* root) {
    char* printed = cJSON_PrintUnformatted(root);
    if (printed) {
        WriteFile(kPath, printed);
        cJSON_free(printed);
    }
}

cJSON* FindPart(cJSON* root, const std::string& name) {
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, root) {
        const cJSON* n = cJSON_GetObjectItem(item, "name");
        if (cJSON_IsString(n) && strcasecmp(n->valuestring, name.c_str()) == 0) {
            return item;
        }
    }
    return nullptr;
}

std::string Clip(const std::string& text, size_t max) {
    if (text.size() <= max) {
        return text;
    }
    return text.substr(0, max);
}

std::string Print(cJSON* root) {
    char* printed = cJSON_PrintUnformatted(root);
    std::string out = printed ? printed : "{}";
    if (printed) {
        cJSON_free(printed);
    }
    return out;
}

}  // namespace

void PartsInit() {}

std::string PartsAdd(const std::string& name, int qty, const std::string& note) {
    if (name.empty()) {
        return "{\"error\":\"name required\"}";
    }
    if (qty < 1) {
        qty = 1;
    }
    if (qty > 9999) {
        qty = 9999;
    }
    cJSON* root = LoadParts();
    cJSON* item = FindPart(root, name);
    if (!item) {
        if (cJSON_GetArraySize(root) >= kMaxParts) {
            cJSON_Delete(root);
            return "{\"error\":\"parts list full\"}";
        }
        item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "name", Clip(name, 32).c_str());
        cJSON_AddNumberToObject(item, "qty", 0);
        cJSON_AddItemToArray(root, item);
    }
    cJSON* q = cJSON_GetObjectItem(item, "qty");
    int have = cJSON_IsNumber(q) ? q->valueint : 0;
    have += qty;
    if (have > 9999) {
        have = 9999;
    }
    cJSON_DeleteItemFromObject(item, "qty");
    cJSON_AddNumberToObject(item, "qty", have);
    if (!note.empty()) {
        cJSON_DeleteItemFromObject(item, "note");
        cJSON_AddStringToObject(item, "note", Clip(note, 48).c_str());
    }
    SaveParts(root);
    cJSON_Delete(root);
    LogChange("add " + Clip(name, 32) + " x" + std::to_string(qty));
    return "{\"ok\":true}";
}

std::string PartsRemove(const std::string& name, int qty) {
    if (name.empty()) {
        return "{\"error\":\"name required\"}";
    }
    if (qty < 1) {
        qty = 1;
    }
    cJSON* root = LoadParts();
    cJSON* item = FindPart(root, name);
    if (!item) {
        cJSON_Delete(root);
        return "{\"error\":\"not on hand\"}";
    }
    cJSON* q = cJSON_GetObjectItem(item, "qty");
    int have = cJSON_IsNumber(q) ? q->valueint : 0;
    have -= qty;
    if (have <= 0) {
        for (int i = 0; i < cJSON_GetArraySize(root); ++i) {
            if (cJSON_GetArrayItem(root, i) == item) {
                cJSON_DeleteItemFromArray(root, i);
                break;
            }
        }
    } else {
        cJSON_DeleteItemFromObject(item, "qty");
        cJSON_AddNumberToObject(item, "qty", have);
    }
    SaveParts(root);
    cJSON_Delete(root);
    LogChange("remove " + Clip(name, 32) + " x" + std::to_string(qty));
    return "{\"ok\":true}";
}

std::string PartsFind(const std::string& query) {
    cJSON* root = LoadParts();
    cJSON* out = cJSON_CreateObject();
    cJSON* hits = cJSON_AddArrayToObject(out, "parts");
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, root) {
        const cJSON* n = cJSON_GetObjectItem(item, "name");
        const cJSON* note = cJSON_GetObjectItem(item, "note");
        bool match = query.empty();
        if (!match && cJSON_IsString(n) && strcasestr(n->valuestring, query.c_str())) {
            match = true;
        }
        if (!match && cJSON_IsString(note) && strcasestr(note->valuestring, query.c_str())) {
            match = true;
        }
        if (match) {
            cJSON_AddItemToArray(hits, cJSON_Duplicate(item, 1));
        }
    }
    cJSON_Delete(root);
    std::string result = Print(out);
    cJSON_Delete(out);
    return result;
}

std::string PartsTodayText() {
    std::string log = ReadFile(kLog);
    std::string today = StampNow();
    if (today.size() < 10 || log.empty()) {
        return {};
    }
    std::string out;
    size_t start = 0;
    while (start < log.size()) {
        size_t end = log.find('\n', start);
        if (end == std::string::npos) {
            end = log.size();
        }
        std::string line = log.substr(start, end - start);
        if (line.size() >= 10 && line.compare(0, 10, today, 0, 10) == 0) {
            out += line;
            out += "\n";
        }
        start = end + 1;
    }
    return out;
}
