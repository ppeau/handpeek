#include "daemon/media_topology.h"

#include <fstream>
#include <string>

namespace fht {

std::string sensor_role(const std::string& name) {
    // Entity names are "<driver> <bus>-<addr>". The device tree label (if exposed) is authoritative.
    auto sp = name.rfind(' ');
    std::string addr = sp == std::string::npos ? name : name.substr(sp + 1);
    std::ifstream lf("/sys/bus/i2c/devices/" + addr + "/of_node/label");
    std::string label;
    if (lf && std::getline(lf, label, '\0') && !label.empty()) return label;
    // Kernel log names on the Frame (2026-11-18): "Failed to get chip ID for slam_left" etc.
    if (addr == "4-0060") return "slam_left";
    if (addr == "4-0036") return "slam_right";
    if (addr == "5-0060") return "upper_left";
    if (addr == "5-003e") return "upper_right";
    return "";
}

uint32_t find_sensor(const MediaGraph& g, uint32_t entity, uint32_t sensor_function) {
    int64_t via_source_index = -1;  // source pad we arrived through (-1: start, any sink pad)
    for (int hops = 0; entity && hops < 16; ++hops) {
        auto e = g.entities.find(entity);
        if (e == g.entities.end()) return 0;
        if (e->second.function == sensor_function) return entity;
        // Candidate inputs: enabled links into this entity's sink pads.
        const MediaGraph::Link* best = nullptr;
        int64_t best_index = -1;
        for (auto& l : g.links) {
            if (!l.enabled) continue;
            auto sp = g.pads.find(l.sink);
            if (sp == g.pads.end() || sp->second.entity != entity) continue;
            int64_t idx = sp->second.index;
            bool fits = via_source_index < 0 ? (best == nullptr || idx < best_index)  // start: lowest sink
                                             : (idx < via_source_index && idx > best_index);
            if (fits) {
                best = &l;
                best_index = idx;
            }
        }
        if (!best) return 0;
        auto src = g.pads.find(best->source);
        if (src == g.pads.end()) return 0;
        entity = src->second.entity;
        via_source_index = src->second.index;
    }
    return 0;
}

}  // namespace fht
