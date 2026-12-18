// Test-only stand-in for the camtap shim: connects to the camtap socket and streams 4 fake cameras with the Frame's
// real cadence (scene frame, 8.3 ms, dark frame, 21.7 ms). Buffers are memfds; scene frames are bright, dark ones black.
//   fake_camtap <seconds>
#include <linux/videodev2.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "camtap/camtap_protocol.h"

using namespace fht::camtap;

static int64_t now_ns() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

int main(int argc, char** argv) {
    int secs = argc > 1 ? atoi(argv[1]) : 3;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    socket_path(addr.sun_path, sizeof(addr.sun_path));
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    for (int i = 0; i < 50 && connect(s, (sockaddr*)&addr, sizeof(addr)) != 0; ++i) usleep(100000);

    const int nodes[4] = {0, 3, 9, 13};
    const int W[4] = {1056, 1056, 640, 640}, H[4] = {1024, 1024, 480, 480};
    const int kBufs = 4;
    uint8_t* maps[4][kBufs];
    for (int c = 0; c < 4; ++c)
        for (int b = 0; b < kBufs; ++b) {
            // Full-VFE nodes (0, 3) mimic the Frame: NV12, rows padded to 1152, bytesperline reported as 1056.
            bool nv12 = c < 2;
            uint32_t stride = nv12 ? 1152 : W[c];
            uint32_t len = nv12 ? stride * H[c] * 3 / 2 : stride * H[c];
            int fd = memfd_create("fakecam", 0);
            if (ftruncate(fd, len) != 0) return 2;
            maps[c][b] = (uint8_t*)mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            BufferMsg m{};
            m.magic = kMagic; m.type = kBuffer; m.node = nodes[c]; m.index = b; m.num_planes = 1;
            m.width = W[c]; m.height = H[c]; m.pixelformat = nv12 ? V4L2_PIX_FMT_NV12 : V4L2_PIX_FMT_GREY;
            m.bytesperline[0] = W[c]; m.length[0] = len;
            iovec iov{&m, sizeof(m)};
            alignas(cmsghdr) char ctrl[CMSG_SPACE(sizeof(int))];
            msghdr mh{}; mh.msg_iov = &iov; mh.msg_iovlen = 1; mh.msg_control = ctrl; mh.msg_controllen = sizeof(ctrl);
            cmsghdr* cm = CMSG_FIRSTHDR(&mh);
            cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS; cm->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(cm), &fd, sizeof(int));
            sendmsg(s, &mh, 0);
            close(fd);
        }
    int64_t end = now_ns() + secs * 1000000000LL;
    uint32_t seq = 0;
    while (now_ns() < end) {
        bool scene = seq % 2 == 0;
        int64_t ts = now_ns();
        for (int c = 0; c < 4; ++c) {
            int b = seq % kBufs;
            bool nv12 = c < 2;
            uint32_t stride = nv12 ? 1152 : W[c];
            for (int y = 0; y < H[c]; ++y) memset(maps[c][b] + (size_t)y * stride, scene ? 120 : 3, W[c]);
            FrameMsg f{};
            f.magic = kMagic; f.type = kFrame; f.node = nodes[c]; f.index = b; f.sequence = seq;
            f.timestamp_ns = ts + c * 200000;
            send(s, &f, sizeof(f), MSG_DONTWAIT);
        }
        ++seq;
        usleep(scene ? 8333 : 21667);
    }
    printf("fake camtap: %u frames per camera\n", seq);
    return 0;
}
