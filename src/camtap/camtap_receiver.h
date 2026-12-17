// camtap receiver: listens on the camtap socket, maps the camera dma-bufs read-only and reports frames.
// Header-only, Linux only. Receiver loop modelled on UmeFrame's tools/fht_camtap_dump.cpp (MIT, see NOTICE).
#pragma once
#include <errno.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <string>

#include "camtap_protocol.h"

namespace handpeek::camtap {

struct MappedBuffer {
    BufferMsg info{};
    const uint8_t* plane[kMaxPlanes] = {};
    size_t map_len[kMaxPlanes] = {};
};

class Receiver {
public:
    ~Receiver() { close_all(); }

    // Creates the listening socket. Returns false (and sets errno) on failure.
    bool listen() {
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        socket_path(addr.sun_path, sizeof(addr.sun_path));
        path_ = addr.sun_path;
        unlink(addr.sun_path);
        ls_ = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        return ls_ >= 0 && bind(ls_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 && ::listen(ls_, 1) == 0;
    }
    const char* path() const { return path_.c_str(); }
    bool connected() const { return cs_ >= 0; }

    // Waits up to timeout_ms for XRService (or the next message). Calls on_frame(const MappedBuffer&, const FrameMsg&)
    // for every frame whose buffer is mapped. Returns false when nothing arrived in time.
    template <class F>
    bool pump(int timeout_ms, F&& on_frame) {
        if (cs_ < 0) {
            pollfd pl{ls_, POLLIN, 0};
            if (poll(&pl, 1, timeout_ms) <= 0) return false;
            cs_ = accept4(ls_, nullptr, nullptr, SOCK_CLOEXEC);
            return cs_ >= 0;
        }
        pollfd p{cs_, POLLIN, 0};
        if (poll(&p, 1, timeout_ms) <= 0) return false;
        alignas(8) uint8_t msgbuf[512];
        alignas(cmsghdr) char ctrl[CMSG_SPACE(sizeof(int) * kMaxPlanes)];
        iovec iov{msgbuf, sizeof(msgbuf)};
        msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = ctrl;
        mh.msg_controllen = sizeof(ctrl);
        ssize_t n = recvmsg(cs_, &mh, MSG_CMSG_CLOEXEC);
        if (n <= 0) {  // XRService went away (SteamVR restart): drop everything, wait for the next connection
            close_all_buffers();
            close(cs_);
            cs_ = -1;
            return false;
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
        if (magic == kMagic && type == kBuffer && n >= (ssize_t)sizeof(BufferMsg)) {
            BufferMsg bm;
            std::memcpy(&bm, msgbuf, sizeof(bm));
            MappedBuffer& m = bufs_[key(bm.node, bm.index)];
            unmap(m);
            m.info = bm;
            for (int k = 0; k < nfds; ++k) {
                size_t len = bm.length[k] ? bm.length[k] : (size_t)lseek(fds[k], 0, SEEK_END);
                void* a = mmap(nullptr, len, PROT_READ, MAP_SHARED, fds[k], 0);
                if (a != MAP_FAILED) {
                    m.plane[k] = static_cast<const uint8_t*>(a);
                    m.map_len[k] = len;
                }
                close(fds[k]);
            }
            return true;
        }
        for (int k = 0; k < nfds; ++k) close(fds[k]);
        if (magic == kMagic && type == kFrame && n >= (ssize_t)sizeof(FrameMsg)) {
            FrameMsg fm;
            std::memcpy(&fm, msgbuf, sizeof(fm));
            auto it = bufs_.find(key(fm.node, fm.index));
            if (it != bufs_.end() && it->second.plane[0]) on_frame(it->second, fm);
        }
        return true;
    }

private:
    static uint64_t key(uint32_t node, uint32_t index) { return (uint64_t)node << 32 | index; }
    static void unmap(MappedBuffer& m) {
        for (uint32_t k = 0; k < kMaxPlanes; ++k)
            if (m.plane[k]) munmap(const_cast<uint8_t*>(m.plane[k]), m.map_len[k]);
        m = MappedBuffer{};
    }
    void close_all_buffers() {
        for (auto& [k, m] : bufs_) unmap(m);
        bufs_.clear();
    }
    void close_all() {
        close_all_buffers();
        if (cs_ >= 0) close(cs_);
        if (ls_ >= 0) {
            close(ls_);
            unlink(path_.c_str());
        }
        cs_ = ls_ = -1;
    }

    int ls_ = -1, cs_ = -1;
    std::string path_;
    std::map<uint64_t, MappedBuffer> bufs_;
};

}  // namespace handpeek::camtap
