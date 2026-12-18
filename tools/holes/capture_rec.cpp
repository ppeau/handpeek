// handpeek-capture: records what the headset shows into a video, to troubleshoot hand detection.
//
//   handpeek-capture OUT.mp4 [FPS=5] [SECONDS=300]
//
// Turns the layer's capture on (handpeek-holes' Vulkan layer in vrcompositor, see holes_shm.h), reads its frames and
// pipes them to ffmpeg (libx264), turned right way up (the Frame's panel is mounted upside down). OUT.mp4.times gets one line per frame: "frame_number monotonic_ns", to line the
// video up with handpeek-holes --record. Ctrl+C or SIGTERM stops it; capture is turned off on the way out.
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "holes/holes_shm.h"

namespace {
volatile sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }
int64_t mono_ns() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: handpeek-capture OUT.mp4 [FPS=5] [SECONDS=300]\n");
        return 2;
    }
    const std::string out = argv[1];
    const int fps = argc > 2 ? atoi(argv[2]) : 5;
    const double secs = argc > 3 ? atof(argv[3]) : 300;
    signal(SIGINT, on_signal), signal(SIGTERM, on_signal), signal(SIGPIPE, SIG_IGN);

    const std::string on = handpeek::holes_capture_on_path();
    if (FILE* f = fopen(on.c_str(), "w")) fprintf(f, "%d\n", fps), fclose(f);
    auto finish = [&](int code) {
        unlink(on.c_str());
        return code;
    };

    // Wait for the layer's ring (made on the first capture after it sees the switch: up to ~1 s).
    const std::string path = handpeek::holes_capture_path();
    handpeek::CaptureHeader* ring = nullptr;
    size_t size = 0;
    for (int64_t until = mono_ns() + 5000000000LL; !ring && mono_ns() < until && !g_stop; usleep(100000)) {
        int fd = open(path.c_str(), O_RDONLY);
        if (fd < 0) continue;
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_size > static_cast<off_t>(sizeof(handpeek::CaptureHeader))) {
            void* p = mmap(nullptr, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
            if (p != MAP_FAILED) {
                auto* h = static_cast<handpeek::CaptureHeader*>(p);
                if (__atomic_load_n(&h->magic, __ATOMIC_ACQUIRE) == handpeek::kCaptureMagic && h->w && h->h &&
                    sizeof(*h) + size_t(h->slots) * h->w * h->h * 4 <= size_t(st.st_size))
                    ring = h, size = st.st_size;
                else
                    munmap(p, st.st_size);
            }
        }
        close(fd);
    }
    if (!ring) {
        fprintf(stderr, "handpeek-capture: no picture from the compositor (is the headset on, and SteamVR restarted "
                        "since handpeek was installed?)\n");
        return finish(1);
    }
    const uint32_t w = ring->w, h = ring->h, slots = ring->slots;
    const size_t bytes = size_t(w) * h * 4;
    fprintf(stderr, "handpeek-capture: %ux%u at %d a second -> %s\n", w, h, fps, out.c_str());

    char cmd[1024];
    snprintf(cmd, sizeof cmd,
             "ffmpeg -hide_banner -loglevel error -y -f rawvideo -pix_fmt rgba -s %ux%u -r %d -i - -vf hflip,vflip "
             "-c:v libx264 -preset veryfast -crf 26 -pix_fmt yuv420p '%s'",
             w, h, fps, out.c_str());
    FILE* ff = popen(cmd, "w");
    FILE* times = fopen((out + ".times").c_str(), "w");
    if (!ff || !times) return finish(1);

    uint64_t seen = __atomic_load_n(&ring->seq, __ATOMIC_ACQUIRE);
    uint64_t written = 0;
    const int64_t end = mono_ns() + static_cast<int64_t>(secs * 1e9);
    while (!g_stop && mono_ns() < end) {
        const uint64_t seq = __atomic_load_n(&ring->seq, __ATOMIC_ACQUIRE);
        if (seq == seen) {
            usleep(20000);
            continue;
        }
        if (seq - seen > slots) seen = seq - slots;  // fell behind: skip to what is still there
        for (; seen < seq; ++seen) {
            const uint32_t k = static_cast<uint32_t>(seen % slots);
            const uint8_t* px = reinterpret_cast<const uint8_t*>(ring + 1) + k * bytes;
            if (fwrite(px, 1, bytes, ff) != bytes) g_stop = 1;
            fprintf(times, "%llu %lld\n", static_cast<unsigned long long>(written++), static_cast<long long>(ring->ns[k]));
        }
    }
    fclose(times);
    pclose(ff);
    fprintf(stderr, "handpeek-capture: %llu frames\n", static_cast<unsigned long long>(written));
    munmap(ring, size);
    return finish(0);
}
