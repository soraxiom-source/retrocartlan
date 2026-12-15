/* RetroCart LAN 3DS reader network upload (GPL-3.0) */
#include "rcl_upload.h"
#include "ds_save.h"

#include <3ds.h>
#include <algorithm>
#include <arpa/inet.h>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <iterator>
#include <fstream>
#include <iostream>
#include <dirent.h>
#include <malloc.h>
#include <memory>
#include <new>
#include <vector>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
struct Config { std::string host, token; int port = 39380; };

std::string trim(std::string s) {
    const char* ws = " \t\r\n";
    auto a = s.find_first_not_of(ws);
    if (a == std::string::npos) return {};
    return s.substr(a, s.find_last_not_of(ws) - a + 1);
}

bool loadConfig(Config& c, std::string& error) {
    std::ifstream in("sdmc:/3ds/retrocartlan/server.cfg");
    if (!in) { error = "server.cfg not found (sdmc:/3ds/retrocartlan/)"; return false; }
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        auto p = line.find('=');
        if (p == std::string::npos) continue;
        auto key = trim(line.substr(0, p)), value = trim(line.substr(p + 1));
        if (key == "host") c.host = value;
        else if (key == "port") c.port = std::atoi(value.c_str());
        else if (key == "token") c.token = value;
    }
    if (c.host.empty() || c.token.empty() || c.port < 1 || c.port > 65535) {
        error = "Invalid host, port, or token in server.cfg";
        return false;
    }
    return true;
}

bool sendAll(int fd, const void* data, size_t size) {
    const char* p = static_cast<const char*>(data);
    while (size) {
        ssize_t n = send(fd, p, size, 0);
        if (n <= 0) return false;
        p += n; size -= static_cast<size_t>(n);
    }
    return true;
}

std::string safeHeader(std::string s) {
    for (char& ch : s) {
        unsigned char u = static_cast<unsigned char>(ch);
        if (ch == '\r' || ch == '\n' || u < 0x20 || u >= 0x7f) ch = '_';
    }
    return s.substr(0, 120);
}
} // namespace

bool rclUploadFile(const std::string& path, const std::string& platform,
                   const std::string& title, std::string& error, std::string* reply) {
    Config cfg;
    if (!loadConfig(cfg, error)) return false;
    struct stat st {};
    if (stat(path.c_str(), &st) != 0 || st.st_size <= 0) { error = "Cannot open ROM file"; return false; }
    std::ifstream in(path, std::ios::binary);
    if (!in) { error = "Cannot read ROM file"; return false; }

    void* socbuf = memalign(0x1000, 0x100000);
    if (!socbuf || R_FAILED(socInit(static_cast<u32*>(socbuf), 0x100000))) {
        free(socbuf); error = "Could not initialize networking"; return false;
    }
    bool ok = false;
    int fd = -1;
    addrinfo hints {}, *result = nullptr;
    hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
    char port[8]; std::snprintf(port, sizeof port, "%d", cfg.port);
    if (getaddrinfo(cfg.host.c_str(), port, &hints, &result) != 0 || !result) {
        error = "Could not resolve Mac address"; goto cleanup;
    }
    fd = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (fd < 0 || connect(fd, result->ai_addr, result->ai_addrlen) != 0) {
        error = "Could not connect to RetroCart LAN"; goto cleanup;
    }
    {
        std::string h = "PUT /api/v1/readers/rom HTTP/1.1\r\nHost: " + cfg.host + "\r\n" +
            "Connection: close\r\nContent-Type: application/octet-stream\r\nContent-Length: " +
            std::to_string(static_cast<unsigned long long>(st.st_size)) + "\r\nX-RCLAN-Token: " + cfg.token +
            "\r\nX-RCLAN-Platform: " + safeHeader(platform) + "\r\nX-RCLAN-Title: " + safeHeader(title) +
            "\r\nX-RCLAN-Source: 3ds-reader\r\n\r\n";
        if (!sendAll(fd, h.data(), h.size())) { error = "Could not send HTTP headers"; goto cleanup; }
    }
    {
        constexpr size_t bufferSize = 64 * 1024;
        std::unique_ptr<char[]> buf(new (std::nothrow) char[bufferSize]);
        if (!buf) { error = "Out of memory for upload buffer"; goto cleanup; }
        long long sent = 0;
        long long shownMiB = -1;
        while (in) {
            in.read(buf.get(), bufferSize); auto n = in.gcount();
            if (n <= 0) break;
            if (!sendAll(fd, buf.get(), static_cast<size_t>(n))) { error = "ROM upload interrupted"; goto cleanup; }
            sent += n;
            const auto sentMiB = sent / 1024 / 1024;
            if (sentMiB != shownMiB) {
                shownMiB = sentMiB;
                std::cout << "\rSending to Mac... " << sentMiB << "/"
                          << static_cast<long long>(st.st_size) / 1024 / 1024 << " MiB" << std::flush;
            }
        }
        if (sent != st.st_size) { error = "Could not read the entire ROM"; goto cleanup; }
    }
    {
        std::string all;
        char response[1024];
        ssize_t n;
        while ((n = recv(fd, response, sizeof response, 0)) > 0) all.append(response, n);
        if (all.empty()) { error = "No reply from the Mac"; goto cleanup; }
        if (all.compare(0, 12, "HTTP/1.1 200") && all.compare(0, 12, "HTTP/1.0 200")) {
            error = "Mac rejected upload: " + all.substr(0, std::min<size_t>(all.find("\r\n"), 80));
            goto cleanup;
        }
        if (reply) *reply = all;
    }
    ok = true;
cleanup:
    if (fd >= 0) close(fd);
    if (result) freeaddrinfo(result);
    socExit(); free(socbuf);
    return ok;
}

// 小さなデータ (セーブ) を POST する
static bool postBuffer(const std::string& url, const std::vector<u8>& data, const std::string& extra, std::string& error) {
    Config cfg;
    if (!loadConfig(cfg, error)) return false;
    void* socbuf = memalign(0x1000, 0x100000);
    if (!socbuf || R_FAILED(socInit(static_cast<u32*>(socbuf), 0x100000))) {
        free(socbuf); error = "Could not initialize networking"; return false;
    }
    bool ok = false;
    int fd = -1;
    addrinfo hints {}, *result = nullptr;
    hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
    char port[8]; std::snprintf(port, sizeof port, "%d", cfg.port);
    std::string all;
    char response[512];
    ssize_t n;
    if (getaddrinfo(cfg.host.c_str(), port, &hints, &result) != 0 || !result) { error = "Could not resolve Mac address"; goto done; }
    fd = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (fd < 0 || connect(fd, result->ai_addr, result->ai_addrlen) != 0) { error = "Could not connect to RetroCart LAN"; goto done; }
    {
        std::string h = "POST " + url + " HTTP/1.1\r\nHost: " + cfg.host + "\r\nConnection: close\r\n"
            "Content-Type: application/octet-stream\r\nContent-Length: " + std::to_string(data.size()) +
            "\r\nX-RCLAN-Token: " + cfg.token + "\r\n" + extra + "\r\n";
        if (!sendAll(fd, h.data(), h.size()) || (!data.empty() && !sendAll(fd, data.data(), data.size()))) {
            error = "Could not send the save"; goto done;
        }
    }
    while ((n = recv(fd, response, sizeof response, 0)) > 0) all.append(response, n);
    if (all.compare(0, 12, "HTTP/1.1 200") && all.compare(0, 12, "HTTP/1.0 200")) {
        error = "Mac rejected the save: " + all.substr(0, std::min<size_t>(all.find("\r\n"), 80)); goto done;
    }
    ok = true;
done:
    if (fd >= 0) close(fd);
    if (result) freeaddrinfo(result);
    socExit(); free(socbuf);
    return ok;
}

// 送った .nds と同じカートリッジが挿さっていれば、セーブも読んで送る
static void uploadDsCartSave(const std::string& ndsPath, const std::string& reply) {
    u8 fileHead[0x200] = {0}, cartHead[0x200];
    std::ifstream in(ndsPath, std::ios::binary);
    in.read(reinterpret_cast<char*>(fileHead), sizeof fileHead);
    if (!dsCartHeader(cartHead)) {
        std::cout << "No DS cart inserted: save not read." << std::endl
                  << "(Keep the cart inserted to send its save.)" << std::endl;
        return;
    }
    if (std::memcmp(fileHead, cartHead, 0x160) != 0) {
        std::cout << "The inserted cart is a different game: save not read." << std::endl;
        return;
    }
    auto k = reply.find("\"key\":\"");
    if (k == std::string::npos) { std::cout << "Server reply has no game key." << std::endl; return; }
    std::string key = reply.substr(k + 7, reply.find('"', k + 7) - (k + 7));
    std::vector<u8> save;
    std::string error;
    std::cout << "Reading the cart save (read only)..." << std::endl;
    if (!dsReadSave(cartHead, save, error)) { std::cout << "Save: " << error << std::endl; return; }
    if (save.empty()) { std::cout << "This game has no save memory." << std::endl; return; }
    if (!postBuffer("/api/v1/games/" + key + "/cart-save", save, "", error)) {
        std::cout << "Save upload failed: " << error << std::endl;
        return;
    }
    std::cout << "Save sent (" << save.size() << " bytes)." << std::endl;
}

// GodMode9 で吸い出した .sav を送る (同じ名前の .nds の隣にある場合)
static bool uploadSaveFile(const std::string& savPath, const std::string& reply) {
    std::ifstream in(savPath, std::ios::binary);
    if (!in) return false;
    std::vector<u8> save((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (save.empty()) return false;
    auto k = reply.find("\"key\":\"");
    if (k == std::string::npos) { std::cout << "Server reply has no game key." << std::endl; return false; }
    std::string key = reply.substr(k + 7, reply.find('"', k + 7) - (k + 7));
    std::string error;
    if (!postBuffer("/api/v1/games/" + key + "/cart-save", save, "", error)) {
        std::cout << "Save upload failed: " << error << std::endl;
        return false;
    }
    std::cout << "Save sent from SD (" << save.size() << " bytes)." << std::endl;
    return true;
}

// DS の ROM ヘッダ (任天堂ロゴの CRC が 0xCF56) を持つファイルだけを DS ROM とみなす
static bool looksLikeNds(const std::string& path) {
    u8 head[0x160] = {0};
    std::ifstream in(path, std::ios::binary);
    in.read(reinterpret_cast<char*>(head), sizeof head);
    if (in.gcount() != sizeof head) return false;
    return head[0x15C] == 0x56 && head[0x15D] == 0xCF;
}

static bool endsWith(const std::string& s, const char* suffix) {
    size_t n = std::strlen(suffix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i)
        if (std::tolower(static_cast<unsigned char>(s[s.size() - n + i])) != suffix[i]) return false;
    return true;
}

static int uploadNdsIn(const char* dirpath, std::string& error) {
    DIR* dir = opendir(dirpath);
    if (!dir) return 0;
    std::vector<std::string> names;
    while (dirent* entry = readdir(dir)) {
        std::string name = entry->d_name;
        if (name.size() > 4 && endsWith(name, ".nds")) names.push_back(name);
    }
    closedir(dir);
    int uploaded = 0;
    for (const auto& name : names) {
        std::string path = std::string(dirpath) + "/" + name;
        if (!looksLikeNds(path)) continue;
        std::string base = name.substr(0, name.size() - 4);
        std::cout << "Found DS ROM: " << base << std::endl;
        std::string reply;
        if (!rclUploadFile(path, "NDS", base, error, &reply)) return -1;
        // 同じ名前の .sav (GodMode9 で一緒にコピーしたもの) があればそれを、無ければ挿さっているカートから読む
        std::string savPath = std::string(dirpath) + "/" + base + ".sav";
        struct stat st {};
        if (stat(savPath.c_str(), &st) == 0 && st.st_size > 0) {
            if (uploadSaveFile(savPath, reply)) std::remove(savPath.c_str());
        } else {
            uploadDsCartSave(path, reply);
        }
        if (std::remove(path.c_str()) != 0) {
            error = "Could not remove uploaded DS ROM from SD";
            return -1;
        }
        ++uploaded;
    }
    return uploaded;
}

int rclUploadPendingNds(std::string& error) {
    // DS Reader の保存先、TWiLight から起動したときの保存先、GodMode9 の出力先
    const char* dirs[] = {"sdmc:/retrocartlan/inbox", "sdmc:/roms/nds/retrocartlan/inbox", "sdmc:/gm9/out"};
    int total = 0;
    for (const char* d : dirs) {
        int n = uploadNdsIn(d, error);
        if (n < 0) return -1;
        total += n;
    }
    return total;
}
