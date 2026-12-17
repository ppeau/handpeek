// camtap protocol: messages from the shim inside XRService to handpeek, over a SOCK_SEQPACKET Unix socket.
// Buffer messages carry the camera buffers' dma-buf fds (SCM_RIGHTS) once per connection; frame messages are
// small "buffer N of /dev/videoX now holds frame S" notices. The receiver maps the dma-bufs read-only.
//
// Adapted from UmeFrame (https://github.com/Minty245/UmeFrame), src/camtap/camtap_protocol.h.
// Copyright (c) 2026 UmeFrame contributors — MIT License (see NOTICE).
#pragma once
#include <cstdint>
#include <cstdio>
#include <unistd.h>

namespace handpeek::camtap {

constexpr uint32_t kMagic = 0x50415443;  // "CTAP"
constexpr uint32_t kMaxPlanes = 4;

enum MsgType : uint32_t { kBuffer = 1, kFrame = 2 };

struct BufferMsg {           // + one dma-buf fd per plane in SCM_RIGHTS
    uint32_t magic, type;    // kMagic, kBuffer
    uint32_t node;           // N of /dev/videoN
    uint32_t index;          // V4L2 buffer index
    uint32_t num_planes;
    uint32_t width, height, pixelformat;  // V4L2 fourcc
    uint32_t bytesperline[kMaxPlanes];
    uint32_t length[kMaxPlanes];          // bytes to map per plane
    uint32_t data_offset[kMaxPlanes];     // offset of the plane inside its dma-buf
};

struct FrameMsg {
    uint32_t magic, type;    // kMagic, kFrame
    uint32_t node, index;
    uint32_t sequence;       // V4L2 sequence number
    uint32_t reserved;
    int64_t timestamp_ns;    // V4L2 buffer timestamp (CLOCK_MONOTONIC)
    uint32_t bytesused[kMaxPlanes];
};

// Real row stride of plane 0. The Frame's VFEs write 128-byte aligned rows while the node may report
// bytesperline = width for NV12; plane 0 of an NV12/NV21 buffer holds Y and UV together (stride * height * 3/2),
// so the stride can be recovered from its length. Other formats trust bytesperline.
inline uint32_t luma_stride(const BufferMsg& b) {
    uint32_t bpl = b.bytesperline[0] ? b.bytesperline[0] : b.width;
    bool nv = b.pixelformat == 0x3231564e /* NV12 */ || b.pixelformat == 0x3132564e /* NV21 */;
    if (nv && b.num_planes >= 1 && b.height && b.length[0]) {
        // The Frame's Arcturus cameras report bytesperline = width (2464) but really use 3328
        // (rows aligned to 256 B, plus tail padding). Take the widest 256-aligned stride that fits.
        uint64_t len = b.length[0], rows = (uint64_t)b.height * 3 / 2;
        uint64_t s = (len / rows) & ~(uint64_t)255;
        if (len % rows == 0) s = len / rows;
        if (s > bpl) bpl = (uint32_t)s;
    }
    return bpl;
}

// Fixed per-user paths, independent of XRService's environment.
inline void socket_path(char* out, size_t n) { std::snprintf(out, n, "/run/user/%u/handpeek-camtap.sock", (unsigned)getuid()); }
inline void marker_path(char* out, size_t n) { std::snprintf(out, n, "/run/user/%u/handpeek-camtap.loaded", (unsigned)getuid()); }

}  // namespace handpeek::camtap
