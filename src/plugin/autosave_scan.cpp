#include "autosave_scan.h"

#include <cstdio>
#include <map>

#ifndef LR_PORTABLE
#include <windows.h>
#else
#include <filesystem>
#endif

#include "../core/gbx.h"
#include "util.h"

namespace lr {

namespace {
const char kSep = LR_SEP[0];

// Windows does not tell A from a in paths.
std::string lowerKey(const std::string& utf8) {
#ifndef LR_PORTABLE
    std::wstring w = toWide(utf8);
    if (!w.empty()) CharLowerBuffW(&w[0], static_cast<DWORD>(w.size()));
    return toUtf8(w);
#else
    std::string s = utf8;
#ifdef _WIN32
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
#endif
    return s;
#endif
}

#ifdef LR_PORTABLE
bool isGbx(const std::string& name) {
    if (name.size() < 4) return false;
    const std::string end = name.substr(name.size() - 4);
    return end == ".gbx" || end == ".Gbx" || end == ".GBX";
}
#endif
} // namespace

std::string normalizeFolder(const std::string& in) {
    std::string s = in;
    auto bad = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '"'; };
    while (!s.empty() && bad(s.back())) s.pop_back();
    size_t b = 0;
    while (b < s.size() && bad(s[b])) ++b;
    s = s.substr(b);
#ifdef _WIN32
    for (char& c : s)
        if (c == '/' || c == '\\') c = kSep;
#endif
    // repeated separators once (two at the start are a network path)
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == kSep && !out.empty() && out.back() == kSep && i > 1) continue;
        out += s[i];
    }
    if (out.find_first_not_of(kSep) == std::string::npos) return "";
    if (out.back() != kSep) out += kSep;
    return out;
}

std::vector<std::string> parseFolderList(const std::string& s) {
    std::vector<std::string> out;
    size_t p = 0;
    while (p <= s.size()) {
        size_t e = s.find('|', p);
        if (e == std::string::npos) e = s.size();
        addFolder(out, s.substr(p, e - p));
        p = e + 1;
    }
    return out;
}

std::string joinFolderList(const std::vector<std::string>& dirs) {
    std::string s;
    for (const std::string& d : dirs) {
        if (d.empty()) continue;
        if (!s.empty()) s += '|';
        s += d;
    }
    return s;
}

bool addFolder(std::vector<std::string>& dirs, const std::string& entry) {
    const std::string n = normalizeFolder(entry);
    if (n.empty()) return false;
    const std::string key = lowerKey(n);
    for (const std::string& d : dirs)
        if (lowerKey(d) == key) return false;
    dirs.push_back(n);
    return true;
}

std::vector<std::string> mergeFolders(const std::vector<std::string>& defaults, const std::vector<std::string>& extra) {
    std::vector<std::string> out;
    for (const std::string& d : defaults) addFolder(out, d);
    for (const std::string& d : extra) addFolder(out, d);
    return out;
}

int countReplays(const std::string& dir) {
    const std::string d = normalizeFolder(dir);
    if (d.empty()) return -1;
    int n = 0;
#ifdef LR_PORTABLE
    std::error_code ec;
    if (!std::filesystem::is_directory(std::filesystem::u8path(d), ec)) return -1;
    for (std::filesystem::directory_iterator it(std::filesystem::u8path(d), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_regular_file(e2) && isGbx(fileNameUtf8(it->path()))) ++n;
    }
#else
    const DWORD attr = GetFileAttributesW(toWide(d).c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return -1;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(toWide(d + "*.gbx").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) ++n;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#endif
    return n;
}

ScanResult scanReplayFolders(const std::vector<std::string>& dirs, const std::string& cachePath, std::set<std::string>& finished,
                             const std::function<bool()>& shouldStop) {
    ScanResult res;
    std::map<std::string, std::string> cache, fresh;
    std::string text;
    if (!cachePath.empty() && readFile(cachePath, text)) {
        size_t p = 0;
        while (p < text.size()) {
            size_t e = text.find('\n', p);
            if (e == std::string::npos) e = text.size();
            std::string line = text.substr(p, e - p);
            size_t bar = line.rfind('|');
            if (bar != std::string::npos) cache[line.substr(0, bar)] = line.substr(bar + 1);
            p = e + 1;
        }
    }
#ifdef LR_PORTABLE
    for (const std::string& dir : dirs) {
        namespace fs = std::filesystem;
        std::error_code ec;
        for (fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            std::string name = fileNameUtf8(it->path());
            if (!isGbx(name)) continue;
            ++res.files;
            const auto stamp = it->last_write_time(e2).time_since_epoch().count();
            std::string key = dir + name + "|" + std::to_string(static_cast<unsigned long long>(it->file_size(e2))) + "|" +
                              std::to_string(static_cast<long long>(stamp));
            std::string uid;
            auto c = cache.find(key);
            if (c != cache.end()) {
                uid = c->second;
            } else if (FILE* fp = openFile(dir + name, "rb")) {
                std::vector<unsigned char> buf(64 * 1024);
                size_t n = std::fread(buf.data(), 1, buf.size(), fp);
                std::fclose(fp);
                uid = replayMapUid(buf.data(), n);
                ++res.read;
            }
            fresh[key] = uid;
            if (!uid.empty()) finished.insert(uid);
            if (shouldStop && shouldStop()) { res.stopped = true; return res; }
        }
    }
#else
    for (const std::string& dir : dirs) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(toWide(dir + "*.gbx").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            ++res.files;
            std::string name = toUtf8(fd.cFileName);
            std::string key = dir + name + "|" + std::to_string(fd.nFileSizeLow) + "|" +
                              std::to_string((static_cast<unsigned long long>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime);
            std::string uid;
            auto it = cache.find(key);
            if (it != cache.end()) {
                uid = it->second;
            } else {
                FILE* fp = nullptr;
                if (_wfopen_s(&fp, toWide(dir + name).c_str(), L"rb") == 0 && fp) {
                    std::vector<unsigned char> buf(64 * 1024);
                    size_t n = std::fread(buf.data(), 1, buf.size(), fp);
                    std::fclose(fp);
                    uid = replayMapUid(buf.data(), n);
                    ++res.read;
                }
            }
            fresh[key] = uid;
            if (!uid.empty()) finished.insert(uid);
            if (shouldStop && shouldStop()) { FindClose(h); res.stopped = true; return res; }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
#endif
    if (!cachePath.empty() && res.read > 0) {
        std::string out;
        for (const auto& kv : fresh) out += kv.first + "|" + kv.second + "\n";
        writeFileAtomic(cachePath, out);
    }
    return res;
}

} // namespace lr
