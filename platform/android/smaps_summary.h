#pragma once
// Where the process's memory is, by mapping, for the Android report's `smaps:` line:
// "smaps: /dev/mali0 3612+0 [anon:scudo:primary] 402+2890 ..." (resident+swapped MiB, largest first).
// Reads /proc/self/smaps (thousands of mappings, a few ms): call it every half minute, not per frame.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace wse::platform::android_mem {

// The group a mapping's name belongs to: anonymous names up to their first ':' or '-' after
// "anon:" ("[anon:dalvik-main space]" -> "[anon:dalvik"), files by top directory ("/system").
inline std::string smaps_group(const std::string& name) {
    if (name.empty()) return "[anon]";
    if (name.rfind("[anon:", 0) == 0) {
        if (name.rfind("[anon:scudo:", 0) == 0) return name;  // primary / secondary heap
        const std::size_t end = name.find_first_of(":-]", 6);
        return name.substr(0, end == std::string::npos ? name.size() : end) + "]";
    }
    if (name.rfind("/memfd:", 0) == 0) {
        const std::size_t end = name.find_first_of(" (", 7);
        return name.substr(0, end == std::string::npos ? name.size() : end);
    }
    if (name.rfind("/dev/", 0) == 0 || name[0] == '[') return name;
    if (name[0] == '/') {
        const std::size_t end = name.find('/', 1);
        return end == std::string::npos ? name : name.substr(0, end);
    }
    return name;
}

// "smaps: <group> <rss>+<swap> ..." for the `top` largest groups, MiB.
inline std::string smaps_summary_line(std::size_t top = 10U) {
    std::ifstream in("/proc/self/smaps");
    if (!in) return {};
    std::unordered_map<std::string, std::pair<std::uint64_t, std::uint64_t>> kib;  // rss, swap
    std::string line, group = "[anon]";
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        if (line.compare(0, 4, "Rss:") == 0) {
            kib[group].first += std::strtoull(line.c_str() + 4, nullptr, 10);
        } else if (line.compare(0, 5, "Swap:") == 0) {
            kib[group].second += std::strtoull(line.c_str() + 5, nullptr, 10);
        } else if (line.find('-') < line.find(' ') && line.find(' ') != std::string::npos &&
                   std::isxdigit(static_cast<unsigned char>(line[0])) != 0) {
            // A mapping header: "start-end perms offset dev inode [name]".
            std::size_t pos = 0;
            for (int field = 0; field < 5 && pos != std::string::npos; ++field) {
                pos = line.find(' ', pos);
                if (pos != std::string::npos) pos = line.find_first_not_of(' ', pos);
            }
            group = smaps_group(pos == std::string::npos ? std::string() : line.substr(pos));
        }
    }
    std::vector<std::pair<std::string, std::pair<std::uint64_t, std::uint64_t>>> rows(kib.begin(), kib.end());
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        return a.second.first + a.second.second > b.second.first + b.second.second;
    });
    std::string out = "smaps:";
    for (std::size_t i = 0; i < rows.size() && i < top; ++i) {
        out += " " + rows[i].first + " " + std::to_string((rows[i].second.first + 512U) / 1024U) + "+" +
               std::to_string((rows[i].second.second + 512U) / 1024U);
    }
    return out;
}

}  // namespace wse::platform::android_mem
