#include "tmx.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#ifndef LR_PORTABLE
#include <windows.h>
#include <wininet.h>
#else
#include <filesystem>
#include <fstream>
#endif

#include "json.h"

namespace lr {

namespace {

[[maybe_unused]] const char* const kUserAgent = "LegacyRandomizer/0.1";  // WinINet only
const char* const kInfoFields =
    "TrackId,TrackName,UId,Uploader.Name,Difficulty,Environment,AuthorTime,GoldTarget,SilverTarget,"
    "BronzeTarget,Tags,UnlimiterVersion,Mood,Routes,PrimaryType,Car";

struct HttpReply {
    unsigned status = 0;
    std::string location;
    std::string body;
};

std::mutex g_testMu;
std::string g_testHost;
int g_testPort = 0;
HttpTransport g_transport;  // guarded by g_testMu

#ifndef LR_PORTABLE
std::string winErr(const char* what, DWORD code) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "%s failed (Windows error %lu)", what, static_cast<unsigned long>(code));
    return buf;
}
#endif

// The host does the request (setHttpTransport).
TmxError httpViaTransport(const HttpTransport& tr, const char* host, const std::string& path, const char* verb,
                          const HttpOptions& o, HttpReply& out) {
    HttpWireReply w;
    tr(verb, std::string("https://") + host + path, o.timeoutMs, o.cancel, w);
    if (o.cancel && o.cancel->cancelled()) return {"cancelled"};
    if (!w.error.empty()) return {std::string(host) + ": " + w.error};
    out.status = static_cast<unsigned>(w.status);
    out.location = std::move(w.location);
    out.body = std::move(w.body);
    return {};
}

#ifndef LR_PORTABLE

// One request. verb is "GET" or "HEAD"; redirects are NOT followed (location is returned).
TmxError httpOnce(const char* host, const std::string& path, const char* verb, const HttpOptions& o, HttpReply& out) {
    out = HttpReply();
    HttpCancel* cancel = o.cancel.get();
    if (cancel && cancel->cancelled()) return {"cancelled"};
    std::string testHost;
    int testPort = 0;
    HttpTransport transport;
    {
        std::lock_guard<std::mutex> l(g_testMu);
        testHost = g_testHost;
        testPort = g_testPort;
        transport = g_transport;
    }
    if (transport) return httpViaTransport(transport, host, path, verb, o, out);
    HINTERNET net = InternetOpenA(kUserAgent, INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!net) return {winErr("InternetOpen", GetLastError())};
    DWORD t = static_cast<DWORD>(o.timeoutMs);
    InternetSetOptionA(net, INTERNET_OPTION_CONNECT_TIMEOUT, &t, sizeof t);
    InternetSetOptionA(net, INTERNET_OPTION_SEND_TIMEOUT, &t, sizeof t);
    InternetSetOptionA(net, INTERNET_OPTION_RECEIVE_TIMEOUT, &t, sizeof t);

    TmxError err;
    const bool test = !testHost.empty();
    HINTERNET con = InternetConnectA(net, test ? testHost.c_str() : host,
                                     test ? static_cast<INTERNET_PORT>(testPort) : static_cast<INTERNET_PORT>(INTERNET_DEFAULT_HTTPS_PORT),
                                     nullptr, nullptr, INTERNET_SERVICE_HTTP, 0, 0);
    if (!con) {
        err.message = std::string("cannot connect to ") + host + ": " + winErr("InternetConnect", GetLastError());
        InternetCloseHandle(net);
        return err;
    }
    DWORD flags = (test ? 0 : INTERNET_FLAG_SECURE) | INTERNET_FLAG_NO_AUTO_REDIRECT | INTERNET_FLAG_NO_COOKIES |
                  INTERNET_FLAG_NO_UI | INTERNET_FLAG_RELOAD;
    HINTERNET req = HttpOpenRequestA(con, verb, path.c_str(), nullptr, nullptr, nullptr, flags, 0);
    // from here a cancel() closes the handles and the blocking calls below return with an error
    if (cancel && !cancel->attach(net, con, req)) {
        if (req) InternetCloseHandle(req);
        InternetCloseHandle(con);
        InternetCloseHandle(net);
        return {"cancelled"};
    }
    if (!req) {
        err.message = winErr("HttpOpenRequest", GetLastError());
    } else if (!HttpSendRequestA(req, nullptr, 0, nullptr, 0)) {
        DWORD e = GetLastError();
        err.message = (e == ERROR_INTERNET_TIMEOUT ? std::string("request to ") + host + " timed out"
                                                    : std::string("request to ") + host + ": " + winErr("HttpSendRequest", e));
    } else {
        DWORD st = 0, sz = sizeof st;
        HttpQueryInfoA(req, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &st, &sz, nullptr);
        out.status = st;
        char loc[1024];
        DWORD ls = sizeof loc;
        if (HttpQueryInfoA(req, HTTP_QUERY_LOCATION, loc, &ls, nullptr)) out.location.assign(loc, ls);
        char buf[16384];
        for (;;) {
            DWORD got = 0;
            if (!InternetReadFile(req, buf, sizeof buf, &got)) {
                err.message = (GetLastError() == ERROR_INTERNET_TIMEOUT ? std::string("download from ") + host + " timed out"
                                                                         : winErr("InternetReadFile", GetLastError()));
                break;
            }
            if (got == 0) break;
            out.body.append(buf, got);
            if (out.body.size() > 64u * 1024 * 1024) { err.message = "response too large"; break; }
        }
    }
    if (cancel && !cancel->detach()) return {"cancelled"};  // cancel() closed the handles
    if (req) InternetCloseHandle(req);
    InternetCloseHandle(con);
    InternetCloseHandle(net);
    return err;
}

#else  // LR_PORTABLE: the host's transport only

TmxError httpOnce(const char* host, const std::string& path, const char* verb, const HttpOptions& o, HttpReply& out) {
    out = HttpReply();
    if (o.cancel && o.cancel->cancelled()) return {"cancelled"};
    HttpTransport transport;
    {
        std::lock_guard<std::mutex> l(g_testMu);
        transport = g_transport;
    }
    if (!transport) return {"no HTTP transport (the host has not been set up)"};
    return httpViaTransport(transport, host, path, verb, o, out);
}

#endif  // LR_PORTABLE

}  // namespace

TmxError httpsGet(const std::string& url, const HttpOptions& o, std::string& body) {
    std::string u = url;
    for (int hop = 0; hop < 6; ++hop) {
        const std::string pre = "https://";
        if (u.compare(0, pre.size(), pre) != 0) return {"not an https address"};
        const size_t slash = u.find('/', pre.size());
        const std::string host = u.substr(pre.size(), slash == std::string::npos ? std::string::npos : slash - pre.size());
        const std::string path = slash == std::string::npos ? "/" : u.substr(slash);
        HttpReply r;
        TmxError e = httpOnce(host.c_str(), path, "GET", o, r);
        if (!e.ok()) return e;
        if (r.status >= 300 && r.status < 400 && !r.location.empty()) {
            u = r.location;
            continue;
        }
        if (r.status < 200 || r.status >= 300) return {host + " answered " + std::to_string(r.status)};
        body.swap(r.body);
        return {};
    }
    return {"too many redirects"};
}

namespace {

bool retryable(const TmxError& e, const HttpReply& r) {
    if (!e.ok()) return true;
    return r.status >= 500 || r.status == 429;
}

// With retries; returns an error for transport failures and for HTTP statuses that are neither
// 2xx nor 3xx.
TmxError httpRequest(Site s, const std::string& path, const char* verb, const HttpOptions& o, HttpReply& out) {
    TmxError err;
    for (int attempt = 0; attempt <= o.retries; ++attempt) {
        err = httpOnce(siteHost(s), path, verb, o, out);
        if (o.cancel && o.cancel->cancelled()) return {"cancelled"};
        if (!retryable(err, out)) break;
        if (attempt < o.retries) std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    if (!err.ok()) return err;
    if (out.status >= 400 || out.status == 0) {
        char buf[200];
        std::snprintf(buf, sizeof buf, "%s answered HTTP %lu for %s", siteHost(s),
                      static_cast<unsigned long>(out.status), path.substr(0, 60).c_str());
        return {buf};
    }
    return {};
}

void appendQuery(std::string& q, const std::string& kv) {
    if (!q.empty()) q += '&';
    q += kv;
}

} // namespace

void HttpCancel::cancel() {
    std::function<void()> abort;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (cancelled_) return;
        cancelled_ = true;
        // closing the handles makes a blocking HttpSendRequest / InternetReadFile on the other thread return
#ifndef LR_PORTABLE
        for (void*& h : h_)
            if (h) {
                InternetCloseHandle(static_cast<HINTERNET>(h));
                h = nullptr;
            }
#endif
        abort = std::move(abort_);
        abort_ = nullptr;
    }
    if (abort) abort();
}

bool HttpCancel::setAbort(std::function<void()> fn) {
    std::lock_guard<std::mutex> l(mu_);
    if (cancelled_) return false;
    abort_ = std::move(fn);
    return true;
}

void HttpCancel::clearAbort() {
    std::lock_guard<std::mutex> l(mu_);
    abort_ = nullptr;
}

bool HttpCancel::cancelled() {
    std::lock_guard<std::mutex> l(mu_);
    return cancelled_;
}

bool HttpCancel::attach(void* net, void* con, void* req) {
    std::lock_guard<std::mutex> l(mu_);
    if (cancelled_) return false;
    h_[0] = req;
    h_[1] = con;
    h_[2] = net;
    return true;
}

bool HttpCancel::detach() {
    std::lock_guard<std::mutex> l(mu_);
    h_[0] = h_[1] = h_[2] = nullptr;
    return !cancelled_;
}

void setTestEndpoint(const std::string& host, int port) {
    std::lock_guard<std::mutex> l(g_testMu);
    g_testHost = host;
    g_testPort = port;
}

void setHttpTransport(HttpTransport t) {
    std::lock_guard<std::mutex> l(g_testMu);
    g_transport = std::move(t);
}

const char* siteHost(Site s) {
    switch (s) {
    case Site::TMNF: return "tmnf.exchange";
    case Site::TMUF: return "tmuf.exchange";
    case Site::TMN_ESWC: return "nations.tm-exchange.com";
    case Site::TMS: return "sunrise.tm-exchange.com";
    case Site::TMO: return "original.tm-exchange.com";
    }
    return "";
}

const char* siteName(Site s) {
    switch (s) {
    case Site::TMNF: return "TMNF";
    case Site::TMUF: return "TMUF";
    case Site::TMN_ESWC: return "TMN ESWC";
    case Site::TMS: return "TM Sunrise";
    case Site::TMO: return "TM Original";
    }
    return "";
}

std::string mapFileName(Site s, long long id) {
    std::string n = std::string(siteName(s)) + "_" + std::to_string(id) + ".Challenge.Gbx";
    for (char& c : n)
        if (c == ' ') c = '_';
    return n;
}

static std::string filterQuery(const TmxFilter& f) {
    std::string q;
    if (f.excludeUnlimiter) appendQuery(q, "inunlimiter=0");
    if (f.requireAuthorTime) appendQuery(q, "authortimemin=" + std::to_string(f.authorTimeMinMs > 0 ? f.authorTimeMinMs : 1));
    else if (f.authorTimeMinMs > 0) appendQuery(q, "authortimemin=" + std::to_string(f.authorTimeMinMs));
    if (f.authorTimeMaxMs > 0) appendQuery(q, "authortimemax=" + std::to_string(f.authorTimeMaxMs));
    // The environment query value is the field value minus one (verified on all five sites).
    if (f.environment > 0) appendQuery(q, "environment=" + std::to_string(f.environment - 1));
    if (f.difficulty >= 0) appendQuery(q, "difficulty=" + std::to_string(f.difficulty));
    if (f.tag >= 0) appendQuery(q, "tag=" + std::to_string(f.tag));
    if (!f.name.empty()) appendQuery(q, "name=" + urlEncode(f.name));
    if (!f.author.empty()) appendQuery(q, "author=" + urlEncode(f.author));
    if (f.primaryType >= 0) appendQuery(q, "primarytype=" + std::to_string(f.primaryType));
    auto mask = [&q](const char* key, int m, int bits) {
        if (m <= 0) return;
        std::string v;
        for (int i = 0; i < bits; ++i)
            if (m & (1 << i)) v += (v.empty() ? "" : "%2C") + std::to_string(i);
        appendQuery(q, std::string(key) + "=" + v);
    };
    mask("mood", f.moodMask, 4);
    mask("routes", f.routesMask, 3);
    if (f.lbType >= 0) appendQuery(q, "lbtype=" + std::to_string(f.lbType));
    if (f.vehicle > 0) appendQuery(q, "vehicle=" + std::to_string(f.vehicle - 1));
    if (!f.uploadedAfter.empty()) appendQuery(q, "uploadedafter=" + urlEncode(f.uploadedAfter));
    if (!f.uploadedBefore.empty()) appendQuery(q, "uploadedbefore=" + urlEncode(f.uploadedBefore));
    for (int i = 0; i < FlagCount; ++i)
        if (f.flags[i] >= 0 && i != FlagReplays) appendQuery(q, std::string(tmxFlagQuery(i)) + "=" + (f.flags[i] ? "1" : "0"));
    return q;
}

std::string buildRandomPath(const TmxFilter& f) {
    const std::string q = filterQuery(f);
    return q.empty() ? "/trackrandom" : "/trackrandom?" + q;
}

std::string buildListPath(const TmxFilter& f, long long after) {
    std::string q = "fields=TrackId%2CUId&count=1000";
    const std::string filter = filterQuery(f);
    if (!filter.empty()) appendQuery(q, filter);
    if (after > 0) appendQuery(q, "after=" + std::to_string(after));
    return "/api/tracks?" + q;
}

const char* tmxFlagQuery(int flag) {
    switch (flag) {
    case FlagScreenshot: return "inscreenshot";
    case FlagFeatured: return "infeatured";
    case FlagHasRecord: return "inhasrecord";
    case FlagReplays: return "inreplays";
    case FlagLatestAuthor: return "inlatestauthor";
    case FlagSupporter: return "insupporter";
    }
    return "";
}

std::string urlEncode(const std::string& s) {
    static const char hex[] = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            o += static_cast<char>(c);
        } else {
            o += '%';
            o += hex[c >> 4];
            o += hex[c & 15];
        }
    }
    return o;
}

std::string buildInfoPath(long long id) {
    return "/api/tracks?id=" + std::to_string(id) + "&fields=" + kInfoFields;
}

std::string downloadUrl(Site s, long long id) {
    return std::string("https://") + siteHost(s) + "/trackgbx/" + std::to_string(id);
}

long long parseTrackIdFromLocation(const std::string& loc) {
    size_t slash = loc.rfind('/');
    if (slash == std::string::npos || slash + 1 >= loc.size()) return -1;
    if (loc.find("/trackshow/") == std::string::npos) return -1;
    long long v = 0;
    size_t i = slash + 1;
    size_t digits = 0;
    for (; i < loc.size() && loc[i] >= '0' && loc[i] <= '9'; ++i, ++digits) {
        v = v * 10 + (loc[i] - '0');
        if (v > 2000000000LL) return -1;
    }
    return digits ? v : -1;
}

TmxError parseInfoJson(Site s, const std::string& json, MapInfo& out) {
    Json root;
    std::string perr;
    if (!JsonParser::parse(json, root, perr)) return {"TMX answer is not valid JSON: " + perr};
    if (const Json* detail = root.get("detail")) return {"TMX error: " + detail->asString()};
    const Json* results = root.get("Results");
    if (!results || results->type != Json::Array) return {"TMX answer has no Results array"};
    if (results->arr.empty()) return {"TMX has no such map"};
    const Json& r = results->arr[0];
    MapInfo m;
    m.site = s;
    if (const Json* v = r.get("TrackId")) m.id = v->asInt();
    if (m.id <= 0) return {"TMX answer has no TrackId"};
    if (const Json* v = r.get("TrackName")) m.name = v->asString();
    if (const Json* v = r.get("UId")) m.uid = v->asString();
    if (const Json* u = r.get("Uploader"))
        if (const Json* n = u->get("Name")) m.author = n->asString();
    if (const Json* v = r.get("AuthorTime")) m.authorMs = static_cast<int>(v->asInt());
    if (const Json* v = r.get("GoldTarget")) m.goldMs = static_cast<int>(v->asInt());
    if (const Json* v = r.get("SilverTarget")) m.silverMs = static_cast<int>(v->asInt());
    if (const Json* v = r.get("BronzeTarget")) m.bronzeMs = static_cast<int>(v->asInt());
    if (const Json* v = r.get("Environment")) m.environment = static_cast<int>(v->asInt());
    if (const Json* v = r.get("Difficulty")) m.difficulty = static_cast<int>(v->asInt(-1));
    if (const Json* v = r.get("Tags"))
        if (v->type == Json::Array)
            for (const Json& t : v->arr) m.tags.push_back(static_cast<int>(t.asInt()));
    if (const Json* v = r.get("UnlimiterVersion")) m.unlimiter = v->type != Json::Null;
    if (const Json* v = r.get("Mood")) m.mood = static_cast<int>(v->asInt(-1));
    if (const Json* v = r.get("Routes")) m.routes = static_cast<int>(v->asInt(-1));
    if (const Json* v = r.get("PrimaryType")) m.primaryType = static_cast<int>(v->asInt(-1));
    if (const Json* v = r.get("Car")) m.car = static_cast<int>(v->asInt(-1));
    m.downloadUrl = downloadUrl(s, m.id);
    out = m;
    return {};
}

namespace {
TmxError resultsOf(const std::string& json, Json& root, const Json*& results) {
    std::string perr;
    if (!JsonParser::parse(json, root, perr)) return {"TMX answer is not valid JSON: " + perr};
    if (const Json* detail = root.get("detail")) return {"TMX error: " + detail->asString()};
    results = root.get("Results");
    if (!results || results->type != Json::Array) return {"TMX answer has no Results array"};
    return {};
}
bool moreOf(const Json& root) {
    const Json* m = root.get("More");
    return m && m->type == Json::Bool && m->b;
}
char lowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
bool sameName(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (lowerAscii(a[i]) != lowerAscii(b[i])) return false;
    return true;
}
} // namespace

TmxError parseListJson(const std::string& json, std::vector<TrackRef>& out, bool& more) {
    Json root;
    const Json* results = nullptr;
    TmxError e = resultsOf(json, root, results);
    if (!e.ok()) return e;
    more = moreOf(root);
    for (const Json& r : results->arr) {
        TrackRef t;
        if (const Json* v = r.get("TrackId")) t.id = v->asInt();
        if (const Json* v = r.get("UId")) t.uid = v->asString();
        if (t.id > 0) out.push_back(t);
    }
    return {};
}

TmxError pickUnplayed(const ListFn& list, long long start, const std::function<bool(const TrackRef&)>& played,
                      const std::function<size_t(size_t)>& random, long long& id, bool& exhausted) {
    exhausted = false;
    size_t seen = 0;
    long long after = start;
    bool wrapped = false;
    for (int page = 0; page < 30; ++page) {
        std::vector<TrackRef> maps;
        bool more = false;
        TmxError e = list(after, maps, more);
        if (!e.ok()) return e;
        seen += maps.size();
        bool round = false;
        std::vector<long long> open;
        for (const TrackRef& t : maps) {
            round = round || (wrapped && t.id == start);
            if (!played(t)) open.push_back(t.id);
        }
        if (!open.empty()) {
            id = open[random(open.size())];
            return {};
        }
        if (more && !maps.empty()) {
            after = maps.back().id;
        } else if (!wrapped) {
            wrapped = true;
            after = 0;
        } else {
            round = true;
        }
        if (round) {
            exhausted = true;
            return {"You have played every map of this filter"};
        }
    }
    return {"All " + std::to_string(seen) + " maps looked at were played before, loosen the filter"};
}

long long parseUserJson(const std::string& json, const std::string& name) {
    Json root;
    const Json* results = nullptr;
    if (!resultsOf(json, root, results).ok()) return 0;
    for (const Json& r : results->arr) {
        const Json *n = r.get("Name"), *id = r.get("UserId");
        if (n && id && sameName(n->asString(), name)) return id->asInt();
    }
    return 0;
}

bool matchesFilter(const MapInfo& m, const TmxFilter& f) {
    if (f.excludeUnlimiter && m.unlimiter) return false;
    if (f.requireAuthorTime && m.authorMs <= 0) return false;
    if (f.authorTimeMinMs > 0 && m.authorMs < f.authorTimeMinMs) return false;
    if (f.authorTimeMaxMs > 0 && (m.authorMs <= 0 || m.authorMs > f.authorTimeMaxMs)) return false;
    if (f.environment > 0 && m.environment != f.environment) return false;
    if (f.difficulty >= 0 && m.difficulty != f.difficulty) return false;
    if (f.primaryType >= 0 && m.primaryType >= 0 && m.primaryType != f.primaryType) return false;
    if (f.moodMask > 0 && m.mood >= 0 && !(f.moodMask & (1 << m.mood))) return false;
    if (f.routesMask > 0 && m.routes >= 0 && !(f.routesMask & (1 << m.routes))) return false;
    if (f.vehicle > 0 && m.car > 0 && m.car != f.vehicle) return false;
    if (f.tag >= 0) {
        bool has = false;
        for (int t : m.tags) has = has || t == f.tag;
        if (!has) return false;
    }
    return true;
}

TmxError getMapInfo(Site s, long long id, MapInfo& out, const HttpOptions& o) {
    HttpReply r;
    TmxError e = httpRequest(s, buildInfoPath(id), "GET", o, r);
    if (!e.ok()) return e;
    return parseInfoJson(s, r.body, out);
}

TmxError getRandomMap(Site s, const TmxFilter& f, MapInfo& out, const HttpOptions& o) {
    std::string lastWhy = "no attempt made";
    for (int attempt = 1; attempt <= f.maxAttempts; ++attempt) {
        HttpReply r;
        TmxError e = httpRequest(s, buildRandomPath(f), "HEAD", o, r);
        if (!e.ok()) {
            // 404 from /trackrandom = nothing matches the filter; do not hammer the site
            if (r.status == 404) return {std::string("no ") + siteName(s) + " map matches the filter"};
            return e;
        }
        long long id = parseTrackIdFromLocation(r.location);
        if (id < 0) { lastWhy = "random pick did not redirect to a map (HTTP " + std::to_string(r.status) + ")"; continue; }
        MapInfo m;
        e = getMapInfo(s, id, m, o);
        if (!e.ok()) { lastWhy = e.message; continue; }
        if (!matchesFilter(m, f)) { lastWhy = "map " + std::to_string(id) + " did not match the filter"; continue; }
        out = m;
        return {};
    }
    return {std::string("gave up after ") + std::to_string(f.maxAttempts) + " picks: " + lastWhy};
}

TmxError listMaps(Site s, const TmxFilter& f, long long after, std::vector<TrackRef>& out, bool& more, const HttpOptions& o) {
    HttpReply r;
    TmxError e = httpRequest(s, buildListPath(f, after), "GET", o, r);
    return e.ok() ? parseListJson(r.body, out, more) : e;
}

long long parseUserId(const std::string& text) {
    if (text.empty() || text.size() > 9 || text.find_first_not_of("0123456789") != std::string::npos) return 0;
    return std::strtoll(text.c_str(), nullptr, 10);
}

TmxError getReplayMaps(Site s, const std::string& userName, std::set<long long>& ids, const HttpOptions& o) {
    HttpReply r;
    TmxError e;
    long long user = parseUserId(userName);
    const bool byId = user > 0;
    if (!byId) {
        e = httpRequest(s, "/api/users?fields=UserId%2CName&count=100&name=" + urlEncode(userName), "GET", o, r);
        if (!e.ok()) return e;
        user = parseUserJson(r.body, userName);
        if (user <= 0) return {"no player named " + userName + " on " + siteHost(s)};
    }
    long long after = 0;
    for (int page = 0; page < 100; ++page) {  // 1000 replays each
        HttpReply p;
        e = httpRequest(s, "/api/replays?userid=" + std::to_string(user) + "&fields=ReplayId%2CTrack.TrackId&count=1000" +
                               (after > 0 ? "&after=" + std::to_string(after) : std::string()), "GET", o, p);
        if (!e.ok()) return e;
        Json root;
        const Json* results = nullptr;
        e = resultsOf(p.body, root, results);
        if (!e.ok()) return e;
        const long long before = after;
        for (const Json& x : results->arr) {
            if (const Json* v = x.get("ReplayId")) after = v->asInt();
            if (const Json* t = x.get("Track"))
                if (const Json* v = t->get("TrackId")) ids.insert(v->asInt());
        }
        if (!moreOf(root) || after == before) break;
    }
    if (byId && ids.empty()) return {"no replays of user " + userName + " on " + siteHost(s)};
    return {};
}

TmxError downloadMap(Site s, long long id, const std::string& path, std::string* bytesOut, const HttpOptions& o) {
    HttpReply r;
    TmxError e = httpRequest(s, "/trackgbx/" + std::to_string(id), "GET", o, r);
    if (!e.ok()) return e;
    if (r.status != 200) return {"download answered HTTP " + std::to_string(r.status)};
    if (r.body.size() < 16 || std::memcmp(r.body.data(), "GBX", 3) != 0)
        return {"downloaded file is not a GBX (" + std::to_string(r.body.size()) + " bytes)"};
    e = writeMapFile(path, r.body);
    if (!e.ok()) return e;
    if (bytesOut) *bytesOut = std::move(r.body);
    return {};
}

#ifdef LR_PORTABLE
TmxError writeMapFile(const std::string& path, const std::string& bytes) {
    namespace fs = std::filesystem;
    const fs::path p = fs::u8path(path), tmp = fs::u8path(path + ".part");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return {"cannot write " + path + ".part"};
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        f.flush();
        if (!f) {
            f.close();
            std::error_code ec;
            fs::remove(tmp, ec);
            return {"short write to " + path + ".part"};
        }
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);  // replaces an existing file
    if (ec) {
        std::error_code ec2;
        fs::remove(tmp, ec2);
        return {"rename of downloaded file failed: " + ec.message()};
    }
    return {};
}
#else
TmxError writeMapFile(const std::string& path, const std::string& bytes) {
    // path is UTF-8; fall back to ANSI for byte strings that are not valid UTF-8
    std::wstring wpath;
    int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0);
    if (wn > 0) {
        wpath.resize(static_cast<size_t>(wn));
        MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wpath[0], wn);
        wpath.resize(static_cast<size_t>(wn - 1));
    } else {
        int an = MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, nullptr, 0);
        if (an <= 0) return {"bad file name " + path};
        wpath.resize(static_cast<size_t>(an));
        MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, &wpath[0], an);
        wpath.resize(static_cast<size_t>(an - 1));
    }
    std::wstring tmp = wpath + L".part";
    FILE* fp = nullptr;
    if (_wfopen_s(&fp, tmp.c_str(), L"wb") != 0 || !fp) return {"cannot write " + path + ".part"};
    size_t wrote = std::fwrite(bytes.data(), 1, bytes.size(), fp);
    int closed = std::fclose(fp);
    if (wrote != bytes.size() || closed != 0) { DeleteFileW(tmp.c_str()); return {"short write to " + path + ".part"}; }
    if (!MoveFileExW(tmp.c_str(), wpath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD e2 = GetLastError();
        DeleteFileW(tmp.c_str());
        return {winErr("rename of downloaded file", e2)};
    }
    return {};
}
#endif

std::string thumbnailPath(long long id) { return "/trackshow/" + std::to_string(id) + "/image/1"; }

bool looksLikeImage(const std::string& b) {
    if (b.size() >= 3 && static_cast<unsigned char>(b[0]) == 0xFF && static_cast<unsigned char>(b[1]) == 0xD8 &&
        static_cast<unsigned char>(b[2]) == 0xFF)
        return true;  // JPEG
    if (b.size() >= 8 && std::memcmp(b.data(), "\x89PNG\r\n\x1a\n", 8) == 0) return true;
    return false;
}

TmxError downloadThumbnail(Site s, long long id, std::string& bytes, const HttpOptions& o) {
    HttpReply r;
    TmxError e = httpRequest(s, thumbnailPath(id), "GET", o, r);
    if (!e.ok()) return e;
    if (r.status != 200) return {"thumbnail answered HTTP " + std::to_string(r.status)};
    if (!looksLikeImage(r.body)) return {"thumbnail is not a JPEG/PNG image"};
    bytes = std::move(r.body);
    return {};
}

} // namespace lr
