// handpeek's settings: ~/.config/handpeek/handpeek.conf, "key = value" lines. Changed from the dashboard panel (saved
// at once) or by hand (read again when the file changes).
#pragma once
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

// handpeek uses peekengine's parts (namespace peek) as its own.
namespace peek {}
namespace handpeek {
using namespace peek;

constexpr int kHoldAlways = 60000;  // hold_ms value meaning "keep the hole until the hand is seen again"
// The steps of hold_ms in the panel.
constexpr int kHoldSteps[] = {0, 500, 1000, 1500, 2000, 3000, 5000, 10000, 30000, kHoldAlways};

struct Settings {
    bool enabled = true;      // passthrough circles on
    int diameter_cm = 24;     // circle size at the hand
    int feather_pct = 35;     // soft edge: share of the radius that fades out
    int opacity_pct = 100;    // camera picture opacity in the circle
    int brightness_pct = 100;  // camera picture gain
    bool test_disc = false;   // a disc 45 cm ahead and 25 cm down, without hands, to check the picture lines up
    int resolution = 384;     // texels across a circle's picture
    int hold_ms = 1500;       // a lost hand's circle stays this long where it was last seen; kHoldAlways: until it
                              // is seen again
    int show_after_ms = 200;  // a hand must be seen this long without a break before its hole opens (false finds
                              // are short); hold_ms only applies to hands that got there
    int fade_ms = 300;        // fade in / out time
    int hands_mode = 0;       // holes around: 0 both hands, 1 the left hand only, 2 the right hand only
    bool stereo = true;       // place circles at the distance measured by the two colour cameras
    float smoothing = 0.2f;   // 0 = none, 0.9 = heavy (hand position)
    bool ghost_hands = false;  // a glowing hand drawn over each tracked hand, all the time (it is always shown
                               // during the room calibration's second part)

    void clamp() {
        diameter_cm = std::clamp(diameter_cm, 8, 60);
        feather_pct = std::clamp(feather_pct, 0, 90);
        opacity_pct = std::clamp(opacity_pct, 10, 100);
        brightness_pct = std::clamp(brightness_pct, 40, 250);
        resolution = std::clamp(resolution, 64, 512);
        hold_ms = std::clamp(hold_ms, 0, kHoldAlways);
        show_after_ms = std::clamp(show_after_ms, 0, 2000);
        fade_ms = std::clamp(fade_ms, 0, 2000);
        hands_mode = std::clamp(hands_mode, 0, 2);
        smoothing = std::clamp(smoothing, 0.0f, 0.95f);
    }
};

inline std::string config_path() {
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/.config/handpeek/handpeek.conf";
}

inline bool load_settings(const std::string& path, Settings& s) {
    std::ifstream f(path);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        auto hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto trim = [](std::string t) {
            t.erase(0, t.find_first_not_of(" \t\r"));
            t.erase(t.find_last_not_of(" \t\r") + 1);
            return t;
        };
        std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        if (v.empty()) continue;
        int i = std::atoi(v.c_str());
        if (k == "enabled") s.enabled = i != 0;
        else if (k == "diameter_cm") s.diameter_cm = i;
        else if (k == "feather_pct") s.feather_pct = i;
        else if (k == "opacity_pct") s.opacity_pct = i;
        else if (k == "brightness_pct") s.brightness_pct = i;
        else if (k == "test_disc") s.test_disc = i != 0;
        else if (k == "resolution") s.resolution = i;
        else if (k == "hold_ms") s.hold_ms = i;
        else if (k == "show_after_ms") s.show_after_ms = i;
        else if (k == "fade_ms") s.fade_ms = i;
        else if (k == "hands_mode") s.hands_mode = i;
        else if (k == "stereo") s.stereo = i != 0;
        else if (k == "ghost_hands") s.ghost_hands = i != 0;
        else if (k == "smoothing") s.smoothing = static_cast<float>(std::atof(v.c_str()));
    }
    s.clamp();
    return true;
}

inline bool save_settings(const std::string& path, const Settings& s) {
    auto slash = path.rfind('/');
    if (slash != std::string::npos) {
        std::string dir = path.substr(0, slash);
        ::mkdir(dir.substr(0, dir.rfind('/')).c_str(), 0755);
        ::mkdir(dir.c_str(), 0755);
    }
    std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) return false;
    std::fprintf(f,
                 "# handpeek settings (the dashboard panel writes this file; edits by hand are read within a second)\n"
                 "enabled = %d\ndiameter_cm = %d\nfeather_pct = %d\nopacity_pct = %d\nbrightness_pct = %d\n"
                 "test_disc = %d\nresolution = %d\nhold_ms = %d\nshow_after_ms = %d\nfade_ms = %d\nhands_mode = %d\n"
                 "smoothing = %.2f\nstereo = %d\nghost_hands = %d\n",
                 s.enabled ? 1 : 0, s.diameter_cm, s.feather_pct, s.opacity_pct, s.brightness_pct, s.test_disc ? 1 : 0,
                 s.resolution, s.hold_ms, s.show_after_ms, s.fade_ms, s.hands_mode, s.smoothing, s.stereo, s.ghost_hands ? 1 : 0);
    std::fclose(f);
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

inline long long file_mtime_ns(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return 0;
    return static_cast<long long>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
}

}  // namespace handpeek
