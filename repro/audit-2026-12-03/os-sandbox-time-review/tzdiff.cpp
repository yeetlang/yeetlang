// The module's own tz-database reader, checked against the C library's (TZ + localtime_r,
// single-threaded here, which is where that method is sound): every zone, random instants.
#include "yeet_foundation_time.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <map>
using namespace Yeet::Foundation::Time;
int main(int argc, char** argv) {
    int perZone = argc > 1 ? atoi(argv[1]) : 400;
    namespace fs = std::filesystem;
    std::vector<std::string> zones;
    for (auto& e : fs::recursive_directory_iterator("/usr/share/zoneinfo")) {
        if (!e.is_regular_file()) continue;
        std::string rel = fs::relative(e.path(), "/usr/share/zoneinfo").string();
        if (rel.rfind("posix/", 0) == 0 || rel.rfind("right/", 0) == 0 || rel.find('.') != std::string::npos || rel == "leapseconds" || rel == "posixrules") continue;
        FILE* f = fopen(e.path().c_str(), "rb"); char magic[4] = {0}; if (f) { size_t n = fread(magic, 1, 4, f); (void)n; fclose(f); }
        if (memcmp(magic, "TZif", 4) == 0) zones.push_back(rel);
    }
    std::mt19937_64 rng(42);
    long checks = 0, fmtDiff = 0, backDiff = 0, backAmbiguous = 0; std::map<std::string, std::string> examples;
    const char* spec = "%Y-%m-%d %H:%M:%S %Z %z";
    for (auto& zone : zones) {
        for (int k = 0; k < perZone; ++k) {
            // 1850..2150, with extra weight on 1970..2040
            int64_t t = (k % 3 == 0) ? (int64_t)(rng() % 2208988800ULL) : (int64_t)(rng() % 9467280000ULL) - 3786825600LL;
            Date d = Date::_at(t);
            std::string mine = d.formatSpecZone(spec, zone);
            setenv("TZ", zone.c_str(), 1); tzset();
            time_t tt = (time_t)t; struct tm tm; localtime_r(&tt, &tm); char buf[128]; strftime(buf, sizeof buf, spec, &tm);
            ++checks;
            if (mine != buf) { ++fmtDiff; if (examples.size() < 6) examples[zone] = "t=" + std::to_string(t) + " mine \"" + mine + "\" libc \"" + buf + "\""; }
            // and back: the libc wall fields, through ymdhmsZone
            int64_t back = Date::ymdhmsZone(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, zone).get_timestamp();
            if (back != t) {
                // the same wall time one hour (or the zone's shift) earlier is the ambiguous case: allowed, counted
                struct tm tm2; time_t b2 = (time_t)back; localtime_r(&b2, &tm2);
                bool sameWall = tm2.tm_hour == tm.tm_hour && tm2.tm_min == tm.tm_min && tm2.tm_sec == tm.tm_sec && tm2.tm_mday == tm.tm_mday;
                if (sameWall && back < t) ++backAmbiguous; else { ++backDiff; if (examples.size() < 6) examples[zone + " (back)"] = "t=" + std::to_string(t) + " came back as " + std::to_string(back); }
            }
        }
    }
    printf("%zu zones, %ld instants: %ld formatted differently from the C library; converting the wall time back: %ld wrong, %ld the earlier of two equal wall times\n",
           zones.size(), checks, fmtDiff, backDiff, backAmbiguous);
    for (auto& e : examples) printf("   %s: %s\n", e.first.c_str(), e.second.c_str());
}
