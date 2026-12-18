// Which cores hand tracking runs on (tracker_cpus). The Frame's CPU mixes slow little cores (cpu0-1, Cortex-A520)
// with fast ones, and SteamOS starts user programs on cpu0-4 (/etc/systemd/user.conf). Left to the scheduler, about
// one tracking frame in ten ran on a little core, and one of the model's two threads sat on cpu1 all the time; the
// hand model takes ~5x as long there (2026-12-06, both hands: 97 ms on cpu1, 19 ms on cpu2-4). So the tracking
// thread and the model's threads (made when the backend starts, they inherit it) stay on the fastest of the cores
// we're given; background work (hand search) goes back to all of them.
// Reads sysfs only (no root). On non-Linux builds nothing is moved.
#pragma once

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "common/cpu_watch.h"

namespace fht {

// "2-4,7" -> {2, 3, 4, 7}. Empty if it isn't a list of cores.
inline std::vector<int> parse_cpu_list(const std::string& s) {
    std::vector<int> out;
    size_t i = 0;
    auto num = [&](int& v) {
        size_t st = i;
        v = 0;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9' && v < 4096) v = v * 10 + (s[i++] - '0');
        return i > st && v < 4096;
    };
    while (i < s.size()) {
        while (i < s.size() && s[i] == ' ') ++i;
        int a, b;
        if (!num(a)) return {};
        b = a;
        if (i < s.size() && s[i] == '-') {
            ++i;
            if (!num(b) || b < a) return {};
        }
        for (int c = a; c <= b; ++c)
            if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
        while (i < s.size() && s[i] == ' ') ++i;
        if (i < s.size() && (s[i++] != ',' || i == s.size())) return {};
    }
    std::sort(out.begin(), out.end());
    return out;
}

// {2, 3, 4, 7} -> "2-4,7"
inline std::string format_cpu_list(const std::vector<int>& cpus) {
    std::string s;
    for (size_t i = 0; i < cpus.size();) {
        size_t j = i;
        while (j + 1 < cpus.size() && cpus[j + 1] == cpus[j] + 1) ++j;
        s += (s.empty() ? "" : ",") + std::to_string(cpus[i]) + (j > i ? "-" + std::to_string(cpus[j]) : "");
        i = j + 1;
    }
    return s;
}

// From each core's capacity (the kernel's relative speed, 1024 = fastest in the system; -1 unknown): the cores
// within 3/4 of the fastest. All of them if any capacity is unknown.
inline std::vector<int> fastest_cpus(const std::vector<std::pair<int, long>>& capacity) {
    long top = 0;
    bool unknown = false;
    for (const auto& c : capacity) {
        top = std::max(top, c.second);
        unknown = unknown || c.second <= 0;
    }
    std::vector<int> out;
    for (const auto& c : capacity)
        if (unknown || c.second * 4 >= top * 3) out.push_back(c.first);
    return out;
}

#ifdef __linux__
// The calling thread's allowed cores.
inline std::vector<int> thread_cpus() {
    std::vector<int> out;
    cpu_set_t s;
    CPU_ZERO(&s);
    if (sched_getaffinity(0, sizeof(s), &s) != 0) return out;
    for (int c = 0; c < CPU_SETSIZE; ++c)
        if (CPU_ISSET(c, &s)) out.push_back(c);
    return out;
}

// Keep the calling thread (and threads it starts from now on) on these cores.
inline bool pin_thread(const std::vector<int>& cpus) {
    if (cpus.empty()) return false;
    cpu_set_t s;
    CPU_ZERO(&s);
    for (int c : cpus)
        if (c >= 0 && c < CPU_SETSIZE) CPU_SET(c, &s);
    return sched_setaffinity(0, sizeof(s), &s) == 0;
}

inline long cpu_capacity(int cpu) {
    return static_cast<long>(read_sys_num("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpu_capacity", -1));
}

// The core the calling thread is on right now (-1 unknown).
inline int current_cpu() { return sched_getcpu(); }
#else
inline int current_cpu() { return -1; }
inline std::vector<int> thread_cpus() { return {}; }
inline bool pin_thread(const std::vector<int>&) { return false; }
inline long cpu_capacity(int) { return -1; }
#endif

// The cores the tracker was started with (captured the first time this is called, before anything is moved).
inline const std::vector<int>& process_cpus() {
    static const std::vector<int> cpus = thread_cpus();
    return cpus;
}

// A slow core: not among the fastest of the cores the tracker was started with (the Frame: cpu0-1). Unknown = no.
inline bool is_slow_cpu(int cpu) {
    static const std::vector<int> fast = [] {
        std::vector<std::pair<int, long>> cap;
        for (int c : process_cpus()) cap.push_back({c, cpu_capacity(c)});
        return fastest_cpus(cap);
    }();
    return cpu >= 0 && !fast.empty() && std::find(fast.begin(), fast.end(), cpu) == fast.end();
}

// Background work (hand search): back on every core the tracker was started with.
inline void unpin_thread() {
    if (!process_cpus().empty()) pin_thread(process_cpus());
}

// Moves the calling thread to the cores `setting` asks for and says where it went, for the log:
// auto = the fastest of the cores we were started with; all = leave it to the scheduler; or a list ("2-4").
inline std::string place_tracking_thread(const std::string& setting) {
    const std::vector<int>& start = process_cpus();
    if (start.empty()) return "where the scheduler puts it (core placement unavailable)";
    if (setting == "all") return "cpu " + format_cpu_list(start) + ", where the scheduler puts it (tracker_cpus = all)";
    std::vector<int> want;
    std::string why;
    if (setting.empty() || setting == "auto") {
        std::vector<std::pair<int, long>> caps;
        for (int c : start) caps.push_back({c, cpu_capacity(c)});
        want = fastest_cpus(caps);
        why = "the fastest of cpu " + format_cpu_list(start);
        if (want.empty() || want == start) return "cpu " + format_cpu_list(start) + " (all equally fast)";
    } else {
        want = parse_cpu_list(setting);
        why = "tracker_cpus";
        if (want.empty()) return "cpu " + format_cpu_list(start) + " (tracker_cpus = \"" + setting + "\" isn't a list of cores like 2-4)";
    }
    if (!pin_thread(want)) return "cpu " + format_cpu_list(start) + " (couldn't move to cpu " + format_cpu_list(want) + ")";
    return "cpu " + format_cpu_list(want) + " (" + why + "); hand search on cpu " + format_cpu_list(start);
}

}  // namespace fht
