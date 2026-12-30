#include "cheated.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#ifndef LR_PORTABLE
#include <windows.h>
#else
#include <ctime>
#include <filesystem>
#endif

namespace lr {

namespace {

#ifdef LR_PORTABLE
std::filesystem::path fsPath(const std::string& utf8) { return std::filesystem::u8path(utf8); }
#else
const std::string& fsPath(const std::string& s) { return s; }
#endif

const char* const kSheet = "1fqmzFGPIFBlJuxlwnPJSh1nCTTxqWXtHtvP5OUxE4Ow";

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool toId(const std::string& cell, long long* id) {
    const std::string t = trim(cell);
    if (t.empty() || t.size() > 12) return false;
    for (char c : t)
        if (c < '0' || c > '9') return false;
    *id = std::strtoll(t.c_str(), nullptr, 10);
    return *id > 0;
}

// The sheet's short names (tabs, "Original Sheet" column) and the names this file uses.
bool siteFromCode(const std::string& code, Site* s) {
    const std::string c = trim(code);
    if (c == "TMNF" || c == "TMNF-X") *s = Site::TMNF;
    else if (c == "TMUF" || c == "TMUF-X") *s = Site::TMUF;
    else if (c == "TMN" || c == "TMN-X") *s = Site::TMN_ESWC;
    else if (c == "TMS" || c == "TMS-X") *s = Site::TMS;
    else if (c == "TMO" || c == "TMO-X") *s = Site::TMO;
    else return false;
    return true;
}

const char* fileCode(Site s) {
    switch (s) {
    case Site::TMNF: return "TMNF";
    case Site::TMUF: return "TMUF";
    case Site::TMN_ESWC: return "TMN";
    case Site::TMS: return "TMS";
    case Site::TMO: return "TMO";
    }
    return "?";
}

std::string today() {
#ifdef LR_PORTABLE
    const std::time_t now = std::time(nullptr);
    std::tm t = {};
#ifdef _WIN32
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t);
#endif
    char b[16];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    return b;
#else
    SYSTEMTIME t;
    GetLocalTime(&t);
    char b[16];
    std::snprintf(b, sizeof b, "%04u-%02u-%02u", t.wYear, t.wMonth, t.wDay);
    return b;
#endif
}

} // namespace

size_t CheatedList::count() const {
    size_t n = 0;
    for (const auto& kv : ids) n += kv.second.size();
    return n;
}

bool CheatedList::has(Site s, long long id) const {
    auto it = ids.find(s);
    return it != ids.end() && it->second.count(id) != 0;
}

std::vector<std::vector<std::string>> parseCsv(const std::string& text) {
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> row;
    std::string cell;
    bool quoted = false, any = false;
    size_t i = 0;
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
        i = 3;  // UTF-8 BOM
    for (; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '"') {
                if (i + 1 < text.size() && text[i + 1] == '"') {
                    cell += '"';
                    ++i;
                } else {
                    quoted = false;
                }
            } else {
                cell += c;
            }
            continue;
        }
        if (c == '"') {
            quoted = true;
            any = true;
        } else if (c == ',') {
            row.push_back(cell);
            cell.clear();
            any = true;
        } else if (c == '\r') {
            continue;
        } else if (c == '\n') {
            if (any || !cell.empty()) row.push_back(cell);
            rows.push_back(row);
            row.clear();
            cell.clear();
            any = false;
        } else {
            cell += c;
            any = true;
        }
    }
    if (any || !cell.empty()) {
        row.push_back(cell);
        rows.push_back(row);
    }
    return rows;
}

size_t parseCheatedTab(const std::string& csv, Site site, CheatedList& out) {
    const auto rows = parseCsv(csv);
    int idCol = -1, siteCol = -1;
    size_t added = 0;
    for (const auto& r : rows) {
        if (idCol < 0) {
            for (size_t c = 0; c < r.size(); ++c) {
                const std::string h = trim(r[c]);
                if (h == "TrackID") idCol = static_cast<int>(c);
                if (h == "Original Sheet") siteCol = static_cast<int>(c);
            }
            continue;  // rows above and including the header
        }
        long long id = 0;
        if (static_cast<int>(r.size()) <= idCol || !toId(r[idCol], &id)) continue;
        Site s = site;
        if (siteCol >= 0 && (static_cast<int>(r.size()) <= siteCol || !siteFromCode(r[siteCol], &s))) continue;
        if (out.ids[s].insert(id).second) ++added;
    }
    return added;
}

const std::vector<CheatedTab>& cheatedTabs() {
    static const std::vector<CheatedTab> k = {
        {"605781157", Site::TMNF, "TMNF-X"},     {"2132753700", Site::TMUF, "TMUF-X"}, {"38022687", Site::TMN_ESWC, "TMN-X"},
        {"1438334892", Site::TMS, "TMS-X"},      {"1739598690", Site::TMO, "TMO-X"},
        {"1351358020", Site::TMNF, "Hidden Tracks"},  // site per row
    };
    return k;
}

std::string cheatedTabUrl(const CheatedTab& t) {
    return std::string("https://docs.google.com/spreadsheets/d/") + kSheet + "/export?format=csv&gid=" + t.gid;
}

bool loadCheatedList(const std::string& path, CheatedList& out) {
    std::ifstream f(fsPath(path), std::ios::binary);
    if (!f) return false;
    CheatedList l;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.compare(0, 10, "# updated ") == 0) {
            l.updated = line.substr(10);
            continue;
        }
        const size_t sp = line.find(' ');
        if (sp == std::string::npos) continue;
        Site s;
        long long id = 0;
        if (!siteFromCode(line.substr(0, sp), &s) || !toId(line.substr(sp + 1), &id)) continue;
        l.ids[s].insert(id);
    }
    out = std::move(l);
    return true;
}

bool saveCheatedList(const std::string& path, const CheatedList& l) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(fsPath(tmp), std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << "# updated " << l.updated << "\n";
        for (const auto& kv : l.ids)
            for (long long id : kv.second) f << fileCode(kv.first) << ' ' << id << "\n";
        if (!f) return false;
    }
#ifdef LR_PORTABLE
    std::error_code ec;
    std::filesystem::rename(std::filesystem::u8path(tmp), std::filesystem::u8path(path), ec);
    return !ec;
#else
    return MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#endif
}

bool downloadCheatedList(CheatedList& out, std::string& why, const std::shared_ptr<HttpCancel>& cancel) {
    CheatedList l;
    HttpOptions o;
    o.timeoutMs = 8000;
    o.retries = 0;
    o.cancel = cancel;
    for (const CheatedTab& t : cheatedTabs()) {
        std::string body;
        TmxError e = httpsGet(cheatedTabUrl(t), o, body);
        if (!e.ok()) {
            why = std::string(t.name) + ": " + e.message;
            return false;
        }
        if (body.find("TrackID") == std::string::npos) {
            why = std::string(t.name) + ": not the expected table";
            return false;
        }
        parseCheatedTab(body, t.site, l);
    }
    l.updated = today();
    out = std::move(l);
    return true;
}

} // namespace lr
