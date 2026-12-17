// libhandpeek_camtap.so: LD_PRELOAD shim that lets handpeek see XRService's camera frames without copying them.
//
// Adapted from UmeFrame (https://github.com/Minty245/UmeFrame), src/camtap/camtap_shim.cpp.
// Copyright (c) 2026 UmeFrame contributors — MIT License (see NOTICE). Changes: handpeek paths and env var,
// camera mode switching removed (this shim never changes XRService's state).
//
// Safety rules (do not break these):
//  - Inert in every process except XRService (checked once, at load).
//  - Never changes what XRService sees: the real ioctl() runs first, its return value and errno are passed back
//    untouched, and the arguments are only read.
//  - Does nothing unless handpeek is listening on /run/user/<uid>/handpeek-camtap.sock (reconnect attempts are
//    rate-limited to one per second). All sends are non-blocking; if handpeek is slow, notices are dropped.
//  - The only extra calls it makes are read-only: VIDIOC_G_FMT, and VIDIOC_EXPBUF for buffers XRService allocated
//    in the driver (MMAP), once per buffer per connection; fstat of the dma-bufs XRService queued (DMABUF), and
//    readlink of /proc/self/fd to check one is still a dma-buf before it's sent.
//  - The only file it writes is its own marker, /run/user/<uid>/handpeek-camtap.loaded.
//  - HANDPEEK_CAMTAP=0 in the environment disables it completely.
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <pthread.h>

#include "camtap_protocol.h"

// No C++ runtime here (no std::mutex, no exceptions): this library is preloaded into every SteamVR process and
// must stay small and depend on libc only.

using namespace handpeek::camtap;

namespace {

using ioctl_fn = int (*)(int, unsigned long, ...);
ioctl_fn real_ioctl = nullptr;
bool active = false;  // true only inside XRService

constexpr unsigned kMaxNodes = 256;  // /dev/video0..255
constexpr unsigned kMaxBufs = 32;

// One dma-buf, as far as fstat tells them apart.
struct BufId {
    dev_t dev = 0;
    ino_t ino = 0;
    bool operator==(const BufId& o) const { return dev == o.dev && ino == o.ino; }
};

// What the receiver has of one buffer on this connection.
struct Sent {
    uint32_t generation = 0;   // g_generation when it was sent; 0 = never
    BufId dmabuf[kMaxPlanes];  // per plane, the dma-buf XRService queued (DMABUF): resent if it queues another
};

pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;
Sent g_sent[kMaxNodes][kMaxBufs];
int g_sock = -1;
uint32_t g_generation = 1;  // bumps on every new connection, so buffers get re-sent
time_t g_last_try = 0;

bool is_capture(uint32_t type) {
    return type == V4L2_BUF_TYPE_VIDEO_CAPTURE || type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
}

void write_marker(const char* text, bool append) {
    char path[96];
    marker_path(path, sizeof(path));
    int m = open(path, O_WRONLY | O_CREAT | O_CLOEXEC | (append ? O_APPEND : O_TRUNC), 0644);
    if (m < 0) return;
    if (write(m, text, strlen(text)) < 0) {}
    close(m);
}

__attribute__((constructor)) void init() {
    real_ioctl = reinterpret_cast<ioctl_fn>(dlsym(RTLD_NEXT, "ioctl"));
    const char* env = getenv("HANDPEEK_CAMTAP");
    if (env && env[0] == '0') return;
    char comm[32] = {};
    int f = open("/proc/self/comm", O_RDONLY | O_CLOEXEC);
    if (f >= 0) {
        ssize_t n = read(f, comm, sizeof(comm) - 1);
        close(f);
        if (n > 0 && comm[n - 1] == '\n') comm[n - 1] = 0;
    }
    active = strcmp(comm, "XRService") == 0;
    if (active) {
        char pid[32];
        snprintf(pid, sizeof(pid), "%d\n", (int)getpid());
        write_marker(pid, false);
    }
}

// N of the /dev/videoN this fd is open on, or -1.
int node_of(int fd) {
    char link[64], target[128] = {};
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    unsigned node = 0;
    if (readlink(link, target, sizeof(target) - 1) <= 0 || sscanf(target, "/dev/video%u", &node) != 1) return -1;
    return node < kMaxNodes ? static_cast<int>(node) : -1;
}

void forget_node(int node) {
    for (Sent& s : g_sent[node]) s = Sent{};
}

bool ensure_connected() {
    if (g_sock >= 0) return true;
    time_t now = time(nullptr);
    if (now == g_last_try) return false;
    g_last_try = now;
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (s < 0) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    socket_path(addr.sun_path, sizeof(addr.sun_path));
    if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(s);
        return false;
    }
    g_sock = s;
    ++g_generation;
    return true;
}

bool send_msg(const void* msg, size_t len, const int* fds, int nfds) {
    iovec iov{const_cast<void*>(msg), len};
    msghdr mh{};
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    alignas(cmsghdr) char ctrl[CMSG_SPACE(sizeof(int) * kMaxPlanes)];
    if (nfds > 0) {
        mh.msg_control = ctrl;
        mh.msg_controllen = CMSG_SPACE(sizeof(int) * nfds);
        cmsghdr* c = CMSG_FIRSTHDR(&mh);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int) * nfds);
        memcpy(CMSG_DATA(c), fds, sizeof(int) * nfds);
    }
    if (sendmsg(g_sock, &mh, MSG_DONTWAIT | MSG_NOSIGNAL) >= 0) return true;
    if (errno != EAGAIN && errno != EWOULDBLOCK) {  // receiver gone
        close(g_sock);
        g_sock = -1;
    }
    return false;
}

// DMABUF memory: at VIDIOC_DQBUF the kernel reports the fd number XRService queued the buffer with. If XRService
// closed that fd since, the number may now name another file; so before a buffer is sent its fd must still be a
// dma-buf at least as big as the plane (readlink of /proc/self/fd and fstat, both read-only).
bool is_dmabuf(int fd, uint32_t length) {
    char link[64], target[64] = {};
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    if (readlink(link, target, sizeof(target) - 1) <= 0) return false;
    bool ok = strncmp(target, "/dmabuf:", 8) == 0 || strncmp(target, "anon_inode:dmabuf", 17) == 0;
    struct stat st{};
    if (!ok || fstat(fd, &st) != 0 || (st.st_size > 0 && static_cast<uint64_t>(st.st_size) < length)) {
        static bool noted = false;
        if (!noted) {
            noted = true;
            char line[160];
            snprintf(line, sizeof(line), "refused a buffer: fd is \"%s\"\n", target);
            write_marker(line, true);
        }
        return false;
    }
    return true;
}

// Make sure the receiver has buffer `b` (just dequeued from `fd`, camera `node`). False if it couldn't be sent.
bool send_buffer(int fd, int node, const v4l2_buffer& b) {
    const bool mp = b.type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    Sent& sent = g_sent[node][b.index];
    uint32_t np = mp ? b.length : 1;
    if (np > kMaxPlanes) np = kMaxPlanes;
    BufId ids[kMaxPlanes];
    if (b.memory == V4L2_MEMORY_DMABUF) {
        for (uint32_t p = 0; p < np; ++p) {
            struct stat st;
            if (fstat(mp ? b.m.planes[p].m.fd : b.m.fd, &st) != 0) return false;
            ids[p] = BufId{st.st_dev, st.st_ino};
        }
    }
    bool same = sent.generation == g_generation;
    for (uint32_t p = 0; p < kMaxPlanes && same; ++p) same = sent.dmabuf[p] == ids[p];
    if (same) return true;
    if (b.memory == V4L2_MEMORY_DMABUF)
        for (uint32_t p = 0; p < np; ++p)
            if (!is_dmabuf(mp ? b.m.planes[p].m.fd : b.m.fd, mp ? b.m.planes[p].length : b.length)) return false;

    v4l2_format f{};
    f.type = b.type;
    if (real_ioctl(fd, VIDIOC_G_FMT, &f) != 0) return false;
    BufferMsg m{};
    m.magic = kMagic;
    m.type = kBuffer;
    m.node = static_cast<uint32_t>(node);
    m.index = b.index;
    if (mp) {
        m.width = f.fmt.pix_mp.width;
        m.height = f.fmt.pix_mp.height;
        m.pixelformat = f.fmt.pix_mp.pixelformat;
        for (uint32_t p = 0; p < kMaxPlanes && p < VIDEO_MAX_PLANES; ++p)
            m.bytesperline[p] = f.fmt.pix_mp.plane_fmt[p].bytesperline;
    } else {
        m.width = f.fmt.pix.width;
        m.height = f.fmt.pix.height;
        m.pixelformat = f.fmt.pix.pixelformat;
        m.bytesperline[0] = f.fmt.pix.bytesperline;
    }

    int fds[kMaxPlanes] = {-1, -1, -1, -1};
    int exported[kMaxPlanes] = {-1, -1, -1, -1};
    for (uint32_t p = 0; p < np; ++p) {
        m.length[p] = mp ? b.m.planes[p].length : b.length;
        m.data_offset[p] = mp ? b.m.planes[p].data_offset : 0;
        if (b.memory == V4L2_MEMORY_DMABUF) {
            fds[p] = mp ? b.m.planes[p].m.fd : b.m.fd;  // sendmsg gives the receiver its own copy
        } else if (b.memory == V4L2_MEMORY_MMAP) {
            v4l2_exportbuffer ex{};
            ex.type = b.type;
            ex.index = b.index;
            ex.plane = p;
            ex.flags = O_RDONLY | O_CLOEXEC;
            if (real_ioctl(fd, VIDIOC_EXPBUF, &ex) != 0) break;
            fds[p] = exported[p] = ex.fd;
        }
    }
    int n = 0;
    while (n < static_cast<int>(np) && fds[n] >= 0) ++n;
    m.num_planes = static_cast<uint32_t>(n);
    bool ok = n > 0 && send_msg(&m, sizeof(m), fds, n);
    for (int d : exported)
        if (d >= 0) close(d);
    if (ok) {
        sent.generation = g_generation;
        for (uint32_t p = 0; p < kMaxPlanes; ++p) sent.dmabuf[p] = ids[p];
    }
    return ok;
}

void after_ioctl(int fd, unsigned long req, void* arg) {
    if (!arg || (req != VIDIOC_DQBUF && req != VIDIOC_REQBUFS && req != VIDIOC_STREAMOFF)) return;
    int node = node_of(fd);
    if (node < 0) return;
    pthread_mutex_lock(&g_mutex);
    struct Unlock {
        ~Unlock() { pthread_mutex_unlock(&g_mutex); }
    } unlock;
    if (req != VIDIOC_DQBUF) {  // buffers reallocated or released: send them afresh
        forget_node(node);
        return;
    }
    const auto& b = *static_cast<const v4l2_buffer*>(arg);
    if (!is_capture(b.type) || b.index >= kMaxBufs) return;
    if (!ensure_connected() || !send_buffer(fd, node, b)) return;
    FrameMsg fm{};
    fm.magic = kMagic;
    fm.type = kFrame;
    fm.node = static_cast<uint32_t>(node);
    fm.index = b.index;
    fm.sequence = b.sequence;
    fm.timestamp_ns = (int64_t)b.timestamp.tv_sec * 1000000000LL + (int64_t)b.timestamp.tv_usec * 1000LL;
    if (b.type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) {
        for (uint32_t p = 0; p < b.length && p < kMaxPlanes; ++p) fm.bytesused[p] = b.m.planes[p].bytesused;
    } else {
        fm.bytesused[0] = b.bytesused;
    }
    send_msg(&fm, sizeof(fm), nullptr, 0);
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int ioctl(int fd, unsigned long req, ...) {
    va_list ap;
    va_start(ap, req);
    void* arg = va_arg(ap, void*);
    va_end(ap);
    if (!real_ioctl) real_ioctl = reinterpret_cast<ioctl_fn>(dlsym(RTLD_NEXT, "ioctl"));
    int ret = real_ioctl(fd, req, arg);
    if (active && ret == 0) {
        int saved = errno;
        after_ioctl(fd, req, arg);
        errno = saved;
    }
    return ret;
}
