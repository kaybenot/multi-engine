#include "me/core/UserFolders.h"

#include <cstdlib>
#include <cstring>

namespace me {

namespace fs = std::filesystem;

fs::path userCacheFolder(const std::string& company, const std::string& product) {
    const auto safe = [](const std::string& name) {  // as the prefs folder's names
        std::string out;
        for (const unsigned char c : name) out += (c < 32 || std::strchr("<>:\"/\\|?*", c)) ? '_' : static_cast<char>(c);
        while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
        while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
        return out;
    };
    fs::path base;
#ifdef _WIN32
    if (const wchar_t* local = _wgetenv(L"LOCALAPPDATA")) base = local;
#elif defined(__APPLE__)
    if (const char* home = std::getenv("HOME")) base = fs::path(home) / "Library" / "Caches";
#else
    if (const char* cache = std::getenv("XDG_CACHE_HOME"); cache && *cache) base = cache;
    else if (const char* home = std::getenv("HOME"); home && *home) base = fs::path(home) / ".cache";
#endif
    if (base.empty()) return {};
    const auto u8 = [](const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); };
    const std::string c = safe(company);
    std::string p = safe(product);
    if (p.empty()) p = "Game";
    return c.empty() ? base / u8(p) : base / u8(c) / u8(p);
}

}  // namespace me
