// fht_camtap_dump: receives camera frames from the camtap shim inside XRService, measures each camera's real
// frame rate, and saves sample images plus the per-frame sensor metadata. Read-only: it only maps the shared
// buffers PROT_READ.
//   fht_camtap_dump [seconds]      (default 10)
// Output: ~/fht_camtap_<time>/ (report.txt, <videoN>.png, <videoN>_meta.txt)
#include <algorithm>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <set>
#include <sys/stat.h>
#include <string>
#include <vector>

#include "camtap/camtap_protocol.h"
#include "common/png_writer.h"

using namespace fht::camtap;

namespace {

FILE* g_report = nullptr;
void out(const char* fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::fputs(buf, stdout);
    std::fflush(stdout);
    if (g_report) std::fputs(buf, g_report);
}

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
    uint32_t frames = 0, first_seq = 0, last_seq = 0, seq_gaps = 0;
    int64_t first_ts = 0, last_ts = 0, min_dt = INT64_MAX, max_dt = 0;
    int saved = 0;                   // frames saved so far (two consecutive ones)
    std::string trace;               // per-frame "seq dt brightness" for the first frames
    uint32_t traced = 0;
    std::set<uint64_t> hashes;       // content hashes of the first frames (to spot duplicated cameras)
    std::set<uint64_t> inodes;       // dma-buf inodes (shared inode = same memory as another node)
    uint32_t width = 0, height = 0;
};

// Content hash of a frame (FNV-1a over every 7th byte of plane 0). Two real sensors never match: sensor noise
// differs even when they look at the same black wall.
uint64_t frame_hash(const Mapped& m) {
    const uint8_t* p = m.plane[0];
    if (!p) return 0;
    size_t len = m.info.length[0] ? m.info.length[0] : m.map_len[0];
    uint64_t h = 1469598103934665603ull;
    for (size_t i = m.info.data_offset[0]; i < len; i += 7) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

// Mean brightness of plane 0 (8-bit formats sample every 16th pixel; others report -1).
double mean_brightness(const Mapped& m) {
    const uint8_t* p = m.plane[0];
    uint32_t w = m.info.width, h = m.info.height, bpl = luma_stride(m.info);
    uint32_t f = m.info.pixelformat;
    if (!p || (f != V4L2_PIX_FMT_GREY && f != V4L2_PIX_FMT_NV12 && f != V4L2_PIX_FMT_NV21)) return -1;
    p += m.info.data_offset[0];
    uint64_t sum = 0, n = 0;
    for (uint32_t y = 0; y < h; y += 16)
        for (uint32_t x = 0; x < w; x += 16) { sum += p[(size_t)y * bpl + x]; ++n; }
    return n ? double(sum) / n : -1;
}

// Convert plane 0 of a frame to 8-bit gray (w*h), whatever the format. Returns false if unknown.
bool to_gray(const Mapped& m, const FrameMsg& fm, std::vector<uint8_t>& gray, uint32_t& w, uint32_t& h) {
    w = m.info.width;
    h = m.info.height;
    uint32_t bpl = m.info.bytesperline[0];
    if (m.info.pixelformat == V4L2_PIX_FMT_NV12 || m.info.pixelformat == V4L2_PIX_FMT_NV21) bpl = luma_stride(m.info);
    const uint8_t* p = m.plane[0];
    if (!p || !w || !h) return false;
    p += m.info.data_offset[0];
    size_t avail = m.map_len[0] > m.info.data_offset[0] ? m.map_len[0] - m.info.data_offset[0] : 0;
    (void)fm;
    gray.assign((size_t)w * h, 0);
    uint32_t f = m.info.pixelformat;
    auto row_ok = [&](uint32_t y, size_t need) { return (size_t)y * bpl + need <= avail; };
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t* o = &gray[(size_t)y * w];
        const uint8_t* r = p + (size_t)y * bpl;
        if (f == V4L2_PIX_FMT_GREY || f == V4L2_PIX_FMT_NV12 || f == V4L2_PIX_FMT_NV21) {
            if (!bpl) bpl = w;
            if (!row_ok(y, w)) return y > 0;
            memcpy(o, r, w);
        } else if (f == V4L2_PIX_FMT_Y10 || f == V4L2_PIX_FMT_Y12 || f == V4L2_PIX_FMT_Y16) {
            if (!bpl) bpl = w * 2;
            if (!row_ok(y, (size_t)w * 2)) return y > 0;
            int shift = f == V4L2_PIX_FMT_Y10 ? 2 : (f == V4L2_PIX_FMT_Y12 ? 4 : 8);
            for (uint32_t x = 0; x < w; ++x) o[x] = (uint8_t)(((uint16_t)r[2 * x] | (uint16_t)r[2 * x + 1] << 8) >> shift);
        } else if (f == V4L2_PIX_FMT_Y10P) {  // MIPI packed: 4 pixels in 5 bytes, first 4 bytes are the MSBs
            if (!bpl) bpl = w * 5 / 4;
            if (!row_ok(y, (size_t)w * 5 / 4)) return y > 0;
            for (uint32_t x = 0; x < w; ++x) o[x] = r[(x / 4) * 5 + (x % 4)];
        } else if (f == V4L2_PIX_FMT_UYVY || f == V4L2_PIX_FMT_YUYV) {
            if (!bpl) bpl = w * 2;
            if (!row_ok(y, (size_t)w * 2)) return y > 0;
            int off = f == V4L2_PIX_FMT_UYVY ? 1 : 0;
            for (uint32_t x = 0; x < w; ++x) o[x] = r[2 * x + off];
        } else {
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    int seconds = argc > 1 ? std::atoi(argv[1]) : 10;

    char stamp[64];
    std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", std::localtime(&now));
    const char* home = std::getenv("HOME");
    std::string dir = std::string(home ? home : ".") + "/fht_camtap_" + stamp;
    mkdir(dir.c_str(), 0755);
    g_report = std::fopen((dir + "/report.txt").c_str(), "w");

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    socket_path(addr.sun_path, sizeof(addr.sun_path));
    unlink(addr.sun_path);
    int ls = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (ls < 0 || bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(ls, 1) != 0) {
        out("Can't listen on %s: %s\n", addr.sun_path, strerror(errno));
        return 1;
    }
    out("Listening on %s. Waiting up to 5 s for XRService (shim reconnects once a second)...\n", addr.sun_path);
    pollfd pl{ls, POLLIN, 0};
    if (poll(&pl, 1, 5000) <= 0) {
        out("No connection. Is the camtap shim enabled? (frame_install.sh camtap-on, then restart SteamVR)\n");
        unlink(addr.sun_path);
        return 1;
    }
    int cs = accept4(ls, nullptr, nullptr, SOCK_CLOEXEC);
    out("XRService connected. Recording %d s...\n", seconds);

    std::map<uint64_t, Mapped> bufs;  // key: node<<32 | index
    std::map<uint32_t, NodeStats> stats;
    auto t0 = std::chrono::steady_clock::now();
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
            out("XRService disconnected.\n");
            break;
        }
        int fds[kMaxPlanes], nfds = 0;
        for (cmsghdr* c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                nfds = std::min<int>((c->cmsg_len - CMSG_LEN(0)) / sizeof(int), kMaxPlanes);
                memcpy(fds, CMSG_DATA(c), sizeof(int) * nfds);
            }
        uint32_t magic = 0, type = 0;
        if (n >= 8) {
            memcpy(&magic, msgbuf, 4);
            memcpy(&type, msgbuf + 4, 4);
        }
        bool buffer_msg = magic == kMagic && type == kBuffer && n >= (ssize_t)sizeof(BufferMsg);
        if (!buffer_msg)  // only buffer messages carry file descriptors we keep; close any others
            for (int k = 0; k < nfds; ++k) close(fds[k]);
        if (magic != kMagic) continue;
        if (buffer_msg) {
            BufferMsg bm;
            memcpy(&bm, msgbuf, sizeof(bm));
            Mapped& m = bufs[(uint64_t)bm.node << 32 | bm.index];
            for (uint32_t pl2 = 0; pl2 < kMaxPlanes; ++pl2)
                if (m.plane[pl2]) munmap(const_cast<uint8_t*>(m.plane[pl2]), m.map_len[pl2]);
            m = Mapped{};
            m.info = bm;
            for (int k = 0; k < nfds; ++k) {
                struct stat st{};
                if (k == 0 && fstat(fds[k], &st) == 0) {
                    stats[bm.node].inodes.insert((uint64_t)st.st_ino);
                    stats[bm.node].width = bm.width;
                    stats[bm.node].height = bm.height;
                }
                size_t len = bm.length[k] ? bm.length[k] : (size_t)lseek(fds[k], 0, SEEK_END);
                void* a = mmap(nullptr, len, PROT_READ, MAP_SHARED, fds[k], 0);
                if (a != MAP_FAILED) {
                    m.plane[k] = static_cast<const uint8_t*>(a);
                    m.map_len[k] = len;
                } else {
                    out("  mmap failed for video%u buf %u plane %d: %s\n", bm.node, bm.index, k, strerror(errno));
                }
                close(fds[k]);
            }
            if (bm.index == 0)
                out("video%u: %ux%u %s, %u plane(s), bytesperline %u/%u (real row stride %u), plane bytes %u/%u\n",
                    bm.node, bm.width, bm.height, fourcc(bm.pixelformat).c_str(), bm.num_planes, bm.bytesperline[0],
                    bm.bytesperline[1], luma_stride(bm),
                    bm.length[0], bm.length[1]);
        } else if (type == kFrame && n >= (ssize_t)sizeof(FrameMsg)) {
            FrameMsg fm;
            memcpy(&fm, msgbuf, sizeof(fm));
            NodeStats& s = stats[fm.node];
            if (s.frames) {
                int64_t dt = fm.timestamp_ns - s.last_ts;
                if (dt > 0 && dt < s.min_dt) s.min_dt = dt;
                if (dt > s.max_dt) s.max_dt = dt;
                if (fm.sequence != s.last_seq + 1) ++s.seq_gaps;
            } else {
                s.first_seq = fm.sequence;
                s.first_ts = fm.timestamp_ns;
            }
            int64_t dt_ns = s.frames ? fm.timestamp_ns - s.last_ts : 0;
            ++s.frames;
            s.last_seq = fm.sequence;
            s.last_ts = fm.timestamp_ns;
            auto it = bufs.find((uint64_t)fm.node << 32 | fm.index);
            if (it != bufs.end() && s.frames > 20 && s.hashes.size() < 200) s.hashes.insert(frame_hash(it->second));
            if (it != bufs.end() && s.frames > 20 && s.traced < 24) {
                char line[96];
                snprintf(line, sizeof(line), "    seq %u  dt %6.2f ms  mean %6.1f\n", fm.sequence, dt_ns * 1e-6,
                         mean_brightness(it->second));
                s.trace += line;
                ++s.traced;
            }
            if (s.saved < 2 && s.frames > 30 && it != bufs.end()) {
                ++s.saved;
                std::vector<uint8_t> gray;
                uint32_t w, h;
                char path[512];
                if (to_gray(it->second, fm, gray, w, h)) {
                    snprintf(path, sizeof(path), "%s/video%u_%c.png", dir.c_str(), fm.node, s.saved == 1 ? 'a' : 'b');
                    fht::png::write_png(path, gray.data(), w, h, 1);
                    out("  saved video%u_%c.png (seq %u)\n", fm.node, s.saved == 1 ? 'a' : 'b', fm.sequence);
                } else {
                    out("  video%u: format %s not converted\n", fm.node, fourcc(it->second.info.pixelformat).c_str());
                }
                const Mapped& m = it->second;
                // Whole raw buffer of the first saved frame, and what's past the image: XRService reads the
                // cameras' factory intrinsics ("KB intrinsics" / OTP) from per-frame metadata, which may ride in the
                // spare space after the image (buffers are sized for NV12, 1.5x the mono image).
                if (s.saved == 1 && m.plane[0]) {
                    size_t len = m.map_len[0];
                    snprintf(path, sizeof(path), "%s/video%u_raw.bin", dir.c_str(), fm.node);
                    if (FILE* f = fopen(path, "wb")) {
                        fwrite(m.plane[0], 1, len, f);
                        fclose(f);
                    }
                    size_t img_end = m.info.data_offset[0] + (size_t)luma_stride(m.info) * m.info.height;
                    size_t nz = 0, first_nz = 0;
                    for (size_t i = img_end; i < len; ++i)
                        if (m.plane[0][i]) {
                            if (!nz) first_nz = i;
                            ++nz;
                        }
                    out("  video%u raw buffer %zu bytes (bytesused %u); after the image (from %zu): %zu non-zero bytes%s",
                        fm.node, len, fm.bytesused[0], img_end, nz, nz ? "" : "\n");
                    if (nz) {
                        out(", first at %zu:\n   ", first_nz);
                        for (size_t i = first_nz; i < first_nz + 64 && i < len; ++i) out("%02x ", m.plane[0][i]);
                        out("\n");
                    }
                }
                // Second plane (if any) is usually per-frame sensor metadata: dump its start.
                if (m.info.num_planes > 1 && m.plane[1]) {
                    snprintf(path, sizeof(path), "%s/video%u_meta.txt", dir.c_str(), fm.node);
                    FILE* f = fopen(path, "w");
                    size_t len = fm.bytesused[1] ? fm.bytesused[1] : m.map_len[1];
                    if (len > 2048) len = 2048;
                    for (size_t i = 0; f && i < len; ++i)
                        fprintf(f, "%02x%s", m.plane[1][i], (i % 32 == 31) ? "\n" : " ");
                    if (f) fclose(f);
                }
            }
        }
    }

    out("\nPer camera:\n");
    for (auto& [node, s] : stats) {
        double span = (s.last_ts - s.first_ts) * 1e-9;
        out("  video%-3u frames %5u  fps %6.1f  frame interval %.2f-%.2f ms  sequence gaps %u (seq %u..%u)\n", node,
            s.frames, span > 0 ? (s.frames - 1) / span : 0.0, s.min_dt == INT64_MAX ? 0 : s.min_dt * 1e-6,
            s.max_dt * 1e-6, s.seq_gaps, s.first_seq, s.last_seq);
    }
    out("\nAre any cameras duplicates? (identical frames = same sensor delivered twice; shared memory = same buffers)\n");
    for (auto a = stats.begin(); a != stats.end(); ++a)
        for (auto b = std::next(a); b != stats.end(); ++b) {
            if (a->second.width != b->second.width || a->second.height != b->second.height) continue;
            size_t same = 0, mem = 0;
            for (uint64_t h : a->second.hashes) same += b->second.hashes.count(h);
            for (uint64_t i : a->second.inodes) mem += b->second.inodes.count(i);
            out("  video%u vs video%u: %zu of %zu sampled frames identical, %zu shared buffers -> %s\n", a->first,
                b->first, same, a->second.hashes.size(), mem,
                same * 2 > a->second.hashes.size() ? "SAME CAMERA" : "different cameras");
        }
    out("\nPer-frame trace (frame interval and mean brightness):\n");
    for (auto& [node, s] : stats) out("  video%u\n%s", node, s.trace.c_str());
    unlink(addr.sun_path);
    out("\nDone. Results in %s\n", dir.c_str());
    if (g_report) std::fclose(g_report);
    return 0;
}
