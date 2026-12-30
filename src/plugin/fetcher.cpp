#include "fetcher.h"

#include <chrono>
#include <cstdio>
#include <map>

#ifndef LR_PORTABLE
#include <windows.h>
#include <objbase.h>
#else
#include <filesystem>
#endif

#include "util.h"

#include <random>
#include <vector>

namespace lr {

// ------------------------------------------------------------------ Fetcher (game thread)

void Fetcher::start(const Job& job) {
    retire();
    reap();
    cur_.reset(new FetchWorker(log_));
    cur_->start(job);
}

void Fetcher::requestStop() {
    retire();
    reap();
}

void Fetcher::stop() {
    retire();
    for (auto& w : old_) w->requestStop();  // all cancelled first, then joined
    old_.clear();                           // ~FetchWorker joins
}

void Fetcher::retire() {
    if (!cur_) return;
    cur_->requestStop();
    old_.push_back(std::move(cur_));
}

void Fetcher::reap() {
    for (size_t i = 0; i < old_.size();) {
        if (old_[i]->finished()) old_.erase(old_.begin() + static_cast<long>(i));  // join is instant
        else ++i;
    }
}

// ------------------------------------------------------------------ FetchWorker

void FetchWorker::start(const Job& job) {
    // single use: one worker per run (Fetcher makes a new one), so nothing to stop here
    if (thread_.joinable()) return;
    {
        std::lock_guard<std::mutex> l(mu_);
        job_ = job;
        taken_.assign(job_.sources.size(), 0);
        stop_ = false;
        wake_ = false;
        ready_.reset();
        status_ = "Starting";
        lastFailed_ = false;
        failures_ = 0;
    }
    ensureDir(job.folder);
    thread_ = std::thread([this] { loop(); });
}

void FetchWorker::requestStop() {
    {
        std::lock_guard<std::mutex> l(mu_);
        stop_ = true;
        // a prefetched map that will never be played
        if (ready_) deleteFile(ready_->path);
        ready_.reset();
    }
    cancel_->cancel();  // a blocking HTTP call of the worker returns now
    cv_.notify_all();
}

void FetchWorker::stop() {
    requestStop();
    if (thread_.joinable()) thread_.join();
}

std::shared_ptr<PreparedMap> FetchWorker::take() {
    std::shared_ptr<PreparedMap> m;
    {
        std::lock_guard<std::mutex> l(mu_);
        m = std::move(ready_);
        ready_.reset();
        if (m) {
            if (Source* s = source(m->site)) s->exclude.insert(m->tmx.id);
            for (size_t i = 0; i < job_.sources.size(); ++i)
                if (job_.sources[i].site == m->site) ++taken_[i];
        }
    }
    cv_.notify_all();
    return m;
}

std::shared_ptr<PreparedMap> FetchWorker::peek() {
    std::lock_guard<std::mutex> l(mu_);
    return ready_;
}

bool FetchWorker::hasReady() {
    std::lock_guard<std::mutex> l(mu_);
    return ready_ != nullptr;
}

FetchWorker::Source* FetchWorker::source(Site site) {
    for (Source& s : job_.sources)
        if (s.site == site) return &s;
    return nullptr;
}

void FetchWorker::exclude(Site site, long long id) {
    std::lock_guard<std::mutex> l(mu_);
    if (Source* s = source(site)) s->exclude.insert(id);
}

void FetchWorker::retryNow() {
    {
        std::lock_guard<std::mutex> l(mu_);
        wake_ = true;
    }
    cv_.notify_all();
}

std::string FetchWorker::status() {
    std::lock_guard<std::mutex> l(mu_);
    return status_;
}

bool FetchWorker::lastFailed() {
    std::lock_guard<std::mutex> l(mu_);
    return lastFailed_;
}

int FetchWorker::failures() {
    std::lock_guard<std::mutex> l(mu_);
    return failures_;
}

std::string FetchWorker::note() {
    std::lock_guard<std::mutex> l(mu_);
    std::string n;
    n.swap(note_);
    return n;
}

bool FetchWorker::excluded(Site site, long long id) {
    std::lock_guard<std::mutex> l(mu_);
    Source* s = source(site);
    return s && s->exclude.count(id) != 0;
}

void FetchWorker::loop() {
#ifndef LR_PORTABLE
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
    {
        Job copy;
        {
            std::lock_guard<std::mutex> l(mu_);
            copy.autosaveDirs = job_.autosaveDirs;
            copy.autosaveCache = job_.autosaveCache;
        }
        try {
            scanAutosaves(copy);
        } catch (const std::exception& ex) {  // out of this thread it would end the game
            if (log_) log_(LogWarn, std::string("autosaves: ") + ex.what());
        }
        try {
            loadTmxReplays();
        } catch (const std::exception& ex) {
            if (log_) log_(LogWarn, std::string("TMX replays: ") + ex.what());
        }
    }
    rng_.seed(std::random_device{}() ^ static_cast<unsigned>(std::chrono::steady_clock::now().time_since_epoch().count()));
    for (;;) {
        {
            std::unique_lock<std::mutex> l(mu_);
            cv_.wait(l, [this] { return stop_ || !ready_; });
            if (stop_) break;
        }
        PreparedMap m;
        std::string err;
        bool ok = false;
        try {
            ok = fetchOne(m, err);
        } catch (const std::exception& ex) {
            err = ex.what();
        }
        std::unique_lock<std::mutex> l(mu_);
        if (stop_) {
            if (ok) deleteFile(m.path);
            break;
        }
        if (ok) {
            ready_ = std::make_shared<PreparedMap>(std::move(m));
            status_ = "ready";
            lastFailed_ = false;
            failures_ = 0;
            continue;
        }
        ++failures_;
        lastFailed_ = true;
        // back-off: 2, 5, 10, 20, 30 s ...
        static const int kWait[] = {2, 5, 10, 20, 30};
        int wait = exhausted_ ? 600 : kWait[failures_ - 1 < 4 ? failures_ - 1 : 4];  // new maps take a while
        status_ = err + " (retry in " + std::to_string(wait) + " s)";
        if (log_) log_(LogWarn, "fetch failed: " + err);
        wake_ = false;
        cv_.wait_for(l, std::chrono::seconds(wait), [this] { return stop_ || wake_; });
        if (stop_) break;
    }
#ifndef LR_PORTABLE
    if (SUCCEEDED(co)) CoUninitialize();
#endif
    done_ = true;
}

bool FetchWorker::fetchOne(PreparedMap& out, std::string& err) {
    // the site of this map: the only one, or of two a coin flip / the one with fewer maps so far
    std::vector<Source> order;
    Job job;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (job_.sources.empty()) {
            err = "no TMX site to pick from";
            return false;
        }
        size_t first = 0;
        if (job_.sources.size() > 1) {
            first = std::uniform_int_distribution<size_t>(0, job_.sources.size() - 1)(rng_);
            if (job_.evenSites)
                for (size_t i = 0; i < job_.sources.size(); ++i)
                    if (taken_[i] < taken_[first]) first = i;
        }
        for (size_t k = 0; k < job_.sources.size(); ++k) order.push_back(job_.sources[(first + k) % job_.sources.size()]);
        for (Source& s : order) s.exclude.clear();  // checked under the lock (excluded())
        job.folder = job_.folder;
        job.thumbs = job_.thumbs;
        status_ = std::string("Picking a random map on ") + siteHost(order[0].site);
    }
    HttpOptions http;
    http.timeoutMs = 10000;
    http.retries = 1;
    http.cancel = cancel_;
    int rejected = 0;
    long long startAt = 0;  // a map that was played before: the next pick starts from there (pickUnplayed)
    size_t which = 0;  // index into order; the other site is tried when this one fails
    for (int attempt = 0; attempt < 8; ++attempt) {
        Source& src = order[which];
        // environment first (chosen ones / equal distribution), then a random map of it
        // a pick from the list stays with the environment and style of the map it starts from
        if (!startAt && !src.environments.empty())
            src.filter.environment = src.environments[std::uniform_int_distribution<size_t>(0, src.environments.size() - 1)(rng_)];
        // several styles: one per request (TMX takes one tag per query)
        if (!startAt && !src.tags.empty()) src.filter.tag = src.tags[std::uniform_int_distribution<size_t>(0, src.tags.size() - 1)(rng_)];
        MapInfo info;
        TmxError e;
        exhausted_ = false;
        if (startAt) {  // the last random map was played before: one of the filter that was not
            long long id = 0;
            e = pickUnplayed(src, startAt, id, http);
            if (e.ok()) e = getMapInfo(src.site, id, info, http);
            if (e.ok() && !matchesFilter(info, src.filter)) { exclude(src.site, id); continue; }
        } else {
            e = getRandomMap(src.site, src.filter, info, http);
        }
        if (!e.ok()) {
            // everything of this environment or style was played: another one may have maps left
            if (exhausted_ && attempt < 7 && (src.environments.size() > 1 || src.tags.size() > 1)) {
                startAt = 0;
                continue;
            }
            if (which + 1 < order.size()) {
                if (log_) log_(LogWarn, std::string(siteHost(src.site)) + ": " + e.message + ", trying " + siteHost(order[which + 1].site));
                ++which;
                startAt = 0;
                continue;
            }
            err = e.message;
            return false;
        }
        const long long picked = info.id;
        if (excluded(src.site, picked)) { ++rejected; startAt = picked; continue; }
        if (!info.uid.empty() && finished_.count(info.uid)) {
            if (log_) log_(LogInfo, "map " + std::to_string(info.id) + " was finished before (autosave), next one");
            exclude(src.site, info.id);
            ++rejected;
            startAt = picked;
            continue;
        }
        {
            std::lock_guard<std::mutex> l(mu_);
            status_ = "Downloading map " + std::to_string(info.id);
        }
        // Only the file name is sanitised: the folder may contain spaces (TMLoader: "...\products\Horizon Host\data\...")
        std::string path = job.folder + mapFileName(src.site, info.id);
        std::string bytes;
        e = downloadMap(src.site, info.id, path, &bytes, http);
        if (!e.ok()) { err = "download of map " + std::to_string(info.id) + ": " + e.message; return false; }
        GbxMapHeader h = parseChallengeHeader(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
        if (!h.ok) {
            if (log_) log_(LogWarn, "map " + std::to_string(info.id) + " has an unreadable header (" + h.error + "), next one");
            exclude(src.site, info.id);
            deleteFile(path);
            continue;
        }
        if (!isRaceMap(h)) {
            if (log_) log_(LogInfo, "map " + std::to_string(info.id) + " is a " + h.mapType + " map, not a race, next one");
            exclude(src.site, info.id);
            deleteFile(path);
            continue;
        }
        if (!h.uid.empty() && finished_.count(h.uid)) {
            if (log_) log_(LogInfo, "map " + std::to_string(info.id) + " was finished before (autosave), next one");
            exclude(src.site, info.id);
            deleteFile(path);
            ++rejected;
            continue;
        }
        PreparedMap m;
        m.site = src.site;
        m.tmx = info;
        m.path = path;
        m.uid = !h.uid.empty() ? h.uid : info.uid;
        m.kind = h.kind;
        m.name = !h.name.empty() ? h.name : info.name;
        m.author = !h.author.empty() ? h.author : info.author;
        m.medals.authorMs = h.authorMs > 0 ? h.authorMs : info.authorMs;
        m.medals.goldMs = h.goldMs > 0 ? h.goldMs : info.goldMs;
        m.medals.silverMs = h.silverMs > 0 ? h.silverMs : info.silverMs;
        m.medals.bronzeMs = h.bronzeMs > 0 ? h.bronzeMs : info.bronzeMs;
        if (src.filter.requireAuthorTime && m.medals.authorMs <= 0) {
            if (log_) log_(LogInfo, "map " + std::to_string(info.id) + " has no author time, next one");
            exclude(src.site, info.id);
            deleteFile(path);
            continue;
        }
        if (m.medals.goldMs <= 0) {
            if (log_) log_(LogInfo, "map " + std::to_string(info.id) + " has no medal times, next one");
            exclude(src.site, info.id);
            deleteFile(path);
            continue;
        }
        // thumbnail: TMX screenshot, else the JPEG embedded in the map file (works offline too)
        std::string ierr;
        if (job.thumbs == ThumbSource::Tmx) {
            std::string img;
            if (downloadThumbnail(src.site, info.id, img, http).ok() && decodeImage(img, 512, 512, false, m.thumb, &ierr))
                m.thumbSource = "TMX";
        }
        if (job.thumbs != ThumbSource::Off && !m.thumb.ok() && !h.thumbnailJpeg.empty() &&
            decodeImage(h.thumbnailJpeg, 512, 512, true, m.thumb, &ierr))
            m.thumbSource = "map file";
        out = std::move(m);
        return true;
    }
    err = rejected ? "No map found that you have not played; loosen the filter" : "no usable map found";
    return false;
}

TmxError FetchWorker::pickUnplayed(const Source& src, long long start, long long& id, const HttpOptions& http) {
    std::set<long long> no;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (const Source* s = source(src.site)) no = s->exclude;
        status_ = std::string("Looking for a map you have not played on ") + siteHost(src.site);
    }
    return lr::pickUnplayed(
        [&](long long after, std::vector<TrackRef>& maps, bool& more) { return listMaps(src.site, src.filter, after, maps, more, http); }, start,
        [&](const TrackRef& t) { return no.count(t.id) != 0 || (!t.uid.empty() && finished_.count(t.uid) != 0); },
        [&](size_t n) { return std::uniform_int_distribution<size_t>(0, n - 1)(rng_); }, id, exhausted_);
}

void FetchWorker::loadTmxReplays() {
    std::string name;
    std::vector<Site> sites;
    {
        std::lock_guard<std::mutex> l(mu_);
        name = job_.tmxName;
        for (const Source& s : job_.sources) sites.push_back(s.site);
        if (!name.empty()) status_ = "Reading your replays on TMX";
    }
    if (name.empty()) return;
    // Kept for some hours: every run would ask for the same lists again, up to dozens of pages for a busy player.
    struct Known { std::chrono::steady_clock::time_point at; std::set<long long> ids; };
    static std::mutex knownMu;
    static std::map<std::pair<int, std::string>, Known> known;
    HttpOptions http;
    http.timeoutMs = 15000;
    http.retries = 1;
    http.cancel = cancel_;
    for (Site s : sites) {
        const auto key = std::make_pair(static_cast<int>(s), name);
        std::set<long long> ids;
        bool have = false;
        {
            std::lock_guard<std::mutex> l(knownMu);
            const auto it = known.find(key);
            if (it != known.end() && std::chrono::steady_clock::now() - it->second.at < std::chrono::hours(6)) {
                ids = it->second.ids;
                have = true;
            }
        }
        if (!have) {
            const TmxError e = getReplayMaps(s, name, ids, http);
            if (!e.ok()) {
                if (cancel_->cancelled()) return;
                if (log_) log_(LogWarn, std::string("TMX replays: ") + e.message);
                std::lock_guard<std::mutex> l(mu_);
                note_ = "Your TMX replays are not skipped: " + e.message + ".";
                continue;
            }
            std::lock_guard<std::mutex> l(knownMu);
            known[key] = {std::chrono::steady_clock::now(), ids};
        }
        if (log_) log_(LogInfo, std::string(siteHost(s)) + ": " + std::to_string(ids.size()) + " maps with a replay of yours are skipped");
        std::lock_guard<std::mutex> l(mu_);
        if (Source* src = source(s)) src->exclude.insert(ids.begin(), ids.end());
    }
}

} // namespace lr

namespace lr {

// Map uids of every replay in the Autosaves folders. A cache (file name, size, write time -> uid) keeps
// later starts fast; only new or changed replays are read (their first 64 KiB).
void FetchWorker::scanAutosaves(const Job& job) {
    finished_.clear();
    if (job.autosaveDirs.empty()) return;
    {
        std::lock_guard<std::mutex> l(mu_);
        status_ = "Scanning your autosave replays";
    }
    std::map<std::string, std::string> cache, fresh;
    std::string text;
    if (!job.autosaveCache.empty() && readFile(job.autosaveCache, text)) {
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
    int files = 0, read = 0;
#ifdef LR_PORTABLE
    for (const std::string& dir : job.autosaveDirs) {
        namespace fs = std::filesystem;
        std::error_code ec;
        for (fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            std::string name = fileNameUtf8(it->path());
            if (name.size() < 4 || (name.compare(name.size() - 4, 4, ".gbx") != 0 && name.compare(name.size() - 4, 4, ".Gbx") != 0 &&
                                    name.compare(name.size() - 4, 4, ".GBX") != 0))
                continue;
            ++files;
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
                ++read;
            }
            fresh[key] = uid;
            if (!uid.empty()) finished_.insert(uid);
            {
                std::lock_guard<std::mutex> l(mu_);
                if (stop_) return;
            }
        }
    }
#else
    for (const std::string& dir : job.autosaveDirs) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(toWide(dir + "*.gbx").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            ++files;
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
                    ++read;
                }
            }
            fresh[key] = uid;
            if (!uid.empty()) finished_.insert(uid);
            {
                std::lock_guard<std::mutex> l(mu_);
                if (stop_) { FindClose(h); return; }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
#endif
    if (!job.autosaveCache.empty() && read > 0) {
        std::string out;
        for (const auto& kv : fresh) out += kv.first + "|" + kv.second + "\n";
        writeFileAtomic(job.autosaveCache, out);
    }
    if (log_)
        log_(LogInfo, "autosaves: " + std::to_string(files) + " replays, " + std::to_string(finished_.size()) + " finished maps (" +
                          std::to_string(read) + " read, rest from cache)");
}

} // namespace lr
