#include "plugin.h"

namespace lr {

Plugin::Plugin(Host& host) : host_(host), run_(host, settings_, history_), panels_(*this), cheated_(host) {
    run_.setExtraExclude([this](Site s, std::set<long long>& ex) {
        if (!settings_.useCheatedList) return;
        std::shared_ptr<const CheatedList> l = cheated_.list();
        auto it = l->ids.find(s);
        if (it != l->ids.end()) ex.insert(it->second.begin(), it->second.end());
    });
}

Plugin::~Plugin() { shutdown(); }

void Plugin::init() {
    settings_.load(host_);
    history_.setFolder(host_.dataFolder());
    const bool recovered = history_.recoverInterrupted();
    history_.reload();
    if (recovered) host_.log(LogInfo, "the last run was cut off (game closed or crashed): saved up to its last finished map");
    panels_.load(host_);
    cheated_.start(host_.dataFolder() + "cheated_maps.txt", settings_.useCheatedList);
    logos_.decode();
    hkSkip_ = host_.registerHotkey("skip", "Randomizer: skip map", "Ctrl+F9", [this] { run_.skip(); });
    hkGoldSkip_ = host_.registerHotkey("gold-skip", "Randomizer: gold skip", "Ctrl+F10", [this] { run_.goldSkip(); });
    hkHud_ = host_.registerHotkey("toggle-hud", "Randomizer: show/hide HUD", "Ctrl+F11", [this] {
        settings_.hudVisible = !settings_.hudVisible;
        markDirty();
    });
    hkNext_ = host_.registerHotkey("next-map", "Randomizer: next map (after a goal)", "", [this] { run_.nextNow(); });
    host_.log(LogInfo, std::string("Legacy Randomizer " LR_PLUGIN_VERSION " ready, ") + std::to_string(history_.runs().size()) +
                           " saved runs, game " + hostGameShortName(host_.game()) + " (its TMX sites), data in " + host_.dataFolder());
    if (settings_.hostEnvMask != 0) {
        std::string env;
        for (int id = 1; id <= 7; ++id)
            if (settings_.hostEnvMask & (1 << (id - 1))) env += (env.empty() ? "" : "/") + std::string(environmentName(id));
        host_.log(LogInfo, "environments of this install: " + env);
    }
}

// The randomizer shows the map with its picture and the medals itself; the Clock and Map Info script widgets of
// Horizon Scripts would sit on top of its panels. While a run goes on they are hidden through the host
// (suspend_widgets: nothing saved, the host shows them again if we stop, are switched off or crash).
void Plugin::syncScriptWidgets() {
    const bool want = settings_.hideScriptWidgets && run_.active();
    if (want == scriptWidgetsHidden_) return;
    // script widget keys: "w-<script id>-<widget id>-<hash>" (Horizon Scripts)
    static const char* const kPrefixes[] = {"w-clock-clock-", "w-map-info-map-info-"};
    bool ok = true;
    for (const char* p : kPrefixes) ok = host_.suspendWidgets("scripts", p, want) && ok;
    scriptWidgetsHidden_ = want;
    if (want && !ok) host_.log(LogInfo, "this " + host_.hostName() + " can't hide script widgets" + host_.widgetHideNote());
}

void Plugin::shutdown() {
    again_.stop();
    if (scriptWidgetsHidden_) {
        static const char* const kPrefixes[] = {"w-clock-clock-", "w-map-info-map-info-"};
        for (const char* p : kPrefixes) host_.suspendWidgets("scripts", p, false);
        scriptWidgetsHidden_ = false;
    }
    run_.shutdown();
    cheated_.stop();
    logos_.release(host_);
}

void Plugin::onEvent(const GameEvent& e) { run_.onEvent(e); }

std::string Plugin::hotkey(int handle) {
    if (handle <= 0) return std::string();
    return host_.hotkeyText(handle);
}

} // namespace lr
