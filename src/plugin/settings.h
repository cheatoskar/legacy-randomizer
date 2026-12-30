// All user settings of the randomizer, stored through the host's settings store (one key per field).
// Window/panel state is stored by panels.cpp (keys "win_<panel>").
#pragma once
#include <string>
#include <vector>

#include "../core/session.h"
#include "../core/tmx.h"
#include "host.h"

namespace lr {

enum class SiteChoice { Auto = 0, Tmnf, Tmuf, Nations, Sunrise, Original };
enum class ThumbSource { Tmx = 0, MapFile = 1, Off = 2 };
enum class HudCorner { TopLeft = 0, TopRight = 1 };
enum class HudPreset { CompactCard = 0, Split = 1 };

struct Settings {
    // rules
    Mode mode = Mode::RMC;
    Goal goal = Goal::Author;  // RandomizerTMF's auto-skip mode
    int rmcMinutes = 60;
    int rmsStartMinutes = 15;
    int rmsAuthorBonusS = 180;
    int rmsGoldBonusS = 60;
    int rmsSkipPenaltyS = 60;
    int freeSkips = 1;        // RMC/RMS: skips that cost nothing (-1 unlimited)
    bool goldSkip = true;
    bool equalEnvironments = false;  // pick the environment first, evenly
    bool excludePlayed = true;       // maps of saved runs
    bool avoidSkipped = false;       // maps skipped in saved runs
    bool excludeFinished = false;    // maps with a replay in the game's Autosaves folder
    std::string extraAutosaveDirs;   // more replay folders for that rule, separated by '|' (see autosave_scan.h)
    std::string tmxName;             // skip maps this TMX user has a replay on ("" off)
    std::string banned;              // TMX ids, comma separated (stored per site: banned_<site>)
    bool useCheatedList = true;      // also skip the community's cheated / unfinishable map list (cheatedsrc.h)
    // map filters (TMX)
    SiteChoice site = SiteChoice::Auto;  // ESWC / Sunrise / Original (Forever uses foreverSource)
    // Forever: 0 the game's own exchange, 1 the other one (TMNF game: TMUF-X, Stadium only), 2 both
    // (a site per map). TMUF offers 0 and 2 (TMNF-X as an extra source).
    int foreverSource = 0;
    bool evenSites = false;      // both sites: keep the count of maps per site even instead of a coin flip
    int atMinMs = 0, atMaxMs = 0;  // author time window, 0 = no bound
    int envMask = 0;             // bit (id-1) per TMX environment id, 0 any
    int hostEnvMask = 0;         // the environments the install has (Host::availableEnvironments, same bits), 0 = not known
    int difficulty = -1;
    // Styles (TMX tags): bit per tag id, 0 any. TMX's /trackrandom takes one tag per query (a list only uses its first,
    // checked 2026-11-27), so with several one is picked per request (FetchSource::tags).
    int tagMask = 0;
    int moodMask = 0, routesMask = 0;
    int lbType = -1;
    int vehicle = 0;             // TMUF only
    std::string name, author, uploadedAfter, uploadedBefore;
    int flags[FlagCount] = {-1, -1, -1, -1, -1, -1};
    bool excludeUnlimiter = true;
    bool requireAuthorTime = true;
    // flow
    bool autoAdvance = true;
    int advanceDelayS = 3;
    bool replayAutosave = false;  // off: Horizon ABI 1.0 has no replay save for plugins yet
    // HUD
    bool hudVisible = true;
    HudPreset hudPreset = HudPreset::Split;
    bool hudCompact = false;      // compact card: smaller variant
    bool hideScriptWidgets = true; // hide the Clock and Map Info script widgets during a run (host 0.3.1+)
    HudCorner hudCorner = HudCorner::TopLeft;
    ThumbSource thumbSource = ThumbSource::Tmx;

    void load(Host& h);
    // The TMX site, its environments and its car belong to one game. Horizon Client 0.3.1+ shares this module's
    // settings between all games, so these three are also kept per game ("site.sunrise", ...). Arguments: the
    // per-game values saved before, -1 = none yet. Without one, a shared value that does not fit this game (an
    // Original site in Sunrise, Snow in Sunrise) is dropped instead of carried over.
    void fitToGame(HostGame g, int siteForGame, int envForGame, int vehicleForGame);
    void save(Host& h) const;
    void resetToDefaults() {
        const int installed = hostEnvMask;
        *this = Settings();
        hostEnvMask = installed;
    }

    SessionConfig sessionConfig() const;
    TmxFilter filter(Site site) const;  // without the environment (the fetcher picks it per request)
    std::string summary(const std::vector<Site>& sites, HostGame g) const;  // "RMC · 60 min · Author · nations.tm-exchange.com · Stadium"
};

Site siteFor(SiteChoice c, HostGame g);
bool isForever(HostGame g);
std::vector<Site> sourceSites(const Settings& s, HostGame g);  // the TMX sites a run picks from (1 or 2)
std::string sitesLabel(const std::vector<Site>& sites);        // "tmnf.exchange + tmuf.exchange"
// Styles: the saved mask ("tags"), or from before 0.3.5 the single "tag" (-1 any) as a list of one.
int tagMaskFromSaved(int savedMask, int oldTag);
// The tag ids of a mask, in id order.
std::vector<int> tagList(int tagMask);

// The environments the environment chips offer for these sources (TMNF: Stadium only). avail: the install's environments
// (Settings::hostEnvMask, 0 = all); never returns an empty list.
int sourceEnvironments(const std::vector<Site>& sites, HostGame g, const int** ids, int avail = 0);
const char* hostGameShortName(HostGame g);
const char* goalTitle(Goal g);      // "Author", "Gold", ..., "Finished"
int siteEnvironments(Site s, const int** ids);  // TMX environment ids (1..7) of a site; returns count
// The same, only those in avail (bit id-1; 0 = all). The array lives until the next call on this thread; may return 0.
int siteEnvironmentsAvail(Site s, int avail, const int** ids);
const char* environmentName(int id);
std::string siteKey(Site s);         // "tmnf", "nations", ...

} // namespace lr
