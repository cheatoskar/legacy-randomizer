// TMX (TrackMania Exchange) client for the TM1-family sites. HTTP goes through WinINet, or, when a host installs a
// transport (setHttpTransport; the OpenTMF build always does), through the host.
//
// Findings (checked live 2026-11-11): all five sites answer the old-style API
//   GET /api/tracks?<filters>&fields=...&count=N   (JSON {"More":..,"Results":[..]})
//   GET /trackrandom?<filters>                     (302 -> /trackshow/<id>, a real random pick)
//   GET /trackgbx/<id>                             (the .Challenge.Gbx)
// "/api/maps" (the TM2020-style API) does not exist here (404), and "random=1" on /api/tracks is
// ignored (always the same first row), so random picks go through /trackrandom and are verified
// against /api/tracks afterwards.
#pragma once
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace lr {

enum class Site { TMNF, TMUF, TMN_ESWC, TMS, TMO };

const char* siteHost(Site s);  // e.g. "tmnf.exchange"
const char* siteName(Site s);  // e.g. "TMNF"
// File name of a downloaded map, e.g. "TM_Sunrise_123.Challenge.Gbx": no spaces, no folder. Only this part
// is sanitised; the folder in front of it is taken as it is (it may contain spaces, e.g. "Horizon Host").
std::string mapFileName(Site s, long long id);

struct TmxFilter {
    // Author time window in ms. Used instead of the API's "Length" field, which is not usable
    // (unrelated to the real length). 0 = no bound.
    int authorTimeMinMs = 0;
    int authorTimeMaxMs = 0;
    // TMX environment id as returned in MapInfo::environment (TMUF: 1 Snow, 2 Desert, 3 Rally,
    // 4 Island, 5 Coast, 6 Bay, 7 Stadium; each site only has its own subset). 0 = any.
    int environment = 0;
    int difficulty = -1;  // 0 Beginner, 1 Intermediate, 2 Expert, 3 Lunatic; -1 = any
    int tag = -1;         // TMX tag id (see <site>/api/meta/tags); -1 = any
    bool excludeUnlimiter = true;     // drop maps with an Unlimiter version
    bool requireAuthorTime = true;    // drop maps without a validated author time
    int maxAttempts = 12;             // random picks before giving up

    // Search filters (TMX query names, checked live 2026-11-11 on
    // /api/tracks of tmnf, nations, sunrise and original: name, author, mood, routes, primarytype,
    // lbtype, uploadedafter/before, inscreenshot/infeatured/inhasrecord; vehicle on tmuf).
    std::string name;                 // part of the map name
    std::string author;               // uploader name (exact)
    int primaryType = 0;              // 0 Race (default: other types can't be played by the run), -1 any
    int moodMask = 0;                 // bits: 1 Sunrise, 2 Day, 4 Sunset, 8 Night; 0 any
    int routesMask = 0;               // bits: 1 Single, 2 Multi, 4 Symmetric; 0 any
    int lbType = -1;                  // 0 Standard, 1 Classic, 2 Nadeo, 3 Uncompetitive, 4 Beta, 5 Star; -1 any
    int vehicle = 0;                  // TMUF only: car by environment id (1..7), 0 any
    std::string uploadedAfter, uploadedBefore;  // "YYYY-MM-DD", "" none
    // hidden In* flags: -1 any, 0 no, 1 yes (index = TmxFlag)
    signed char flags[6] = {-1, -1, -1, -1, -1, -1};
};

// FlagReplays is never sent: on TMX, inreplays=1 returns no maps without a login (checked 2026-11-11).
enum TmxFlag { FlagScreenshot = 0, FlagFeatured, FlagHasRecord, FlagReplays, FlagLatestAuthor, FlagSupporter, FlagCount };
const char* tmxFlagQuery(int flag);  // "inscreenshot", ...
std::string urlEncode(const std::string& s);

struct MapInfo {
    Site site = Site::TMNF;
    long long id = 0;
    std::string uid, name, author;
    int authorMs = 0, goldMs = 0, silverMs = 0, bronzeMs = 0;  // 0 = unknown
    int environment = 0;
    int difficulty = -1;
    std::vector<int> tags;
    bool unlimiter = false;
    int mood = -1, routes = -1, primaryType = -1, car = -1;  // -1 unknown
    std::string downloadUrl;
};

struct TmxError {
    std::string message;  // empty = ok
    bool ok() const { return message.empty(); }
};

// Cancels the requests that carry it, from any thread: cancel() closes their open WinINet handles, so a
// blocking connect/send/read returns at once; every later request with it fails at once ("cancelled").
class HttpCancel {
public:
    void cancel();
    bool cancelled();
    // used by the request (tmx.cpp): register the open handles; false = already cancelled
    bool attach(void* net, void* con, void* req);
    // the request is done: true = it closes its handles itself, false = cancel() has closed them
    bool detach();
    // A transport that has no handles to close (setHttpTransport) registers what cancels its request instead:
    // cancel() calls it (once, outside the lock); clearAbort() when the request is done.
    // setAbort returns false when cancel() came first (the request must not start).
    bool setAbort(std::function<void()> fn);
    void clearAbort();

private:
    std::mutex mu_;
    bool cancelled_ = false;
    void* h_[3] = {nullptr, nullptr, nullptr};  // req, con, net
    std::function<void()> abort_;
};

struct HttpOptions {
    int timeoutMs = 15000;
    int retries = 1;  // extra attempts after the first
    std::shared_ptr<HttpCancel> cancel;  // optional
};

// GET of an https:// URL on any host, following up to 5 redirects (Google's CSV export answers 307 to its content
// host). Error for transport failures and statuses other than 2xx.
TmxError httpsGet(const std::string& url, const HttpOptions& o, std::string& body);

// Tests only: every request goes to host:port over plain HTTP (a local fake server). "" = off.
void setTestEndpoint(const std::string& host, int port);

// One HTTP request done by the host instead of by this library (OpenTMF: shared budgets, host allow list, TLS).
// verb is "GET" or "HEAD", url the full https:// address. Redirects are NOT followed: a 3xx comes back with its
// Location. Blocks until the answer is there (worker threads only). error is empty when an answer came, else the
// reason (timeout, host not allowed, cancelled ...). It must watch `cancel` (HttpCancel::setAbort).
struct HttpWireReply {
    int status = 0;
    std::string location, body, error;
};
using HttpTransport = std::function<void(const std::string& verb, const std::string& url, int timeoutMs,
                                         const std::shared_ptr<HttpCancel>& cancel, HttpWireReply& out)>;
void setHttpTransport(HttpTransport t);  // empty = back to WinINet (Windows builds); the portable build has no other

// --- pure helpers (no network, unit-tested) ---
std::string buildRandomPath(const TmxFilter& f);                 // "/trackrandom?..."
std::string buildInfoPath(long long id);                         // "/api/tracks?id=..&fields=.."
std::string downloadUrl(Site s, long long id);                   // "https://host/trackgbx/<id>"
// "/api/tracks?...": up to 1000 maps of the filter, those behind the map `after` (0 = from the start). after must be a map
// that exists; the order is TMX's own.
std::string buildListPath(const TmxFilter& f, long long after);
struct TrackRef { long long id = 0; std::string uid; };
TmxError parseListJson(const std::string& json, std::vector<TrackRef>& out, bool& more);
// Picks a map that was not played from a filter's list. The list is read from the map `start` on (a random one, so the
// pick is random too), to its end and then from its start: at most all of it once. TMX cannot leave out single maps.
// exhausted: the whole list was read, every map was played.
using ListFn = std::function<TmxError(long long after, std::vector<TrackRef>& out, bool& more)>;
TmxError pickUnplayed(const ListFn& list, long long start, const std::function<bool(const TrackRef&)>& played,
                      const std::function<size_t(size_t)>& random, long long& id, bool& exhausted);
// The user with exactly this name (any case) in an /api/users answer, 0 none (TMX finds parts of names too).
long long parseUserJson(const std::string& json, const std::string& name);
long long parseTrackIdFromLocation(const std::string& location); // "/trackshow/123" -> 123, else -1
// Parses the /api/tracks answer; fills the first result.
TmxError parseInfoJson(Site s, const std::string& json, MapInfo& out);
// True when the map satisfies the filter (also used to verify /trackrandom picks).
bool matchesFilter(const MapInfo& m, const TmxFilter& f);

// --- network ---
TmxError getMapInfo(Site s, long long id, MapInfo& out, const HttpOptions& o = HttpOptions());
TmxError getRandomMap(Site s, const TmxFilter& f, MapInfo& out, const HttpOptions& o = HttpOptions());
TmxError listMaps(Site s, const TmxFilter& f, long long after, std::vector<TrackRef>& out, bool& more, const HttpOptions& o = HttpOptions());
// "1846" -> 1846; 0 for everything that is not a plain number.
long long parseUserId(const std::string& text);
// Every map a user has a replay on (public, no login). A number is the user's id on this site, anything else the exact
// name. An unknown one is an error.
TmxError getReplayMaps(Site s, const std::string& userName, std::set<long long>& ids, const HttpOptions& o = HttpOptions());
// Downloads the .Challenge.Gbx to path (UTF-8; via a temp file, only replaced on success) and
// optionally returns the bytes.
TmxError downloadMap(Site s, long long id, const std::string& path, std::string* bytesOut = nullptr,
                     const HttpOptions& o = HttpOptions());
// The write step of downloadMap: bytes to path (UTF-8, taken as it is) via path + ".part" and a rename.
TmxError writeMapFile(const std::string& path, const std::string& bytes);

// Screenshot TMX shows for a map: GET /trackshow/<id>/image/1 (JPEG; checked live on
// sunrise.tm-exchange.com and tmnf.exchange 2026-11-11). Fails when the map has none.
std::string thumbnailPath(long long id);       // "/trackshow/<id>/image/1"
bool looksLikeImage(const std::string& bytes); // JPEG or PNG signature
TmxError downloadThumbnail(Site s, long long id, std::string& bytes, const HttpOptions& o = HttpOptions());

} // namespace lr
