// Rebuilt on every build (see CMakeLists.txt), so __DATE__/__TIME__ are the build time.
#include "app/version.hpp"

#include <cstdio>
#include <cstring>

#ifndef YOMI_VERSION
#define YOMI_VERSION "dev"
#endif

namespace yomi {

const char* appVersion() { return YOMI_VERSION; }

std::string versionLabel() {
    static const char* months = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char* d = __DATE__;  // "Nov 23 2026"
    char mon[4] = {d[0], d[1], d[2], 0};
    const char* hit = std::strstr(months, mon);
    int m = hit ? (int)(hit - months) / 3 + 1 : 0;
    int day = (d[4] == ' ' ? 0 : d[4] - '0') * 10 + (d[5] - '0');
    char buf[64];
    std::snprintf(buf, sizeof buf, "v%s · %02d-%02d %.5s", YOMI_VERSION, m, day, __TIME__);
    return buf;
}

}  // namespace yomi
