// The community list of cheated / unfinishable TMX maps ("100% TMX Project" sheet, public Google sheet).
// One tab per exchange (TMNF-X, TMUF-X, TMN-X, TMS-X, TMO-X) plus "Hidden Tracks" (a site column per row).
// Every listed TrackID is excluded from the random picks. The list is downloaded once per start in the background
// and kept in a file of the plugin's data folder, so it also works offline.
#pragma once
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "tmx.h"

namespace lr {

struct CheatedList {
    std::map<Site, std::set<long long>> ids;
    std::string updated;  // local date of the last successful download, "" never
    size_t count() const;
    bool has(Site s, long long id) const;
};

// CSV with quotes ("" inside, commas and line breaks in quoted cells); empty rows kept as empty vectors.
std::vector<std::vector<std::string>> parseCsv(const std::string& text);

// One exported tab: the rows after the header row (the row with a "TrackID" cell). A tab whose header has an
// "Original Sheet" column (Hidden Tracks) names the site per row; else every id belongs to `site`.
// Rows without a numeric TrackID are skipped. Adds to `out`, returns the number of ids added.
size_t parseCheatedTab(const std::string& csv, Site site, CheatedList& out);

// The tabs of the sheet: export URL per tab and its site (Hidden Tracks: site per row, `site` unused).
struct CheatedTab {
    const char* gid;
    Site site;
    const char* name;
};
const std::vector<CheatedTab>& cheatedTabs();
std::string cheatedTabUrl(const CheatedTab& t);

// File: "# updated <date>" then "<site name> <id>" per line. false: missing or unreadable.
bool loadCheatedList(const std::string& path, CheatedList& out);
bool saveCheatedList(const std::string& path, const CheatedList& l);

// Downloads every tab (short timeout). false + why when any tab failed (then nothing is replaced by the caller).
bool downloadCheatedList(CheatedList& out, std::string& why, const std::shared_ptr<HttpCancel>& cancel);

} // namespace lr
