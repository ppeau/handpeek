#include "daemon/media_topology.h"

#include <fcntl.h>
#include <linux/media.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace fht {

bool read_media_sources(const std::string& media_dev, std::map<int, NodeSource>& out, std::string& error) {
    out.clear();
    int fd = open(media_dev.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        error = media_dev + ": " + std::strerror(errno);
        return false;
    }
    media_v2_topology topo{};
    if (ioctl(fd, MEDIA_IOC_G_TOPOLOGY, &topo) != 0) {
        error = std::string("MEDIA_IOC_G_TOPOLOGY: ") + std::strerror(errno);
        close(fd);
        return false;
    }
    std::vector<media_v2_entity> ents(topo.num_entities);
    std::vector<media_v2_interface> intfs(topo.num_interfaces);
    std::vector<media_v2_pad> pads(topo.num_pads);
    std::vector<media_v2_link> links(topo.num_links);
    topo.ptr_entities = reinterpret_cast<uintptr_t>(ents.data());
    topo.ptr_interfaces = reinterpret_cast<uintptr_t>(intfs.data());
    topo.ptr_pads = reinterpret_cast<uintptr_t>(pads.data());
    topo.ptr_links = reinterpret_cast<uintptr_t>(links.data());
    int r = ioctl(fd, MEDIA_IOC_G_TOPOLOGY, &topo);
    close(fd);
    if (r != 0) {
        error = std::string("MEDIA_IOC_G_TOPOLOGY (2): ") + std::strerror(errno);
        return false;
    }

    MediaGraph g;
    for (auto& e : ents) g.entities[e.id] = MediaGraph::Entity{e.name, e.function};
    for (auto& p : pads) g.pads[p.id] = MediaGraph::Pad{p.entity_id, p.index, (p.flags & MEDIA_PAD_FL_SINK) != 0};
    for (auto& l : links)
        if ((l.flags & MEDIA_LNK_FL_LINK_TYPE) == MEDIA_LNK_FL_DATA_LINK)
            g.links.push_back(MediaGraph::Link{l.source_id, l.sink_id, (l.flags & MEDIA_LNK_FL_ENABLED) != 0});

    for (auto& in : intfs) {
        if (in.intf_type != MEDIA_INTF_T_V4L_VIDEO) continue;
        // Which /dev/videoN is this devnode? Match major:minor against sysfs.
        char want[32];
        std::snprintf(want, sizeof(want), "%u:%u", in.devnode.major, in.devnode.minor);
        int node = -1;
        for (int n = 0; n < 64 && node < 0; ++n) {
            std::ifstream f("/sys/class/video4linux/video" + std::to_string(n) + "/dev");
            std::string s;
            if (f && std::getline(f, s) && s == want) node = n;
        }
        if (node < 0) continue;
        uint32_t entity = 0;  // interface link -> the video node's entity
        for (auto& l : links)
            if ((l.flags & MEDIA_LNK_FL_LINK_TYPE) == MEDIA_LNK_FL_INTERFACE_LINK && l.source_id == in.id) entity = l.sink_id;
        uint32_t sensor = find_sensor(g, entity, MEDIA_ENT_F_CAM_SENSOR);
        if (sensor) {
            const std::string& name = g.entities[sensor].name;
            out[node] = NodeSource{name, sensor_role(name)};
        }
    }
    return true;
}

}  // namespace fht
