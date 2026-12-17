// handpeek-camdump: receives camera frames from libhandpeek_camtap.so (inside XRService), reports each camera's
// format and real frame rate, and saves one image per camera (colour PPM for NV12/NV21, grey PGM otherwise).
// Read-only: the shared buffers are mapped PROT_READ.
//
//   handpeek-camdump [--seconds N] [--out DIR]     (defaults: 5 s, /tmp/handpeek-camdump)
//
// Receiver loop modelled on UmeFrame's tools/fht_camtap_dump.cpp (MIT, see NOTICE).
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../camtap/camtap_protocol.h"

using namespace handpeek::camtap;

namespace {

std::string fourcc(uint32_t f) {
    char s[5] = {char(f & 0xFF), char((f >> 8) & 0xFF), char((f >> 16) & 0xFF), char((f >> 24) & 0xFF), 0};
    return s;
}

struct Mapped {
    BufferMsg info{};
    const uint8_t* plane[kMaxPlanes] = {};
    size_t map_len[kMaxPlanes] = {};
};

struct NodeStats {
    uint32_t frames = 0, gaps = 0, last_seq = 0;
    int64_t first_ts = 0, last_ts = 0;
    bool saved = false;
    BufferMsg info{};
};

uint8_t clamp8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }

// Saves the frame; returns a short description of what was written.
std::string save_frame(const Mapped& m, const std::string& base) {
    const BufferMsg& b = m.info;
    const uint32_t w = b.width, h = b.height, f = b.pixelformat;
    const uint8_t* p = m.plane[0];
    if (!p || !w || !h) return "no data";
    p += b.data_offset[0];
    const size_t avail = m.map_len[0] > b.data_offset[0] ? m.map_len[0] - b.data_offset[0] : 0;

    if (f == V4L2_PIX_FMT_NV12 || f == V4L2_PIX_FMT_NV21) {
        // Raw dump of every plane, to diagnose layout (stride, padding, compression).
        for (uint32_t k = 0; k < b.num_planes && k < kMaxPlanes; ++k) {
            if (!m.plane[k]) continue;
            std::printf("    plane%u: bytesperline %u length %u data_offset %u mapped %zu\n", k, b.bytesperline[k],
                        b.length[k], b.data_offset[k], m.map_len[k]);
            if (FILE* r = std::fopen((base + ".plane" + std::to_string(k) + ".raw").c_str(), "wb")) {
                std::fwrite(m.plane[k], 1, m.map_len[k], r);
                std::fclose(r);
            }
        }
        const uint32_t s = luma_stride(b);
        const uint8_t* uv = p + (size_t)s * h;  // UV interleaved after Y in plane 0
        if ((size_t)s * h * 3 / 2 > avail) return "NV12 buffer too small";
        const bool vu = f == V4L2_PIX_FMT_NV21;
        std::vector<uint8_t> rgb((size_t)w * h * 3);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const int Y = p[(size_t)y * s + x];
                const uint8_t* c = uv + (size_t)(y / 2) * s + (x & ~1u);
                const int U = (vu ? c[1] : c[0]) - 128, V = (vu ? c[0] : c[1]) - 128;
                uint8_t* o = &rgb[((size_t)y * w + x) * 3];
                o[0] = clamp8(Y + ((359 * V) >> 8));
                o[1] = clamp8(Y - ((88 * U + 183 * V) >> 8));
                o[2] = clamp8(Y + ((454 * U) >> 8));
            }
        FILE* o = std::fopen((base + ".ppm").c_str(), "wb");
        if (!o) return "write failed";
        std::fprintf(o, "P6\n%u %u\n255\n", w, h);
        std::fwrite(rgb.data(), 1, rgb.size(), o);
        std::fclose(o);
        return base + ".ppm (colour)";
    }

    std::vector<uint8_t> gray((size_t)w * h);
    uint32_t bpl = b.bytesperline[0];
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t* o = &gray[(size_t)y * w];
        if (f == V4L2_PIX_FMT_GREY) {
            if (!bpl) bpl = w;
            if ((size_t)y * bpl + w > avail) return "GREY buffer too small";
            std::memcpy(o, p + (size_t)y * bpl, w);
        } else if (f == V4L2_PIX_FMT_Y10 || f == V4L2_PIX_FMT_Y12 || f == V4L2_PIX_FMT_Y16) {
            if (!bpl) bpl = w * 2;
            if ((size_t)y * bpl + w * 2 > avail) return "Y1x buffer too small";
            const int shift = f == V4L2_PIX_FMT_Y10 ? 2 : (f == V4L2_PIX_FMT_Y12 ? 4 : 8);
            const uint8_t* r = p + (size_t)y * bpl;
            for (uint32_t x = 0; x < w; ++x) o[x] = (uint8_t)(((uint16_t)r[2 * x] | (uint16_t)r[2 * x + 1] << 8) >> shift);
        } else if (f == V4L2_PIX_FMT_Y10P) {  // MIPI packed: 4 pixels in 5 bytes
            if (!bpl) bpl = w * 5 / 4;
            if ((size_t)y * bpl + w * 5 / 4 > avail) return "Y10P buffer too small";
            const uint8_t* r = p + (size_t)y * bpl;
            for (uint32_t x = 0; x < w; ++x) o[x] = r[(x / 4) * 5 + (x % 4)];
        } else if (f == V4L2_PIX_FMT_YUYV || f == V4L2_PIX_FMT_UYVY) {
            if (!bpl) bpl = w * 2;
            if ((size_t)y * bpl + w * 2 > avail) return "YUYV buffer too small";
            const uint8_t* r = p + (size_t)y * bpl;
            const int off = f == V4L2_PIX_FMT_UYVY ? 1 : 0;
            for (uint32_t x = 0; x < w; ++x) o[x] = r[2 * x + off];
        } else {
            return "format " + fourcc(f) + " not converted";
        }
    }
    FILE* o = std::fopen((base + ".pgm").c_str(), "wb");
    if (!o) return "write failed";
    std::fprintf(o, "P5\n%u %u\n255\n", w, h);
    std::fwrite(gray.data(), 1, gray.size(), o);
    std::fclose(o);
    return base + ".pgm (grey)";
}

}  // namespace

int main(int argc, char** argv) {
    int seconds = 5;
    std::string dir = "/tmp/handpeek-camdump";
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--out") && i + 1 < argc) dir = argv[++i];
    }
    mkdir(dir.c_str(), 0755);

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    socket_path(addr.sun_path, sizeof(addr.sun_path));
    unlink(addr.sun_path);
    int ls = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (ls < 0 || bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(ls, 1) != 0) {
        std::printf("can't listen on %s: %s\n", addr.sun_path, std::strerror(errno));
        return 1;
    }
    char marker[96];
    marker_path(marker, sizeof(marker));
    std::printf("[camdump] listening on %s (shim marker %s: %s)\n", addr.sun_path, marker,
                access(marker, F_OK) == 0 ? "present" : "MISSING - shim not loaded in XRService");
    pollfd pl{ls, POLLIN, 0};
    if (poll(&pl, 1, 5000) <= 0) {
        std::printf("[camdump] no connection from XRService within 5 s\n");
        unlink(addr.sun_path);
        return 2;
    }
    int cs = accept4(ls, nullptr, nullptr, SOCK_CLOEXEC);
    std::printf("[camdump] XRService connected, recording %d s\n", seconds);

    std::map<uint64_t, Mapped> bufs;  // node<<32 | index
    std::map<uint32_t, NodeStats> stats;
    const auto t0 = std::chrono::steady_clock::now();
    alignas(8) uint8_t msgbuf[512];
    alignas(cmsghdr) char ctrl[CMSG_SPACE(sizeof(int) * kMaxPlanes)];
    while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(seconds)) {
        pollfd p{cs, POLLIN, 0};
        if (poll(&p, 1, 200) <= 0) continue;
        iovec iov{msgbuf, sizeof(msgbuf)};
        msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = ctrl;
        mh.msg_controllen = sizeof(ctrl);
        ssize_t n = recvmsg(cs, &mh, MSG_CMSG_CLOEXEC);
        if (n <= 0) {
            std::printf("[camdump] XRService disconnected\n");
            break;
        }
        int fds[kMaxPlanes], nfds = 0;
        for (cmsghdr* c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                nfds = std::min<int>((c->cmsg_len - CMSG_LEN(0)) / sizeof(int), kMaxPlanes);
                std::memcpy(fds, CMSG_DATA(c), sizeof(int) * nfds);
            }
        uint32_t magic = 0, type = 0;
        if (n >= 8) {
            std::memcpy(&magic, msgbuf, 4);
            std::memcpy(&type, msgbuf + 4, 4);
        }
        const bool buffer_msg = magic == kMagic && type == kBuffer && n >= (ssize_t)sizeof(BufferMsg);
        if (!buffer_msg)
            for (int k = 0; k < nfds; ++k) close(fds[k]);
        if (magic != kMagic) continue;

        if (buffer_msg) {
            BufferMsg bm;
            std::memcpy(&bm, msgbuf, sizeof(bm));
            Mapped& m = bufs[(uint64_t)bm.node << 32 | bm.index];
            for (uint32_t k = 0; k < kMaxPlanes; ++k)
                if (m.plane[k]) munmap(const_cast<uint8_t*>(m.plane[k]), m.map_len[k]);
            m = Mapped{};
            m.info = bm;
            for (int k = 0; k < nfds; ++k) {
                size_t len = bm.length[k] ? bm.length[k] : (size_t)lseek(fds[k], 0, SEEK_END);
                void* a = mmap(nullptr, len, PROT_READ, MAP_SHARED, fds[k], 0);
                if (a != MAP_FAILED) {
                    m.plane[k] = static_cast<const uint8_t*>(a);
                    m.map_len[k] = len;
                } else {
                    std::printf("  mmap failed video%u buf %u plane %d: %s\n", bm.node, bm.index, k, std::strerror(errno));
                }
                close(fds[k]);
            }
            stats[bm.node].info = bm;
        } else if (type == kFrame && n >= (ssize_t)sizeof(FrameMsg)) {
            FrameMsg fm;
            std::memcpy(&fm, msgbuf, sizeof(fm));
            NodeStats& s = stats[fm.node];
            if (s.frames && fm.sequence != s.last_seq + 1) ++s.gaps;
            if (!s.frames) s.first_ts = fm.timestamp_ns;
            ++s.frames;
            s.last_seq = fm.sequence;
            s.last_ts = fm.timestamp_ns;
            auto it = bufs.find((uint64_t)fm.node << 32 | fm.index);
            if (!s.saved && s.frames > 10 && it != bufs.end()) {
                s.saved = true;
                std::string what = save_frame(it->second, dir + "/video" + std::to_string(fm.node));
                std::printf("  video%u: saved %s\n", fm.node, what.c_str());
            }
        }
    }

    std::printf("\n[camdump] per camera node:\n");
    for (auto& [node, s] : stats) {
        const double span = (s.last_ts - s.first_ts) * 1e-9;
        const BufferMsg& b = s.info;
        std::printf("  video%-3u %4ux%-4u %-4s planes %u stride %u  frames %5u  %5.1f fps  gaps %u\n", node, b.width,
                    b.height, fourcc(b.pixelformat).c_str(), b.num_planes, luma_stride(b), s.frames,
                    span > 0 ? (s.frames - 1) / span : 0.0, s.gaps);
    }
    unlink(addr.sun_path);
    return 0;
}
