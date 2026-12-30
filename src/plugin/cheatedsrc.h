// The cheated map list for the run (core/cheated.h): read from the data folder at start, refreshed once per start
// in the background. A failed download keeps the last copy (logged). Game thread: list(), status(); the download
// runs on its own thread and only swaps the list under a lock.
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "../core/cheated.h"
#include "host.h"

namespace lr {

class CheatedSource {
public:
    explicit CheatedSource(Host& host) : host_(host), cancel_(std::make_shared<HttpCancel>()) {}
    ~CheatedSource() { stop(); }

    void start(const std::string& path, bool download);  // load the file, then download once if asked
    void refresh();                                       // the toggle was switched on: download now (once)
    void stop();
    std::shared_ptr<const CheatedList> list();
    bool downloading() const { return busy_; }

private:
    void download();
    Host& host_;
    std::string path_;
    std::mutex mu_;
    std::shared_ptr<const CheatedList> list_ = std::make_shared<CheatedList>();
    std::shared_ptr<HttpCancel> cancel_;
    std::thread thread_;
    std::atomic<bool> busy_{false};
    bool tried_ = false;
};

} // namespace lr
