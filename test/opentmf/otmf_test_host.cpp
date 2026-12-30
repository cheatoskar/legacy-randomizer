// A stand-in for OpenTMF's plugin host (opentmf_plugin.h, ABI 1 draft revision 2) that runs the Legacy Randomizer for
// real, without the game and without any network: every TMX answer comes from files (test/opentmf/fixtures, invented by
// make_fixtures.py). Windows x64.
//
//   otmf_test_host --plugin <dll> --fixtures <dir> --work <dir>      the shipped DLL, loaded like OpenTMF loads it:
//        otmf_plugin_info / otmf_plugin_init, ImGui attached to this host's context and allocator, menu and overlay
//        drawn for many frames at several sizes (screenshots), events with short structs, set_enabled, shutdown.
//   otmf_test_host --embedded --fixtures <dir> --work <dir>          host_opentmf.cpp compiled into this program (so the
//        test can press Start): a whole run with fake data. The plugin picks maps through /trackrandom + /api/tracks,
//        downloads them (/trackgbx), loads them with play_map_file, sees MAP_LOADED / RACE_START / FINISH / RACE_END,
//        leaves with return_to_menu, skips with its hotkey, stops; the checks look at every request the host served.
//   otmf_test_host --case <name> --fixtures <dir> --work <dir>       one awkward situation (429, no network, a map the install
//        cannot load, switched off mid-call, a map changed by hand, unloaded during a download ...), see runCase.
//
// What the host enforces like OpenTMF's rules say (PLUGIN-API 6.9): https only, exact host names, the five TMX
// sites share one lane with one request at a time and a gap between starts (scaled down here: --gap-ms, 1000 in the real
// host), screenshots (/trackshow/) use the media lane, a callback with CALLBACK_ANY_THREAD runs on the network thread.
// Exit code 0 = every check passed.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <functional>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "imgui.h"
#include "opentmf_imgui.h"
#include "opentmf_plugin.h"

#ifdef LR_TEST_EMBEDDED
#include "../../src/plugin/host_opentmf.cpp"
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

// ------------------------------------------------------------------ checks

static std::atomic<int> g_pass{0}, g_fail{0};
static void check(bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    (ok ? g_pass : g_fail)++;
}
static void info(const std::string& s) { std::printf("  .. %s\n", s.c_str()); }

// ------------------------------------------------------------------ the fake host's state

static OtmfPluginHandle const kHandle = reinterpret_cast<OtmfPluginHandle>(0x4C52);  // "LR"
static std::atomic<bool> g_badHandle{false};
static void H(OtmfPluginHandle p) {
    if (p != kHandle) g_badHandle = true;
}

static fs::path g_fixtures, g_work, g_data, g_gameDir, g_userDir;
static int g_gapMs = 120;       // the TMX API lane's gap between request starts (real host: 1000)
static bool g_united = false;
static int g_envMask = -2;       // OtmfGameInfo.environments: -2 the install of the variant (Nations: Stadium, United: all), -1 no field
static bool g_oldHost = false;   // a host from before: no environments field, no save_replay
static int g_countdownMs = 3000; // MAP_LOADED -> RACE_START: OpenTMF sends RACE_START only after the countdown

static std::mutex g_logMu;
static std::vector<std::string> g_log;
static std::map<std::string, std::string> g_settings;
// how often the plugin called each host function; its worker threads call log and http_* while the main thread reads
static std::mutex g_callsMu;
static std::map<std::string, int> g_callCount;
static void called(const char* fn) {
    std::lock_guard<std::mutex> l(g_callsMu);
    ++g_callCount[fn];
}
static int calls(const char* fn) {
    std::lock_guard<std::mutex> l(g_callsMu);
    return g_callCount[fn];
}
static OtmfStyle g_style;
static OtmfUiMetrics g_metrics;
static OtmfGameInfo g_game;
static std::string g_gameFolder, g_userFolder, g_dataFolder, g_installFolder;

static int g_state = OTMF_STATE_MAIN_MENU;
static uint64_t g_subscribed = 0;
static OtmfCallback g_hk[8];
static void* g_hkUser[8];
static std::string g_hkAction[8];
static int g_hkCount = 0;
static bool g_disabled = false;
static std::string g_disableReason;

// textures the plugin made (id -> RGBA), sampled by the software renderer
struct Tex {
    int w = 0, h = 0;
    std::vector<unsigned char> rgba;
};
static std::map<uint64_t, Tex> g_tex;
static uint64_t g_nextTex = 100;
static int g_texMade = 0, g_texReleased = 0;
static std::vector<uint64_t> g_thumbTex;

// ------------------------------------------------------------------ fixtures

struct MapMeta {
    long long id = 0;
    std::string uid, name, author;
    int at = 0, gold = 0, silver = 0, bronze = 0;
};
static std::map<long long, MapMeta> g_maps;
static std::vector<long long> g_random;

static std::string slurp(const fs::path& p, bool* ok = nullptr) {
    std::ifstream f(p, std::ios::binary);
    if (ok) *ok = static_cast<bool>(f);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static void loadFixtures() {
    std::stringstream meta(slurp(g_fixtures / "meta.txt"));
    std::string line;
    while (std::getline(meta, line)) {
        std::vector<std::string> f;
        std::stringstream ls(line);
        std::string c;
        while (std::getline(ls, c, '|')) f.push_back(c);
        if (f.size() < 8) continue;
        MapMeta m;
        m.id = std::atoll(f[0].c_str());
        m.uid = f[1];
        m.name = f[2];
        m.author = f[3];
        m.at = std::atoi(f[4].c_str());
        m.gold = std::atoi(f[5].c_str());
        m.silver = std::atoi(f[6].c_str());
        m.bronze = std::atoi(f[7].c_str());
        g_maps[m.id] = m;
    }
    std::stringstream rnd(slurp(g_fixtures / "random.txt"));
    while (std::getline(rnd, line))
        if (!line.empty()) g_random.push_back(std::atoll(line.c_str()));
}

// ------------------------------------------------------------------ HTTP

struct HttpJob {
    uint64_t id = 0;
    std::string method, url, host, path;
    uint32_t flags = 0;
    OtmfHttpCallback cb = nullptr;
    void* user = nullptr;
    bool lane_media = false;
};

static std::mutex g_netMu;
static std::condition_variable g_netCv;
static std::deque<HttpJob> g_netQueue;
static std::set<uint64_t> g_cancelled;
static std::atomic<bool> g_netStop{false};
static std::thread g_netThread;
static std::atomic<uint64_t> g_nextReq{1};
static std::mutex g_mainQMu;
static std::deque<std::function<void()>> g_mainQ;  // callbacks without ANY_THREAD: run at the start of a frame

struct ReqRecord {
    std::string method, url, host, lane;
    int status = 0;
    double startMs = 0;
};
static std::vector<ReqRecord> g_reqs;  // guarded by g_netMu
static int g_apiInFlightMax = 0, g_apiOutstanding = 0;
static std::atomic<int> g_notAllowed{0};
static int g_randomIdx = 0;
static std::map<long long, int> g_pickedEnv;  // network thread only: map id -> the environment the last pick asked for
static Clock::time_point g_t0 = Clock::now();
static double nowMs() { return std::chrono::duration<double, std::milli>(Clock::now() - g_t0).count(); }

static bool allowedHost(const std::string& h) {
    static const char* const kHosts[] = {"tmnf.exchange", "tmuf.exchange", "nations.tm-exchange.com", "sunrise.tm-exchange.com",
                                         "original.tm-exchange.com", "docs.google.com"};
    for (const char* a : kHosts)
        if (h == a) return true;
    return false;
}

// The answers, from the fixture files only.
static int g_sheetReqs = 0, g_sheetNoFollow = 0;  // cheated-map sheet requests; those without FOLLOW_REDIRECTS

static void serve(const HttpJob& j, int& status, std::string& body, std::string& location, std::string& ctype) {
    status = 404;
    ctype = "text/plain";
    const std::string& p = j.path;
    if (j.host == "docs.google.com") {  // the cheated-map sheet: one CSV tab per request, the host follows Google's redirect
        ++g_sheetReqs;
        if (!(j.flags & OTMF_HTTP_FOLLOW_REDIRECTS)) ++g_sheetNoFollow;
        if (p.compare(0, 14, "/spreadsheets/") != 0 || p.find("format=csv") == std::string::npos) return;
        status = 200;
        ctype = "text/csv";
        body = "TrackID,Name\r\n999999999,fixture cheated map\r\n";
        return;
    }
    if (p.compare(0, 12, "/trackrandom") == 0) {
        if (g_random.empty()) return;
        const long long id = g_random[static_cast<size_t>(g_randomIdx++) % g_random.size()];
        // Like TMX: the pick has the environment that was asked for. The fixture maps are all Stadium; the info answer below
        // says the asked one instead. Answering "environment=3" with Stadium maps made the plugin reject 12 picks in a row and
        // back off (2, 5, 10, 20 s), so --envs 0x03 failed whenever it drew Island a few times running.
        const size_t env = p.find("environment=");
        g_pickedEnv[id] = env == std::string::npos ? 0 : std::atoi(p.c_str() + env + 12) + 1;
        status = 302;
        location = "/trackshow/" + std::to_string(id);
        return;
    }
    if (p.compare(0, 11, "/api/tracks") == 0) {
        const size_t q = p.find("id=");
        const long long id = q == std::string::npos ? 0 : std::atoll(p.c_str() + q + 3);
        bool ok = false;
        body = slurp(g_fixtures / "api" / (std::to_string(id) + ".json"), &ok);
        if (ok) { status = 200; ctype = "application/json"; }
        const std::string stadium = "\"Environment\": 7";
        const size_t at = body.find(stadium);
        if (ok && g_pickedEnv[id] > 0 && at != std::string::npos)
            body.replace(at, stadium.size(), "\"Environment\": " + std::to_string(g_pickedEnv[id]));
        return;
    }
    if (p.compare(0, 10, "/trackgbx/") == 0) {
        const long long id = std::atoll(p.c_str() + 10);
        bool ok = false;
        body = slurp(g_fixtures / "gbx" / (std::to_string(id) + ".Challenge.Gbx"), &ok);
        if (ok) { status = 200; ctype = "application/octet-stream"; }
        return;
    }
    if (p.compare(0, 11, "/trackshow/") == 0 && p.find("/image/") != std::string::npos) {
        const long long id = std::atoll(p.c_str() + 11);
        bool ok = false;
        body = slurp(g_fixtures / "img" / (std::to_string(id) + ".jpg"), &ok);
        if (ok) { status = 200; ctype = "image/jpeg"; }
        return;
    }
}

// Fault injection for the cases below. g_fault runs on the network thread, is set before startNet() and returns true when
// it made the answer itself.
static std::function<bool(const HttpJob&, int& status, std::string& body)> g_fault;
static std::atomic<bool> g_hold{false}, g_held{false};

static void netLoop() {
    Clock::time_point lastApi = Clock::now() - std::chrono::seconds(10), lastMedia = lastApi;
    for (;;) {
        HttpJob j;
        {
            std::unique_lock<std::mutex> l(g_netMu);
            g_netCv.wait(l, [] { return g_netStop || !g_netQueue.empty(); });
            if (g_netStop && g_netQueue.empty()) return;
            j = std::move(g_netQueue.front());
            g_netQueue.pop_front();
        }
        int status = 0;
        std::string body, location, ctype;
        bool cancelled;
        double laneStartMs = nowMs();
        {
            std::lock_guard<std::mutex> l(g_netMu);
            cancelled = g_cancelled.count(j.id) != 0;
        }
        if (!cancelled) {
            // the lane's gap between starts
            // OpenTMF keeps the API lane's gap per host (PLUGIN-API 6.9): the cheated-map sheet does not hold up TMX
            static std::map<std::string, Clock::time_point> lastApiByHost;
            if (!j.lane_media && !lastApiByHost.count(j.host)) lastApiByHost[j.host] = lastApi;
            Clock::time_point& last = j.lane_media ? lastMedia : lastApiByHost[j.host];
            const auto gap = std::chrono::milliseconds(j.lane_media ? g_gapMs / 4 : g_gapMs);
            const auto due = last + gap;
            while (Clock::now() < due && !g_netStop) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            last = Clock::now();
            laneStartMs = std::chrono::duration<double, std::milli>(last - g_t0).count();
        }
        // a slow network: the answer waits until the test lets go or the plugin cancels
        while (g_hold && !g_netStop) {
            {
                std::lock_guard<std::mutex> l(g_netMu);
                if (g_cancelled.count(j.id)) break;
            }
            g_held = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        {
            std::lock_guard<std::mutex> l(g_netMu);
            cancelled = g_cancelled.count(j.id) != 0;
        }
        ReqRecord rec;
        rec.method = j.method;
        rec.url = j.url;
        rec.host = j.host;
        rec.lane = j.lane_media ? "media" : "api";
        rec.startMs = laneStartMs;
        if (cancelled) status = OTMF_HTTP_ERR_CANCELLED;
        else if (!allowedHost(j.host)) { status = OTMF_HTTP_ERR_NOT_ALLOWED; ++g_notAllowed; }
        else if (!g_fault || !g_fault(j, status, body)) serve(j, status, body, location, ctype);
        rec.status = status;
        {
            std::lock_guard<std::mutex> l(g_netMu);
            g_reqs.push_back(rec);
            if (!j.lane_media) g_apiOutstanding = std::max(0, g_apiOutstanding - 1);
        }
        auto deliver = [j, status, body, location, ctype] {
            OtmfHttpHeader hdrs[2];
            uint32_t n = 0;
            if (!location.empty()) hdrs[n++] = {"location", location.c_str()};
            if (!ctype.empty()) hdrs[n++] = {"content-type", ctype.c_str()};
            OtmfHttpResponse r;
            std::memset(&r, 0, sizeof r);
            r.size = sizeof r;
            r.request_id = j.id;
            r.status = status;
            r.final_url = j.url.c_str();
            r.headers = hdrs;
            r.header_count = n;
            r.body = body.empty() ? nullptr : body.data();
            r.body_len = static_cast<uint32_t>(body.size());
            j.cb(j.user, &r);
        };
        if (j.flags & OTMF_HTTP_CALLBACK_ANY_THREAD) {
            deliver();
        } else {
            std::lock_guard<std::mutex> l(g_mainQMu);
            g_mainQ.push_back(deliver);
        }
    }
}

static OtmfResult hHttpRequest(OtmfPluginHandle p, const OtmfHttpRequest* req, OtmfHttpCallback cb, void* user, uint64_t* outId) {
    H(p);
    called("http_request");
    if (!req || !req->url || !cb || req->size < sizeof(OtmfHttpRequest)) return OTMF_ERR_INVALID_ARG;
    HttpJob j;
    j.id = g_nextReq++;
    j.method = req->method ? req->method : "GET";
    j.url = req->url;
    j.flags = req->flags;
    j.cb = cb;
    j.user = user;
    if (outId) *outId = j.id;
    const std::string pre = "https://";
    if (j.url.compare(0, pre.size(), pre) != 0) {
        check(false, "request is https: " + j.url);
        return OTMF_ERR_INVALID_ARG;
    }
    const size_t slash = j.url.find('/', pre.size());
    j.host = j.url.substr(pre.size(), slash == std::string::npos ? std::string::npos : slash - pre.size());
    j.path = slash == std::string::npos ? "/" : j.url.substr(slash);
    j.lane_media = (req->flags & OTMF_HTTP_LANE_MEDIA) != 0;
    if (j.lane_media && j.path.compare(0, 11, "/trackshow/") != 0) {
        check(false, "media lane only for /trackshow/ paths: " + j.url);
    }
    if (!j.lane_media && j.path.compare(0, 11, "/trackshow/") == 0 && j.path.find("/image/") != std::string::npos)
        check(false, "screenshot request without the media lane flag: " + j.url);
    {
        std::lock_guard<std::mutex> l(g_netMu);
        if (!j.lane_media) {
            g_apiOutstanding++;
            g_apiInFlightMax = std::max(g_apiInFlightMax, g_apiOutstanding);
        }
        g_netQueue.push_back(std::move(j));
    }
    g_netCv.notify_one();
    return OTMF_OK;
}
static void hHttpCancel(OtmfPluginHandle p, uint64_t id) {
    H(p);
    called("http_cancel");
    std::lock_guard<std::mutex> l(g_netMu);
    g_cancelled.insert(id);
}
static void hHttpCancelAll(OtmfPluginHandle p) {
    H(p);
    called("http_cancel_all");
    std::lock_guard<std::mutex> l(g_netMu);
    for (const HttpJob& j : g_netQueue) g_cancelled.insert(j.id);
}
static OtmfResult hHttpSync(OtmfPluginHandle, const OtmfHttpRequest*, OtmfHttpResponse**) { return OTMF_ERR_NOT_SUPPORTED; }
static void hHttpFree(OtmfPluginHandle, OtmfHttpResponse*) {}

// ------------------------------------------------------------------ the game

static std::deque<std::pair<OtmfEvent, OtmfMapInfo>> g_events;  // posted by the host, delivered at the start of a frame
static std::vector<std::string> g_mapStrings;                    // keeps the OtmfMapInfo strings alive
static OtmfPluginCallbacks g_cb;

struct Played {
    std::string path;
    long long id = 0;
    int state = 0;
};
static std::vector<Played> g_played;
static int g_returnCalls = 0;
static int g_refusePlays = 0;     // the next N play_map_file calls get NOT_SUPPORTED
static long long g_refusedId = 0;
static int g_loadFrames = -1, g_raceFrames = -1;
static long long g_loadingId = 0, g_currentId = 0;
static bool g_wrongStateTested = false;
static double g_raceStartAt = -1;
static bool g_finishedRun = false;  // the last race was finished (save_replay needs that)
static int g_saveBadState = 0;
static std::vector<std::string> g_saveNames, g_savedPaths;

static OtmfMapInfo makeMap(long long id) {
    static std::deque<std::string> keep;
    const MapMeta& m = g_maps[id];
    keep.push_back(m.uid);
    keep.push_back(m.name);
    keep.push_back(m.author);
    keep.push_back("C:/fixture/maps/" + std::to_string(id));
    OtmfMapInfo mi;
    std::memset(&mi, 0, sizeof mi);
    mi.size = sizeof mi;
    mi.uid = keep[keep.size() - 4].c_str();
    mi.name = keep[keep.size() - 3].c_str();
    mi.author = keep[keep.size() - 2].c_str();
    mi.path = keep[keep.size() - 1].c_str();
    mi.environment = "Stadium";
    mi.author_time = m.at;
    mi.gold_time = m.gold;
    mi.silver_time = m.silver;
    mi.bronze_time = m.bronze;
    mi.play_mode = OTMF_MODE_SOLO;
    mi.mood = "Day";
    mi.map_type = "Race";
    return mi;
}

static void post(uint32_t type, long long mapId, int timeMs = -1, int end_screen = 0) {
    OtmfEvent e;
    std::memset(&e, 0, sizeof e);
    e.size = sizeof e;
    e.type = type;
    e.play_mode = OTMF_MODE_SOLO;
    e.time_ms = timeMs;
    e.checkpoint_index = -1;
    e.is_local_player = 1;
    e.end_screen = static_cast<uint32_t>(end_screen);
    e.game_state = static_cast<uint32_t>(g_state);
    e.speed_kmh = -1;
    OtmfMapInfo mi;
    std::memset(&mi, 0, sizeof mi);
    if (mapId) mi = makeMap(mapId);
    g_events.emplace_back(e, mi);
    g_events.back().first.map = mapId ? &g_events.back().second : nullptr;
}

static long long mapIdOfPath(const std::string& path) {
    const size_t us = path.rfind('_');
    const size_t dot = path.find(".Challenge", us == std::string::npos ? 0 : us);
    if (us == std::string::npos || dot == std::string::npos) return 0;
    return std::atoll(path.substr(us + 1, dot - us - 1).c_str());
}

static OtmfResult hPlayMap(OtmfPluginHandle p, const char* path, uint32_t flags) {
    H(p);
    called("play_map_file");
    if (!path) return OTMF_ERR_INVALID_ARG;
    const std::string sp = path;
    if (sp.find('\\') != std::string::npos) check(false, "play_map_file path has no backslash (OpenTMF paths use '/'): " + sp);
    if (g_state == OTMF_STATE_LOADING) return OTMF_ERR_BUSY;
    if (g_state != OTMF_STATE_MAIN_MENU && g_state != OTMF_STATE_END_RACE) return OTMF_ERR_WRONG_STATE;
    std::error_code ec;
    if (!fs::exists(fs::u8path(sp), ec)) return OTMF_ERR_INVALID_ARG;
    const std::string head = slurp(fs::u8path(sp)).substr(0, 3);
    if (head != "GBX") return OTMF_ERR_INVALID_ARG;
    const long long id = mapIdOfPath(sp);
    if (!g_maps.count(id)) return OTMF_ERR_INVALID_ARG;
    if (g_refusePlays > 0) {  // "a map of an environment the install does not have: NOT_SUPPORTED at once"
        --g_refusePlays;
        g_refusedId = id;
        return OTMF_ERR_NOT_SUPPORTED;
    }
    g_played.push_back({sp, id, g_state});
    g_state = OTMF_STATE_LOADING;
    g_loadingId = id;
    g_loadFrames = 12;
    return OTMF_OK;
}
static OtmfResult hReturnToMenu(OtmfPluginHandle p) {
    H(p);
    called("return_to_menu");
    g_returnCalls++;
    if (g_state != OTMF_STATE_SOLO_RACE && g_state != OTMF_STATE_END_RACE) return OTMF_ERR_WRONG_STATE;
    g_state = OTMF_STATE_MAIN_MENU;
    g_raceFrames = -1;
    g_raceStartAt = -1;
    post(OTMF_EVENT_MENU_ENTERED, 0);
    return OTMF_OK;
}

// one frame of the game: loading -> race start -> (the test scenario decides when to finish)
static void gameFrame() {
    if (g_state == OTMF_STATE_LOADING && g_loadFrames >= 0 && --g_loadFrames < 0) {
        g_state = OTMF_STATE_SOLO_RACE;
        g_currentId = g_loadingId;
        g_finishedRun = false;
        post(OTMF_EVENT_MAP_LOADED, g_currentId);
        g_raceStartAt = nowMs() + g_countdownMs;  // the countdown: no RACE_START yet
        g_raceFrames = -1;
    } else if (g_state == OTMF_STATE_SOLO_RACE && g_raceStartAt > 0 && nowMs() >= g_raceStartAt) {
        g_raceStartAt = -1;
        post(OTMF_EVENT_RACE_START, g_currentId, 0);
        g_raceFrames = 0;
    } else if (g_state == OTMF_STATE_SOLO_RACE && g_raceFrames >= 0) {
        ++g_raceFrames;
    }
}
// The player (or another plugin) starts a map without passing the menu: RACE_END without a result screen, then the load.
[[maybe_unused]] static void hostLoadsMap(long long id) {
    post(OTMF_EVENT_RACE_END, g_currentId);
    g_state = OTMF_STATE_LOADING;
    g_loadingId = id;
    g_loadFrames = 12;
    g_raceFrames = -1;
    g_raceStartAt = -1;
}
[[maybe_unused]] static void finishMap(int timeMs) {  // the player finishes: FINISH, then RACE_END with the end screen
    post(OTMF_EVENT_FINISH, g_currentId, timeMs);
    g_finishedRun = true;
    g_state = OTMF_STATE_END_RACE;
    post(OTMF_EVENT_RACE_END, g_currentId, timeMs, 1);
}

// ------------------------------------------------------------------ host table

static void hLog(OtmfPluginHandle p, int32_t level, const char* text) {
    H(p);
    std::lock_guard<std::mutex> l(g_logMu);
    g_log.push_back(std::to_string(level) + " " + (text ? text : ""));
    std::printf("  log %d: %s\n", level, text ? text : "");
}
static int32_t hGetString(OtmfPluginHandle p, const char* key, const char* fb, char* out, uint32_t size) {
    H(p);
    auto it = g_settings.find(key);
    const std::string v = it == g_settings.end() ? (fb ? fb : "") : it->second;
    if (out && size) {
        const size_t n = std::min<size_t>(v.size(), size - 1);
        std::memcpy(out, v.data(), n);
        out[n] = 0;
    }
    return static_cast<int32_t>(v.size());
}
static void hSetString(OtmfPluginHandle p, const char* k, const char* v) {
    H(p);
    g_settings[k] = v;
}
static int32_t hGetInt(OtmfPluginHandle p, const char* k, int32_t fb) {
    H(p);
    auto it = g_settings.find(k);
    return it == g_settings.end() ? fb : std::atoi(it->second.c_str());
}
static void hSetInt(OtmfPluginHandle p, const char* k, int32_t v) {
    H(p);
    g_settings[k] = std::to_string(v);
}
static float hGetFloat(OtmfPluginHandle p, const char*, float fb) {
    H(p);
    return fb;
}
static void hSetFloat(OtmfPluginHandle p, const char*, float) { H(p); }
static const char* hDataFolder(OtmfPluginHandle p) {
    H(p);
    return g_dataFolder.c_str();
}
static void* hImguiContext() { return ImGui::GetCurrentContext(); }
static int32_t hImguiVersion() { return IMGUI_VERSION_NUM; }
static void hImguiAllocators(void** a, void** f, void** u) {
    ImGuiMemAllocFunc af;
    ImGuiMemFreeFunc ff;
    ImGui::GetAllocatorFunctions(&af, &ff, u);
    *a = reinterpret_cast<void*>(af);
    *f = reinterpret_cast<void*>(ff);
}
static uint32_t hImguiLayout(uint32_t* out, uint32_t count) {
    uint32_t mine[OTMF_IMGUI_LAYOUT_COUNT];
    otmf_imgui_layout_mine(mine);
    for (uint32_t i = 0; i < count && i < OTMF_IMGUI_LAYOUT_COUNT; ++i) out[i] = mine[i];
    return OTMF_IMGUI_LAYOUT_COUNT;
}
static const OtmfStyle* hStyle() { return &g_style; }
static const OtmfUiMetrics* hMetrics() { return &g_metrics; }
static const OtmfGameInfo* hGameInfo() { return &g_game; }
static int32_t hGameState() { return g_state; }
static int32_t hIsOnline() { return 0; }
static bool g_actionsAllowed = true;
static int32_t hActions(OtmfPluginHandle p) {
    H(p);
    return g_actionsAllowed ? 1 : 0;
}
static const OtmfMapInfo* hCurrentMap(OtmfPluginHandle) { return nullptr; }
static OtmfResult hCar(OtmfPluginHandle, int32_t, OtmfCarState*) { return OTMF_ERR_NOT_SUPPORTED; }
static int32_t hCps(OtmfPluginHandle, int32_t, int32_t*, int32_t) { return 0; }
static int32_t hPlayers() { return 1; }
static int32_t hGhostCount(OtmfPluginHandle) { return 0; }
static OtmfResult hGhost(OtmfPluginHandle, int32_t, OtmfGhostInfo*) { return OTMF_ERR_INVALID_ARG; }
static int32_t hGhostCps(OtmfPluginHandle, int32_t, int32_t*, int32_t) { return 0; }
static void hSubscribe(OtmfPluginHandle p, uint32_t mask) {
    H(p);
    g_subscribed = mask;
}
static void hSubscribeEx(OtmfPluginHandle p, uint64_t mask, uint32_t) {
    H(p);
    g_subscribed = mask;
}
static void hPostReplay(OtmfPluginHandle, const char*) {}
// save_replay as PLUGIN-API 6.12a says: a name without path and extension, END_RACE after a finished run, then REPLAY_SAVED
static OtmfResult hSaveReplay(OtmfPluginHandle p, const char* name) {
    H(p);
    called("save_replay");
    if (!name || !*name) return OTMF_ERR_INVALID_ARG;
    const std::string n = name;
    if (n.find_first_of("/\\:") != std::string::npos || n.find(".Gbx") != std::string::npos || n.find(".Replay") != std::string::npos) {
        check(false, "save_replay name has no path parts or extension: " + n);
        return OTMF_ERR_INVALID_ARG;
    }
    if (g_state != OTMF_STATE_END_RACE || !g_finishedRun) {
        ++g_saveBadState;
        return OTMF_ERR_WRONG_STATE;
    }
    std::error_code ec;
    fs::create_directories(g_data / "replays", ec);
    const fs::path file = g_data / "replays" / fs::u8path(n + ".Replay.Gbx");
    std::ofstream(file, std::ios::binary) << "GBX";
    static std::deque<std::string> keep;
    keep.push_back(file.generic_string());
    g_saveNames.push_back(n);
    g_savedPaths.push_back(keep.back());
    OtmfEvent e;
    std::memset(&e, 0, sizeof e);
    e.size = sizeof e;
    e.type = OTMF_EVENT_REPLAY_SAVED;
    e.path = keep.back().c_str();
    e.source = "legacy-randomizer";
    e.game_state = static_cast<uint32_t>(g_state);
    OtmfMapInfo mi;
    std::memset(&mi, 0, sizeof mi);
    g_events.emplace_back(e, mi);
    g_events.back().first.map = nullptr;
    return OTMF_OK;
}
static void hRunOnGame(OtmfPluginHandle p, OtmfCallback cb, void* user) {
    H(p);
    std::lock_guard<std::mutex> l(g_mainQMu);
    g_mainQ.push_back([cb, user] { cb(user); });  // queued, run at the start of the next frame (OpenTMF: end of frame)
}
static int32_t hRegisterHotkey(OtmfPluginHandle p, const char* action, const char*, const char*, OtmfCallback cb, void* user) {
    H(p);
    if (g_hkCount >= 8) return 0;
    g_hk[g_hkCount] = cb;
    g_hkUser[g_hkCount] = user;
    g_hkAction[g_hkCount] = action ? action : "";
    return ++g_hkCount;
}
static const char* hHotkeyText(OtmfPluginHandle, int32_t) { return "Ctrl+F9"; }
static int32_t hMenuOpen() { return 1; }
static void hRestartNote(OtmfPluginHandle, const char*) {}
static uint64_t hCreateTexture(OtmfPluginHandle p, uint32_t w, uint32_t h, const void* rgba) {
    H(p);
    if (!w || !h || !rgba) return 0;
    Tex t;
    t.w = static_cast<int>(w);
    t.h = static_cast<int>(h);
    t.rgba.assign(static_cast<const unsigned char*>(rgba), static_cast<const unsigned char*>(rgba) + static_cast<size_t>(w) * h * 4);
    const uint64_t id = g_nextTex++;
    g_tex[id] = std::move(t);
    g_texMade++;
    return id;
}
static void hReleaseTexture(OtmfPluginHandle p, uint64_t id) {
    H(p);
    if (g_tex.erase(id)) g_texReleased++;
}
static OtmfResult hRegisterPanel(OtmfPluginHandle, const OtmfPanelDef*) { return OTMF_ERR_NOT_SUPPORTED; }
static void hUnregisterPanel(OtmfPluginHandle, const char*) {}
static int32_t hPanelVisible(OtmfPluginHandle, const char*) { return 0; }
static void hSetHostFlag(OtmfPluginHandle, uint32_t, int32_t) {}
static uint32_t hHostFlags() { return 0; }
static OtmfResult hOpenPage(OtmfPluginHandle, const char*) { return OTMF_ERR_NOT_SUPPORTED; }
static void hNotify(OtmfPluginHandle, const OtmfToast*) {}
static OtmfResult hSuspend(OtmfPluginHandle p, const char*, const char*, int32_t) {
    H(p);
    called("suspend_widgets");
    return OTMF_OK;
}
static OtmfResult hSelectPanel(OtmfPluginHandle, const char*) { return OTMF_ERR_NOT_SUPPORTED; }
static const OtmfVideoFrame* hVideo() { return nullptr; }
static int32_t hView() { return 0; }
static OtmfResult hAddEntry(OtmfPluginHandle, const OtmfMenuEntry*) { return OTMF_ERR_NOT_SUPPORTED; }
static void hRemoveEntry(OtmfPluginHandle, const char*) {}
static const char* hMenuCtx(OtmfPluginHandle) { return ""; }
static OtmfResult hShaderSetF(OtmfPluginHandle, const char*, float) { return OTMF_ERR_NOT_SUPPORTED; }
static OtmfResult hShaderSetI(OtmfPluginHandle, const char*, int32_t) { return OTMF_ERR_NOT_SUPPORTED; }
static OtmfResult hShaderSetV(OtmfPluginHandle, const char*, const float*) { return OTMF_ERR_NOT_SUPPORTED; }
static OtmfResult hShaderGetF(OtmfPluginHandle, const char*, float*) { return OTMF_ERR_NOT_SUPPORTED; }
static OtmfResult hShaderGetI(OtmfPluginHandle, const char*, int32_t*) { return OTMF_ERR_NOT_SUPPORTED; }
static OtmfResult hShaderGetV(OtmfPluginHandle, const char*, float*) { return OTMF_ERR_NOT_SUPPORTED; }
static OtmfResult hShaderEnable(OtmfPluginHandle, const char*, int32_t) { return OTMF_ERR_NOT_SUPPORTED; }
static OtmfResult hShaderLook(OtmfPluginHandle, const char*) { return OTMF_ERR_NOT_SUPPORTED; }
static void hDisableSelf(OtmfPluginHandle p, const char* reason) {
    H(p);
    g_disabled = true;
    g_disableReason = reason ? reason : "";
}

static OtmfColor C(float r, float g, float b, float a = 1.0f) { return OtmfColor{r, g, b, a}; }

static void fillTables(ImFont* body, ImFont* title, ImFont* mono, bool window) {
    std::memset(&g_style, 0, sizeof g_style);
    g_style.size = sizeof g_style;
    // Stadium-like tokens (the host's ui-core fills the real ones)
    g_style.accent = C(0.18f, 0.86f, 0.52f);
    g_style.accent2 = C(0.40f, 0.95f, 0.66f);
    g_style.accent3 = C(0.62f, 1.0f, 0.80f);
    g_style.accent_ink = C(0.02f, 0.10f, 0.06f);
    g_style.ok = C(0.35f, 0.85f, 0.45f);
    g_style.warn = C(1.0f, 0.78f, 0.30f);
    g_style.bad = C(0.95f, 0.35f, 0.30f);
    g_style.bg = C(0.04f, 0.05f, 0.06f, 0.96f);
    g_style.bg2 = C(0.08f, 0.09f, 0.11f);
    g_style.surface = C(0.09f, 0.10f, 0.12f);
    g_style.text = C(1, 1, 1);
    g_style.text2 = C(0.82f, 0.85f, 0.88f);
    g_style.muted = C(0.55f, 0.58f, 0.63f);
    g_style.radius_sm = 0;
    g_style.radius = 0;
    g_style.radius_lg = 0;
    g_style.scale = 1.0f;
    g_style.font_body = body;
    g_style.font_title = title;
    g_style.font_mono = mono;
    g_style.theme = OTMF_THEME_STADIUM;
    g_style.style_flags = OTMF_STYLE_UPPER_LABELS;
    g_style.accent_deep = C(0.10f, 0.55f, 0.33f);
    g_style.accent_ground = C(0.18f, 0.86f, 0.52f, 0.16f);
    g_style.surface2 = C(0.12f, 0.13f, 0.16f);
    g_style.surface3 = C(0.16f, 0.18f, 0.21f);
    g_style.field = C(0.06f, 0.07f, 0.08f);
    g_style.field_border = C(1, 1, 1, 0.14f);
    g_style.line = C(1, 1, 1, 0.10f);
    g_style.row = C(1, 1, 1, 0.03f);
    g_style.row_selected = C(0.18f, 0.86f, 0.52f, 0.16f);
    g_style.button = C(1, 1, 1, 0.08f);
    g_style.button_hover = C(1, 1, 1, 0.14f);
    g_style.header_band = C(0, 0, 0, 0);
    g_style.widget_bg = C(0.05f, 0.06f, 0.08f, 0.72f);
    g_style.radius_pill = 0;
    g_style.radius_widget = 0;
    g_style.widget_alpha = 1.0f;
    g_style.card = C(1, 1, 1, 0.04f);
    std::memset(&g_metrics, 0, sizeof g_metrics);
    g_metrics.size = sizeof g_metrics;
    g_metrics.scale = 1.0f;
    g_metrics.content_scale = 1.0f;
    g_metrics.display_w = window ? 1280.0f : 1280.0f;
    g_metrics.display_h = 720.0f;
    g_metrics.page_w = 860.0f;
    g_metrics.page_h = 600.0f;
    g_metrics.view_count = 1;
    std::memset(&g_game, 0, sizeof g_game);
    g_game.size = sizeof g_game;
    g_game.game = OTMF_GAME_OPENTMF;
    g_game.game_name = "OpenTMF";
    g_game.host_version = "0.5.0-test";
    g_game.platform = "windows-x64";
    g_game.language = "en";
    g_game.game_folder = g_gameFolder.c_str();
    g_game.user_folder = g_userFolder.c_str();
    g_game.install_folder = g_installFolder.c_str();
    g_game.variant = g_united ? OTMF_VARIANT_UNITED : OTMF_VARIANT_NATIONS;
    if (g_oldHost || g_envMask == -1) g_game.size = static_cast<uint32_t>(offsetof(OtmfGameInfo, environments));  // no such field
    else g_game.environments = g_envMask == -2 ? (g_united ? 0x7Fu : 0x01u) : static_cast<uint32_t>(g_envMask);
}

static OtmfHostApi makeApi() {
    OtmfHostApi a;
    std::memset(&a, 0, sizeof a);
    a.size = sizeof a;
    a.abi = OTMF_ABI;
    a.abi_minor = OTMF_ABI_MINOR;
    a.plugin = kHandle;
    a.log = hLog;
    a.get_string = hGetString;
    a.set_string = hSetString;
    a.get_int = hGetInt;
    a.set_int = hSetInt;
    a.get_float = hGetFloat;
    a.set_float = hSetFloat;
    a.data_folder = hDataFolder;
    a.imgui_context = hImguiContext;
    a.imgui_version = hImguiVersion;
    a.imgui_allocators = hImguiAllocators;
    a.imgui_layout = hImguiLayout;
    a.style = hStyle;
    a.ui_metrics = hMetrics;
    a.game_info = hGameInfo;
    a.get_game_state = hGameState;
    a.is_online = hIsOnline;
    a.actions_allowed = hActions;
    a.current_map = hCurrentMap;
    a.get_car_state = hCar;
    a.get_checkpoint_times = hCps;
    a.local_player_count = hPlayers;
    a.ghost_count = hGhostCount;
    a.get_ghost = hGhost;
    a.get_ghost_checkpoints = hGhostCps;
    a.subscribe = hSubscribe;
    a.subscribe_ex = hSubscribeEx;
    a.post_replay_saved = hPostReplay;
    a.play_map_file = hPlayMap;
    a.return_to_menu = hReturnToMenu;
    a.save_replay = g_oldHost ? nullptr : hSaveReplay;
    a.run_on_game_thread = hRunOnGame;
    a.register_hotkey = hRegisterHotkey;
    a.hotkey_text = hHotkeyText;
    a.menu_open = hMenuOpen;
    a.request_restart_note = hRestartNote;
    a.create_texture_rgba = hCreateTexture;
    a.release_texture = hReleaseTexture;
    a.register_panel = hRegisterPanel;
    a.unregister_panel = hUnregisterPanel;
    a.panel_visible = hPanelVisible;
    a.set_host_flag = hSetHostFlag;
    a.host_flags = hHostFlags;
    a.open_page = hOpenPage;
    a.notify = hNotify;
    a.suspend_widgets = hSuspend;
    a.select_panel = hSelectPanel;
    a.video_frame = hVideo;
    a.current_view = hView;
    a.add_menu_entry = hAddEntry;
    a.remove_menu_entry = hRemoveEntry;
    a.menu_context_path = hMenuCtx;
    a.http_request = hHttpRequest;
    a.http_request_sync = hHttpSync;
    a.http_free_response = hHttpFree;
    a.http_cancel = hHttpCancel;
    a.http_cancel_all = hHttpCancelAll;
    a.shader_set_float = hShaderSetF;
    a.shader_set_int = hShaderSetI;
    a.shader_set_vec4 = hShaderSetV;
    a.shader_get_float = hShaderGetF;
    a.shader_get_int = hShaderGetI;
    a.shader_get_vec4 = hShaderGetV;
    a.shader_set_enabled = hShaderEnable;
    a.shader_load_look = hShaderLook;
    a.disable_self = hDisableSelf;
    return a;
}

// ------------------------------------------------------------------ software renderer + PNG (the window "draws")

struct Canvas {
    int w = 0, h = 0;
    std::vector<float> px;  // RGBA
    void clear(float r, float g, float b) {
        px.assign(static_cast<size_t>(w) * h * 4, 1.0f);
        for (size_t i = 0; i < px.size(); i += 4) { px[i] = r; px[i + 1] = g; px[i + 2] = b; }
    }
};

static std::vector<unsigned char> g_fontRgba;
static int g_fontW = 0, g_fontH = 0;

static void sampleTex(ImTextureID id, float u, float v, float out[4]) {
    const unsigned char* d = nullptr;
    int tw = 0, th = 0;
    if (id == 1) { d = g_fontRgba.data(); tw = g_fontW; th = g_fontH; }
    else {
        auto it = g_tex.find(static_cast<uint64_t>(id));
        if (it == g_tex.end()) { out[0] = out[1] = out[2] = out[3] = 1; return; }
        d = it->second.rgba.data();
        tw = it->second.w;
        th = it->second.h;
    }
    const int x = std::clamp(static_cast<int>(u * tw), 0, tw - 1), y = std::clamp(static_cast<int>(v * th), 0, th - 1);
    const unsigned char* p = d + (static_cast<size_t>(y) * tw + x) * 4;
    for (int i = 0; i < 4; ++i) out[i] = p[i] / 255.0f;
}

static void rasterize(const ImDrawData* dd, Canvas& cv) {
    for (int n = 0; n < dd->CmdListsCount; ++n) {
        const ImDrawList* dl = dd->CmdLists[n];
        for (const ImDrawCmd& cmd : dl->CmdBuffer) {
            if (cmd.UserCallback) continue;
            const ImVec4 clip = cmd.ClipRect;
            for (unsigned i = cmd.IdxOffset; i + 2 < cmd.IdxOffset + cmd.ElemCount; i += 3) {
                const ImDrawVert& a = dl->VtxBuffer[dl->IdxBuffer[i] + cmd.VtxOffset];
                const ImDrawVert& b = dl->VtxBuffer[dl->IdxBuffer[i + 1] + cmd.VtxOffset];
                const ImDrawVert& c = dl->VtxBuffer[dl->IdxBuffer[i + 2] + cmd.VtxOffset];
                const float minx = std::max({std::min({a.pos.x, b.pos.x, c.pos.x}), clip.x, 0.0f});
                const float maxx = std::min({std::max({a.pos.x, b.pos.x, c.pos.x}), clip.z, static_cast<float>(cv.w)});
                const float miny = std::max({std::min({a.pos.y, b.pos.y, c.pos.y}), clip.y, 0.0f});
                const float maxy = std::min({std::max({a.pos.y, b.pos.y, c.pos.y}), clip.w, static_cast<float>(cv.h)});
                const float den = (b.pos.y - c.pos.y) * (a.pos.x - c.pos.x) + (c.pos.x - b.pos.x) * (a.pos.y - c.pos.y);
                if (std::fabs(den) < 1e-6f) continue;
                for (int y = static_cast<int>(miny); y < static_cast<int>(std::ceil(maxy)); ++y)
                    for (int x = static_cast<int>(minx); x < static_cast<int>(std::ceil(maxx)); ++x) {
                        const float px = x + 0.5f, py = y + 0.5f;
                        const float l1 = ((b.pos.y - c.pos.y) * (px - c.pos.x) + (c.pos.x - b.pos.x) * (py - c.pos.y)) / den;
                        const float l2 = ((c.pos.y - a.pos.y) * (px - c.pos.x) + (a.pos.x - c.pos.x) * (py - c.pos.y)) / den;
                        const float l3 = 1.0f - l1 - l2;
                        if (l1 < -0.001f || l2 < -0.001f || l3 < -0.001f) continue;
                        float t[4];
                        sampleTex(cmd.GetTexID(), l1 * a.uv.x + l2 * b.uv.x + l3 * c.uv.x, l1 * a.uv.y + l2 * b.uv.y + l3 * c.uv.y, t);
                        auto ch = [&](int s) { return (l1 * ((a.col >> s) & 255) + l2 * ((b.col >> s) & 255) + l3 * ((c.col >> s) & 255)) / 255.0f; };
                        const float cr = ch(0) * t[0], cg = ch(8) * t[1], cb = ch(16) * t[2], ca = ch(24) * t[3];
                        float* d = &cv.px[(static_cast<size_t>(y) * cv.w + x) * 4];
                        d[0] = d[0] * (1 - ca) + cr * ca;
                        d[1] = d[1] * (1 - ca) + cg * ca;
                        d[2] = d[2] * (1 - ca) + cb * ca;
                    }
            }
        }
    }
}

static uint32_t crc32(const unsigned char* d, size_t n, uint32_t crc = 0) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < n; ++i) crc = table[(crc ^ d[i]) & 255] ^ (crc >> 8);
    return ~crc;
}

static void writePng(const fs::path& path, const Canvas& cv) {
    std::string raw;
    for (int y = 0; y < cv.h; ++y) {
        raw += '\0';
        for (int x = 0; x < cv.w; ++x)
            for (int c = 0; c < 3; ++c)
                raw += static_cast<char>(std::clamp(static_cast<int>(cv.px[(static_cast<size_t>(y) * cv.w + x) * 4 + c] * 255.0f + 0.5f), 0, 255));
    }
    std::string z = "\x78\x01";  // zlib header, stored blocks
    for (size_t pos = 0; pos < raw.size(); pos += 65535) {
        const size_t n = std::min<size_t>(65535, raw.size() - pos);
        z += static_cast<char>(pos + n >= raw.size() ? 1 : 0);
        z += static_cast<char>(n & 255);
        z += static_cast<char>(n >> 8);
        z += static_cast<char>(~n & 255);
        z += static_cast<char>((~n >> 8) & 255);
        z.append(raw, pos, n);
    }
    uint32_t a = 1, b = 0;
    for (unsigned char c : raw) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    const uint32_t ad = (b << 16) | a;
    for (int i = 3; i >= 0; --i) z += static_cast<char>((ad >> (8 * i)) & 255);
    std::string out = "\x89PNG\r\n\x1a\n";
    auto chunk = [&](const char* type, const std::string& data) {
        for (int i = 3; i >= 0; --i) out += static_cast<char>((data.size() >> (8 * i)) & 255);
        std::string td = std::string(type, 4) + data;
        out += td;
        const uint32_t c = crc32(reinterpret_cast<const unsigned char*>(td.data()), td.size());
        for (int i = 3; i >= 0; --i) out += static_cast<char>((c >> (8 * i)) & 255);
    };
    std::string ihdr;
    for (int i = 3; i >= 0; --i) ihdr += static_cast<char>((cv.w >> (8 * i)) & 255);
    for (int i = 3; i >= 0; --i) ihdr += static_cast<char>((cv.h >> (8 * i)) & 255);
    ihdr += std::string("\x08\x02\x00\x00\x00", 5);
    chunk("IHDR", ihdr);
    chunk("IDAT", z);
    chunk("IEND", "");
    std::ofstream f(path, std::ios::binary);
    f.write(out.data(), static_cast<std::streamsize>(out.size()));
}

// ------------------------------------------------------------------ frames

static int g_winW = 1280, g_winH = 720;
static int g_frame = 0;
static bool g_menuOpen = true;
static int g_menuDrawn = 0, g_overlayDrawn = 0;
static int g_maxVtx = 0;
static bool g_paused = false;  // switched off in the menu: OpenTMF calls nothing and drops the plugin's queued tasks

static void pumpMain() {
    for (;;) {
        std::function<void()> f;
        {
            std::lock_guard<std::mutex> l(g_mainQMu);
            if (g_mainQ.empty()) return;
            f = std::move(g_mainQ.front());
            g_mainQ.pop_front();
        }
        if (!g_paused) f();
    }
}

static void deliverEvents() {
    while (!g_events.empty()) {
        auto ev = std::move(g_events.front());
        g_events.pop_front();
        OtmfMapInfo mi = ev.second;
        OtmfEvent e = ev.first;
        e.map = ev.first.map ? &mi : nullptr;
        const uint64_t bit = OTMF_EVENT_BIT(e.type);
        if (!g_paused && (g_subscribed & bit) && g_cb.on_event) g_cb.on_event(&e);
    }
}

// One frame: pending host callbacks, game, events, then the plugin draws its menu page (in a window like the host's)
// and its overlay. render: also rasterise into a PNG.
static void frame(const char* shot = nullptr) {
    pumpMain();
    gameFrame();
    deliverEvents();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(g_winW), static_cast<float>(g_winH));
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    if (g_menuOpen && !g_paused && g_cb.draw_menu) {
        ImGui::SetNextWindowPos(ImVec2(40, 30), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(std::min<float>(g_winW - 80.0f, 860.0f), std::min<float>(g_winH - 60.0f, 600.0f)), ImGuiCond_Always);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(g_style.bg.r, g_style.bg.g, g_style.bg.b, g_style.bg.a));
        if (ImGui::Begin("##plugin page", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
            g_cb.draw_menu();
            ++g_menuDrawn;
        }
        ImGui::End();
        ImGui::PopStyleColor();
    }
    if (!g_paused && g_cb.draw_overlay) {
        g_cb.draw_overlay();
        ++g_overlayDrawn;
    }
    ImGui::Render();
    const ImDrawData* dd = ImGui::GetDrawData();
    g_maxVtx = std::max(g_maxVtx, dd->TotalVtxCount);
    if (shot) {
        Canvas cv;
        cv.w = g_winW;
        cv.h = g_winH;
        cv.clear(0.10f, 0.12f, 0.16f);
        rasterize(dd, cv);
        const fs::path p = g_work / "shots" / (std::string(shot) + ".png");
        writePng(p, cv);
        info("screenshot " + p.string());
    }
    ++g_frame;
}

[[maybe_unused]] static void hostSetEnabled(bool on) {
    if (on) g_paused = false;
    g_cb.set_enabled(on ? 1 : 0);
    if (!on) {
        g_paused = true;
        hHttpCancelAll(kHandle);
    }
}

static void frames(int n) {
    for (int i = 0; i < n; ++i) {
        frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
}

// Every wait ends on its event; the limit only turns a hang into a failed check, so it is far above any real wait.
static const int kHangMs = 90000;

static bool waitFor(const std::function<bool()>& done, int timeoutMs) {
    const auto end = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!done()) {
        if (Clock::now() > end) return false;
        frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

static bool logHas(const std::string& part) {
    std::lock_guard<std::mutex> l(g_logMu);
    for (const std::string& s : g_log)
        if (s.find(part) != std::string::npos) return true;
    return false;
}

static void pressHotkey(const char* action) {
    for (int i = 0; i < g_hkCount; ++i)
        if (g_hkAction[i] == action && g_hk[i]) {
            g_hk[i](g_hkUser[i]);
            return;
        }
    check(false, std::string("hotkey registered: ") + action);
}

// ------------------------------------------------------------------ setup / teardown shared by both modes

static ImFont* g_font = nullptr;

static void setupImGui() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(static_cast<float>(g_winW), static_cast<float>(g_winH));
    const char* seg = "C:\\Windows\\Fonts\\segoeui.ttf";
    g_font = fs::exists(seg) ? io.Fonts->AddFontFromFileTTF(seg, 16.0f) : io.Fonts->AddFontDefault();
    unsigned char* pixels = nullptr;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &g_fontW, &g_fontH);
    g_fontRgba.assign(pixels, pixels + static_cast<size_t>(g_fontW) * g_fontH * 4);
    io.Fonts->SetTexID(static_cast<ImTextureID>(1));
    ImGui::StyleColorsDark();
}

static void setupFolders() {
    std::error_code ec;
    fs::remove_all(g_work, ec);
    g_data = g_work / "opentmf-data" / "plugins" / "data" / "legacy-randomizer";
    g_gameDir = g_work / "opentmf-game";
    g_userDir = g_work / "opentmf-user";
    fs::create_directories(g_data);
    fs::create_directories(g_gameDir);
    fs::create_directories(g_userDir);
    fs::create_directories(g_work / "shots");
    auto fwd = [](const fs::path& p) {
        std::string s = fs::absolute(p).generic_string();
        if (!s.empty() && s.back() != '/') s += '/';
        return s;
    };
    g_dataFolder = fwd(g_data);
    g_gameFolder = fwd(g_gameDir);
    g_userFolder = fwd(g_userDir);
    g_installFolder = fwd(g_work / "tmnf-install");
}

static void startNet() { g_netThread = std::thread(netLoop); }
static void stopNet() {
    {
        std::lock_guard<std::mutex> l(g_netMu);
        g_netStop = true;
    }
    g_netCv.notify_all();
    if (g_netThread.joinable()) g_netThread.join();
}

static void commonInitChecks(const OtmfPluginInfo* pi) {
    check(pi != nullptr, "otmf_plugin_info returns a table");
    if (!pi) return;
    check(pi->size >= sizeof(OtmfPluginInfo), "info.size covers the struct");
    check(pi->abi == OTMF_ABI, "info.abi = 1");
    check(std::string(pi->id) == "legacy-randomizer", "info.id = legacy-randomizer");
    check(std::string(pi->version) == "0.4.2", std::string("info.version = 0.4.2 (plugin.json), is ") + pi->version);
    const uint32_t want = OTMF_CAP_MENU | OTMF_CAP_OVERLAY | OTMF_CAP_GAME_EVENTS | OTMF_CAP_GAME_CONTROL | OTMF_CAP_NETWORK;
    check((pi->caps & want) == want, "caps: menu, overlay, game events, game control, network");
    check((pi->caps & ~want) == 0, "no capability the plugin does not need (no shader, no frame, no device)");
}

static void commonEndChecks() {
    check(!g_badHandle, "every call carried the plugin handle");
    check(!g_disabled, "the plugin never called disable_self" + (g_disabled ? " (" + g_disableReason + ")" : std::string()));
    check(!logHas("stopped:"), "no 'stopped:' (exception guard) line in the log");
    {
        std::lock_guard<std::mutex> l(g_logMu);
        int errors = 0;
        for (const std::string& s : g_log)
            if (s.compare(0, 2, "3 ") == 0) { ++errors; info("error log: " + s); }
        check(errors == 0, "no error-level log line");
    }
    check(g_texMade == g_texReleased, "textures: " + std::to_string(g_texMade) + " made, " + std::to_string(g_texReleased) + " released");
    check(g_notAllowed == 0, "no request to a host outside plugin.json's list");
}

// ------------------------------------------------------------------ mode 1: the shipped DLL

#ifndef LR_TEST_EMBEDDED
static int runDll(const std::string& dll) {
    std::printf("== DLL smoke test: %s\n", dll.c_str());
#ifdef _WIN32
    HMODULE mod = LoadLibraryExW(fs::absolute(fs::u8path(dll)).c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    check(mod != nullptr, "LoadLibraryExW");
    auto sym = [&](const char* n) { return reinterpret_cast<void*>(GetProcAddress(mod, n)); };
#else
    void* mod = dlopen(fs::absolute(fs::u8path(dll)).string().c_str(), RTLD_NOW | RTLD_LOCAL);
    check(mod != nullptr, std::string("dlopen") + (mod ? "" : std::string(": ") + dlerror()));
    auto sym = [&](const char* n) { return dlsym(mod, n); };
#endif
    if (!mod) return 1;
    auto infoFn = reinterpret_cast<OtmfPluginInfoFn>(sym(OTMF_EXPORT_INFO));
    auto initFn = reinterpret_cast<OtmfPluginInitFn>(sym(OTMF_EXPORT_INIT));
    check(infoFn && initFn, "exports otmf_plugin_info and otmf_plugin_init");
    check(sym("HorizonPlugin_Info") == nullptr, "no HorizonPlugin_* export (one build per host)");
    if (!infoFn || !initFn) return 1;
    commonInitChecks(infoFn());

    setupFolders();
    loadFixtures();
    setupImGui();
    fillTables(g_font, g_font, g_font, false);
    g_settings["advance_delay_s"] = "0";
    startNet();
    OtmfHostApi api = makeApi();
    std::memset(&g_cb, 0, sizeof g_cb);
    g_cb.size = sizeof g_cb;
    const int32_t rc = initFn(&api, &g_cb);
    check(rc == 0, "otmf_plugin_init returns 0, got " + std::to_string(rc));
    if (rc != 0) return 1;
    check(g_cb.size >= offsetof(OtmfPluginCallbacks, draw_overlay) + sizeof(void*), "callback table filled (size " + std::to_string(g_cb.size) + ")");
    check(g_cb.draw_menu && g_cb.draw_overlay && g_cb.on_event && g_cb.shutdown && g_cb.set_enabled, "callbacks: draw_menu, draw_overlay, on_event, shutdown, set_enabled");
    check(g_hkCount == 4, "4 hotkeys registered (skip, gold-skip, toggle-hud, next-map)");
    check((g_subscribed & OTMF_EVENT_BIT(OTMF_EVENT_FINISH)) && (g_subscribed & OTMF_EVENT_BIT(OTMF_EVENT_RACE_END)) &&
              (g_subscribed & OTMF_EVENT_BIT(OTMF_EVENT_MAP_LOADED)),
          "subscribed to map loaded, finish and race end");
    // the cheated-map list is fetched in the background at startup (docs.google.com, checked at the end)

    // drawing: the menu page and the HUD overlay, several window sizes (the page lays itself out by its width)
    frames(60);
    check(g_menuDrawn >= 60 && g_overlayDrawn >= 60, "60 frames drawn (menu and overlay)");
    check(g_maxVtx > 1000, "the window has geometry: " + std::to_string(g_maxVtx) + " vertices");
    g_winW = 1280; g_winH = 720;
    frame("dll-menu-1280x720");
    g_winW = 900; g_winH = 640;
    frames(5);
    frame("dll-menu-900x640");
    g_winW = 640; g_winH = 520;
    frames(5);
    frame("dll-menu-640x520");
    g_winW = 1280; g_winH = 720;
    check(g_texMade >= 1, "the plugin makes its textures through create_texture_rgba (site logo): " + std::to_string(g_texMade));

    // events the plugin must survive without a run: all of them, and a table that stops after 'type'
    for (uint32_t t = 1; t <= 10; ++t) post(t, t % 2 ? 910001 : 0, 12345, 0);
    frames(3);
    OtmfEvent shortEv;
    std::memset(&shortEv, 0, sizeof shortEv);
    shortEv.size = static_cast<uint32_t>(offsetof(OtmfEvent, type) + sizeof(shortEv.type));
    shortEv.type = OTMF_EVENT_FINISH;
    g_cb.on_event(&shortEv);
    shortEv.size = 4;
    g_cb.on_event(&shortEv);
    g_cb.on_event(nullptr);
    check(true, "on_event with full, short and NULL events did not crash");
    g_cb.set_enabled(0);
    g_cb.set_enabled(1);
    frames(5);
    // layout mode / menu closed
    g_menuOpen = false;
    frames(5);
    g_menuOpen = true;
    check(calls("return_to_menu") == 0 && calls("play_map_file") == 0, "nothing was loaded or left without a run");

    const auto t0 = Clock::now();
    g_cb.shutdown();
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    check(ms < 3000, "shutdown took " + std::to_string(static_cast<int>(ms)) + " ms");
    stopNet();
#ifdef _WIN32
    check(FreeLibrary(mod) != 0, "FreeLibrary after shutdown");
#else
    check(dlclose(mod) == 0, "dlclose after shutdown");
#endif
    commonEndChecks();
    return 0;
}
#endif

// ------------------------------------------------------------------ mode 2: a whole run with fake data

#ifdef LR_TEST_EMBEDDED
static int runEmbedded() {
    std::printf("== embedded run test (host_opentmf.cpp compiled in)%s\n", g_united ? ", United" : "");
    commonInitChecks(otmf_plugin_info());
    setupFolders();
    loadFixtures();
    setupImGui();
    fillTables(g_font, g_font, g_font, false);
    g_settings["advance_delay_s"] = "0";   // no wait on the end screen: the test is not about the delay
    g_settings["rmc_minutes"] = "30";
    g_settings["replay_autosave"] = "1";
    startNet();
    OtmfHostApi api = makeApi();
    std::memset(&g_cb, 0, sizeof g_cb);
    g_cb.size = sizeof g_cb;
    check(otmf_plugin_init(&api, &g_cb) == 0, "otmf_plugin_init");
    check(g_plugin != nullptr, "plugin object exists");
    check(g_host->game() == (g_united ? lr::HostGame::Tmuf : lr::HostGame::Tmnf),
          std::string("game() is ") + (g_united ? "TMUF (variant United)" : "TMNF (variant Nations)"));
    check(g_host->dataFolder() == g_dataFolder, "dataFolder() is the host's, with '/' and a trailing slash");
    check(g_host->ownAutosaveFolder() == g_dataFolder.substr(0, g_dataFolder.find("plugins/data/")) + "replays/Autosaves/",
          "OpenTMF's own autosaves are known: " + g_host->ownAutosaveFolder());
    check(g_host->canSaveReplay() == !g_oldHost, std::string("canSaveReplay() follows the host's save_replay: ") + (g_oldHost ? "off (old host)" : "on"));
    check(g_host->raceStartWaitMs() >= 8000, "the plugin waits at least 8 s for RACE_START");
    {
        // OtmfGameInfo.environments (bit 0 Stadium, 1 Island, 2 Bay, 3 Coast, 4 Desert, 5 Rally, 6 Snow) -> TMX ids (bit id-1)
        static const int kTmxId[7] = {7, 4, 6, 5, 2, 3, 1};
        const uint32_t field = (g_oldHost || g_envMask == -1) ? 0u : g_game.environments;
        int expect = 0;
        for (int i = 0; i < 7; ++i)
            if (field & (1u << i)) expect |= 1 << (kTmxId[i] - 1);
        check(g_host->availableEnvironments() == expect,
              "availableEnvironments() " + std::to_string(g_host->availableEnvironments()) + " = TMX bits of the host's field " + std::to_string(field));
        check(g_plugin->settings().hostEnvMask == expect, "the settings know the installed environments");
        const int* ids = nullptr;
        const int n = lr::sourceEnvironments(lr::sourceSites(g_plugin->settings(), g_host->game()), g_host->game(), &ids, g_plugin->settings().hostEnvMask);
        bool onlyInstalled = n > 0;
        for (int i = 0; i < n; ++i)
            if (expect && !(expect & (1 << (ids[i] - 1)))) onlyInstalled = false;
        check(onlyInstalled, "the environment chips offer only installed environments (" + std::to_string(n) + ")");
    }
    check(g_host->hostName() == "OpenTMF" && g_host->cheatedListDownload(), "host texts: OpenTMF, cheated-list download on");

    // 1. idle: draw the page
    frames(30);
    g_winW = 1280; g_winH = 720;
    frame("run-0-menu");

    // 2. Start (the button calls exactly this)
    std::string why;
    const bool started = g_plugin->run().start(&why);
    check(started, "Start accepted" + (started ? std::string() : ": " + why));
    if (!started) return 1;

    // 3. map 1 is picked, downloaded and loaded with play_map_file
    bool loaded = waitFor([] { return calls("play_map_file") >= 1; }, kHangMs);
    check(loaded, "play_map_file called for map 1");
    if (!loaded) return 1;
    check(g_played[0].state == OTMF_STATE_MAIN_MENU, "map 1 loaded from the main menu");
    check(fs::exists(fs::u8path(g_played[0].path)) && g_played[0].path.find(g_dataFolder) == 0,
          "map file is in the plugin's data folder: " + g_played[0].path);
    check(slurp(fs::u8path(g_played[0].path)) == slurp(g_fixtures / "gbx" / (std::to_string(g_played[0].id) + ".Challenge.Gbx")),
          "the downloaded file is byte for byte the fixture");

    // 3b. the countdown: the map is loaded, RACE_START is not there yet. The plugin waits (longer than the old 2 s fallback)
    //     and the run's clock stands still.
    //     Checked after every frame before RACE_START, so a slow machine cannot move the check past it.
    waitFor([] { return g_state == OTMF_STATE_SOLO_RACE; }, kHangMs);
    int countdownFrames = 0;
    bool stayedLoading = true, clockStood = true;
    const bool raceStarted = waitFor([&] {
        if (g_raceFrames >= 0) return true;
        ++countdownFrames;
        stayedLoading = stayedLoading && g_plugin->run().phase() == lr::Phase::Loading;
        clockStood = clockStood && g_plugin->run().session() && g_plugin->run().session()->elapsedMs() == 0;
        return false;
    }, kHangMs);
    check(raceStarted && countdownFrames > 0, "RACE_START came after a countdown (" + std::to_string(countdownFrames) + " frames)");
    check(stayedLoading, "phase Loading while the countdown runs (not started from MAP_LOADED)");
    check(!logHas("no RACE_START from the host"), "no 'no RACE_START' line during the countdown");
    check(clockStood, "the run's clock did not run in the countdown");

    // 4. race starts (MAP_LOADED, RACE_START), the HUD shows it
    waitFor([] { return g_raceFrames > 20; }, kHangMs);
    check(g_plugin->run().phase() == lr::Phase::Playing, "phase Playing after RACE_START");
    check(!logHas("no RACE_START from the host"), "no 'no RACE_START' line at all (RACE_START was waited for)");
    // thumbnails come on the media lane; give them a moment
    waitFor([] { std::lock_guard<std::mutex> l(g_netMu); for (const ReqRecord& r : g_reqs) if (r.lane == "media") return true; return false; }, kHangMs);
    frames(40);
    frame("run-1-race");
    {
        const MapMeta& m = g_maps[g_played[0].id];
        check(g_plugin->run().displayMap() && g_plugin->run().displayMap()->tmx.id == m.id, "HUD shows the map the host loaded");
    }

    // 5. finish under the author time -> goal -> end screen -> the plugin leaves by itself -> next map
    {
        const MapMeta& m = g_maps[g_played[0].id];
        finishMap(m.at - 7);
    }
    check(waitFor([] { return calls("play_map_file") >= 2; }, kHangMs), "after the goal: return_to_menu, then play_map_file for map 2");
    check(g_returnCalls >= 1, "return_to_menu called after the goal (" + std::to_string(g_returnCalls) + "x)");
    if (g_oldHost) {
        check(calls("save_replay") == 0, "an old host: save_replay is never called");
    } else {
        check(calls("save_replay") == 1, "save_replay was called once for the goal (" + std::to_string(calls("save_replay")) + "x)");
        check(g_saveBadState == 0, "save_replay only in END_RACE after a finished run");
        check(g_savedPaths.size() == 1 && fs::exists(fs::u8path(g_savedPaths[0])), "the host wrote the replay file");
        check(g_saveNames.size() == 1 && g_saveNames[0].compare(0, 17, "LegacyRandomizer_") == 0 &&
                  g_saveNames[0].find("_" + std::to_string(g_played[0].id) + "_") != std::string::npos,
              "replay name has no folder or extension: " + (g_saveNames.empty() ? std::string("-") : g_saveNames[0]));
        check(!logHas("replay save"), "no 'replay save' warning in the log");
    }
    check(g_played.size() >= 2 && g_played[1].id != g_played[0].id, "map 2 is another map");
    check(g_plugin->run().session() && g_plugin->run().session()->authorCount() == 1, "the session counts 1 author medal");

    // 6. map 2: skip with the hotkey (like the player's Ctrl+F9)
    waitFor([] { return g_raceFrames > 20; }, kHangMs);
    frames(10);
    frame("run-2-race2");
    pressHotkey("skip");
    check(waitFor([] { return calls("play_map_file") >= 3; }, kHangMs), "after the skip: map 3 is played");
    check(g_plugin->run().session() && g_plugin->run().session()->skipCount() >= 1, "the session counts the skip");

    // 7. map 3: a finish that is no goal (gold time under author goal), then the end screen results
    waitFor([] { return g_raceFrames > 20; }, kHangMs);
    {
        const MapMeta& m = g_maps[g_played[2].id];
        post(OTMF_EVENT_FINISH, g_currentId, m.gold);  // gold, not author: no goal, the run goes on playing the map
        frames(20);
        check(g_plugin->run().phase() == lr::Phase::Playing, "a gold finish under goal Author keeps playing the map");
    }
    // goal now
    {
        const MapMeta& m = g_maps[g_played[2].id];
        finishMap(m.at - 3);
    }
    check(waitFor([] { return calls("play_map_file") >= 4; }, kHangMs), "map 4 after the second goal");
    waitFor([] { return g_raceFrames > 10; }, kHangMs);
    frames(20);

    // 8. Stop during map 4
    g_plugin->run().stop();
    frames(30);
    frame("run-3-results");
    check(g_plugin->run().phase() == lr::Phase::Over, "phase Over after Stop");
    // a small thread writes the run file (run-*.json.tmp, then a rename): look once the plugin reports it
    check(waitFor([] { return logHas("run saved"); }, kHangMs), "the plugin reports the saved run");
    {
        std::vector<std::string> runs;
        std::error_code ec;
        for (auto& e : fs::directory_iterator(g_data / "runs", ec))
            if (e.path().filename().string().compare(0, 4, "run-") == 0) runs.push_back(e.path().filename().string());
        check(runs.size() == 1, "the run was saved as a JSON file in <data>/runs (" + std::to_string(runs.size()) + " files)");
        if (!runs.empty()) {
            const std::string js = slurp(g_data / "runs" / runs[0]);
            check(js.find("tmnf.exchange") != std::string::npos || g_united, "run file names the TMX site");
            check(js.find("Test Loop") != std::string::npos || js.find("Long Jump") != std::string::npos, "run file lists played maps");
        }
    }

    // 9. a run with a gap: TMX answers we did not ask for are never made up
    // 10. shut down while idle
    const auto t0 = Clock::now();
    g_cb.shutdown();
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    check(ms < 3000, "shutdown took " + std::to_string(static_cast<int>(ms)) + " ms");
    stopNet();

    // checks over everything the host served
    {
        std::lock_guard<std::mutex> l(g_netMu);
        int api2 = 0, media = 0, random = 0, tracks = 0, gbx = 0, shot = 0, sheet = 0, other = 0;
        std::map<std::string, double> lastApiStart;  // per host, like the host's lane
        double minGap = 1e9;
        std::set<std::string> hosts;
        for (const ReqRecord& r : g_reqs) {
            hosts.insert(r.host);
            if (r.lane == "api") {
                ++api2;
                if (lastApiStart.count(r.host)) minGap = std::min(minGap, r.startMs - lastApiStart[r.host]);
                lastApiStart[r.host] = r.startMs;
            } else {
                ++media;
            }
            if (r.url.find("/trackrandom") != std::string::npos) { ++random; check(r.method == "HEAD", "/trackrandom is a HEAD request (Location only)"); }
            else if (r.url.find("/api/tracks") != std::string::npos) ++tracks;
            else if (r.url.find("/trackgbx/") != std::string::npos) ++gbx;
            else if (r.url.find("/image/") != std::string::npos) ++shot;
            else if (r.host == "docs.google.com") ++sheet;
            else ++other;
        }
        info(std::to_string(g_reqs.size()) + " requests: " + std::to_string(random) + " trackrandom, " + std::to_string(tracks) + " api/tracks, " +
             std::to_string(gbx) + " trackgbx, " + std::to_string(shot) + " screenshots");
        check(other == 0, "no request outside /trackrandom, /api/tracks, /trackgbx, /trackshow image and the cheated-map sheet");
        check(sheet >= 1 && g_sheetNoFollow == 0, "the cheated-map sheet was fetched with FOLLOW_REDIRECTS (" + std::to_string(sheet) + " tabs)");
        check(random >= 4 && tracks >= 4 && gbx >= 4, "at least 4 maps went through random pick, info and download");
        check(shot >= 1 && media == shot, "screenshots only on the media lane");
        check(g_apiInFlightMax <= 2, "at most 2 API requests were open at once (the fetcher is sequential): " + std::to_string(g_apiInFlightMax));
        check(minGap >= g_gapMs * 0.8, "API requests started at least " + std::to_string(g_gapMs) + " ms apart (host lane), min " + std::to_string(static_cast<int>(minGap)));
        {
            // only installed environments are asked for (TMX query value = id - 1), and with a restricted United install always
            static const int kTmxId[7] = {7, 4, 6, 5, 2, 3, 1};
            const uint32_t field = (g_oldHost || g_envMask == -1) ? 0u : g_game.environments;
            std::set<int> allowed;
            for (int i = 0; i < 7; ++i)
                if (field & (1u << i)) allowed.insert(kTmxId[i] - 1);
            const bool restricted = g_united && field != 0 && field != 0x7Fu;
            int withEnv = 0, withoutEnv = 0, outside = 0;
            for (const ReqRecord& r : g_reqs) {
                if (r.url.find("/trackrandom") == std::string::npos) continue;
                const size_t p = r.url.find("environment=");
                if (p == std::string::npos) { ++withoutEnv; continue; }
                ++withEnv;
                const int v = std::atoi(r.url.c_str() + p + 12);
                if (!allowed.empty() && !allowed.count(v)) ++outside;
            }
            check(outside == 0, "no random pick asked for an environment the install lacks (" + std::to_string(withEnv) + " with environment)");
            if (restricted) check(withoutEnv == 0, "with a restricted install every random pick names an environment");
        }
        const std::string expect = g_united ? "tmuf.exchange" : "tmnf.exchange";
        hosts.erase("docs.google.com");  // the cheated-map sheet, checked above
        check(hosts.size() == 1 && *hosts.begin() == expect, "only " + expect + " was asked (the game's own site), got " + (hosts.empty() ? "none" : *hosts.begin()));
        for (const ReqRecord& r : g_reqs) {
            if (r.url.find("/trackrandom") == std::string::npos) continue;
            check(r.url.find("primarytype=0") != std::string::npos, "random pick asks for Race maps only");
            break;
        }
    }
    check(g_texMade >= 6, "textures: 5 logos + map thumbnail(s), made " + std::to_string(g_texMade));
    commonEndChecks();
    return 0;
}

// ------------------------------------------------------------------ mode 3: one awkward situation per process (--case)

static void caseBegin(const std::function<void()>& beforeInit = nullptr) {
    setupFolders();
    loadFixtures();
    setupImGui();
    fillTables(g_font, g_font, g_font, false);
    g_settings["advance_delay_s"] = "0";
    g_settings["cheated_list"] = "0";  // the cases count TMX requests
    if (beforeInit) beforeInit();
    startNet();
    static OtmfHostApi api;
    api = makeApi();
    std::memset(&g_cb, 0, sizeof g_cb);
    g_cb.size = sizeof g_cb;
    check(otmf_plugin_init(&api, &g_cb) == 0, "otmf_plugin_init");
}

static double msOf(const std::function<void()>& f) {
    const auto t0 = Clock::now();
    f();
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

static void caseEnd() {
    const double ms = msOf([] { g_cb.shutdown(); });
    check(ms < 1500, "shutdown took " + std::to_string(static_cast<int>(ms)) + " ms");
    stopNet();
    commonEndChecks();
}

static bool startRun() {
    std::string why;
    const bool ok = g_plugin->run().start(&why);
    check(ok, "Start accepted" + (ok ? std::string() : ": " + why));
    return ok;
}

static bool playing(int nthMap) {
    return waitFor([nthMap] { return calls("play_map_file") >= nthMap && g_raceFrames > 3 && g_plugin->run().phase() == lr::Phase::Playing; }, kHangMs);
}

static size_t requestCount() {
    std::lock_guard<std::mutex> l(g_netMu);
    return g_reqs.size();
}

// TMX answers 429, then an empty body, then an empty map file: the run says so, backs off and goes on by itself.
static void caseFaults() {
    static int random = 0, info = 0, gbx = 0;  // network thread only
    g_fault = [](const HttpJob& j, int& status, std::string& body) {
        body.clear();
        status = 200;
        if (j.path.compare(0, 12, "/trackrandom") == 0 && ++random <= 2) { status = 429; return true; }
        if (j.path.compare(0, 11, "/api/tracks") == 0 && ++info <= 1) return true;
        if (j.path.compare(0, 10, "/trackgbx/") == 0 && ++gbx <= 1) return true;
        return false;
    };
    caseBegin();
    if (!startRun()) return;
    check(waitFor([] { return g_plugin->run().fetchFailing(); }, kHangMs), "the failed fetch is shown");
    check(g_plugin->run().fetchStatus().find("429") != std::string::npos, "the status names HTTP 429: " + g_plugin->run().fetchStatus());
    check(playing(1), "the run goes on by itself once TMX answers");
    check(logHas("not a GBX (0 bytes)"), "an empty map file is refused, not loaded");
    caseEnd();
}

// No network at all: the run waits and says why; Stop, a new Start and shutdown do not block the game.
static void caseOffline() {
    g_fault = [](const HttpJob&, int& status, std::string&) { status = OTMF_HTTP_ERR_NETWORK; return true; };
    caseBegin();
    if (!startRun()) return;
    check(waitFor([] { return g_plugin->run().fetchFailing(); }, kHangMs), "the failed fetch is shown");
    check(g_plugin->run().fetchStatus().find("network error") != std::string::npos, "the status names the reason: " + g_plugin->run().fetchStatus());
    check(msOf([] { g_plugin->run().stop(); }) < 500, "Stop returns at once");
    check(g_plugin->run().phase() == lr::Phase::Over, "phase Over after Stop");
    frames(5);
    if (!startRun()) return;
    frames(5);
    caseEnd();
}

// play_map_file answers NOT_SUPPORTED for a map whose environment is not installed (PLUGIN-API 6.12a): that map is skipped.
static void caseMissingEnvironment() {
    g_refusePlays = 1;
    caseBegin();
    if (!startRun()) return;
    check(playing(2), "the next map is played after one the install cannot load");
    check(g_plugin->run().active(), "the run goes on");
    check(g_refusedId != 0 && !g_played.empty() && g_played[0].id != g_refusedId, "the refused map is not tried again");
    caseEnd();
}

// Switched off in the frame in which a game-thread call was queued: OpenTMF drops the tasks of a paused plugin.
static void caseToggle() {
    caseBegin();
    if (!startRun()) return;
    const bool queued = waitFor([] { std::lock_guard<std::mutex> l(g_mainQMu); return !g_mainQ.empty(); }, kHangMs);
    check(queued && calls("play_map_file") == 0, "a call is queued, the map not loaded yet");
    hostSetEnabled(false);
    check(g_plugin->run().phase() == lr::Phase::Over, "switching off ends the run");
    frames(10);
    check(calls("play_map_file") == 0, "the paused plugin loads nothing");
    hostSetEnabled(true);
    frames(5);
    if (!startRun()) return;
    check(playing(1), "a new run plays after switching the plugin on again");
    caseEnd();
}

// The player starts another map without passing the menu (result screen -> next map): no MENU_ENTERED in between.
static void caseManualMap() {
    caseBegin();
    if (!startRun() || !playing(1)) { check(false, "map 1 is played"); return; }
    const long long mine = g_played[0].id;
    const long long other = mine == 910006 ? 910005 : 910006;
    hostLoadsMap(other);
    waitFor([] { return g_raceFrames > 3; }, kHangMs);
    check(g_currentId == other, "the other map runs");
    check(g_plugin->run().leftMap(), "the run knows its map was left, so the HUD offers Resume");
    const int clock = g_plugin->run().session()->elapsedMs();
    finishMap(1000);
    frames(20);
    check(g_plugin->run().session()->elapsedMs() == clock, "the run's clock stands on another map");
    check(g_plugin->run().session()->authorCount() == 0, "a finish on another map does not count");
    g_plugin->run().resume();
    check(waitFor([&] { return g_currentId == mine && g_raceFrames > 3; }, kHangMs), "Resume leaves the other map and loads the run's map");
    frames(5);
    check(!g_plugin->run().leftMap() && g_plugin->run().session()->elapsedMs() > clock, "the clock runs again");
    // the ordinary way out: through the menu
    hReturnToMenu(kHandle);
    frames(5);
    check(g_plugin->run().leftMap(), "left to the menu: Resume is offered");
    g_plugin->run().resume();
    check(waitFor([&] { return g_state == OTMF_STATE_SOLO_RACE && g_raceFrames > 3 && !g_plugin->run().leftMap(); }, kHangMs), "Resume from the menu");
    caseEnd();
}

// Unloaded while requests hang in a slow network: shutdown must not wait for them (the game would freeze on exit).
static void caseUnload() {
    caseBegin();
    g_hold = true;
    std::thread release([] {  // so that a plugin that does wait fails the check instead of hanging the test
        for (int i = 0; i < 800 && g_hold; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        g_hold = false;
    });
    lr::PlayAgain again;  // "Play" in the history: its own worker, next to the run's
    again.request(lr::Site::TMNF, 910001, g_dataFolder + "maps/again/");
    check(waitFor([] { return g_held.load(); }, kHangMs), "a download hangs in the network");
    const double ms = msOf([&] { again.stop(); });
    check(ms < 1500, "stopping a hanging Play download took " + std::to_string(static_cast<int>(ms)) + " ms");
    startRun();
    g_held = false;
    check(waitFor([] { return g_held.load(); }, kHangMs), "the run's request hangs in the network");
    caseEnd();
    g_hold = false;
    release.join();
}

// "Skip finished maps" reads the Autosaves folder: a file name that is not valid Unicode must not end the game.
static void caseBadFileName() {
    caseBegin([] {
        g_settings["exclude_finished"] = "1";
        const fs::path dir = g_userDir / "Tracks" / "Replays" / "Autosaves";
        fs::create_directories(dir);
        std::ofstream(dir / "normal.Replay.Gbx", std::ios::binary) << "GBX";
#ifdef _WIN32
        const std::wstring bad = dir.wstring() + L"\\bad" + std::wstring(1, static_cast<wchar_t>(0xD800)) + L".Replay.Gbx";
        const HANDLE h = CreateFileW(bad.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(h != INVALID_HANDLE_VALUE, "a replay with a lone surrogate in its name exists");
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
#else
        std::ofstream(dir / "bad\xff.Replay.Gbx", std::ios::binary) << "GBX";
#endif
    });
    if (!startRun()) return;
    check(playing(1), "the run plays");
    check(logHas("autosaves: 2 replays"), "both replays were looked at");
    caseEnd();
}

// After an exception in a callback the host calls the plugin no more (and never its shutdown): no worker may go on asking TMX.
static void caseFailed() {
    g_fault = [](const HttpJob&, int& status, std::string&) { status = OTMF_HTTP_ERR_NETWORK; return true; };
    caseBegin();
    if (!startRun()) return;
    check(waitFor([] { return g_plugin->run().fetchFailing(); }, kHangMs), "the fetcher is in its back-off");
    fail("test", "made up");
    check(g_disabled, "the plugin disabled itself");
    const size_t before = requestCount();
    std::this_thread::sleep_for(std::chrono::milliseconds(3000));  // the back-off is 2 s: a live worker asks again within that
    check(requestCount() == before, "no request after the failure");
    g_disabled = false;  // expected here
    {
        std::lock_guard<std::mutex> l(g_logMu);
        g_log.clear();
    }
    caseEnd();
}

// Hot seat / split screen: actions_allowed is 0, the run waits; the menu later lets it go on.
static void casePaused() {
    caseBegin();
    if (!startRun()) return;
    g_actionsAllowed = false;
    waitFor([] { return g_plugin->run().fetcher().hasReady(); }, kHangMs);
    frames(50);
    check(calls("play_map_file") == 0, "nothing is loaded while the host allows no actions");
    check(g_plugin->run().notice().find("Paused") != std::string::npos, "the HUD says so: " + g_plugin->run().notice());
    g_actionsAllowed = true;
    check(playing(1), "the run goes on afterwards");
    caseEnd();
}

// Survival: a skip that costs more than the time left ends the run, which is saved; a run cut off by a crash is recovered.
static void caseSurvival() {
    caseBegin([] {
        g_settings["mode"] = "rms";
        g_settings["free_skips"] = "0";
        g_settings["rms_start_minutes"] = "2";
        g_settings["rms_skip_penalty_s"] = "3600";
        lr::RunRecord r;
        r.site = "tmnf.exchange";
        r.mode = "rmc";
        r.maps.resize(1);
        r.maps[0].tmxId = 910001;
        fs::create_directories(g_data / "runs");
        std::ofstream(g_data / "runs" / "_inprogress.json", std::ios::binary) << lr::runToJson(r);
    });
    check(g_plugin->history().runs().size() == 1 && g_plugin->history().runs()[0].endedBy == "interrupted", "the cut-off run was recovered");
    check(!fs::exists(g_data / "runs" / "_inprogress.json"), "its checkpoint is gone");
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));  // run files are named by the second
    if (!startRun() || !playing(1)) { check(false, "map 1 is played"); return; }
    check(g_played[0].id != 910001, "a map of the recovered run is not picked again");
    pressHotkey("skip");
    frames(20);
    check(g_plugin->run().phase() == lr::Phase::Over, "the penalty ends the run");
    check(g_plugin->run().lastRun().endedBy == "timer" && g_plugin->run().lastRun().maps.size() == 1, "ended by the timer, one map");
    waitFor([] { return logHas("run saved"); }, kHangMs);
    check(fs::exists(fs::u8path(g_plugin->run().lastRunPath())), "the run file is written");
    caseEnd();
}

// "TMX name or ID": the maps that player has a replay on are left out, here all but one, over two pages of replays.
static void tmxPlayer(const char* text, bool byName) {
    static std::atomic<int> users{0}, replays{0};
    users = replays = 0;
    g_fault = [](const HttpJob& j, int& status, std::string& body) {
        if (j.path.compare(0, 10, "/api/users") == 0) {
            ++users;
            body = "{\"More\":false,\"Results\":[{\"UserId\":76,\"Name\":\"Fixture2\"},{\"UserId\":77,\"Name\":\"Fixture\"}]}";
        } else if (j.path.compare(0, 12, "/api/replays") == 0) {
            ++replays;
            if (j.path.find("userid=77&") == std::string::npos) body = "{\"More\":false,\"Results\":[]}";
            else if (j.path.find("&after=") == std::string::npos)
                body = "{\"More\":true,\"Results\":[{\"ReplayId\":9,\"Track\":{\"TrackId\":910001}},{\"ReplayId\":8,\"Track\":{\"TrackId\":910002}},"
                       "{\"ReplayId\":7,\"Track\":{\"TrackId\":910003}}]}";
            else
                body = "{\"More\":false,\"Results\":[{\"ReplayId\":6,\"Track\":{\"TrackId\":910004}},{\"ReplayId\":5,\"Track\":{\"TrackId\":910006}}]}";
        } else if (j.path.compare(0, 11, "/api/tracks") == 0 && j.path.find("?id=") == std::string::npos && j.path.find("&id=") == std::string::npos) {
            body = "{\"More\":false,\"Results\":[";
            for (int i = 1; i <= 6; ++i) body += (i > 1 ? ",{\"TrackId\":91000" : "{\"TrackId\":91000") + std::to_string(i) + "}";
            body += "]}";
        } else {
            return false;
        }
        status = 200;
        return true;
    };
    caseBegin([&] { g_settings["tmx_name"] = text; });
    if (!startRun() || !playing(1)) { check(false, "a map is played: " + g_plugin->run().fetchStatus()); return; }
    check(g_played[0].id == 910005, "the one map without a replay of that player: " + std::to_string(g_played[0].id));
    check(replays == 2, "both pages of replays were read");
    check(users == (byName ? 1 : 0), byName ? "the name was looked up once" : "an ID needs no look-up");
    check(logHas("5 maps with a replay of yours are skipped"), "the log says how many");
    caseEnd();
}
static void caseTmxName() { tmxPlayer("fixture", true); }
static void caseTmxId() { tmxPlayer("77", false); }

static int runCase(const std::string& name) {
    static const std::map<std::string, void (*)()> kCases = {
        {"faults", caseFaults},       {"offline", caseOffline},   {"missing-environment", caseMissingEnvironment},
        {"toggle", caseToggle},       {"manual-map", caseManualMap}, {"unload", caseUnload},
        {"bad-file-name", caseBadFileName}, {"failed", caseFailed}, {"paused", casePaused}, {"survival", caseSurvival},
        {"tmx-name", caseTmxName}, {"tmx-id", caseTmxId},
    };
    const auto it = kCases.find(name);
    if (it == kCases.end()) {
        std::printf("unknown case %s, there are:", name.c_str());
        for (const auto& kv : kCases) std::printf(" %s", kv.first.c_str());
        std::printf("\n");
        return 2;
    }
    std::printf("== case %s\n", name.c_str());
    it->second();
    return 0;
}
#endif

// ------------------------------------------------------------------ main

// An exception nobody catches must say what it was: abort() alone leaves an empty log behind. (With MSVC the handler is per
// thread: one thrown on a worker thread still ends the process without a word, exit code 0xC0000409.)
static void onTerminate() {
    try {
        if (std::current_exception()) std::rethrow_exception(std::current_exception());
        std::printf("  [FAIL] std::terminate without an exception\n");
    } catch (const std::exception& ex) {
        std::printf("  [FAIL] uncaught exception: %s\n", ex.what());
    } catch (...) {
        std::printf("  [FAIL] uncaught exception of an unknown type\n");
    }
    std::fflush(stdout);
    std::_Exit(3);
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // nothing is lost when the process dies
    std::set_terminate(onTerminate);
    std::string dll;
    bool embedded = false;
    std::string caseName;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--plugin" && i + 1 < argc) dll = argv[++i];
        else if (a == "--embedded") embedded = true;
        else if (a == "--case" && i + 1 < argc) { caseName = argv[++i]; embedded = true; }
        else if (a == "--fixtures" && i + 1 < argc) g_fixtures = fs::absolute(fs::u8path(argv[++i]));
        else if (a == "--work" && i + 1 < argc) g_work = fs::absolute(fs::u8path(argv[++i]));
        else if (a == "--gap-ms" && i + 1 < argc) g_gapMs = std::atoi(argv[++i]);
        else if (a == "--united") g_united = true;
        else if (a == "--envs" && i + 1 < argc) g_envMask = static_cast<int>(std::strtol(argv[++i], nullptr, 0));
        else if (a == "--old-host") g_oldHost = true;
        else if (a == "--countdown-ms" && i + 1 < argc) g_countdownMs = std::atoi(argv[++i]);
    }
    if (g_fixtures.empty() || g_work.empty() || (dll.empty() && !embedded)) {
        std::printf("usage: otmf_test_host --fixtures <dir> --work <dir> (--plugin <dll> | --embedded | --case <name>) [--united] [--gap-ms N]\n");
        return 2;
    }
    int rc = 2;
#ifdef LR_TEST_EMBEDDED
    if (embedded) rc = caseName.empty() ? runEmbedded() : runCase(caseName);
#else
    if (!dll.empty()) rc = runDll(dll);
#endif
    std::printf("\n%d checks passed, %d failed\n", g_pass.load(), g_fail.load());
    return rc != 0 || g_fail.load() ? 1 : 0;
}
