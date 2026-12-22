// Small helpers: UTF-8 paths, files, timestamps. Windows API by default; with LR_PORTABLE (the OpenTMF build:
// Windows x64, Android arm64, Linux) std::filesystem and the C library, paths with '/'.
#pragma once
#include <cstdio>
#ifdef LR_PORTABLE
#include <filesystem>
#endif
#include <string>
#include <vector>

// The folder separator of the paths the host gives us (Horizon: backslash, OpenTMF: slash).
#ifdef LR_PORTABLE
#define LR_SEP "/"
#else
#define LR_SEP "\\"
#endif

namespace lr {

#ifndef LR_PORTABLE
std::wstring toWide(const std::string& utf8);
std::string toUtf8(const std::wstring& w);
#else
std::string fileNameUtf8(const std::filesystem::path& p);  // the last part; never throws for odd names
#endif
FILE* openFile(const std::string& utf8Path, const char* mode);  // "rb" / "wb"; nullptr on failure
bool ensureDir(const std::string& utf8Dir);  // creates missing parents too
bool readFile(const std::string& utf8Path, std::string& out);
bool writeFileAtomic(const std::string& utf8Path, const std::string& data);  // via .tmp + rename
void deleteFile(const std::string& utf8Path);
std::vector<std::string> listFiles(const std::string& utf8Dir, const char* pattern);  // file names only
std::string isoLocalTime();      // "2026-11-11T10:22:05"
std::string fileStampLocal();    // "20261111-102205"
std::string jsonEscape(const std::string& s);
std::string formatMs(int ms);    // "0:42.310", "-:--.---" for <= 0
std::string formatClock(int ms); // timer: "47:12", "1:02:03"
std::vector<long long> parseIdList(const std::string& s);  // "123, 456 789" -> {123, 456, 789}

} // namespace lr
