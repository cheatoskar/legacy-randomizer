// The OpenTMF host for the randomizer: implements lr::Host on top of OtmfHostApi (third_party/opentmf, ABI 1 minor 0,
// DRAFT revision 2) and exports otmf_plugin_info / otmf_plugin_init. Next to host_horizon.cpp: same plugin code, another
// seam; the Horizon build does not contain this file and the OpenTMF build does not contain host_horizon.cpp.
//
// What differs from Horizon:
//  - TMX requests go through the host's http_request (https only, host names from plugin.json "network.hosts", one
//    request at a time and at least 1 s apart for all TMX sites, screenshots on the media lane). lr::setHttpTransport.
//  - Maps are loaded with play_map_file from a file in the plugin's data folder (same call as Horizon).
//  - Paths are UTF-8 with '/', no D3D9, no Competition Patch, textures come from create_texture_rgba.
//  - The game is OpenTMF: game_info.variant says Nations (TMNF-X) or United (TMUF-X).
#include "opentmf_plugin.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "imgui.h"
#include "opentmf_imgui.h"
#include "plugin.h"
#include "../core/tmx.h"

namespace {

const OtmfHostApi* g_api = nullptr;
OtmfPluginHandle g_self = nullptr;
std::atomic<bool> g_dead{false};  // an exception was caught: the plugin gets no more calls

// true when the host's table is large enough to contain `field` and the entry is set
#define HOST_HAS(field) (g_api && OTMF_HAS(OtmfHostApi, g_api, field) && g_api->field)

ImVec4 col(const OtmfColor& c) { return ImVec4(c.r, c.g, c.b, c.a); }
const char* s(const char* p) { return p ? p : ""; }

void runTrampoline(void* user) {
    std::unique_ptr<std::function<void()>> fn(static_cast<std::function<void()>*>(user));
    if (g_dead || !*fn) return;
    try {
        (*fn)();
    } catch (...) {
    }
}

void hotkeyTrampoline(void* user) {
    auto* fn = static_cast<std::function<void()>*>(user);
    if (g_dead || !*fn) return;
    try {
        (*fn)();
    } catch (...) {
    }
}

lr::HostResult resultOf(OtmfResult r) {
    switch (r) {
    case OTMF_OK:
    case OTMF_OK_GHOST_AT_RESTART: return lr::HostResult::Ok;
    case OTMF_ERR_NOT_SUPPORTED: return lr::HostResult::NotSupported;
    case OTMF_ERR_WRONG_STATE: return lr::HostResult::WrongState;
    case OTMF_ERR_BLOCKED_ONLINE: return lr::HostResult::BlockedOnline;
    case OTMF_ERR_INVALID_ARG: return lr::HostResult::InvalidArg;
    case OTMF_ERR_BUSY: return lr::HostResult::Busy;
    default: return lr::HostResult::Failed;  // FAILED, WRONG_MAP, PERMISSION, WRONG_THREAD
    }
}

// ------------------------------------------------------------------ HTTP through the host

struct HttpWait {
    std::mutex mu;
    std::condition_variable cv;
    bool done = false;
    int status = 0;
    std::string location, body;
    uint64_t id = 0;
    bool haveId = false;
};

std::string headerValue(const OtmfHttpResponse* r, const char* lowerName) {
    if (!OTMF_HAS(OtmfHttpResponse, r, header_count) || !r->headers) return std::string();
    for (uint32_t i = 0; i < r->header_count; ++i) {
        const OtmfHttpHeader& h = r->headers[i];
        if (!h.name || !h.value) continue;
        std::string n = h.name;
        for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (n == lowerName) return h.value;
    }
    return std::string();
}

void httpDone(void* user, const OtmfHttpResponse* r) {
    std::unique_ptr<std::shared_ptr<HttpWait>> w(static_cast<std::shared_ptr<HttpWait>*>(user));
    std::lock_guard<std::mutex> l((*w)->mu);
    HttpWait& st = **w;
    if (r) {
        st.status = r->status;
        st.location = headerValue(r, "location");
        if (r->body && r->body_len) st.body.assign(static_cast<const char*>(r->body), r->body_len);
    } else {
        st.status = OTMF_HTTP_ERR_NETWORK;
    }
    st.done = true;
    st.cv.notify_all();
}

const char* httpErrorText(int code) {
    switch (code) {
    case OTMF_HTTP_ERR_NETWORK: return "network error";
    case OTMF_HTTP_ERR_TIMEOUT: return "request timed out";
    case OTMF_HTTP_ERR_TOO_LARGE: return "answer too large";
    case OTMF_HTTP_ERR_CANCELLED: return "cancelled";
    case OTMF_HTTP_ERR_NOT_ALLOWED: return "host not allowed (or network switched off for this plugin)";
    case OTMF_HTTP_ERR_TLS: return "TLS error";
    default: return "request failed";
    }
}

// lr::HttpTransport: one request, blocks the calling worker thread until the host has answered.
void hostHttp(const std::string& verb, const std::string& url, int timeoutMs, const std::shared_ptr<lr::HttpCancel>& cancel,
              lr::HttpWireReply& out) {
    if (!HOST_HAS(http_request)) {
        out.error = "this OpenTMF has no HTTP function";
        return;
    }
    // screenshots (TMX /trackshow/ pages) use the host's media lane, everything else the API lane
    const bool media = url.find("/trackshow/") != std::string::npos;
    static const OtmfHttpHeader kHeaders[] = {{"Accept", "*/*"}};
    OtmfHttpRequest req;
    std::memset(&req, 0, sizeof req);
    req.size = sizeof req;
    req.method = verb.c_str();
    req.url = url.c_str();
    req.headers = kHeaders;
    req.header_count = 1;
    // main thread is busy drawing: the callback runs on the host's network thread and only wakes us
    // No FOLLOW_REDIRECTS for TMX: the randomizer reads Location. The cheated-map sheet (docs.google.com) redirects to a
    // *.googleusercontent.com host the plugin may not call itself; OpenTMF follows that one redirect for us (PLUGIN-API 6.9).
    const bool sheet = url.rfind("https://docs.google.com/", 0) == 0;
    req.flags = OTMF_HTTP_CALLBACK_ANY_THREAD | (media ? OTMF_HTTP_LANE_MEDIA : 0u) | (sheet ? OTMF_HTTP_FOLLOW_REDIRECTS : 0u);
    req.timeout_ms = static_cast<uint32_t>(std::max(timeoutMs, 15000));
    req.max_body = 32u * 1024 * 1024;

    auto wait = std::make_shared<HttpWait>();
    auto* user = new std::shared_ptr<HttpWait>(wait);
    uint64_t id = 0;
    OtmfResult r = g_api->http_request(g_self, &req, &httpDone, user, &id);
    if (r != OTMF_OK) {
        delete user;  // the callback is not coming
        out.error = r == OTMF_ERR_PERMISSION ? "the network permission is not granted" : "http_request refused";
        return;
    }
    {
        std::lock_guard<std::mutex> l(wait->mu);
        wait->id = id;
        wait->haveId = true;
    }
    if (cancel &&
        !cancel->setAbort([id] {
            if (HOST_HAS(http_cancel)) g_api->http_cancel(g_self, id);
        })) {
        if (HOST_HAS(http_cancel)) g_api->http_cancel(g_self, id);
    }
    {
        std::unique_lock<std::mutex> l(wait->mu);
        // the host calls back exactly once, also on error and cancel; the cap only protects against a host that does not
        wait->cv.wait_for(l, std::chrono::milliseconds(req.timeout_ms + 150000), [&] { return wait->done; });
        if (!wait->done) out.error = "no answer from the host";
    }
    if (cancel) cancel->clearAbort();
    if (!out.error.empty()) {
        if (HOST_HAS(http_cancel)) g_api->http_cancel(g_self, id);
        return;
    }
    if (wait->status < 0) {
        out.error = httpErrorText(wait->status);
        return;
    }
    out.status = wait->status;
    out.location = std::move(wait->location);
    out.body = std::move(wait->body);
}

// ------------------------------------------------------------------ lr::Host

class OtmfHost final : public lr::Host {
public:
    void log(lr::LogLevel level, const std::string& line) override {
        if (HOST_HAS(log)) g_api->log(g_self, static_cast<int32_t>(level), line.c_str());
    }

    std::string getString(const char* key, const std::string& fallback) override {
        if (!HOST_HAS(get_string)) return fallback;
        std::vector<char> buf(1024);
        int32_t n = g_api->get_string(g_self, key, fallback.c_str(), buf.data(), static_cast<uint32_t>(buf.size()));
        if (n < 0) return fallback;
        if (static_cast<size_t>(n) >= buf.size()) {  // OpenTMF returns the full length: ask again with room
            buf.resize(static_cast<size_t>(n) + 1);
            n = g_api->get_string(g_self, key, fallback.c_str(), buf.data(), static_cast<uint32_t>(buf.size()));
            if (n < 0) return fallback;
            if (static_cast<size_t>(n) >= buf.size()) n = static_cast<int32_t>(buf.size()) - 1;
        }
        return std::string(buf.data(), static_cast<size_t>(n));
    }
    void setString(const char* key, const std::string& value) override {
        if (HOST_HAS(set_string)) g_api->set_string(g_self, key, value.c_str());
    }
    int getInt(const char* key, int fallback) override { return HOST_HAS(get_int) ? g_api->get_int(g_self, key, fallback) : fallback; }
    void setInt(const char* key, int value) override {
        if (HOST_HAS(set_int)) g_api->set_int(g_self, key, value);
    }

    static std::string withSlash(std::string d) {
        std::replace(d.begin(), d.end(), '\\', '/');
        if (!d.empty() && d.back() != '/') d += '/';
        return d;
    }
    std::string dataFolder() override { return withSlash(HOST_HAS(data_folder) ? s(g_api->data_folder(g_self)) : ""); }
    std::string gameFolder() override {
        const OtmfGameInfo* gi = HOST_HAS(game_info) ? g_api->game_info() : nullptr;
        return withSlash(gi && OTMF_HAS(OtmfGameInfo, gi, game_folder) ? s(gi->game_folder) : "");
    }
    std::string userFolder() override {
        const OtmfGameInfo* gi = HOST_HAS(game_info) ? g_api->game_info() : nullptr;
        return withSlash(gi && OTMF_HAS(OtmfGameInfo, gi, user_folder) ? s(gi->user_folder) : "");
    }

    // OpenTMF never writes into the game's user folder: its autosaves are in <data>/replays/Autosaves, the plugin's folder is
    // <data>/plugins/data/<id>/ (PLUGIN-API 3 and 6.8). Without this "Skip finished maps" misses every map finished in OpenTMF.
    std::string ownAutosaveFolder() override {
        const std::string d = dataFolder();
        static const char kTail[] = "/plugins/data/legacy-randomizer/";
        const size_t n = sizeof kTail - 1;
        if (d.size() <= n || d.compare(d.size() - n, n, kTail) != 0) return "";
        return d.substr(0, d.size() - n) + "/replays/Autosaves/";
    }

    std::string hostName() override { return "OpenTMF"; }
    std::string menuName() override { return "OpenTMF menu"; }
    std::string foreverNote() override { return "OpenTMF's plugin interface is a draft, expect rough edges."; }
    std::string widgetHideNote() override { return ""; }
    bool cheatedListDownload() override { return true; }  // docs.google.com, the host follows its redirect (PLUGIN-API 6.9)

    lr::HostGame game() override {
        const OtmfGameInfo* gi = HOST_HAS(game_info) ? g_api->game_info() : nullptr;
        if (!gi) return lr::HostGame::Unknown;
        // OpenTMF reads the packs of Nations (TMNF-X) or United (TMUF-X); unknown counts as Nations
        return OTMF_HAS(OtmfGameInfo, gi, variant) && gi->variant == OTMF_VARIANT_UNITED ? lr::HostGame::Tmuf : lr::HostGame::Tmnf;
    }
    std::string gameName() override {
        const OtmfGameInfo* gi = HOST_HAS(game_info) ? g_api->game_info() : nullptr;
        return gi && gi->game_name ? gi->game_name : "OpenTMF";
    }
    // OtmfGameInfo.environments (bit 0 Stadium, 1 Island, 2 Bay, 3 Coast, 4 Desert, 5 Rally, 6 Snow) as TMX ids (bit id-1).
    // An older host (no field) or 0: not known, the plugin offers all of the site's.
    int availableEnvironments() override {
        const OtmfGameInfo* gi = HOST_HAS(game_info) ? g_api->game_info() : nullptr;
        if (!gi || !OTMF_HAS(OtmfGameInfo, gi, environments) || gi->environments == 0) return 0;
        static const int kTmxId[7] = {7, 4, 6, 5, 2, 3, 1};
        int mask = 0;
        for (int i = 0; i < 7; ++i)
            if (gi->environments & (1u << i)) mask |= 1 << (kTmxId[i] - 1);
        return mask;
    }
    // RACE_START comes after the countdown (the original sends it at the start of the run): wait for it, the countdown
    // is 3 s, a slow load adds to it. Only a host that never sends it gets the map started without it.
    int raceStartWaitMs() override { return 8000; }
    bool raceEndOnForever() override { return true; }

    lr::GameState gameState() override {
        if (!HOST_HAS(get_game_state)) return lr::GameState::Unknown;
        const int32_t st = g_api->get_game_state();
        return st >= 0 && st <= OTMF_STATE_LOADING ? static_cast<lr::GameState>(st) : lr::GameState::Unknown;
    }
    bool isOnline() override { return HOST_HAS(is_online) && g_api->is_online() != 0; }
    bool actionsAllowed() override { return !HOST_HAS(actions_allowed) || g_api->actions_allowed(g_self) != 0; }
    bool menuOpen() override { return HOST_HAS(menu_open) && g_api->menu_open() != 0; }
    bool layoutMode() override { return HOST_HAS(host_flags) && (g_api->host_flags() & OTMF_HOST_FLAG_LAYOUT) != 0; }

    lr::HostResult playMapFile(const std::string& path) override {
        if (!HOST_HAS(play_map_file)) return lr::HostResult::NotSupported;
        const OtmfResult r = g_api->play_map_file(g_self, path.c_str(), 0);
        // Here NOT_SUPPORTED is about this one map (its environment is not installed, PLUGIN-API 6.12a), not about the host as
        // on Horizon: a failed map, so the run takes the next one instead of ending.
        return r == OTMF_ERR_NOT_SUPPORTED ? lr::HostResult::Failed : resultOf(r);
    }
    lr::HostResult returnToMenu() override {
        if (!HOST_HAS(return_to_menu)) return lr::HostResult::NotSupported;
        return resultOf(g_api->return_to_menu(g_self));
    }
    void runOnGameThread(std::function<void()> fn) override {
        if (!HOST_HAS(run_on_game_thread)) return;
        g_api->run_on_game_thread(g_self, runTrampoline, new std::function<void()>(std::move(fn)));
    }

    int registerHotkey(const char* action, const char* name, const char* key, std::function<void()> cb) override {
        if (!HOST_HAS(register_hotkey)) return 0;
        hotkeys_.push_back(std::make_unique<std::function<void()>>(std::move(cb)));
        return g_api->register_hotkey(g_self, action, name, key, hotkeyTrampoline, hotkeys_.back().get());
    }
    std::string hotkeyText(int handle) override { return HOST_HAS(hotkey_text) ? s(g_api->hotkey_text(g_self, handle)) : ""; }

    bool uiMetrics(lr::UiMetrics* out) override {
        const OtmfUiMetrics* m = metrics();
        if (!m) return false;
        out->scale = m->scale;
        out->contentScale = m->content_scale;
        out->pageW = m->page_w;
        out->pageH = m->page_h;
        return true;
    }

    lr::UiStyle style() override {
        lr::UiStyle u;
        const OtmfStyle* hs = HOST_HAS(style) ? g_api->style() : nullptr;
        const OtmfUiMetrics* m = metrics();
        const bool metricsScale = m && m->scale > 0;
        if (metricsScale) u.scale = m->scale;
        if (!hs || !OTMF_HAS(OtmfStyle, hs, font_mono)) return u;
        u.accent = col(hs->accent);
        u.ok = col(hs->ok);
        u.warn = col(hs->warn);
        u.bad = col(hs->bad);
        u.text = col(hs->text);
        u.text2 = col(hs->text2);
        u.muted = col(hs->muted);
        u.surface = col(hs->surface);
        u.body = static_cast<ImFont*>(hs->font_body);
        u.title = static_cast<ImFont*>(hs->font_title);
        u.mono = static_cast<ImFont*>(hs->font_mono);
        if (!metricsScale && hs->scale > 0) u.scale = hs->scale;
        // the player's theme, read every frame: it switches live (same fields and values as Horizon ABI 1.10)
        if (OTMF_HAS(OtmfStyle, hs, theme)) {
            u.theme = static_cast<int>(hs->theme);
            if (OTMF_HAS(OtmfStyle, hs, style_flags)) u.upperLabels = (hs->style_flags & OTMF_STYLE_UPPER_LABELS) != 0;
            if (OTMF_HAS(OtmfStyle, hs, widget_bg)) u.widgetBg = col(hs->widget_bg);
            if (OTMF_HAS(OtmfStyle, hs, radius_widget)) u.radiusWidget = hs->radius_widget;
            if (OTMF_HAS(OtmfStyle, hs, widget_alpha) && hs->widget_alpha > 0.0f) u.widgetAlpha = hs->widget_alpha;
            if (OTMF_HAS(OtmfStyle, hs, card)) u.card = col(hs->card);
            u.radius = hs->radius;
            if (OTMF_HAS(OtmfStyle, hs, radius_pill)) u.radiusPill = hs->radius_pill;
            u.accentInk = col(hs->accent_ink);
            if (OTMF_HAS(OtmfStyle, hs, line)) u.line = col(hs->line);
            if (OTMF_HAS(OtmfStyle, hs, button_hover)) u.button = col(hs->button), u.buttonHover = col(hs->button_hover);
        }
        return u;
    }

    double nowMs() override {
        using namespace std::chrono;
        return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
    }

    bool canCreateTextures() override { return HOST_HAS(create_texture_rgba) && HOST_HAS(release_texture); }
    ImTextureID createTextureRGBA(int w, int h, const void* rgba) override {
        if (w <= 0 || h <= 0 || !canCreateTextures()) return 0;
        return static_cast<ImTextureID>(g_api->create_texture_rgba(g_self, static_cast<uint32_t>(w), static_cast<uint32_t>(h), rgba));
    }
    void releaseTexture(ImTextureID t) override {
        if (t && HOST_HAS(release_texture)) g_api->release_texture(g_self, static_cast<uint64_t>(t));
    }

    bool suspendWidgets(const char* pluginId, const char* keyPrefix, bool on) override {
        if (!HOST_HAS(suspend_widgets)) return false;
        return g_api->suspend_widgets(g_self, pluginId, keyPrefix, on ? 1 : 0) == OTMF_OK;
    }

    // save_replay(plugin, name) (PLUGIN-API 6.12a): a name without extension and path, only in END_RACE after a finished run,
    // into OpenTMF's own replay folder; REPLAY_SAVED then brings the full path. The plugin's name has a sub folder and
    // ".Replay.Gbx" (Horizon style): both are folded into the name here.
    bool canSaveReplay() override { return HOST_HAS(save_replay); }
    std::string replayFolderNote() override { return "Into OpenTMF's Replays folder."; }
    lr::HostResult saveReplay(const std::string& name) override {
        if (!HOST_HAS(save_replay)) return lr::HostResult::NotSupported;
        std::string n = name;
        static const char kExt[] = ".Replay.Gbx";
        const size_t el = sizeof kExt - 1;
        if (n.size() > el && n.compare(n.size() - el, el, kExt) == 0) n.resize(n.size() - el);
        for (char& c : n)
            if (c == '/' || c == '\\' || c == ':') c = '_';
        return resultOf(g_api->save_replay(g_self, n.c_str()));
    }

private:
    static const OtmfUiMetrics* metrics() {
        if (!HOST_HAS(ui_metrics)) return nullptr;
        const OtmfUiMetrics* m = g_api->ui_metrics();
        return m && OTMF_HAS(OtmfUiMetrics, m, page_h) ? m : nullptr;
    }

    std::vector<std::unique_ptr<std::function<void()>>> hotkeys_;
};

OtmfHost* g_host = nullptr;
lr::Plugin* g_plugin = nullptr;

void attachContext() {
    if (HOST_HAS(imgui_context)) ImGui::SetCurrentContext(static_cast<ImGuiContext*>(g_api->imgui_context()));
}

lr::GameEvent convert(const OtmfEvent* e) {
    lr::GameEvent g;
    g.type = static_cast<lr::EventType>(e->type);
    if (OTMF_HAS(OtmfEvent, e, time_ms)) g.timeMs = e->time_ms;
    if (OTMF_HAS(OtmfEvent, e, checkpoint_index)) g.checkpoint = e->checkpoint_index;
    if (OTMF_HAS(OtmfEvent, e, respawns)) g.respawns = e->respawns;
    if (OTMF_HAS(OtmfEvent, e, is_local_player)) g.isLocalPlayer = e->is_local_player != 0;
    if (OTMF_HAS(OtmfEvent, e, is_pb)) g.isPb = e->is_pb != 0;
    if (OTMF_HAS(OtmfEvent, e, end_screen)) g.endScreen = e->end_screen != 0;
    if (OTMF_HAS(OtmfEvent, e, is_online)) g.online = e->is_online != 0;
    if (OTMF_HAS(OtmfEvent, e, game_state)) g.state = static_cast<lr::GameState>(e->game_state);
    // a run is solo: not online, not an editor test, not a replay, not hot seat or split screen
    if (OTMF_HAS(OtmfEvent, e, play_mode)) g.solo = e->play_mode == OTMF_MODE_SOLO || e->play_mode == OTMF_MODE_UNKNOWN;
    if (OTMF_HAS(OtmfEvent, e, map) && e->map) {
        const OtmfMapInfo* m = e->map;
        g.hasMap = true;
        if (OTMF_HAS(OtmfMapInfo, m, path)) g.mapPath = s(m->path);
        if (OTMF_HAS(OtmfMapInfo, m, uid)) g.mapUid = s(m->uid);
        if (OTMF_HAS(OtmfMapInfo, m, name)) g.mapName = s(m->name);
        if (OTMF_HAS(OtmfMapInfo, m, author)) g.mapAuthor = s(m->author);
        if (OTMF_HAS(OtmfMapInfo, m, bronze_time)) {
            g.authorMs = m->author_time;
            g.goldMs = m->gold_time;
            g.silverMs = m->silver_time;
            g.bronzeMs = m->bronze_time;
        }
    }
    if (OTMF_HAS(OtmfEvent, e, path)) g.replayPath = s(e->path);
    if (OTMF_HAS(OtmfEvent, e, source)) g.replaySource = s(e->source);
    return g;
}

// An exception must not cross the ABI: log it, stop the plugin (the host lists it as failed), keep the game running.
void fail(const char* where, const char* what) {
    if (g_dead.exchange(true)) return;
    std::string msg = std::string("stopped: ") + where + " failed (" + (what ? what : "unknown error") + ")";
    if (HOST_HAS(log)) g_api->log(g_self, OTMF_LOG_ERROR, msg.c_str());
    if (HOST_HAS(disable_self)) g_api->disable_self(g_self, msg.c_str());
    // the host calls a failed plugin no more, not even its shutdown: the fetcher must not go on asking TMX (returns at once)
    try {
        if (g_plugin) g_plugin->run().fetcher().requestStop();
    } catch (...) {
    }
}

#define LR_GUARD(where, body)                      \
    do {                                           \
        if (g_dead) return;                        \
        try {                                      \
            body;                                  \
        } catch (const std::exception& ex) {       \
            fail(where, ex.what());                \
        } catch (...) {                            \
            fail(where, nullptr);                  \
        }                                          \
    } while (0)

void cbShutdown() {
    try {
        if (g_plugin) {
            attachContext();
            if (HOST_HAS(http_cancel_all)) g_api->http_cancel_all(g_self);
            g_plugin->shutdown();
            delete g_plugin;
            g_plugin = nullptr;
        }
    } catch (...) {
        g_plugin = nullptr;
    }
    lr::setHttpTransport(nullptr);
    delete g_host;
    g_host = nullptr;
    g_api = nullptr;
}

void cbSetEnabled(int32_t enabled) {
    // switched off from the menu: end a running run (it is saved), the host stops calling us
    LR_GUARD("set_enabled", if (g_plugin && !enabled) g_plugin->run().stop());
}

void cbOnEvent(const OtmfEvent* e) {
    if (!g_plugin || !e || e->size < offsetof(OtmfEvent, type) + sizeof(e->type)) return;
    LR_GUARD("on_event", g_plugin->onEvent(convert(e)));
}

void cbDrawMenu() {
    if (!g_plugin) return;
    LR_GUARD("draw_menu", attachContext(); g_plugin->drawMenu());
}

void cbDrawOverlay() {
    if (!g_plugin) return;
    LR_GUARD("draw_overlay", attachContext(); g_plugin->drawOverlay());
}

}  // namespace

extern "C" {

OTMF_EXPORT const OtmfPluginInfo* otmf_plugin_info(void) {
    static const OtmfPluginInfo info = {
        sizeof(OtmfPluginInfo),
        OTMF_ABI,
        OTMF_ABI_MINOR,
        "legacy-randomizer",
        "Legacy Randomizer",
        LR_PLUGIN_VERSION,
        OTMF_CAP_MENU | OTMF_CAP_OVERLAY | OTMF_CAP_GAME_EVENTS | OTMF_CAP_GAME_CONTROL | OTMF_CAP_NETWORK,
        OTMF_FLAG_SOLO_ONLY | OTMF_FLAG_LIVE_TOGGLE,
        "cheatoskar",
        "Random Map Challenge and Survival with maps from TrackMania Exchange, inside the game.",
    };
    return &info;
}

OTMF_EXPORT int32_t otmf_plugin_init(const OtmfHostApi* host, OtmfPluginCallbacks* out) {
    if (!host || !out || host->abi != OTMF_ABI) return 1;
    g_api = host;
    g_self = host->plugin;
    g_dead = false;
    if (!otmf_imgui_attach(host)) {
        if (HOST_HAS(log)) g_api->log(g_self, OTMF_LOG_ERROR, "Dear ImGui of the host differs from this plugin's (1.91.5 expected)");
        g_api = nullptr;
        return 2;
    }
    try {
        g_host = new OtmfHost();
        lr::setHttpTransport(&hostHttp);
        g_plugin = new lr::Plugin(*g_host);
        g_plugin->init();
    } catch (const std::exception& ex) {
        if (HOST_HAS(log)) g_api->log(g_self, OTMF_LOG_ERROR, (std::string("init failed: ") + ex.what()).c_str());
        cbShutdown();
        return 3;
    } catch (...) {
        cbShutdown();
        return 3;
    }
    if (HOST_HAS(subscribe))
        g_api->subscribe(g_self, OTMF_EVENT_BIT(OTMF_EVENT_MAP_LOADED) | OTMF_EVENT_BIT(OTMF_EVENT_RACE_START) |
                                     OTMF_EVENT_BIT(OTMF_EVENT_FINISH) | OTMF_EVENT_BIT(OTMF_EVENT_RACE_END) |
                                     OTMF_EVENT_BIT(OTMF_EVENT_MENU_ENTERED) | OTMF_EVENT_BIT(OTMF_EVENT_REPLAY_SAVED) |
                                     OTMF_EVENT_BIT(OTMF_EVENT_ONLINE_CHANGED));
    OtmfPluginCallbacks mine;
    std::memset(&mine, 0, sizeof mine);
    mine.size = sizeof mine;
    mine.shutdown = &cbShutdown;
    mine.set_enabled = &cbSetEnabled;
    mine.on_event = &cbOnEvent;
    mine.draw_menu = &cbDrawMenu;
    mine.draw_overlay = &cbDrawOverlay;
    otmf_fill_callbacks(out, &mine);
    return 0;
}

}  // extern "C"
