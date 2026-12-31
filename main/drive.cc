#include "drive.h"

#include "notebooks.h"
#include "transcripts.h"
#include "wifi_portal.h"

#include <cJSON.h>
#include <dirent.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <nvs.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#define TAG "drive"

namespace {

constexpr const char* kScope = "https://www.googleapis.com/auth/drive.file";
constexpr const char* kFolderMime = "application/vnd.google-apps.folder";

std::mutex g_mu;
std::string g_client_id;
std::string g_client_secret;
std::string g_refresh;
std::string g_access;
int64_t g_access_until_us = 0;
std::string g_device_code;
std::string g_user_code;
std::string g_verify_url;
std::string g_status = "DRIVE IDLE";
std::string g_notice;
bool g_link = false;
bool g_link_ui = false;
bool g_sync = false;
bool g_inbox = false;
int g_poll_s = 5;
int64_t g_link_deadline_us = 0;
int64_t g_next_poll_us = 0;
int g_backoff_s = 30;

struct HttpResult {
    int status = 0;
    std::string body;
};

std::string UrlEncode(const std::string& in) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : in) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

std::string JsonString(const cJSON* root, const char* key) {
    const cJSON* item = cJSON_GetObjectItem(root, key);
    return cJSON_IsString(item) ? item->valuestring : "";
}

HttpResult Http(esp_http_client_method_t method, const std::string& url, const std::string& content_type,
                const std::string& body, const std::string& bearer) {
    HttpResult result;
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 15000;
    cfg.method = method;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        return result;
    }
    if (!content_type.empty()) {
        esp_http_client_set_header(client, "Content-Type", content_type.c_str());
    }
    if (!bearer.empty()) {
        std::string auth = "Bearer " + bearer;
        esp_http_client_set_header(client, "Authorization", auth.c_str());
    }
    esp_err_t err = esp_http_client_open(client, body.size());
    if (err != ESP_OK) {
        esp_http_client_cleanup(client);
        return result;
    }
    if (!body.empty()) {
        int wrote = esp_http_client_write(client, body.data(), body.size());
        if (wrote < 0) {
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            return result;
        }
    }
    esp_http_client_fetch_headers(client);
    result.status = esp_http_client_get_status_code(client);
    char buf[512];
    while (result.body.size() < 24000) {
        int n = esp_http_client_read(client, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        result.body.append(buf, n);
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return result;
}

std::string ReadFile(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        return {};
    }
    std::string out;
    char buf[256];
    while (out.size() < 20000) {
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (n == 0) {
            break;
        }
        out.append(buf, n);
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

std::string StampNow() {
    time_t now = time(nullptr);
    if (now < 1700000000) {
        return "clock-unset";
    }
    struct tm local {};
    localtime_r(&now, &local);
    char buf[24];
    strftime(buf, sizeof(buf), "%Y-%m-%d", &local);
    return buf;
}

std::string StampMinute() {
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

void SaveRefresh(const std::string& token) {
    nvs_handle_t nvs;
    if (nvs_open("grumble", NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    nvs_set_str(nvs, "drv_refresh", token.c_str());
    nvs_commit(nvs);
    nvs_close(nvs);
}

std::string LoadRefresh() {
    nvs_handle_t nvs;
    if (nvs_open("grumble", NVS_READONLY, &nvs) != ESP_OK) {
        return {};
    }
    size_t len = 0;
    std::string out;
    if (nvs_get_str(nvs, "drv_refresh", nullptr, &len) == ESP_OK && len > 1) {
        out.assign(len, '\0');
        if (nvs_get_str(nvs, "drv_refresh", out.data(), &len) == ESP_OK && !out.empty() &&
            out.back() == '\0') {
            out.pop_back();
        }
    }
    nvs_close(nvs);
    return out;
}

bool RefreshAccess() {
    std::string id, secret, refresh;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        id = g_client_id;
        secret = g_client_secret;
        refresh = g_refresh;
        if (!g_access.empty() && esp_timer_get_time() < g_access_until_us) {
            return true;
        }
    }
    if (id.empty() || secret.empty() || refresh.empty()) {
        return false;
    }
    std::string body = "client_id=" + UrlEncode(id) + "&client_secret=" + UrlEncode(secret) +
                       "&refresh_token=" + UrlEncode(refresh) + "&grant_type=refresh_token";
    HttpResult res = Http(HTTP_METHOD_POST, "https://oauth2.googleapis.com/token",
                          "application/x-www-form-urlencoded", body, "");
    cJSON* root = cJSON_Parse(res.body.c_str());
    std::string access = root ? JsonString(root, "access_token") : "";
    int expires = 3000;
    if (root) {
        const cJSON* exp = cJSON_GetObjectItem(root, "expires_in");
        if (cJSON_IsNumber(exp)) {
            expires = exp->valueint;
        }
        cJSON_Delete(root);
    }
    if (access.empty()) {
        ESP_LOGW(TAG, "token refresh failed status %d", res.status);
        return false;
    }
    std::lock_guard<std::mutex> lock(g_mu);
    g_access = access;
    g_access_until_us = esp_timer_get_time() + static_cast<int64_t>(expires - 60) * 1000000;
    return true;
}

std::string Access() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_access;
}

std::string FindFile(const std::string& name, const std::string& parent, const std::string& mime) {
    std::string q = "name = '" + name + "' and trashed = false";
    if (!parent.empty()) {
        q += " and '" + parent + "' in parents";
    }
    if (!mime.empty()) {
        q += " and mimeType = '" + mime + "'";
    }
    std::string url = "https://www.googleapis.com/drive/v3/files?pageSize=1&fields=files(id)&q=" + UrlEncode(q);
    HttpResult res = Http(HTTP_METHOD_GET, url, "", "", Access());
    cJSON* root = cJSON_Parse(res.body.c_str());
    std::string id;
    if (root) {
        const cJSON* files = cJSON_GetObjectItem(root, "files");
        const cJSON* first = cJSON_GetArrayItem(files, 0);
        id = first ? JsonString(first, "id") : "";
        cJSON_Delete(root);
    }
    return id;
}

std::string CreateMeta(const std::string& name, const std::string& parent, const std::string& mime) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", name.c_str());
    if (!mime.empty()) {
        cJSON_AddStringToObject(root, "mimeType", mime.c_str());
    }
    if (!parent.empty()) {
        cJSON* parents = cJSON_AddArrayToObject(root, "parents");
        cJSON_AddItemToArray(parents, cJSON_CreateString(parent.c_str()));
    }
    char* printed = cJSON_PrintUnformatted(root);
    std::string body = printed ? printed : "{}";
    if (printed) {
        cJSON_free(printed);
    }
    cJSON_Delete(root);
    HttpResult res = Http(HTTP_METHOD_POST, "https://www.googleapis.com/drive/v3/files",
                          "application/json", body, Access());
    cJSON* parsed = cJSON_Parse(res.body.c_str());
    std::string id = parsed ? JsonString(parsed, "id") : "";
    if (parsed) {
        cJSON_Delete(parsed);
    }
    return id;
}

bool UploadText(const std::string& file_id, const std::string& name, const std::string& parent,
                const std::string& mime, const std::string& text) {
    if (!file_id.empty()) {
        std::string url = "https://www.googleapis.com/upload/drive/v3/files/" + file_id +
                          "?uploadType=media";
        HttpResult res = Http(HTTP_METHOD_PATCH, url, mime, text, Access());
        return res.status >= 200 && res.status < 300;
    }
    std::string boundary = "grumbletone";
    cJSON* meta = cJSON_CreateObject();
    cJSON_AddStringToObject(meta, "name", name.c_str());
    cJSON* parents = cJSON_AddArrayToObject(meta, "parents");
    cJSON_AddItemToArray(parents, cJSON_CreateString(parent.c_str()));
    char* printed = cJSON_PrintUnformatted(meta);
    std::string meta_json = printed ? printed : "{}";
    if (printed) {
        cJSON_free(printed);
    }
    cJSON_Delete(meta);
    std::string body = "--" + boundary + "\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n" +
                       meta_json + "\r\n--" + boundary + "\r\nContent-Type: " + mime + "\r\n\r\n" +
                       text + "\r\n--" + boundary + "--\r\n";
    HttpResult res = Http(HTTP_METHOD_POST,
                          "https://www.googleapis.com/upload/drive/v3/files?uploadType=multipart",
                          "multipart/related; boundary=" + boundary, body, Access());
    return res.status >= 200 && res.status < 300;
}

std::string EnsureNamed(const std::string& name, const std::string& parent, const std::string& mime) {
    std::string id = FindFile(name, parent, mime);
    if (id.empty()) {
        id = CreateMeta(name, parent, mime);
    }
    return id;
}

const char* kInboxHeader =
    "# Grumbletone inbox\n"
    "House rule: at the end of a work session, or when a fix lands, Grumbletone writes a short "
    "wrap-up to Grumbletone/OUTBOX.md for the owner's other assistants.\n"
    "Append a dated entry at the end of this file, below ## New. Include a Project: line so the "
    "radio can file it in the matching notebook.\n"
    "The radio moves filed notes under ## Read.\n"
    "\n"
    "## 2026-01-01 00:00\n"
    "Project: example\n"
    "From: assistant name\n"
    "The note goes here.\n"
    "\n"
    "## Read\n"
    "\n"
    "## New\n";

const char* kOutboxHeader =
    "# Grumbletone outbox\n"
    "Grumbletone appends wrap-ups here, tagged with a Project: line.\n";

std::string TopicInboxHeader(const std::string& topic) {
    return "# " + topic +
           " inbox\n"
           "Append a dated entry at the end of this file, below ## New. "
           "Project: is optional; this folder is the project.\n"
           "The radio moves filed notes under ## Read.\n"
           "\n"
           "## 2026-01-01 00:00\n"
           "From: assistant name\n"
           "The note goes here.\n"
           "\n"
           "## Read\n"
           "\n"
           "## New\n";
}

std::string TopicOutboxHeader(const std::string& topic) {
    return "# " + topic +
           " outbox\n"
           "Grumbletone writes messages the owner dictated for this project's assistant.\n";
}

void EnsureMailbox(const std::string& root) {
    if (FindFile("INBOX.md", root, "").empty()) {
        UploadText("", "INBOX.md", root, "text/markdown", kInboxHeader);
    }
    if (FindFile("OUTBOX.md", root, "").empty()) {
        UploadText("", "OUTBOX.md", root, "text/markdown", kOutboxHeader);
    }
}

void EnsureTopicMailbox(const std::string& folder, const std::string& topic) {
    if (FindFile("INBOX.md", folder, "").empty()) {
        UploadText("", "INBOX.md", folder, "text/markdown", TopicInboxHeader(topic));
    }
    if (FindFile("OUTBOX.md", folder, "").empty()) {
        UploadText("", "OUTBOX.md", folder, "text/markdown", TopicOutboxHeader(topic));
    }
}

void PutFile(const std::string& parent, const std::string& name, const std::string& mime,
             const std::string& text) {
    if (text.empty()) {
        return;
    }
    std::string id = FindFile(name, parent, "");
    UploadText(id, name, parent, mime, text);
}

std::string Download(const std::string& file_id) {
    if (file_id.empty()) {
        return {};
    }
    std::string url = "https://www.googleapis.com/drive/v3/files/" + file_id + "?alt=media";
    HttpResult res = Http(HTTP_METHOD_GET, url, "", "", Access());
    if (res.status < 200 || res.status >= 300) {
        return {};
    }
    return res.body;
}

std::string FieldLine(const std::string& entry, const char* key) {
    size_t p = entry.find(key);
    if (p == std::string::npos) {
        return {};
    }
    size_t line = entry.find('\n', p);
    std::string value = entry.substr(p + strlen(key),
                                     (line == std::string::npos ? entry.size() : line) - p - strlen(key));
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
        value.erase(value.begin());
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\r')) {
        value.pop_back();
    }
    return value;
}

std::string NotePhrase(const std::string& entry, const std::string& project) {
    if (!project.empty() && project != "home") {
        return project + "'s bot left you a note";
    }
    std::string from = FieldLine(entry, "From:");
    if (!from.empty() && from != "assistant name") {
        return from + " left you a note";
    }
    return "A bot left you a note";
}

size_t FindHeading(const std::string& text, const char* heading) {
    if (text.rfind(heading, 0) == 0) {
        return 0;
    }
    size_t at = text.find(std::string("\n") + heading);
    return at == std::string::npos ? std::string::npos : at + 1;
}

bool ExampleEntry(const std::string& entry) {
    return entry.find("Project: example") != std::string::npos ||
           entry.find("From: assistant name") != std::string::npos;
}

std::vector<std::string> CollectEntries(const std::string& region) {
    std::vector<std::string> entries;
    size_t pos = 0;
    while (pos < region.size()) {
        size_t start = region.find("## ", pos);
        if (start == std::string::npos) {
            break;
        }
        if (start > 0 && region[start - 1] != '\n') {
            pos = start + 3;
            continue;
        }
        size_t next = region.find("\n## ", start + 3);
        std::string entry = region.substr(start, (next == std::string::npos ? region.size() : next) - start);
        pos = next == std::string::npos ? region.size() : next + 1;
        if (entry.rfind("## Read", 0) == 0 || entry.rfind("## New", 0) == 0) {
            continue;
        }
        while (!entry.empty() && (entry.back() == '\n' || entry.back() == '\r')) {
            entry.pop_back();
        }
        if (!entry.empty()) {
            entries.push_back(entry);
        }
    }
    return entries;
}

std::string InboxHeaderOnly(const std::string& text) {
    std::string header;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t line_end = text.find('\n', pos);
        std::string line = text.substr(pos, (line_end == std::string::npos ? text.size() : line_end) - pos);
        if (line.rfind("## Read", 0) == 0 || line.rfind("## New", 0) == 0) {
            break;
        }
        if (line.rfind("## ", 0) == 0) {
            size_t next = text.find("\n## ", pos + 3);
            std::string entry = text.substr(pos, (next == std::string::npos ? text.size() : next) - pos);
            if (!ExampleEntry(entry)) {
                break;
            }
            header += entry;
            if (!header.empty() && header.back() != '\n') {
                header.push_back('\n');
            }
            if (next == std::string::npos) {
                break;
            }
            pos = next + 1;
            continue;
        }
        header += line;
        header.push_back('\n');
        if (line_end == std::string::npos) {
            break;
        }
        pos = line_end + 1;
    }
    return header;
}

std::string JoinEntries(const std::vector<std::string>& entries) {
    std::string out;
    for (const auto& entry : entries) {
        out += entry;
        out.push_back('\n');
    }
    return out;
}

std::string EntryKey(const std::string& folder, const std::string& entry) {
    uint64_t hash = 1469598103934665603ULL;
    auto mix = [&](const std::string& text) {
        for (unsigned char c : text) {
            hash ^= c;
            hash *= 1099511628211ULL;
        }
        hash ^= 0xff;
        hash *= 1099511628211ULL;
    };
    mix(folder);
    mix(entry);
    char buf[20];
    snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(hash));
    return buf;
}

bool EntrySeen(const std::string& key) {
    std::string seen = ReadFile("/store/inbox_seen.txt");
    return seen.find(key) != std::string::npos;
}

void RememberSeen(const std::string& key) {
    if (EntrySeen(key)) {
        return;
    }
    std::string seen = ReadFile("/store/inbox_seen.txt");
    seen += key;
    seen.push_back('\n');
    if (seen.size() > 8000) {
        seen = seen.substr(seen.size() - 8000);
        size_t cut = seen.find('\n');
        if (cut != std::string::npos) {
            seen.erase(0, cut + 1);
        }
    }
    WriteFile("/store/inbox_seen.txt", seen);
}

void RememberNotice(const std::string& phrase) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_notice.empty()) {
        g_notice = phrase;
    } else if (g_notice.find("another note") == std::string::npos) {
        g_notice += ". Another note arrived too";
    }
}

void ImportInboxFile(const std::string& folder, const std::string& fallback_topic) {
    std::string id = FindFile("INBOX.md", folder, "");
    std::string text = Download(id);
    if (text.empty()) {
        return;
    }
    size_t new_at = FindHeading(text, "## New");
    std::string header = InboxHeaderOnly(text);

    std::vector<std::string> already;
    std::vector<std::string> unread;
    for (const auto& entry : CollectEntries(text)) {
        if (ExampleEntry(entry)) {
            continue;
        }
        if (EntrySeen(EntryKey(folder, entry))) {
            already.push_back(entry);
        } else {
            unread.push_back(entry);
        }
    }

    std::string rewritten = header;
    if (!rewritten.empty() && rewritten.back() != '\n') {
        rewritten.push_back('\n');
    }
    rewritten += "\n## Read\n";
    rewritten += JoinEntries(already);
    std::vector<std::pair<std::string, std::string>> filed;
    for (const auto& entry : unread) {
        std::string project = FieldLine(entry, "Project:");
        if (project.empty()) {
            project = fallback_topic.empty() ? "home" : fallback_topic;
        }
        if (project == "example") {
            continue;
        }
        rewritten += entry;
        rewritten.push_back('\n');
        filed.push_back({project, entry});
    }
    rewritten += "\n## New\n";
    if (filed.empty()) {
        if (new_at == std::string::npos) {
            UploadText(id, "INBOX.md", folder, "text/markdown", rewritten);
        }
        return;
    }
    if (!UploadText(id, "INBOX.md", folder, "text/markdown", rewritten)) {
        return;
    }
    for (const auto& item : filed) {
        NotebookSave(item.first, "Inbox: " + item.second);
        RememberSeen(EntryKey(folder, item.second));
        RememberNotice(NotePhrase(item.second, item.first));
    }
}

void ImportAllInboxes(const std::string& root) {
    ImportInboxFile(root, "home");
    for (const auto& topic : NotebookTopics()) {
        std::string folder = FindFile(topic.name, root, kFolderMime);
        if (!folder.empty()) {
            ImportInboxFile(folder, topic.name);
        }
    }
}

bool SyncOnce() {
    if (!WifiIsConnected() || !RefreshAccess()) {
        return false;
    }
    std::string root = EnsureNamed("Grumbletone", "", kFolderMime);
    if (root.empty()) {
        return false;
    }
    EnsureMailbox(root);
    PutFile(root, "OUTBOX.md", "text/markdown", ReadFile("/store/OUTBOX.md"));
    PutFile(root, "ledger.json", "application/json", ReadFile("/store/ledger.json"));
    PutFile(root, "parts.json", "application/json", ReadFile("/store/parts.json"));
    PutFile(root, "parts_log.txt", "text/plain", ReadFile("/store/parts_log.txt"));

    for (const auto& topic : NotebookTopics()) {
        std::string folder = EnsureNamed(topic.name, root, kFolderMime);
        if (folder.empty()) {
            continue;
        }
        EnsureTopicMailbox(folder, topic.name);
        std::string safe = SafeName(topic.name);
        PutFile(folder, "notes.md", "text/markdown", ReadFile("/store/n_" + safe + ".md"));
        PutFile(folder, "readings.json", "application/json", ReadFile("/store/r_" + safe + ".json"));
        PutFile(folder, "transcript.md", "text/markdown", ReadFile("/store/t_" + safe + ".md"));
        PutFile(folder, "OUTBOX.md", "text/markdown", ReadFile("/store/o_" + safe + ".md"));
    }
    PutFile(root, "home-transcript.md", "text/markdown", ReadFile("/store/t_home.md"));

    DIR* dir = opendir("/store");
    if (dir) {
        while (dirent* ent = readdir(dir)) {
            if (strncmp(ent->d_name, "BUG-", 4) == 0) {
                std::string path = std::string("/store/") + ent->d_name;
                PutFile(root, ent->d_name, "text/markdown", ReadFile(path));
            }
        }
        closedir(dir);
    }
    ImportAllInboxes(root);
    return true;
}

bool PollInboxesOnly() {
    if (!WifiIsConnected() || !RefreshAccess()) {
        return false;
    }
    std::string root = FindFile("Grumbletone", "", kFolderMime);
    if (root.empty()) {
        return SyncOnce();
    }
    ImportAllInboxes(root);
    return true;
}

void BeginLink() {
    std::string id;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        id = g_client_id;
        g_status = "LINKING";
    }
    if (id.empty() || !WifiIsConnected()) {
        std::lock_guard<std::mutex> lock(g_mu);
        g_link = false;
        g_status = "NEED CLIENT";
        return;
    }
    std::string body = "client_id=" + UrlEncode(id) + "&scope=" + UrlEncode(kScope);
    HttpResult res = Http(HTTP_METHOD_POST, "https://oauth2.googleapis.com/device/code",
                          "application/x-www-form-urlencoded", body, "");
    cJSON* root = cJSON_Parse(res.body.c_str());
    if (!root) {
        std::lock_guard<std::mutex> lock(g_mu);
        g_link = false;
        g_status = "LINK FAILED";
        return;
    }
    std::string device = JsonString(root, "device_code");
    std::string user = JsonString(root, "user_code");
    std::string url = JsonString(root, "verification_url");
    int interval = 5;
    int expires = 1800;
    const cJSON* iv = cJSON_GetObjectItem(root, "interval");
    const cJSON* ex = cJSON_GetObjectItem(root, "expires_in");
    if (cJSON_IsNumber(iv)) {
        interval = iv->valueint;
    }
    if (cJSON_IsNumber(ex)) {
        expires = ex->valueint;
    }
    cJSON_Delete(root);
    std::lock_guard<std::mutex> lock(g_mu);
    if (device.empty() || user.empty()) {
        g_link = false;
        g_status = "LINK FAILED";
        return;
    }
    g_device_code = device;
    g_user_code = user;
    g_verify_url = url.empty() ? "https://www.google.com/device" : url;
    g_poll_s = interval < 5 ? 5 : interval;
    g_link_deadline_us = esp_timer_get_time() + static_cast<int64_t>(expires) * 1000000;
    g_next_poll_us = esp_timer_get_time() + static_cast<int64_t>(g_poll_s) * 1000000;
    g_status = "ENTER CODE";
}

void PollLink() {
    std::string id, secret, device;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (esp_timer_get_time() > g_link_deadline_us) {
            g_link = false;
            g_status = "CODE EXPIRED";
            return;
        }
        if (esp_timer_get_time() < g_next_poll_us) {
            return;
        }
        g_next_poll_us = esp_timer_get_time() + static_cast<int64_t>(g_poll_s) * 1000000;
        id = g_client_id;
        secret = g_client_secret;
        device = g_device_code;
    }
    std::string body = "client_id=" + UrlEncode(id) + "&client_secret=" + UrlEncode(secret) +
                       "&device_code=" + UrlEncode(device) +
                       "&grant_type=" + UrlEncode("urn:ietf:params:oauth:grant-type:device_code");
    HttpResult res = Http(HTTP_METHOD_POST, "https://oauth2.googleapis.com/token",
                          "application/x-www-form-urlencoded", body, "");
    cJSON* root = cJSON_Parse(res.body.c_str());
    std::string err = root ? JsonString(root, "error") : "";
    std::string refresh = root ? JsonString(root, "refresh_token") : "";
    std::string access = root ? JsonString(root, "access_token") : "";
    if (root) {
        cJSON_Delete(root);
    }
    if (err == "authorization_pending") {
        return;
    }
    if (err == "slow_down") {
        std::lock_guard<std::mutex> lock(g_mu);
        g_poll_s += 5;
        return;
    }
    std::lock_guard<std::mutex> lock(g_mu);
    g_link = false;
    if (!refresh.empty()) {
        g_refresh = refresh;
        g_access = access;
        g_access_until_us = esp_timer_get_time() + 3000LL * 1000000;
        SaveRefresh(refresh);
        g_sync = true;
        g_status = "DRIVE LINKED";
    } else {
        g_status = err.empty() ? "LINK FAILED" : err;
    }
}

void DriveTask(void*) {
    int64_t next_sync_us = 0;
    int64_t next_inbox_us = 0;
    while (true) {
        bool link = false;
        bool sync = false;
        bool inbox = false;
        bool have_device = false;
        bool linked = false;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            link = g_link;
            sync = g_sync;
            inbox = g_inbox;
            have_device = !g_device_code.empty();
            linked = !g_refresh.empty();
        }
        if (link && !have_device) {
            BeginLink();
        } else if (link) {
            PollLink();
        }
        int64_t now = esp_timer_get_time();
        if (linked && WifiIsConnected() && now > next_inbox_us) {
            inbox = true;
        }
        if (inbox && !sync && WifiIsConnected()) {
            bool ok = PollInboxesOnly();
            std::lock_guard<std::mutex> lock(g_mu);
            if (ok || g_refresh.empty()) {
                g_inbox = false;
                next_inbox_us = now + 2LL * 60 * 1000000;
            } else {
                next_inbox_us = now + 30LL * 1000000;
            }
        }
        if ((sync || now > next_sync_us) && WifiIsConnected()) {
            bool ok = SyncOnce();
            std::lock_guard<std::mutex> lock(g_mu);
            if (ok) {
                g_sync = false;
                g_inbox = false;
                next_inbox_us = now + 2LL * 60 * 1000000;
                g_backoff_s = 30;
                if (!g_link) {
                    g_status = "DRIVE OK";
                }
                next_sync_us = now + 10LL * 60 * 1000000;
            } else if (!g_refresh.empty()) {
                g_status = "DRIVE RETRY";
                next_sync_us = now + static_cast<int64_t>(g_backoff_s) * 1000000;
                if (g_backoff_s < 600) {
                    g_backoff_s *= 2;
                }
            } else {
                next_sync_us = now + 60LL * 1000000;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

}  // namespace

void DriveInit(const DeviceSettings& settings) {
    g_client_id = settings.drive_client_id;
    g_client_secret = settings.drive_client_secret;
    g_refresh = LoadRefresh();
    xTaskCreate(DriveTask, "drive", 12288, nullptr, 3, nullptr);
}

void DriveSetClient(const std::string& client_id, const std::string& client_secret) {
    std::lock_guard<std::mutex> lock(g_mu);
    g_client_id = client_id;
    g_client_secret = client_secret;
}

void DriveStartLink() {
    std::lock_guard<std::mutex> lock(g_mu);
    g_link = true;
    g_link_ui = true;
    g_device_code.clear();
    g_user_code.clear();
    g_status = "LINKING";
}

void DriveRequestSync() {
    std::lock_guard<std::mutex> lock(g_mu);
    g_sync = true;
}

void DrivePollInbox() {
    std::lock_guard<std::mutex> lock(g_mu);
    g_inbox = true;
}

void DriveCancelLinkUi() {
    std::lock_guard<std::mutex> lock(g_mu);
    g_link_ui = false;
}

bool DriveLinkActive() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_link && g_link_ui && !g_user_code.empty();
}

std::string DriveUserCode() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_user_code;
}

std::string DriveVerifyUrl() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_verify_url;
}

std::string DriveStatusLine() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_status;
}

std::string DriveTakeNotice() {
    std::lock_guard<std::mutex> lock(g_mu);
    std::string out = g_notice;
    g_notice.clear();
    return out;
}

std::string DriveWriteBug(const std::string& topic, const std::string& error_text) {
    std::string use = topic.empty() ? NotebookActiveTopic() : topic;
    if (use.empty()) {
        use = "home";
    }
    std::string name = "BUG-" + StampNow() + "-" + SafeName(use) + ".md";
    std::string body = "# Bug report\n\n";
    body += "Date: " + StampMinute() + "\n";
    body += "Topic: " + use + "\n\n";
    body += "## Error\n\n";
    body += error_text.empty() ? "(none)\n" : error_text + "\n";
    body += "\n## Recent transcript\n\n";
    std::string recent = TranscriptRecent();
    body += recent.empty() ? "(none)\n" : recent;
    WriteFile("/store/" + name, body);
    DriveRequestSync();
    return "{\"ok\":true,\"file\":\"" + name + "\"}";
}

std::string DriveWriteOutbox(const std::string& project, const std::string& done,
                             const std::string& next, const std::string& check) {
    std::string path = "/store/OUTBOX.md";
    std::string body = ReadFile(path);
    if (body.empty()) {
        body = kOutboxHeader;
    }
    body += "\n## " + StampMinute() + "\n";
    body += "Project: " + (project.empty() ? std::string("home") : project) + "\n";
    body += "Done: " + done + "\n";
    body += "Next: " + next + "\n";
    body += "Check: " + check + "\n";
    if (body.size() > 12000) {
        body = body.substr(body.size() - 12000);
    }
    WriteFile(path, body);
    DriveRequestSync();
    return "{\"ok\":true}";
}

std::string DriveTellAssistant(const std::string& topic, const std::string& message) {
    if (topic.empty() || message.empty()) {
        return "{\"error\":\"topic and message required\"}";
    }
    std::string project = topic;
    if (project.size() > 4 && (project.compare(project.size() - 4, 4, " bot") == 0 ||
                               project.compare(project.size() - 4, 4, " Bot") == 0)) {
        project.resize(project.size() - 4);
    }
    std::string path = "/store/o_" + SafeName(project) + ".md";
    std::string body = ReadFile(path);
    if (body.empty()) {
        body = TopicOutboxHeader(project);
    }
    body += "\n## " + StampMinute() + "\n";
    body += "To: " + project + " bot\n";
    body += message + "\n";
    if (body.size() > 12000) {
        body = body.substr(body.size() - 12000);
    }
    WriteFile(path, body);
    NotebookSave(project, "Told assistant: " + message);
    DriveRequestSync();
    return "{\"ok\":true}";
}
