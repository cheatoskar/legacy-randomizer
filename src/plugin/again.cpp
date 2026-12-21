#include "again.h"

#include "util.h"

namespace lr {

const char* playAgainRefusal(bool runActive, const char* pause, bool inMainMenu) {
    if (runActive) return "Stop the run first.";
    if (pause) return pause;
    if (!inMainMenu) return "Go to the main menu first.";
    return nullptr;
}

bool siteFromHost(const std::string& host, Site* out) {
    const Site all[] = {Site::TMNF, Site::TMUF, Site::TMN_ESWC, Site::TMS, Site::TMO};
    for (Site s : all) {
        if (host == siteHost(s)) {
            *out = s;
            return true;
        }
    }
    return false;
}

PlayAgain::~PlayAgain() { stop(); }

void PlayAgain::stop() {
    cancel_->cancel();  // else the game waits on exit until the download has ended or timed out, twice (one retry)
    if (thread_.joinable()) thread_.join();
}

bool PlayAgain::request(Site site, long long tmxId, const std::string& folder) {
    if (busy_) return false;
    if (thread_.joinable()) thread_.join();
    busy_ = true;
    done_ = false;
    thread_ = std::thread([this, site, tmxId, folder] {
        ensureDir(folder);
        const std::string path = folder + mapFileName(site, tmxId);
        HttpOptions o;
        o.timeoutMs = 15000;
        o.retries = 1;
        o.cancel = cancel_;
        const TmxError e = downloadMap(site, tmxId, path, nullptr, o);
        {
            std::lock_guard<std::mutex> g(m_);
            ok_ = e.ok();
            result_ = e.ok() ? path : e.message;
        }
        done_ = true;
        busy_ = false;
    });
    return true;
}

bool PlayAgain::take(std::string* path, bool* ok) {
    if (!done_) return false;
    done_ = false;
    std::lock_guard<std::mutex> g(m_);
    *path = result_;
    *ok = ok_;
    return true;
}

} // namespace lr
