#include "cheatedsrc.h"

namespace lr {

void CheatedSource::start(const std::string& path, bool doDownload) {
    path_ = path;
    auto l = std::make_shared<CheatedList>();
    if (loadCheatedList(path_, *l))
        host_.log(LogInfo, "cheated map list: " + std::to_string(l->count()) + " maps (from " + (l->updated.empty() ? "?" : l->updated) + ")");
    {
        std::lock_guard<std::mutex> g(mu_);
        list_ = l;
    }
    if (doDownload) download();
}

void CheatedSource::refresh() {
    if (!tried_) download();
}

void CheatedSource::download() {
    if (busy_ || path_.empty() || !host_.cheatedListDownload()) return;
    tried_ = true;
    if (thread_.joinable()) thread_.join();
    busy_ = true;
    std::shared_ptr<HttpCancel> cancel = cancel_;
    thread_ = std::thread([this, cancel] {
        CheatedList fresh;
        std::string why;
        if (downloadCheatedList(fresh, why, cancel)) {
            const size_t n = fresh.count();
            const bool saved = saveCheatedList(path_, fresh);
            {
                std::lock_guard<std::mutex> g(mu_);
                list_ = std::make_shared<CheatedList>(std::move(fresh));
            }
            host_.log(saved ? LogInfo : LogWarn, "cheated map list downloaded: " + std::to_string(n) + " maps" + (saved ? "" : " (file not written)"));
        } else if (!cancel->cancelled()) {
            host_.log(LogWarn, "cheated map list: download failed (" + why + "), the last copy stays");
        }
        busy_ = false;
    });
}

void CheatedSource::stop() {
    cancel_->cancel();
    if (thread_.joinable()) thread_.join();
}

std::shared_ptr<const CheatedList> CheatedSource::list() {
    std::lock_guard<std::mutex> g(mu_);
    return list_;
}

} // namespace lr
