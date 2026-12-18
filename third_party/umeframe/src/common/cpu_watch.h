// What the CPU and battery were doing while tracking ran, for the tracker's 10 s log:
//  - CpuWatch: which core each tracking frame ran on and its clock at the frame's start and end (the one-hand
//    stutter was the clock dozing between frames: same work took 13 ms at full clock, 19 ms dozed).
//  - BatteryWatch: battery power draw, sampled about once a second, so power tests don't need an external meter.
// Both read sysfs only (no root). On non-Linux builds they report nothing.
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#ifdef __linux__
#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#include <unistd.h>
#endif

namespace fht {

inline bool read_sys(const std::string& path, std::string& out) {
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return false;
    char b[128];
    out.clear();
    if (std::fgets(b, sizeof b, f)) out = b;
    std::fclose(f);
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
    return !out.empty();
}

inline long long read_sys_num(const std::string& path, long long fallback = -1) {
    std::string s;
    if (!read_sys(path, s)) return fallback;
    try {
        return std::stoll(s);
    } catch (...) {
        return fallback;
    }
}

class CpuWatch {
public:
    // Call at the start and the end of each tracking frame (same thread).
    void start() { begin_ = sample(begin_cpu_); }
    void end() {
        int cpu = -1;
        long khz = sample(cpu);
        if (cpu < 0 || khz <= 0) return;
        Core& c = cores_[cpu];
        ++c.n;
        c.end_khz += khz;
        if (begin_cpu_ == cpu && begin_ > 0) {
            c.start_khz += begin_;
            ++c.n_start;
        }
    }
    // "cpu7 x250 at 1.8 -> 3.0 GHz (top 3.3); cpu4 x50 ..." and reset; empty if nothing ran.
    std::string take() {
        std::string line;
        std::vector<std::pair<int, int>> order;  // (frames, cpu), busiest first
        for (auto& [cpu, c] : cores_) order.push_back({c.n, cpu});
        std::sort(order.rbegin(), order.rend());
        for (auto& [n, cpu] : order) {
            Core& c = cores_[cpu];
            char b[128];
            std::snprintf(b, sizeof b, "%scpu%d x%d at %.2f -> %.2f GHz (top %.2f)", line.empty() ? "" : ", ", cpu, n,
                          c.n_start ? c.start_khz / c.n_start / 1e6 : 0.0, c.end_khz / std::max(1, n) / 1e6,
                          max_khz(cpu) / 1e6);
            line += b;
        }
        cores_.clear();
        return line;
    }
    // Startup note: the clock governors and the kernel's cap on clock-floor requests (a floor above it is ignored).
    static std::string describe() {
        std::map<std::string, std::string> govs;  // governor -> cpus
        for (int cpu = 0; cpu < 16; ++cpu) {
            std::string g;
            if (!read_sys("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq/scaling_governor", g)) continue;
            std::string& l = govs[g];
            l += (l.empty() ? "" : ",") + std::to_string(cpu);
        }
        std::string s;
        for (auto& [g, cpus] : govs) s += (s.empty() ? "" : "; ") + g + " on cpu " + cpus;
        if (s.empty()) s = "governor unknown";
        long long cap = read_sys_num("/proc/sys/kernel/sched_util_clamp_min");
        if (cap >= 0) s += "; kernel floor cap " + std::to_string(cap) + "/1024";
        return s;
    }

private:
    struct Core {
        int n = 0, n_start = 0;
        double start_khz = 0, end_khz = 0;
    };
    long sample(int& cpu) {
#ifdef __linux__
        cpu = sched_getcpu();
        if (cpu < 0 || cpu >= 64) return -1;
        int& fd = fds_[cpu];
        if (fd == 0) {
            std::string p = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq/scaling_cur_freq";
            fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0) fd = -1;
        }
        if (fd < 0) return -1;
        char b[32];
        ssize_t r = ::pread(fd, b, sizeof b - 1, 0);
        if (r <= 0) return -1;
        b[r] = 0;
        return std::atol(b);
#else
        cpu = -1;
        return -1;
#endif
    }
    long max_khz(int cpu) {
        auto it = max_.find(cpu);
        if (it != max_.end()) return it->second;
        long m = static_cast<long>(
            read_sys_num("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq/cpuinfo_max_freq", 0));
        max_[cpu] = m;
        return m;
    }
    std::map<int, Core> cores_;
    std::map<int, long> max_;
    int fds_[64] = {};
    long begin_ = 0;
    int begin_cpu_ = -1;
};

// Battery power as the Frame's gauge reports it, like Pyrowave's power_probe.sh (v2): the sign is kept (which way is
// "draining" depends on the gauge) and the status is shown, because on a cable the gauge only sees the difference
// between the charger and the draw. Compare runs with the same status, ideally unplugged.
// Also the tracker's own CPU use (% of one core), which doesn't depend on the cable.
class BatteryWatch {
public:
    // Call often; samples at most once a second.
    template <class TimePoint>
    void tick(TimePoint now) {
        double t = std::chrono::duration<double>(now.time_since_epoch()).count();
        if (t - last_ < 1.0) return;
        last_ = t;
        sample_cpu(t);
        if (dir_.empty() && !find()) return;
        double w;
        long long p = read_sys_num(dir_ + "/power_now", LLONG_MIN);
        if (p != LLONG_MIN) {
            w = static_cast<double>(p) * 1e-6;
        } else {
            long long i = read_sys_num(dir_ + "/current_now", LLONG_MIN), v = read_sys_num(dir_ + "/voltage_now", -1);
            if (i == LLONG_MIN || v <= 0) return;
            w = static_cast<double>(i) * static_cast<double>(v) * 1e-12;
        }
        std::string st;
        read_sys(dir_ + "/status", st);
        if (!st.empty()) status_ = st;
        sum_ += w;
        lo_ = n_ ? std::min(lo_, w) : w;
        hi_ = n_ ? std::max(hi_, w) : w;
        ++n_;
    }
    // "-11.42 W avg (-12.0 to -10.9), Discharging; tracker CPU 85% of one core" and reset; empty if nothing.
    std::string take() {
        std::string out;
        char b[160];
        if (n_) {
            std::snprintf(b, sizeof b, "%.2f W avg (%.2f to %.2f), %s", sum_ / n_, lo_, hi_,
                          status_.empty() ? "status unknown" : status_.c_str());
            out = b;
            if (status_ != "Discharging") out += " (on a cable this is charger minus draw, not the draw)";
        }
        if (cpu_secs_ > 0) {
            std::snprintf(b, sizeof b, "%stracker CPU %.0f%% of one core", out.empty() ? "" : "; ",
                          100.0 * cpu_used_ / cpu_secs_);
            out += b;
        }
        sum_ = 0;
        n_ = 0;
        cpu_used_ = cpu_secs_ = 0;
        return out;
    }

private:
    void sample_cpu(double t) {
#ifdef __linux__
        FILE* f = std::fopen("/proc/self/stat", "r");
        if (!f) return;
        char buf[1024];
        size_t r = std::fread(buf, 1, sizeof buf - 1, f);
        std::fclose(f);
        buf[r] = 0;
        const char* q = std::strrchr(buf, ')');  // fields after the program name
        if (!q) return;
        unsigned long long ut = 0, stt = 0;
        // after ") ": state(3) ... utime is field 14, stime 15 -> the 12th and 13th after the state
        if (std::sscanf(q + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &stt) != 2) return;
        double used = static_cast<double>(ut + stt) / static_cast<double>(sysconf(_SC_CLK_TCK));
        if (cpu_t_ > 0) {
            cpu_used_ += used - cpu_prev_;
            cpu_secs_ += t - cpu_t_;
        }
        cpu_prev_ = used;
        cpu_t_ = t;
#else
        (void)t;
#endif
    }
    bool find() {
#ifdef __linux__
        if (tried_) return false;
        tried_ = true;
        DIR* d = opendir("/sys/class/power_supply");
        if (!d) return false;
        while (dirent* e = readdir(d)) {
            if (e->d_name[0] == '.') continue;
            std::string p = std::string("/sys/class/power_supply/") + e->d_name, type;
            if (read_sys(p + "/type", type) && type == "Battery") {
                dir_ = p;
                break;
            }
        }
        closedir(d);
        return !dir_.empty();
#else
        return false;
#endif
    }
    std::string dir_, status_;
    bool tried_ = false;
    double last_ = -10, sum_ = 0, lo_ = 0, hi_ = 0;
    int n_ = 0;
    double cpu_t_ = 0, cpu_prev_ = 0, cpu_used_ = 0, cpu_secs_ = 0;
};

}  // namespace fht
