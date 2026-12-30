#include "run.h"

#include "autosave_scan.h"
#include "util.h"

namespace lr {

const char* phaseName(Phase p) {
    switch (p) {
    case Phase::Idle: return "idle";
    case Phase::Preparing: return "preparing";
    case Phase::Loading: return "loading";
    case Phase::Playing: return "playing";
    case Phase::Leaving: return "leaving";
    case Phase::WaitingMap: return "waiting for map";
    case Phase::Over: return "over";
    }
    return "";
}

namespace {

const char* modeKey(Mode m) { return m == Mode::RMC ? "rmc" : m == Mode::RMS ? "rms" : "free"; }

bool sameUid(const std::string& a, const std::string& b) { return a.empty() || b.empty() || a == b; }

} // namespace

// Why the randomizer waits: net play, or the Competition Patch (its run gate), told apart when the host says so.
const char* pauseReason(Host& h) {
    if (h.isOnline()) return "Paused online";
    if (h.actionsAllowed()) return nullptr;
    return h.competitionPatch() ? "Paused: Competition Patch" : "Paused";
}

namespace {

const char* resultText(HostResult r) {
    switch (r) {
    case HostResult::Ok: return "ok";
    case HostResult::NotSupported: return "not supported for this game";
    case HostResult::WrongState: return "wrong game state";
#ifdef LR_PORTABLE  // OpenTMF has no Competition Patch
    case HostResult::BlockedOnline: return "paused by the host (online)";
#else
    case HostResult::BlockedOnline: return "paused by the host (online or Competition Patch)";
#endif
    case HostResult::InvalidArg: return "invalid argument";
    case HostResult::Failed: return "failed";
    case HostResult::Busy: return "busy";
    }
    return "?";
}

} // namespace

bool RunController::waitForRaceEnd() const {
    return settings_.replayAutosave && host_.canSaveReplay() && (!forever() || host_.raceEndOnForever());
}

RunController::RunController(Host& host, Settings& settings, History& history)
    : host_(host), settings_(settings), history_(history),
      fetcher_([&host](LogLevel l, const std::string& m) { host.log(l, m); }) {}

RunController::~RunController() { shutdown(); }

void RunController::shutdown() {
    *alive_ = false;
    fetcher_.stop();  // quick: the workers' requests are cancelled
    if (saver_.joinable()) saver_.join();
    releaseMap(cur_);
    releaseMap(pending_);
    releaseMap(next_);
    releaseDeadTextures();
}

// The HUD shows the next map once it is downloaded, not only after it started (2026-11-26). Its texture is made by
// the UI on this object; when it becomes pending_ / cur_ the same object (and texture) is used. A next map that is
// dropped without being taken (run stopped, new run) gives its texture back here.
void RunController::refreshNext() {
    std::shared_ptr<PreparedMap> n;
    if (active() && cur_) {
        if (pending_) n = pending_;
        else if (!injected_.empty()) n = injected_.front();
        else n = fetcher_.peek();
    }
    if (n == next_) return;
    if (next_ && next_ != cur_ && next_ != pending_) releaseMap(next_);
    next_ = n;
}

void RunController::releaseDeadTextures() {
    for (ImTextureID t : deadTex_) host_.releaseTexture(t);
    deadTex_.clear();
}

bool RunController::forever() const { return host_.game() == HostGame::Tmnf || host_.game() == HostGame::Tmuf; }

bool RunController::start(std::string* why) {
    auto no = [why](const char* m) { if (why) *why = m; return false; };
    if (active()) return no("A run is already going on.");
    if (const char* r = pauseReason(host_)) {
        if (why) *why = r;
        return false;
    }
    // A queued game-thread call of an earlier run is void. A host may drop it for good (OpenTMF: the plugin was switched off
    // before the frame ended); callQueued_ would then stay set and no map of any later run would ever load.
    *alive_ = false;
    alive_ = std::make_shared<bool>(true);
    callQueued_ = false;
    sites_ = sourceSites(settings_, host_.game());
    site_ = sites_[0];
    mapSites_.clear();
    cfg_ = settings_.sessionConfig();
    session_.reset(new Session(cfg_));
    session_->start();
    releaseMap(cur_);
    releaseMap(pending_);
    releaseMap(next_);
    replays_.clear();
    curReplay_.clear();
    onOurMap_ = userLeft_ = goalReached_ = waitUser_ = raceEnded_ = leaveSent_ = reloading_ = manualLeave_ = resumeAfterMenu_ = false;
    loadFailures_ = 0;
    retryAt_ = 0;
    notice_.clear();
    error_.clear();
    started_ = isoLocalTime();
    lastTick_ = host_.nowMs();
    tickCarry_ = 0;
    if (injected_.empty()) {
        Fetcher::Job job;
        job.folder = host_.dataFolder() + "maps" LR_SEP;
        job.thumbs = settings_.thumbSource;
        job.evenSites = settings_.evenSites;
        const std::set<long long> banned = [&] {
            std::set<long long> b;
            for (long long id : parseIdList(settings_.banned)) b.insert(id);
            return b;
        }();
        for (Site s : sites_) {
            Fetcher::Source src;
            src.site = s;
            src.filter = settings_.filter(s);
            // past runs per site + TMX id (the same id on two sites is two different maps)
            if (settings_.excludePlayed) src.exclude = history_.playedIds(siteHost(s));
            if (settings_.avoidSkipped)
                for (long long id : history_.skippedIds(siteHost(s))) src.exclude.insert(id);
            src.exclude.insert(banned.begin(), banned.end());
            if (extraExclude_) extraExclude_(s, src.exclude);
            if (host_.game() == HostGame::Tmnf && s == Site::TMUF) {
                // TMNF plays only Stadium maps driven with the Stadium car
                src.environments = {7};
                src.filter.vehicle = 7;
            } else {
                // environments: the chosen ones, or with "equal distribution" all of the site's, one per request
                const int* envs = nullptr;
                const int nAll = siteEnvironments(s, &envs);
                // only what the install has (OpenTMF without Snow: no Snow map is ever picked)
                int nEnv = siteEnvironmentsAvail(s, settings_.hostEnvMask, &envs);
                if (nEnv == 0) continue;  // none of this site's environments is installed
                for (int i = 0; i < nEnv; ++i)
                    if (settings_.envMask & (1 << (envs[i] - 1))) src.environments.push_back(envs[i]);
                // chosen environments this site doesn't have (TMNF-X next to TMUF-X with only Snow): leave it out
                if (src.environments.empty() && settings_.envMask != 0 && sites_.size() > 1) continue;
                if (src.environments.empty() && (nEnv < nAll || (settings_.equalEnvironments && nEnv > 1)))
                    src.environments.assign(envs, envs + nEnv);
            }
            src.tags = tagList(settings_.tagMask);
            if (src.tags.size() < 2) src.tags.clear();  // none or one: filter.tag already says it
            job.sources.push_back(src);
        }
        if (job.sources.empty()) return no("None of the TMX sites has the chosen environments.");
        job.tmxName = settings_.tmxName;
        if (settings_.excludeFinished) {
            std::string user = host_.userFolder(), game = host_.gameFolder();
            const std::string own = host_.ownAutosaveFolder();
            if (!own.empty()) job.autosaveDirs.push_back(own);
            // Forever / Sunrise: the user folder (Documents\TrackMania...); ESWC: <exe dir>\GameData\...
            if (!user.empty()) job.autosaveDirs.push_back(user + "Tracks" LR_SEP "Replays" LR_SEP "Autosaves" LR_SEP);
            if (!game.empty()) job.autosaveDirs.push_back(game + "GameData" LR_SEP "Tracks" LR_SEP "Replays" LR_SEP "Autosaves" LR_SEP);
            job.autosaveDirs = mergeFolders(job.autosaveDirs, parseFolderList(settings_.extraAutosaveDirs));
            job.autosaveCache = host_.dataFolder() + "autosaves_cache.txt";
        }
        fetcher_.start(job);
    }
    phase_ = Phase::Preparing;
    host_.log(LogInfo, std::string("run started: ") + modeKey(cfg_.mode) + ", goal " +
                           Session::goalKey(cfg_.goal) + ", site " + sitesLabel(sites_));
    return true;
}

void RunController::stop() {
    if (active()) endRun("user");
}

void RunController::newRun() {
    if (phase_ == Phase::Over) phase_ = Phase::Idle;
}

std::shared_ptr<PreparedMap> RunController::takeNext() {
    if (!injected_.empty()) {
        std::shared_ptr<PreparedMap> m = injected_.front();
        injected_.erase(injected_.begin());
        return m;
    }
    return fetcher_.take();
}

void RunController::releaseMap(std::shared_ptr<PreparedMap>& m) {
    if (m && m->tex) {
        deadTex_.push_back(m->tex);  // released next frame: this frame's draw data may still show it
        m->tex = 0;
    }
    m.reset();
}

void RunController::setError(const std::string& e) {
    error_ = e;
    host_.log(LogWarn, e);
}

int RunController::pendingLoadAgeMs() const {
    if (phase_ != Phase::Loading) return 0;
    return static_cast<int>(host_.nowMs() - loadSentAt_);
}

std::string RunController::fetchStatus() { return injected_.empty() ? fetcher_.status() : "Preview map ready"; }
bool RunController::fetchFailing() { return injected_.empty() && fetcher_.lastFailed(); }

int RunController::bestMs() const {
    if (!session_) return 0;
    if (session_->state() == State::Playing) return session_->currentBestMs();
    if ((phase_ == Phase::Leaving || phase_ == Phase::Over) && !session_->history().empty())
        return session_->history().back().bestMs;
    return 0;
}

Medal RunController::bestMedal() const {
    if (!session_) return Medal::None;
    if (session_->state() == State::Playing) return session_->currentMedal();
    if ((phase_ == Phase::Leaving || phase_ == Phase::Over) && !session_->history().empty())
        return session_->history().back().medal;
    return Medal::None;
}

bool RunController::canSkip() const { return phase_ == Phase::Playing && session_ && session_->state() == State::Playing; }
bool RunController::canGoldSkip() const { return canSkip() && session_->canGoldSkip(); }

// ------------------------------------------------------------------ user actions

void RunController::skip() {
    if (!canSkip()) return;
    SkipKind k = session_->skip();
    if (k == SkipKind::NotAllowed) return;
    host_.log(LogInfo, k == SkipKind::Free ? "free skip" : "skip");
    mapResolved(false);
}

void RunController::goldSkip() {
    if (!canGoldSkip()) return;
    if (!session_->goldSkip()) return;
    host_.log(LogInfo, "gold skip");
    mapResolved(false);
}

void RunController::nextNow() {
    if (phase_ != Phase::Leaving) return;
    waitUser_ = false;
    advanceAt_ = 0;
    goalAt_ = -1e12;  // don't wait for the replay any more
    pump();
}

// Resume works from any state the player can be in after leaving: the main menu, or a race of another map (e.g. one
// started from TM Horizon's Play). A race is left first (like the leave after a goal), then the map loads from the
// menu (pump). Before, Resume did nothing outside the main menu.
void RunController::resume() {
    if (phase_ != Phase::Playing || !userLeft_ || !cur_ || callQueued_ || !host_.actionsAllowed()) return;
    GameState gs = host_.gameState();
    if (gs == GameState::MainMenu) {
        playCurrentAgain();
        return;
    }
    // TMNF/TMUF too since Horizon Client 0.3.4 (Esc > Quit); older hosts and Competition Patch refuse: the error says
    // what to do
    if (gs != GameState::SoloRace && gs != GameState::EndRace) {
        notice_ = gs == GameState::Editor ? "Leave the editor, then press Resume."
                  : gs == GameState::Replay ? "Leave the replay, then press Resume."
                                            : "Wait for the main menu, then press Resume.";
        return;
    }
    callQueued_ = true;
    std::shared_ptr<bool> alive = alive_;
    host_.runOnGameThread([this, alive] {
        if (!*alive) return;
        callQueued_ = false;
        if (phase_ != Phase::Playing || !userLeft_) return;
        HostResult r = host_.returnToMenu();
        if (r == HostResult::Ok) {
            resumeAfterMenu_ = true;
            resumeUntil_ = host_.nowMs() + 15000;
            notice_ = "Leaving this map, then loading the run's map";
            host_.log(LogInfo, "resume: leaving the race of another map first");
        } else {
            setError(std::string("Could not leave this map: ") + resultText(r) + ". Quit it (Esc > Quit), then press Resume.");
        }
    });
}

void RunController::playCurrentAgain() {
    resumeAfterMenu_ = false;
    callQueued_ = true;
    std::shared_ptr<bool> alive = alive_;
    std::shared_ptr<PreparedMap> m = cur_;
    host_.runOnGameThread([this, alive, m] {
        if (!*alive) return;
        callQueued_ = false;
        if (cur_ != m || phase_ != Phase::Playing) return;
        HostResult r = host_.playMapFile(m->path);
        if (r == HostResult::Ok) {
            reloading_ = true;
            notice_ = "Loading the map again";
        } else {
            setError(std::string("Could not reload the map: ") + resultText(r));
        }
    });
}

void RunController::dropPendingMap() {
    if (!pending_ || (phase_ != Phase::Loading && phase_ != Phase::Preparing && phase_ != Phase::WaitingMap)) return;
    host_.log(LogWarn, "dropping map " + std::to_string(pending_->tmx.id) + " (did not start)");
    fetcher_.exclude(pending_->site, pending_->tmx.id);
    releaseMap(pending_);
    phase_ = session_ && session_->history().empty() && !cur_ ? Phase::Preparing : Phase::WaitingMap;
    notice_.clear();
}

// ------------------------------------------------------------------ frame

void RunController::update() {
    releaseDeadTextures();  // the previous frame is rendered
    int saved = saveState_.exchange(0);
    if (saved == 1) host_.log(LogInfo, "run saved: " + lastPath_);
    else if (saved == 2) {
        lastPath_.clear();
        setError("Could not save the run file.");
    }
    double now = host_.nowMs();
    double dt = now - lastTick_;
    lastTick_ = now;
    if (!active() || !session_) return;
    const std::string note = fetcher_.note();
    if (!note.empty()) setError(note);
    GameState gs = host_.gameState();
    if (phase_ == Phase::Playing && onOurMap_ && !userLeft_ && (gs == GameState::SoloRace || gs == GameState::EndRace) &&
        !host_.isOnline() && dt > 0) {
        double total = dt + tickCarry_;
        int ms = static_cast<int>(total);
        tickCarry_ = total - ms;
        session_->tick(ms);
        if (session_->state() == State::Over) {
            endRun("timer");
            return;
        }
    }
    pump();
    refreshNext();
}

void RunController::pump() {
    if (!active()) return;
    if (const char* r = pauseReason(host_)) {
        notice_ = std::string(r) + ".";
        return;
    }
    double now = host_.nowMs();
    GameState gs = host_.gameState();
    switch (phase_) {
    case Phase::Preparing:
    case Phase::WaitingMap:
        if (callQueued_ || now < retryAt_) return;
        if (!pending_) pending_ = takeNext();
        if (!pending_) return;  // the fetch status is shown by the UI
        if (gs == GameState::MainMenu) tryPlayNext();
        else if (gs == GameState::SoloRace || gs == GameState::EndRace) leaveMap();
        else {
            // Say why we wait: the host's game state decides (a race reported as Editor waits here forever)
            switch (gs) {
            case GameState::Editor: notice_ = "Leave the editor"; break;
            case GameState::Replay: notice_ = "Leave the replay"; break;
            case GameState::Loading: notice_ = "Game loading"; break;
            default: notice_ = "Waiting for the main menu"; break;
            }
            if (waitLoggedState_ != static_cast<int>(gs)) {
                waitLoggedState_ = static_cast<int>(gs);
                host_.log(LogInfo, "waiting to start a map: host game state " + std::to_string(static_cast<int>(gs)) +
                                       " (needs main menu, solo race or end screen)");
            }
        }
        return;
    case Phase::Loading: {
        double age = now - loadSentAt_;
        // hosts without race events (Sunrise in host 0.1.0): the map counts as started once it is
        // loaded and the game is in the solo race for 2 s
        if (!hostHasRaceEvents_ && pending_ && mapLoadedAt_ > loadSentAt_ && gs == GameState::SoloRace &&
            now - mapLoadedAt_ > host_.raceStartWaitMs() &&
            (loadedUid_.empty() || pending_->uid.empty() || loadedUid_ == pending_->uid)) {
            host_.log(LogInfo, "no RACE_START from the host: starting the map from MAP_LOADED");
            beginMap();
            return;
        }
        if ((gs == GameState::MainMenu && age > 15000) || age > 45000) {
            if (error_.empty()) setError("The map did not start. Take another map, or wait.");
        } else if (pending_ && mapLoadedAt_ > loadSentAt_ && now - mapLoadedAt_ > 8000 && notice_ == "Loading map") {
            // the map is in the game but no race started: TM Original opens some maps in the editor
            // (2026-11-26, TMX 12288, map kind 9). Say what to do instead of waiting silently.
            notice_ = "The map opened without a race. Drive it, or take another map.";
            host_.log(LogInfo, "map " + std::to_string(pending_->tmx.id) + " (map kind " + std::to_string(pending_->kind) +
                                   ") loaded, but no race started after 8 s");
        }
        return;
    }
    case Phase::Leaving:
        if (gs == GameState::MainMenu) {
            phase_ = Phase::WaitingMap;
            leaveSent_ = false;
            manualLeave_ = false;
            notice_.clear();
            retryAt_ = 0;
            pump();
            return;
        }
        if (waitUser_) {
            notice_ = "Goal reached. Press \"Next map\" when you are ready.";
            return;
        }
        // after a goal, wait for RACE_END (the replay is complete there), at most 5 s, but only when we save that
        // replay ourselves. TMNF/TMUF hosts send no RACE_END, and their end screen lasts only about 2 s: waiting
        // there missed it every time and left the player in the next attempt (2026-11-26).
        if (goalReached_ && !raceEnded_ && now - goalAt_ < 5000 && waitForRaceEnd()) return;
        if (now >= advanceAt_) leaveMap();
        return;
    case Phase::Playing:
        if (resumeAfterMenu_) {
            if (!userLeft_ || now > resumeUntil_) {
                resumeAfterMenu_ = false;
                if (userLeft_) notice_ = "You left the map. Resume it or skip it.";
            } else if (gs == GameState::MainMenu && !callQueued_) {
                playCurrentAgain();
            }
            return;
        }
        if (userLeft_ && gs == GameState::MainMenu && !reloading_)
            notice_ = "You left the map. Resume it or skip it.";
        // hosts that deliver race events on Sunrise (host `next`) need no hint
        else if (host_.game() == HostGame::Sunrise && !hostHasRaceEvents_ && notice_.empty() &&
                 host_.nowMs() - mapLoadedAt_ > 5000)
            notice_ = "Sunrise: finish detection not available yet, skip manually.";
        else if (hostHasRaceEvents_ && notice_ == "Sunrise: finish detection not available yet, skip manually.")
            notice_.clear();
        return;
    case Phase::Idle:
    case Phase::Over: return;
    }
}

void RunController::tryPlayNext() {
    if (callQueued_ || !pending_) return;
    callQueued_ = true;
    std::shared_ptr<bool> alive = alive_;
    std::shared_ptr<PreparedMap> m = pending_;
    host_.runOnGameThread([this, alive, m] {
        if (!*alive) return;
        callQueued_ = false;
        if (pending_ != m || !active() || (phase_ != Phase::Preparing && phase_ != Phase::WaitingMap)) return;
        double now = host_.nowMs();
        if (host_.gameState() != GameState::MainMenu) { retryAt_ = now + 500; return; }
        HostResult r = host_.playMapFile(m->path);
        switch (r) {
        case HostResult::Ok:
            phase_ = Phase::Loading;
            waitLoggedState_ = -1;
            loadSentAt_ = now;
            loadedUid_.clear();
            error_.clear();
            notice_ = "Loading map";
            host_.log(LogInfo, "play map " + std::to_string(m->tmx.id) + " (map kind " + std::to_string(m->kind) + "): " + m->path);
            return;
        case HostResult::WrongState:
        case HostResult::Busy:
            retryAt_ = now + 1000;
            return;
        case HostResult::BlockedOnline:
            retryAt_ = now + 2000;
            notice_ = std::string(pauseReason(host_) ? pauseReason(host_) : "Paused by the host") + ".";
            return;
        case HostResult::NotSupported:
            setError("This game can't start maps yet (host: not supported).");
            endRun("error");
            return;
        case HostResult::InvalidArg:
        case HostResult::Failed:
            break;
        }
        ++loadFailures_;
        setError("Map " + std::to_string(m->tmx.id) + " failed to load (" + resultText(r) + "), taking the next one.");
        fetcher_.exclude(m->site, m->tmx.id);
        deleteFile(m->path);
        releaseMap(pending_);
        retryAt_ = now + 1000;
        if (loadFailures_ >= 5) {
            setError("Five maps in a row failed to load; run stopped.");
            endRun("error");
        }
    });
}

void RunController::leaveMap() {
    double now = host_.nowMs();
    if (callQueued_ || manualLeave_ || now < retryAt_ || (leaveSent_ && now - leaveSentAt_ < 8000)) return;
    GameState gs = host_.gameState();
    if (gs != GameState::EndRace && gs != GameState::SoloRace) return;
    callQueued_ = true;
    std::shared_ptr<bool> alive = alive_;
    host_.runOnGameThread([this, alive] {
        if (!*alive) return;
        callQueued_ = false;
        if (!active()) return;
        GameState g = host_.gameState();
        if (g != GameState::EndRace && g != GameState::SoloRace) return;
        HostResult r = host_.returnToMenu();
        Leave l = leaveOutcome(r, forever());
        if (l == Leave::Sent) {
            leaveSent_ = true;
            leaveSentAt_ = host_.nowMs();
        } else if (l == Leave::Manual) {
            // the host can't leave this map (TMNF/TMUF before Horizon Client 0.3.4, or with Competition Patch)
            manualLeave_ = true;
            notice_ = manualLeaveNotice(goalReached_);
            host_.log(LogInfo, std::string("the player quits the map himself: ") + resultText(r));
        } else if (l == Leave::Retry) {
            retryAt_ = host_.nowMs() + 500;  // the game is busy with its own race status (finish, restart)
        } else {
            retryAt_ = host_.nowMs() + 1000;
            host_.log(LogWarn, std::string("return to menu: ") + resultText(r));
        }
    });
}

void RunController::beginMap() {
    releaseMap(cur_);
    cur_ = pending_;
    pending_.reset();
    SessionMap sm;
    sm.id = cur_->tmx.id;
    sm.uid = cur_->uid;
    sm.name = cur_->name;
    sm.author = cur_->author;
    sm.medals = cur_->medals;
    session_->mapStarted(sm);
    mapSites_.push_back(cur_->site);
    phase_ = Phase::Playing;
    onOurMap_ = true;
    userLeft_ = goalReached_ = waitUser_ = raceEnded_ = reloading_ = resumeAfterMenu_ = false;
    curReplay_.clear();
    notice_.clear();
    error_.clear();
    loadFailures_ = 0;
    host_.log(LogInfo, "map started: " + std::to_string(sm.id) + " " + stripTmCodes(sm.name));
}

void RunController::mapResolved(bool goal) {
    double now = host_.nowMs();
    replays_.resize(session_->history().size());
    if (!replays_.empty()) replays_.back() = curReplay_;
    curReplay_.clear();
    goalReached_ = goal;
    goalAt_ = now;
    replayTried_ = false;
    raceEnded_ = false;
    leaveSent_ = false;
    retryAt_ = 0;
    phase_ = Phase::Leaving;
    if (session_->state() == State::Over) {
        endRun("timer");
        return;
    }
    waitUser_ = goal && !settings_.autoAdvance;
    advanceAt_ = goal ? now + settings_.advanceDelayS * 1000.0 : now;
    writeCheckpoint();
    pump();
}

void RunController::writeCheckpoint() {
    const std::string path = history_.checkpointPath();
    if (path.empty() || !session_) return;
    History::writeRun(path, runToJson(snapshot("interrupted")));  // a small file; a failure only loses the safety net
}

RunRecord RunController::snapshot(const char* by) const {
    RunRecord r;
    r.game = host_.gameName();
    r.site = sitesLabel(sites_);
    r.mode = modeKey(cfg_.mode);
    r.goal = Session::goalKey(cfg_.goal);
    r.timeLimitMs = cfg_.mode == Mode::FreePlay ? 0 : cfg_.startMs;
    r.started = started_;
    r.ended = by[0] ? isoLocalTime() : std::string();
    r.endedBy = by;
    if (!session_) return r;
    r.elapsedMs = session_->elapsedMs();
    r.authors = session_->authorCount();
    r.golds = session_->goldCount();
    r.skips = session_->skipCount();
    const std::vector<HistoryEntry>& h = session_->history();
    for (size_t i = 0; i < h.size(); ++i) {
        RunMapRecord m;
        m.tmxId = h[i].map.id;
        m.uid = h[i].map.uid;
        m.name = h[i].map.name;
        m.author = h[i].map.author;
        m.result = resultKey(h[i].result);
        m.medal = Session::medalName(h[i].medal);
        m.bestMs = h[i].bestMs;
        m.spentMs = h[i].spentMs;
        m.medals = h[i].map.medals;
        if (i < replays_.size()) m.replay = replays_[i];
        m.site = siteHost(i < mapSites_.size() ? mapSites_[i] : site_);
        r.maps.push_back(m);
    }
    return r;
}

void RunController::endRun(const char* by) {
    if (session_ && session_->state() != State::Over) session_->stop();
    fetcher_.requestStop();  // a download in progress is thrown away when it ends; nothing new starts
    // a map the game is loading right now (Loading: PlayMapFile sent) keeps its file: the game reads it.
    // Every queued call of ours checks active() first, so no map is started after this.
    if (pending_ && phase_ != Phase::Loading) deleteFile(pending_->path);
    releaseMap(pending_);
    releaseMap(cur_);
    releaseMap(next_);
    injected_.clear();
    phase_ = Phase::Over;
    notice_.clear();
    if (!session_) return;

    last_ = snapshot(by);
    // listed in History at once, the file written by a small thread (update() reports the outcome)
    lastPath_ = history_.add(last_);
    if (saver_.joinable()) saver_.join();  // the previous run's file: long written by now
    saveState_ = 0;
    if (lastPath_.empty()) {
        setError("Could not save the run file.");
    } else {
        std::string path = lastPath_, json = runToJson(last_), cp = history_.checkpointPath();
        saver_ = std::thread([this, path, json, cp] {
            const bool ok = History::writeRun(path, json);
            if (ok && !cp.empty()) deleteFile(cp);  // the run is saved for real now
            saveState_ = ok ? 1 : 2;
        });
    }
    host_.log(LogInfo, std::string("run ended (") + by + "): AT " + std::to_string(last_.authors) + ", gold " +
                           std::to_string(last_.golds) + ", skips " + std::to_string(last_.skips));
}

// ------------------------------------------------------------------ game events

void RunController::onEvent(const GameEvent& e) {
    if (e.type == EventType::RaceStart || e.type == EventType::Checkpoint || e.type == EventType::Finish)
        hostHasRaceEvents_ = true;
    if (!active()) return;
    switch (e.type) {
    case EventType::MapLoaded:
        loadedUid_ = e.mapUid;
        mapLoadedAt_ = host_.nowMs();
        if (phase_ == Phase::Playing && cur_) {
            onOurMap_ = sameUid(e.mapUid, cur_->uid);
            // another map without MENU_ENTERED before it (OpenTMF: from the result screen): left all the same, offer Resume
            if (!onOurMap_ && !userLeft_ && hostHasRaceEvents_) {
                userLeft_ = true;
                notice_ = "You left the map. Resume it or skip it.";
            }
        }
        return;
    case EventType::RaceStart: {
        std::string uid = e.hasMap ? e.mapUid : loadedUid_;
        raceEnded_ = false;
        if (phase_ == Phase::Loading && pending_) {
            if (sameUid(uid, pending_->uid)) beginMap();
            else setError("A different map is running; waiting for the randomizer map.");
        } else if (phase_ == Phase::Playing && cur_) {
            onOurMap_ = sameUid(uid, cur_->uid);
            if (onOurMap_) {
                userLeft_ = reloading_ = false;
                notice_.clear();
            }
        }
        return;
    }
    case EventType::Finish:
        if (phase_ != Phase::Playing || !onOurMap_ || userLeft_ || !e.isLocalPlayer || !e.solo) return;
        {
            FinishOutcome o = session_->finish(e.timeMs);
            if (o.accepted)
                host_.log(LogInfo, "finish " + formatMs(e.timeMs) + " (" + Session::medalName(o.medal) + ")" +
                                       (o.counted ? ", goal" : ""));
            if (o.counted) mapResolved(true);
        }
        return;
    case EventType::RaceEnd:
        raceEnded_ = true;
        if (phase_ == Phase::Leaving && goalReached_ && settings_.replayAutosave && host_.canSaveReplay() && !replayTried_ &&
            cur_) {
            replayTried_ = true;
            std::string name = "LegacyRandomizer" LR_SEP + fileStampLocal() + "_" + std::to_string(cur_->tmx.id) + "_" +
                               Session::medalName(bestMedal()) + ".Replay.Gbx";
            HostResult r = host_.saveReplay(name);
            if (r == HostResult::Ok && !replays_.empty()) replays_.back() = name;
            else if (r != HostResult::Ok) host_.log(LogWarn, std::string("replay save: ") + resultText(r));
        }
        return;
    case EventType::MenuEntered:
        if (phase_ == Phase::Playing && !reloading_) {
            userLeft_ = true;
            onOurMap_ = false;
        }
        return;
    case EventType::ReplaySaved:
        if (phase_ == Phase::Leaving && !replays_.empty()) replays_.back() = e.replayPath;
        else if (phase_ == Phase::Playing) curReplay_ = e.replayPath;
        return;
    case EventType::OnlineChanged:
        if (e.online) notice_ = "Paused: the randomizer does nothing in net play.";
        else notice_.clear();
        return;
    case EventType::Respawn:
    case EventType::Checkpoint:
    case EventType::GameStateChanged: return;
    }
}

} // namespace lr
