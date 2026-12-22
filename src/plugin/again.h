// "Play": a map of an earlier run (or the last map) again, outside a run. The map is downloaded from its TMX site
// into <data>\maps\again\ on a worker thread, then handed to the host's play-map-file path on the game thread, with
// the same rules as the run's maps: the main menu only, never online or while the Competition Patch gate is closed.
#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include <thread>

#include "../core/tmx.h"

namespace lr {

// Why "Play" can't load a map now; nullptr: it can. pause: pauseReason() ("Paused online", ...), nullptr none.
const char* playAgainRefusal(bool runActive, const char* pause, bool inMainMenu);
// The TMX site of a host name as saved in the history ("tmuf.exchange"); false: not one of the five.
bool siteFromHost(const std::string& host, Site* out);

class PlayAgain {
public:
    PlayAgain() : cancel_(std::make_shared<HttpCancel>()) {}
    ~PlayAgain();
    // Starts the download; false: one is already running.
    bool request(Site site, long long tmxId, const std::string& folder);
    bool busy() const { return busy_; }
    // Once, when the download is done: the file path (ok) or the error text (!ok). false: nothing new.
    bool take(std::string* path, bool* ok);
    void stop();  // for good: cancels a running download and joins (quick)

private:
    std::shared_ptr<HttpCancel> cancel_;
    std::thread thread_;
    std::atomic<bool> busy_{false}, done_{false};
    std::mutex m_;
    std::string result_;
    bool ok_ = false;
};

} // namespace lr
