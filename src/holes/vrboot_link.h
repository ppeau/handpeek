// SteamVR on the PC, through vrboot (github.com/ppeau/vrboot), when it is installed: its Frame part answers
// `vrboot-panel status|start|restart|stop` with one word. Polled on a thread while the dashboard is open, so the
// panel never waits for the network. Without vrboot, the panel offers to set it up (its Frame part is installed from
// its GitHub release; its PC part is installed by the user on the PC).
#pragma once
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

namespace handpeek {

class VrbootLink {
public:
    // installed: false = no vrboot on this Frame. state: running, stopped, starting, stopping, not_paired,
    // unreachable, or "" before the first answer. setting_up: its installer is running.
    struct Status {
        bool installed = false, setting_up = false;
        std::string state;
        bool operator!=(const Status& o) const {
            return installed != o.installed || setting_up != o.setting_up || state != o.state;
        }
    };

    static std::string bin() {
        const char* h = getenv("HOME");
        return std::string(h ? h : "/home/steamos") + "/.local/share/vrboot/bin/vrboot-panel";
    }

    void start() { th_ = std::thread([this] { run(); }); }
    void stop() {
        {
            std::lock_guard<std::mutex> l(m_);
            stop_ = true;
        }
        cv_.notify_all();
        if (th_.joinable()) th_.join();
    }
    void set_visible(bool v) {
        if (v && !visible_) poll_now();
        visible_ = v;
    }
    // "start", "restart", "stop", "setup" or "poll".
    void request(const std::string& what) {
        {
            std::lock_guard<std::mutex> l(m_);
            req_ = what;
        }
        cv_.notify_all();
    }
    void poll_now() { request("poll"); }
    Status status() {
        std::lock_guard<std::mutex> l(m_);
        return st_;
    }

private:
    static bool exists(const std::string& p) {
        struct stat s{};
        return stat(p.c_str(), &s) == 0 && (s.st_mode & S_IXUSR);
    }
    static std::string run_cmd(const std::string& cmd) {
        std::string out;
        if (FILE* f = popen(cmd.c_str(), "r")) {
            char b[128];
            while (fgets(b, sizeof b, f)) out += b;
            pclose(f);
        }
        while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
        size_t nl = out.rfind('\n');
        return nl == std::string::npos ? out : out.substr(nl + 1);
    }

    void run() {
        using namespace std::chrono;
        auto next = steady_clock::now();
        for (;;) {
            std::string req;
            {
                std::unique_lock<std::mutex> l(m_);
                cv_.wait_until(l, next, [&] { return stop_ || !req_.empty(); });
                if (stop_) return;
                req.swap(req_);
            }
            Status s = status();
            s.installed = exists(bin());
            if (req == "setup" && !s.installed) {
                set_setting_up(true);
                // vrboot's own installer (user folder only, no sudo); it registers its panel with SteamVR
                system("/usr/bin/curl -fsSL https://raw.githubusercontent.com/ppeau/vrboot/main/scripts/install.sh"
                       " | /usr/bin/bash >/dev/null 2>&1");
                s.installed = exists(bin());
                s.setting_up = false;
            }
            if (s.installed && (visible_ || !req.empty())) {
                const std::string action = req == "start" || req == "restart" || req == "stop" ? req : "status";
                s.state = run_cmd(bin() + " " + action + " 2>/dev/null");
            }
            {
                std::lock_guard<std::mutex> l(m_);
                st_ = s;
            }
            changed = true;
            const bool moving = s.state == "starting" || s.state == "stopping";
            next = steady_clock::now() + (moving ? seconds(1) : visible_ ? seconds(3) : seconds(10));
        }
    }
    void set_setting_up(bool on) {
        {
            std::lock_guard<std::mutex> l(m_);
            st_.setting_up = on;
        }
        changed = true;
    }

public:
    std::atomic<bool> changed{true};

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::thread th_;
    bool stop_ = false;
    std::atomic<bool> visible_{false};
    std::string req_;
    Status st_;
};

}  // namespace handpeek
