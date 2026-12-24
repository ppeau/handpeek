// handpeek-holes: tells handpeek's compositor layer where the hands are, so Valve's own passthrough shows through a
// hole around each hand in the PC stream.
//
// Hands: peekengine's hand tracker, one for all the apps on it (tracker/hands_client.h: started when it isn't running,
// stops by itself). Head and eyes: SteamVR. Everything is in SteamVR's raw tracking space, as the tracker's hands. Each
// loop it projects each palm into each eye's picture and writes an ellipse (uv centre, 1/radius) to
// /run/user/<uid>/handpeek-holes. The room calibration follows the room (room/room_keeper.h): see calib/room_calibration.h.
// At start it also makes handpeek's variant of the compositor's stream shader for the installed SteamVR (needs
// spirv-dis/spirv-as from SteamOS and python3), and turns on SteamVR's camera/forceSceneAlphaBlending.

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <poll.h>
#include <unistd.h>

#include <openvr.h>

#include <atomic>
#include <cerrno>
#include <climits>
#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

#include "fht/protocol.h"
#include "core/blending.h"
#include "calib/calib_ui.h"
#include "holes/holes_panel.h"
#include "holes/vrboot_link.h"
#include "holes/holes_shm.h"
#include "holes/shaders.h"
#include "room/room_keeper.h"
#include "tracker/hands_client.h"
#include "vr/vk_textures.h"
#include "output/packet.h"
#include "overlay/settings.h"

namespace {

std::atomic<bool> g_stop{false};
std::atomic<bool> g_signalled{false};
void on_signal(int) { g_stop = true; g_signalled = true; }

void log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void log(const char* fmt, ...) {
    time_t t = time(nullptr);
    char ts[16];
    strftime(ts, sizeof ts, "%H:%M:%S", localtime(&t));
    fprintf(stderr, "%s handpeek-holes: ", ts);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

int64_t mono_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

std::string home();
std::string home() {
    const char* h = getenv("HOME");
    return h ? h : "";
}

std::vector<char> read_file(const std::string& path) {
    std::vector<char> v;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return v;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) v.insert(v.end(), buf, buf + n);
    fclose(f);
    return v;
}

std::string exe_dir_path() {
    char b[4096];
    const ssize_t n = readlink("/proc/self/exe", b, sizeof b - 1);
    if (n <= 0) return ".";
    b[n] = 0;
    std::string p(b);
    return p.substr(0, p.rfind('/'));
}
using peek::Hand;
using peek::V3f;

// Fine tuning, re-read every second: ~/.config/handpeek/holes.conf ("key = value" lines).
struct Tuning {
    int swap_eyes = 0;  // 1: the compositor's first eye is the right one
    float dx = 0, dy = 0;  // shift of the holes, share of the picture (+ right, + down)
    float scale = 1;       // hole size factor
    float ex[2] = {0, 0}, ey[2] = {0, 0};  // per-eye shift (left, right), share of the picture
    int only_eye = -1;                     // test: 0 = holes in the left eye only, 1 = right eye only
    float sep = 0;         // + moves the left eye's holes right and the right eye's left (share of the picture)
    int symmetric = 1;     // the stream's eye pictures are centred: widest half-angle on both sides
    int inward = 95;       // panel: each eye's hole toward the nose, thousandths of the picture
    int up = 100;          // panel: holes moved up, thousandths of the picture
    int depth = 100;       // panel: % of the real eye spacing used for the holes (more = edges follow depth more)
};
void save_tuning(const std::string& path, const Tuning& t) {
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f) return;
    fprintf(f, "# handpeek holes placement (the panel writes this file)\ninward = %d\nup = %d\ndepth = %d\nsymmetric = %d\n",
            t.inward, t.up, t.depth, t.symmetric);
    fclose(f);
    rename(tmp.c_str(), path.c_str());
}
void load_tuning(const std::string& path, Tuning& t) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char k[64];
        float v;
        if (sscanf(line, " %63[a-z_] = %f", k, &v) != 2) continue;
        if (!strcmp(k, "swap_eyes")) t.swap_eyes = v != 0;
        else if (!strcmp(k, "dx")) t.dx = v;
        else if (!strcmp(k, "dy")) t.dy = v;
        else if (!strcmp(k, "scale")) t.scale = v;
        else if (!strcmp(k, "sep")) t.sep = v;
        else if (!strcmp(k, "dx_left")) t.ex[0] = v;
        else if (!strcmp(k, "dy_left")) t.ey[0] = v;
        else if (!strcmp(k, "dx_right")) t.ex[1] = v;
        else if (!strcmp(k, "dy_right")) t.ey[1] = v;
        else if (!strcmp(k, "only_eye")) t.only_eye = static_cast<int>(v);
        else if (!strcmp(k, "symmetric")) t.symmetric = v != 0;
        else if (!strcmp(k, "inward")) t.inward = static_cast<int>(v);
        else if (!strcmp(k, "up")) t.up = static_cast<int>(v);
        else if (!strcmp(k, "depth")) t.depth = static_cast<int>(v);
    }
    fclose(f);
}

// A lost hand's hole is still held (lost for age_ns).
bool in_hold(const handpeek::Settings& s, int64_t age_ns) {
    return s.hold_ms >= handpeek::kHoldAlways || age_ns <= static_cast<int64_t>(s.hold_ms) * 1000000LL;
}
}  // namespace

// SteamVR shows the passthrough through the holes only with camera/forceSceneAlphaBlending on: shared with Zonepeek
// (peekengine's core/blending.h).
void alpha_blending_on() {
    if (peek::blending_on("handpeek")) log("turned on camera/forceSceneAlphaBlending");
}
void alpha_blending_off() {
    if (peek::blending_off("handpeek")) log("turned off camera/forceSceneAlphaBlending");
}

// The SteamVR app the user starts from the menu (not started automatically).
constexpr const char* kAppKey = "handpeek.holes";
bool register_app() {
    const std::string dir = home() + "/.local/share/handpeek";
    const std::string manifest = dir + "/handpeek.vrmanifest";
    const std::string bin = dir + "/current/bin/handpeek-holes";
    FILE* f = fopen(manifest.c_str(), "w");
    if (!f) return false;
    fprintf(f,
            "{\n  \"source\": \"builtin\",\n  \"applications\": [{\n    \"app_key\": \"%s\",\n"
            "    \"launch_type\": \"binary\",\n    \"binary_path_linux\": \"%s\",\n"
            "    \"binary_path_linux_arm\": \"%s\",\n"
            "    \"is_dashboard_overlay\": true,\n    \"show_overlay_in_quicklaunch\": true,\n"
            "    \"image_path\": \"%s\",\n    \"strings\": { \"en_us\": { \"name\": \"Handpeek\", "
            "\"description\": \"Passthrough holes around the hands\" } }\n  }]\n}\n",
            kAppKey, bin.c_str(), bin.c_str(), (dir + "/current/share/handpeek/handpeek.png").c_str());
    fclose(f);
    vr::EVRInitError err = vr::VRInitError_None;
    vr::VR_Init(&err, vr::VRApplication_Utility);
    if (err != vr::VRInitError_None) {
        log("SteamVR not reachable: %s", vr::VR_GetVRInitErrorAsEnglishDescription(err));
        return false;
    }
    vr::VRApplications()->RemoveApplicationManifest(manifest.c_str());  // re-read it if it was already known
    vr::EVRApplicationError ae = vr::VRApplications()->AddApplicationManifest(manifest.c_str(), false);
    // Started by the user from the dashboard's "+" menu, never automatically.
    vr::VRApplications()->SetApplicationAutoLaunch(kAppKey, false);
    log("registered %s (%s): %s", kAppKey, manifest.c_str(), vr::VRApplications()->GetApplicationsErrorNameFromEnum(ae));
    vr::VR_Shutdown();
    return ae == vr::VRApplicationError_None;
}

// For the uninstall: SteamVR forgets the app, and the setting goes back off if handpeek turned it on.
bool unregister_app() {
    vr::EVRInitError err = vr::VRInitError_None;
    vr::VR_Init(&err, vr::VRApplication_Utility);
    if (err != vr::VRInitError_None) {
        log("SteamVR not reachable: %s", vr::VR_GetVRInitErrorAsEnglishDescription(err));
        return false;
    }
    alpha_blending_off();
    vr::VRApplications()->RemoveApplicationManifest((home() + "/.local/share/handpeek/handpeek.vrmanifest").c_str());
    log("unregistered %s", kAppKey);
    vr::VR_Shutdown();
    return true;
}

// Status of the dashboard icon: green square = the PC stream is here and the holes are on,
// orange square = no PC stream, grey hand and no square = holes turned off in the panel.
enum class Dot { None, Green, Orange, Red, Grey };
std::vector<uint8_t> status_icon(int n, Dot dot);
// The bar icon goes out taller than wide, with empty rows on top, so it sits as low as SteamVR's own icons.
constexpr int kIconW = 96, kIconPad = 20;
std::vector<uint8_t> pad_icon(const std::vector<uint8_t>& sq) {
    std::vector<uint8_t> out(static_cast<size_t>(kIconW) * (kIconW + kIconPad) * 4, 0);
    std::copy(sq.begin(), sq.end(), out.begin() + static_cast<size_t>(kIconW) * kIconPad * 4);
    return out;
}
std::vector<uint8_t> status_icon(int n, Dot dot) {
    using P = handpeek::HolesPanel;
    return P::icon(n, dot == Dot::Green ? P::kIconGreen : dot == Dot::Orange ? P::kIconOrange : dot == Dot::Red ? P::kIconRed : P::kIconNone);
}

// A PNG file of an RGBA picture (not compressed: the icon is small), for IVROverlay::SetOverlayFromFile.
bool write_png(const std::string& path, const uint8_t* rgba, int w, int h) {
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    auto be32 = [](std::vector<uint8_t>& v, uint32_t x) {
        for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<uint8_t>(x >> s));
    };
    auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
        be32(out, static_cast<uint32_t>(data.size()));
        const size_t from = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), data.begin(), data.end());
        uint32_t c = 0xFFFFFFFFu;
        for (size_t i = from; i < out.size(); ++i) c = table[(c ^ out[i]) & 0xFF] ^ (c >> 8);
        be32(out, c ^ 0xFFFFFFFFu);
    };
    std::vector<uint8_t> hdr;
    be32(hdr, static_cast<uint32_t>(w)), be32(hdr, static_cast<uint32_t>(h));
    hdr.insert(hdr.end(), {8, 6, 0, 0, 0});  // 8 bits, RGBA
    chunk("IHDR", hdr);
    std::vector<uint8_t> raw;  // each row: filter byte 0, then the pixels
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba + static_cast<size_t>(y) * w * 4, rgba + static_cast<size_t>(y + 1) * w * 4);
    }
    std::vector<uint8_t> z = {0x78, 0x01};  // zlib, stored blocks
    uint32_t a = 1, b = 0;
    for (uint8_t v : raw) a = (a + v) % 65521, b = (b + a) % 65521;
    for (size_t i = 0; i < raw.size();) {
        const size_t n = std::min<size_t>(65535, raw.size() - i);
        z.push_back(i + n == raw.size() ? 1 : 0);
        z.push_back(static_cast<uint8_t>(n)), z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n)), z.push_back(static_cast<uint8_t>(~n >> 8));
        z.insert(z.end(), raw.begin() + i, raw.begin() + i + n);
        i += n;
    }
    be32(z, (b << 16) | a);
    chunk("IDAT", z);
    chunk("IEND", {});
    FILE* f = fopen((path + ".tmp").c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok && rename((path + ".tmp").c_str(), path.c_str()) == 0;
}

// The PC stream is there right now: the compositor layer drew it with handpeek's shader in the last 1.5 s.
// "Start with SteamVR" (off unless the user turns it on in the panel): a user service that starts Handpeek once each
// time SteamVR starts. Closing Handpeek keeps it closed until SteamVR starts again.
std::string autostart_unit() {
    const char* h = getenv("HOME");
    return std::string(h ? h : "/home/steamos") + "/.config/systemd/user/handpeek-autostart.service";
}
bool autostart_on() {
    return access(autostart_unit().c_str(), F_OK) == 0 &&
           system("/usr/bin/systemctl --user -q is-enabled handpeek-autostart.service 2>/dev/null") == 0;
}
bool set_autostart(bool on) {
    const std::string unit = autostart_unit();
    if (!on) {
        system("/usr/bin/systemctl --user disable --now handpeek-autostart.service >/dev/null 2>&1");
        unlink(unit.c_str());
        system("/usr/bin/systemctl --user daemon-reload >/dev/null 2>&1");
        log("Start with SteamVR: off");
        return true;
    }
    const std::string dir = unit.substr(0, unit.rfind('/'));
    system(("/usr/bin/mkdir -p '" + dir + "'").c_str());
    FILE* f = fopen(unit.c_str(), "w");
    if (!f) return false;
    // Once per SteamVR start (a new compositor): not again after the user closes Handpeek in the same session.
    fprintf(f,
            "[Unit]\nDescription=Start Handpeek with SteamVR (turned on in Handpeek's panel)\n\n"
            "[Service]\nExecStart=/bin/sh -c 'last=; while :; do p=$$(pgrep -x vrcompositor | head -n1); "
            "if [ -n \"$$p\" ] && [ \"$$p\" != \"$$last\" ]; then last=$$p; sleep 5; "
            "systemctl --user -q is-active handpeek-holes.service || /usr/bin/systemd-run --user --unit=handpeek-holes "
            "--collect --setenv=HANDPEEK_RELAUNCHED=1 %%h/.local/share/handpeek/current/bin/handpeek-holes; fi; sleep 3; done'\n"
            "Restart=always\nRestartSec=5\n\n[Install]\nWantedBy=default.target\n");
    fclose(f);
    const int r = system("/usr/bin/systemctl --user daemon-reload && /usr/bin/systemctl --user enable --now "
                         "handpeek-autostart.service >/dev/null 2>&1");
    log("Start with SteamVR: on%s", r == 0 ? "" : " (could not enable the service)");
    return r == 0;
}

bool stream_live(int64_t now) {
    static const handpeek::HolesBeat* b = nullptr;
    if (!b) {
        int fd = open(handpeek::holes_beat_path().c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {  // an older layer (SteamVR not restarted since the update) writes no beat: its log says enough
            auto t = read_file("/run/user/" + std::to_string(getuid()) + "/handpeek-holes-layer.log");
            return std::string(t.begin(), t.end()).find("uses a handpeek shader") != std::string::npos;
        }
        struct stat sb {};
        void* p = MAP_FAILED;
        if (fstat(fd, &sb) == 0 && sb.st_size >= static_cast<off_t>(sizeof(handpeek::HolesBeat)))
            p = mmap(nullptr, sizeof(handpeek::HolesBeat), PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (p == MAP_FAILED) return false;
        b = static_cast<const handpeek::HolesBeat*>(p);
    }
    if (b->magic != handpeek::kBeatMagic) return false;
    const int64_t t = __atomic_load_n(&b->stream_ns, __ATOMIC_ACQUIRE);
    return t > 0 && now - t < 1500000000LL;
}

// A SteamVR notification in the headset (seen even with the dashboard closed).
vr::VRNotificationId notify(vr::VROverlayHandle_t owner, const char* text) {
    if (owner == vr::k_ulOverlayHandleInvalid || !vr::VRNotifications()) return 0;
    vr::VRNotificationId id = 0;
    auto r = vr::VRNotifications()->CreateNotification(owner, 0, vr::EVRNotificationType_Transient, text,
                                                        vr::EVRNotificationStyle_Application, nullptr, &id);
    log("notification \"%s\": %d", text, static_cast<int>(r));
    return r == vr::VRNotificationError_OK ? id : 0;
}

int main(int argc, char** argv) {
    bool verbose = false;
    float predict_s = 0.0f;
    const char* record_path = nullptr;  // --record FILE: every tracker packet with the head pose, to replay offline
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--verbose")) verbose = true;
        else if (!strcmp(argv[i], "--predict") && i + 1 < argc) predict_s = static_cast<float>(atof(argv[++i]));
        else if (!strcmp(argv[i], "--record") && i + 1 < argc) record_path = argv[++i];
        else if (!strcmp(argv[i], "--register")) return register_app() ? 0 : 1;
        else if (!strcmp(argv[i], "--unregister")) return unregister_app() ? 0 : 1;
        else if (!strcmp(argv[i], "--make-shaders")) {  // the installer runs this, so they are ready before the
            bool made = false;                           // compositor next starts (it loads them when it starts)
            return peek::ensure_shaders(made) ? 0 : 1;
        }
    }
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    setvbuf(stderr, nullptr, _IOLBF, 0);

    bool made = false;
    peek::ensure_shaders(made);

    // Started by "Start with SteamVR" right after SteamVR: it may need a little time before it accepts apps.
    const bool relaunched = getenv("HANDPEEK_RELAUNCHED") != nullptr;
    unsetenv("HANDPEEK_RELAUNCHED");
    vr::EVRInitError err = vr::VRInitError_None;
    for (int tries = relaunched ? 30 : 1;; ) {
        vr::VR_Init(&err, vr::VRApplication_Overlay);
        if (err == vr::VRInitError_None || --tries <= 0 || g_signalled) break;
        sleep(2);
    }
    if (err != vr::VRInitError_None) {
        log("SteamVR not reachable: %s", vr::VR_GetVRInitErrorAsEnglishDescription(err));
        return 1;
    }
    if (relaunched) log("started with SteamVR");
    alpha_blending_on();
    if (made) log("new compositor shaders: SteamVR must restart once for them");

    // Shared file
    const std::string path = handpeek::holes_shm_path();
    int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0 || ftruncate(fd, sizeof(handpeek::HolesShm)) != 0) {
        log("can't create %s", path.c_str());
        return 1;
    }
    auto* shm = static_cast<handpeek::HolesShm*>(
        mmap(nullptr, sizeof(handpeek::HolesShm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    close(fd);
    if (shm == MAP_FAILED) return 1;
    shm->magic = handpeek::kHolesMagic;

    peek::HandsClient tracker;
    if (!tracker.start("handpeek", peek::kHandpeekPort))
        log("can't listen for hands on 127.0.0.1:%d: another program has it", peek::kHandpeekPort);
    const int udp = tracker.fd();
    peek::HandView hand_view("handpeek", exe_dir_path());

    const std::string conf = handpeek::config_path();
    handpeek::Settings set;
    handpeek::load_settings(conf, set);
    long long conf_mtime = handpeek::file_mtime_ns(conf);
    const std::string tune_path = home() + "/.config/handpeek/holes.conf";
    Tuning tune;
    load_tuning(tune_path, tune);
    long long tune_mtime = handpeek::file_mtime_ns(tune_path);

    // Dashboard panel
    vr::IVROverlay* ov = vr::VROverlay();
    std::string e;
    handpeek::VkTextures vk;
    const bool have_vk = vk.init(e);
    if (!have_vk) log("no panel: %s", e.c_str());
    // The bar icon goes to SteamVR as a PNG file (SetOverlayFromFile), one per state, not as a Vulkan texture.
    // Steam's bar on the Frame loads the icon as a web picture and loads it again only when SteamVR sends
    // VREvent_DashboardThumbChanged. Measured on SteamVR 2.19 (2026-12-20): SetOverlayTexture on the icon sends that
    // event for the first one or two textures of a run and never again (same texture rewritten, another texture,
    // another size, ClearOverlayTexture first: all the same), so the bar kept the first colour. SetOverlayFromFile
    // sends it every time.
    handpeek::VkTextures::Target panel_tex;
    vr::VROverlayHandle_t panel_ov = vr::k_ulOverlayHandleInvalid, thumb_ov = vr::k_ulOverlayHandleInvalid;
    if (have_vk) vk.own(panel_tex);
    bool thumb_drawn[5] = {};
    auto show_icon = [&](Dot dot) {
        if (thumb_ov == vr::k_ulOverlayHandleInvalid) return false;
        const std::string file = "/run/user/" + std::to_string(getuid()) + "/handpeek-icon-" + std::to_string(static_cast<int>(dot)) + ".png";
        bool& drawn = thumb_drawn[static_cast<int>(dot)];
        if (!drawn) {  // the first time in this run: write the file
            auto icon = pad_icon(status_icon(kIconW, dot));
            drawn = write_png(file, icon.data(), kIconW, kIconW + kIconPad);
        }
        return drawn && ov->SetOverlayFromFile(thumb_ov, file.c_str()) == vr::VROverlayError_None;
    };
    if (have_vk) {
        if (ov->CreateDashboardOverlay("handpeek.holes.panel", "Handpeek", &panel_ov, &thumb_ov) == vr::VROverlayError_None) {
            // 2 m for every 900 pixels of width: the text keeps the size it had in the tall panel
            ov->SetOverlayWidthInMeters(panel_ov, 2.0f * handpeek::HolesPanel::kW / 900.0f);
            ov->SetOverlayInputMethod(panel_ov, vr::VROverlayInputMethod_Mouse);
            vr::HmdVector2_t scale{static_cast<float>(handpeek::HolesPanel::kW), static_cast<float>(handpeek::HolesPanel::kH)};
            ov->SetOverlayMouseScale(panel_ov, &scale);
            // "Close" in the panel's menu in the dashboard's bar (like app windows): sends VREvent_OverlayClosed.
            ov->SetOverlayFlag(panel_ov, vr::VROverlayFlags_EnableControlBarClose, true);
            show_icon(Dot::Orange);  // until the first status check
        } else {
            log("can't add the dashboard panel");
        }
    }
    peek::CalibOverlay guide(vk, "handpeek.holes.calibration", "Handpeek: room calibration");
    handpeek::HolesPanel panel;
    if (FILE* vf = std::fopen((exe_dir_path() + "/../VERSION").c_str(), "r")) {
        char vb[64] = {};
        if (std::fgets(vb, sizeof vb, vf)) panel.version = vb;
        std::fclose(vf);
        while (!panel.version.empty() && (panel.version.back() == '\n' || panel.version.back() == ' ')) panel.version.pop_back();
    }
    handpeek::HoleStatus status;
    Dot shown_dot = Dot::None;
    // The bar sometimes misses an icon change (two in the same second at start, measured 2026-12-21: it then shows a
    // question mark until the next change). The icon is set again 2 s after each change and each time the dashboard
    // opens.
    int64_t icon_again_ns = 0;
    handpeek::VrbootLink vrboot;  // SteamVR on the PC, through vrboot when it is installed
    vrboot.start();
    handpeek::VrbootLink::Status pc_status;
    int64_t restart_armed_until = 0;
    int restart_left_shown = 0;
    bool panel_dirty = true, panel_drawn = false;
    int64_t last_status = 0;
    const int64_t started_ns = mono_ns();
    int64_t stream_seen_ns = 0, stream_warned_ns = 0, worn_since_ns = 0;
    bool worn_checked = false;
    vr::VRNotificationId stream_note = 0;
    bool stream_was = false;

    vr::HmdMatrix34_t eye_to_head[2];
    float proj[2][4];  // left, right, top, bottom tangents (OpenVR: top < bottom, y down)
    for (int e = 0; e < 2; ++e) {
        eye_to_head[e] = vr::VRSystem()->GetEyeToHeadTransform(static_cast<vr::EVREye>(e));
        vr::VRSystem()->GetProjectionRaw(static_cast<vr::EVREye>(e), &proj[e][0], &proj[e][1], &proj[e][2], &proj[e][3]);
        log("eye %d: l %.3f r %.3f t %.3f b %.3f, at %+.3f %+.3f %+.3f", e, proj[e][0], proj[e][1], proj[e][2], proj[e][3],
            eye_to_head[e].m[0][3], eye_to_head[e].m[1][3], eye_to_head[e].m[2][3]);
    }

    peek::HandJudge judge;  // is it a hand? (calib/hand_judge.h)
    judge.verbose = verbose;
    Hand (&hands)[2] = judge.hands;
    std::vector<uint8_t> pkt(4096);
    // Record: per packet "HPRC", int64 receive time (ns, monotonic), uint8 head pose valid, 3 pad, 12 floats of the
    // head pose (device to SteamVR's raw space), uint32 length, then the packet's bytes.
    FILE* rec = record_path ? std::fopen(record_path, "wb") : nullptr;
    if (record_path) log(rec ? "recording tracker packets to %s" : "cannot record to %s", record_path);
    int64_t last_log = mono_ns(), packets = 0, loops = 0, packets_seen_ns = 0;
    bool autostart = autostart_on();  // "Start with SteamVR"
    // The room: a calibration is kept in the space of the room's fingerprint and put in place once the cameras have
    // recognised the room (right after SteamVR starts, or in another room). Not looked for without a calibration.
    peek::RoomKeeper room;
    peek::RoomCalibration calib("handpeek", room, judge, [](const std::string& s) { log("%s", s.c_str()); });
    room.needed(calib.any());
    room.start("handpeek", home() + "/.config/zonepeek/room.map", [](const std::string& s) { log("%s", s.c_str()); });
    peek::CalibButtons calib_buttons;
    bool have_actions = false;
    while (!g_stop) {
        const int64_t now = mono_ns();
        if (now - last_log > 1000000000LL) {
            long long mt = handpeek::file_mtime_ns(conf);
            if (mt != conf_mtime) conf_mtime = mt, handpeek::load_settings(conf, set), panel_dirty = true;
            long long tm = handpeek::file_mtime_ns(tune_path);
            if (tm != tune_mtime) {
                tune_mtime = tm, tune = Tuning{}, load_tuning(tune_path, tune), panel_dirty = true;
                log("tuning: swap_eyes %d dx %.3f dy %.3f scale %.2f", tune.swap_eyes, tune.dx, tune.dy, tune.scale);
            }
        }

        // SteamVR events and panel clicks
        vr::VREvent_t ev;
        while (vr::VRSystem()->PollNextEvent(&ev, sizeof(ev)))
            if (ev.eventType == vr::VREvent_Quit) {
                vr::VRSystem()->AcknowledgeQuit_Exiting();
                g_stop = true;
            } else if (ev.eventType == vr::VREvent_DashboardActivated && shown_dot != Dot::None) {
                icon_again_ns = now + 500000000LL;
            }
        if (icon_again_ns && now > icon_again_ns) {
            icon_again_ns = 0;
            if (shown_dot != Dot::None) show_icon(shown_dot);
        }
        while (panel_ov != vr::k_ulOverlayHandleInvalid && ov->PollNextOverlayEvent(panel_ov, &ev, sizeof(ev))) {
            if (ev.eventType == vr::VREvent_OverlayClosed) {  // "Close" in the bar: the same as Quit Handpeek
                log("closed from the dashboard's bar");
                g_stop = true;
                continue;
            }
            if (ev.eventType != vr::VREvent_MouseButtonDown) continue;
            const int x = static_cast<int>(ev.data.mouse.x), y = handpeek::HolesPanel::kH - static_cast<int>(ev.data.mouse.y);
            using A = handpeek::HoleAction;
            const A a = panel.hit(x, y);
            bool tune_changed = false;
            switch (a) {
                case A::Toggle: set.enabled = !set.enabled; break;
                case A::Ghost: set.ghost_hands = !set.ghost_hands; break;
                case A::HandsLeft: set.hands_mode = 1; break;
                case A::HandsBoth: set.hands_mode = 0; break;
                case A::HandsRight: set.hands_mode = 2; break;
                case A::SizeDown: set.diameter_cm -= 1; break;
                case A::SizeUp: set.diameter_cm += 1; break;
                case A::FeatherDown: set.feather_pct -= 5; break;
                case A::FeatherUp: set.feather_pct += 5; break;
                case A::OpacityDown: set.opacity_pct -= 10; break;
                case A::OpacityUp: set.opacity_pct += 10; break;
                case A::ShowDown: set.show_after_ms -= 50; break;
                case A::ShowUp: set.show_after_ms += 50; break;
                case A::HoldDown:
                case A::HoldUp: {
                    const int n = sizeof(handpeek::kHoldSteps) / sizeof(int);
                    int i = 0;
                    while (i < n - 1 && handpeek::kHoldSteps[i] < set.hold_ms) ++i;  // first step >= current
                    i = a == A::HoldUp ? std::min(i + 1, n - 1) : std::max(i - 1, 0);
                    set.hold_ms = handpeek::kHoldSteps[i];
                    break;
                }
                case A::InDown: tune.inward -= 5, tune_changed = true; break;
                case A::InUp: tune.inward += 5, tune_changed = true; break;
                case A::UpDown: tune.up -= 5, tune_changed = true; break;
                case A::UpUp: tune.up += 5, tune_changed = true; break;
                case A::DepthDown: tune.depth = std::max(0, tune.depth - 25), tune_changed = true; break;
                case A::DepthUp: tune.depth = std::min(1000, tune.depth + 25), tune_changed = true; break;
                case A::Quit: g_stop = true; break;
                case A::Autostart: set_autostart(!autostart), autostart = autostart_on(), panel_dirty = true; break;
                case A::PcStart: vrboot.request("start"); break;
                case A::PcRestart:  // two taps within 5 s
                    if (restart_armed_until > now) vrboot.request("restart"), restart_armed_until = 0;
                    else restart_armed_until = now + 5000000000LL;
                    break;
                case A::PcSetup: vrboot.request("setup"); break;
                case A::Calibrate:
                    if (calib.running()) {
                        calib.cancel("abandoned from the panel"), room.needed(calib.any());
                    } else {
                        if (!have_actions) {  // (nothing is set up before the first one)
                            char real[PATH_MAX];
                            const std::string m = exe_dir_path() + "/../share/handpeek/input/actions.json";
                            const auto ie = vr::VRInput()->SetActionManifestPath(realpath(m.c_str(), real) ? real : m.c_str());
                            if (ie != vr::VRInputError_None) log("controller actions: %d", static_cast<int>(ie));
                            have_actions = true;
                        }
                        log("room calibration: begins");
                        room.needed(true), room.search();
                        calib.start(now);
                    }
                    panel_dirty = true;
                    break;
                case A::PcPair: ov->ShowDashboard("vrboot.panel"); break;  // vrboot's own panel has the code keypad
                case A::None: break;
            }
            if (a == A::PcStart || a == A::PcRestart || a == A::PcSetup || a == A::PcPair) panel_dirty = true;
            if (a == A::None || a == A::Quit || a == A::Autostart || a == A::Calibrate || a == A::PcStart || a == A::PcRestart || a == A::PcSetup || a == A::PcPair) continue;
            if (tune_changed) {
                save_tuning(tune_path, tune);
                tune_mtime = handpeek::file_mtime_ns(tune_path);
            } else {
                set.clamp();
                handpeek::save_settings(conf, set);
                conf_mtime = handpeek::file_mtime_ns(conf);
            }
            panel_dirty = true;
        }
        if (now - last_status > 1000000000LL) {
            last_status = now;
            handpeek::HoleStatus st;
            for (auto& hv : hands) st.hands += hv.have && now - hv.seen_ns < 300000000;
            st.tracker = packets_seen_ns && now - packets_seen_ns < 2000000000LL;
            st.compositor = stream_live(now);
            if (st.compositor) stream_seen_ns = now;
            if (st.compositor != stream_was) log("PC stream %s", st.compositor ? "is here" : "is gone");
            stream_was = st.compositor;
            // The compositor stops drawing while the headset is off the head (standby), and after it is put back
            // on the PC stream takes ~20-30 s to come back: neither is a lost link. So the link counts as lost
            // after 3 s without the stream while the headset is worn, but not in the first 40 s after it is put
            // back on (or after Handpeek starts).
            const bool worn = vr::VRSystem()->GetTrackedDeviceActivityLevel(vr::k_unTrackedDeviceIndex_Hmd) ==
                              vr::k_EDeviceActivityLevel_UserInteraction;
            // Worn already when Handpeek starts: no put-back-on wait, only 3 s.
            if (!worn) worn_since_ns = 0, worn_checked = true;
            else if (!worn_since_ns) worn_since_ns = worn_checked ? now : now - 40000000000LL;
            worn_checked = true;
            const bool lost = worn && now - std::max(stream_seen_ns, started_ns) > 3000000000LL &&
                              now - worn_since_ns > 40000000000LL;
            st.link = st.compositor ? 0 : lost ? 2 : 1;
            {  // the icon follows the panel's PC link chip: green here, orange reconnecting, red lost
                const Dot dot = !set.enabled ? Dot::Grey : st.link == 0 ? Dot::Green : st.link == 1 ? Dot::Orange : Dot::Red;
                if (dot != shown_dot && thumb_ov != vr::k_ulOverlayHandleInvalid) {
                    const bool ok = show_icon(dot);
                    log("icon: %s%s", dot == Dot::Green ? "green" : dot == Dot::Orange ? "orange" : dot == Dot::Red ? "red" : "no square",
                        ok ? "" : " (not shown)");
                    shown_dot = dot;
                    icon_again_ns = now + 2000000000LL;
                }
            }
            if (st.link == 2) {  // warn, then every 5 min while it lasts
                if (!stream_warned_ns || now - stream_warned_ns > 300000000000LL) {
                    stream_note = notify(panel_ov, "Handpeek: the Steam Frame is not connected to SteamVR on the "
                                                   "PC. The holes only work in the PC stream: reconnect it.");
                    stream_warned_ns = now;
                }
            } else {
                stream_warned_ns = 0;
                if (stream_note && st.compositor) {  // back: take the warning away if it is still up
                    vr::VRNotifications()->RemoveNotification(stream_note);
                    stream_note = 0;
                }
            }
            vr::EVRSettingsError cse = vr::VRSettingsError_None;
            const bool cam = vr::VRSettings()->GetBool("camera", "enableCamera", &cse);
            st.camera = cse != vr::VRSettingsError_None || cam;  // unknown: don't warn
            st.room = calib.panel();
            if (st.hands != status.hands || st.tracker != status.tracker || st.link != status.link ||
                st.camera != status.camera || st.room != status.room)
                panel_dirty = true;
            status = st;
        }
        vrboot.set_visible(ov->IsDashboardVisible());
        if (vrboot.changed.exchange(false)) {
            const handpeek::VrbootLink::Status ps = vrboot.status();
            if (ps != pc_status) pc_status = ps, panel_dirty = true;
        }
        {
            const int left = restart_armed_until > now ? static_cast<int>((restart_armed_until - now + 999999999LL) / 1000000000LL) : 0;
            if (left != restart_left_shown) restart_left_shown = left, panel_dirty = true;
        }
        // Redraw the panel only while the dashboard is open (or once at start): a repaint and upload costs tens of ms.
        if (panel_dirty && panel_ov != vr::k_ulOverlayHandleInvalid && (!panel_drawn || ov->IsDashboardVisible())) {
            panel_drawn = true;
            handpeek::PcCard pc;
            pc.installed = pc_status.installed, pc.setting_up = pc_status.setting_up, pc.state = pc_status.state;
            pc.restart_armed = restart_left_shown;
            const handpeek::Canvas& c = panel.draw(set, tune.inward, tune.up, tune.depth, status, pc, autostart);  // with the room card
            vk.upload(panel_tex, c.data(), handpeek::HolesPanel::kW, handpeek::HolesPanel::kH, ov, panel_ov);
            panel_dirty = false;
        }

        vr::TrackedDevicePose_t hp{};
        vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseRawAndUncalibrated, predict_s, &hp, 1);

        // ---- the room and its calibration ----
        peek::RoomCalibration::Buttons buttons;
        buttons.menu = ov->IsDashboardVisible();
        if (calib.active() && have_actions) calib_buttons.read(buttons);
        const bool was_active = calib.active();
        calib.update(now, hp, buttons);
        if (was_active && !calib.active()) room.needed(calib.any());
        if (calib.changed()) last_status = 0, panel_dirty = true;
        room.in_use(calib.in_place() && !calib.running());  // checked every 2 minutes
        const peek::HandJudge::Mode mode = calib.mode();
        const bool show_hands = mode == peek::HandJudge::Mode::Visible;  // the calibration's second part
        if (!hand_view.run(set.ghost_hands || calib.running())) log("can't start the hand view (handpeek-handview)");  // early: it takes a second to come up
        if (have_vk) guide.show(calib.key(), [&] { return calib.card(); }, now);

        for (;;) {
            ssize_t n = udp >= 0 ? recv(udp, pkt.data(), pkt.size(), 0) : -1;
            if (n <= 0) break;
            if (rec) {
                const uint8_t valid[4] = {static_cast<uint8_t>(hp.bPoseIsValid ? 1 : 0), 0, 0, 0};
                const uint32_t len = static_cast<uint32_t>(n);
                std::fwrite("HPRC", 1, 4, rec);
                std::fwrite(&now, sizeof now, 1, rec);
                std::fwrite(valid, 1, 4, rec);
                std::fwrite(&hp.mDeviceToAbsoluteTracking, sizeof(float), 12, rec);
                std::fwrite(&len, sizeof len, 1, rec);
                std::fwrite(pkt.data(), 1, len, rec);
            }
            fht::wire::Packet p;
            if (!fht::read_packet(pkt.data(), static_cast<int>(n), p) || (p.flags & fht::wire::kAhead)) continue;
            ++packets;
            packets_seen_ns = now;
            if (show_hands || set.ghost_hands) hand_view.send(p, hp.mDeviceToAbsoluteTracking, now);
            judge.packet(p, hp.mDeviceToAbsoluteTracking, hp.bPoseIsValid, now, mode, set.show_after_ms);
        }


        judge.tick(now);
        handpeek::HolesPush out;
        handpeek::holes_off(out);
        out.params[0] = 1.0f - set.feather_pct / 100.0f;
        out.params[1] = set.opacity_pct / 100.0f;
        const float radius = set.diameter_cm / 200.0f;
        V3f dbg_head[2] = {};
        int64_t dbg_age[2] = {-1, -1};
        bool shown = false;  // a hole is on screen: keep following the head at full rate
        if (set.enabled && hp.bPoseIsValid) {
            for (int k = 0; k < 2; ++k) {
                const Hand& hv = hands[k];
                if (set.hands_mode != 0 && set.hands_mode != k + 1) continue;  // [0] left, [1] right: not chosen
                if (!hv.hole_on || !in_hold(set, now - hv.hole_ns)) continue;  // no confirmed hand, or held too long
                V3f in_head = peek::to_head(hp.mDeviceToAbsoluteTracking, hv.hole);
                dbg_head[k] = in_head, dbg_age[k] = (now - hv.hole_ns) / 1000000;
                for (int e = 0; e < 2; ++e) {
                    // depth: the eyes are spread by this factor, so the holes' edges move more in depth with the hand
                    vr::HmdMatrix34_t eh = eye_to_head[e];
                    eh.m[0][3] *= tune.depth / 100.0f;
                    V3f q = peek::to_head(eh, in_head);
                    if (q.z > -0.05f) continue;  // behind or at the eye
                    const float dist = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
                    const float tx = q.x / -q.z, ty = -q.y / -q.z;  // tangents, y down
                    float l = proj[e][0], r = proj[e][1], t = proj[e][2], b = proj[e][3];
                    if (tune.symmetric) {
                        const float h = std::max(-l, r), v = std::max(-t, b);
                        l = -h, r = h, t = -v, b = v;
                    }
                    const float ang = radius * tune.scale / dist;
                    float* o = out.hand[(tune.swap_eyes ? 1 - e : e) * 2 + k];
                    if (tune.only_eye >= 0 && tune.only_eye != e) continue;
                    const float in = tune.inward / 1000.0f;
                    o[0] = (tx - l) / (r - l) + tune.dx + (e == 0 ? tune.sep + in : -tune.sep - in) + tune.ex[e];
                    o[1] = (ty - t) / (b - t) + tune.dy - tune.up / 1000.0f + tune.ey[e];
                    o[2] = (r - l) / ang;
                    o[3] = (b - t) / ang;
                    // on screen: the circle (radius 1/o[2], 1/o[3] in picture units) touches the picture
                    if (o[0] > -1.0f / o[2] && o[0] < 1.0f + 1.0f / o[2] && o[1] > -1.0f / o[3] && o[1] < 1.0f + 1.0f / o[3])
                        shown = true;
                }
            }
        }
        __atomic_store_n(&shm->seq, shm->seq + 1, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        shm->push = out;
        shm->written_ns = now;
        __atomic_store_n(&shm->seq, shm->seq + 1, __ATOMIC_RELEASE);

        ++loops;
        if (now - last_log > 1000000000LL) {
            if (verbose)
                log("hands in head frame: left (%+.2f %+.2f %+.2f) %lld ms, right (%+.2f %+.2f %+.2f) %lld ms; pose %d enabled %d",
                    dbg_head[0].x, dbg_head[0].y, dbg_head[0].z, (long long)dbg_age[0], dbg_head[1].x, dbg_head[1].y,
                    dbg_head[1].z, (long long)dbg_age[1], hp.bPoseIsValid, set.enabled);
            if (verbose)
                log("%lld packets/s, %lld loops/s; left %s (%.2f %.2f), right %s (%.2f %.2f) in the left eye", (long long)packets,
                    (long long)loops, hands[0].have ? "seen" : "-", out.hand[0][0], out.hand[0][1], hands[1].have ? "seen" : "-",
                    out.hand[1][0], out.hand[1][1]);
            packets = loops = 0;
            last_log = now;
        }
        if (shown) {
            usleep(5000);
        } else if (!set.enabled) {
            usleep(100000);  // holes off: only the panel, SteamVR events and the hand count; packets wait in the socket
        } else {
            // No hole to draw: sleep until the tracker sends hands (or 100 ms, for the panel and SteamVR events).
            pollfd pf{udp, POLLIN, 0};
            poll(&pf, udp >= 0 ? 1 : 0, 100);
        }
    }
    if (rec) std::fclose(rec);
    handpeek::HolesPush off;
    handpeek::holes_off(off);
    __atomic_store_n(&shm->seq, shm->seq + 1, __ATOMIC_RELEASE);
    shm->push = off;
    shm->written_ns = 0;
    __atomic_store_n(&shm->seq, shm->seq + 1, __ATOMIC_RELEASE);
    if (panel_ov != vr::k_ulOverlayHandleInvalid) {
        ov->ClearOverlayTexture(panel_ov), ov->ClearOverlayTexture(thumb_ov);
        usleep(150000);
        ov->DestroyOverlay(panel_ov);
    }
    calib.cancel("handpeek closes");
    room.stop();
    hand_view.run(false);
    guide.drop();
    tracker.stop();
    vrboot.stop();
    alpha_blending_off();
    vr::VR_Shutdown();
    if (have_vk) vk.destroy();
    log("stopped");
    return 0;
}
