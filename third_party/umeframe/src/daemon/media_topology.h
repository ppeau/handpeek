// Which sensor feeds each /dev/videoN, read from the kernel's media graph (/dev/media0). The routing changes with
// hardware (e.g. the color passthrough module takes two receivers), so we look it up instead of hard-coding nodes.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace fht {

struct NodeSource {
    std::string sensor;  // media entity name, e.g. "og01a1b 4-0060"
    std::string role;    // slam_left | slam_right | upper_left | upper_right | "" if unknown
};

// The parts of the kernel's media graph we need. Kept separate from the ioctl so the walk is unit tested.
struct MediaGraph {
    struct Entity { std::string name; uint32_t function = 0; };
    struct Pad { uint32_t entity = 0; uint32_t index = 0; bool sink = false; };
    struct Link { uint32_t source = 0, sink = 0; bool enabled = false; };  // pad ids
    std::map<uint32_t, Entity> entities;
    std::map<uint32_t, Pad> pads;
    std::vector<Link> links;  // data links only
};

// Walks upstream from `entity` (e.g. a video node's entity) through enabled links to the camera sensor feeding it.
// Pad-aware: an entity reached through its source pad N continues from its sink pad with the highest index below N.
// That matters on the Frame, where one CSI PHY carries two sensors (sink 0 -> source 1, sink 2 -> source 3).
// Returns the sensor entity id, or 0. `sensor_function`: MEDIA_ENT_F_CAM_SENSOR.
uint32_t find_sensor(const MediaGraph& g, uint32_t entity, uint32_t sensor_function);

// Map video node number -> sensor behind it (following enabled links). Nodes with no sensor are left out.
// Returns false + error if the media device can't be read.
bool read_media_sources(const std::string& media_dev, std::map<int, NodeSource>& out, std::string& error);

// Role for a sensor entity name ("og01a1b 4-0060" -> "slam_left"), from the device tree label if the kernel exposes
// one, else from the Frame's known I2C addresses.
std::string sensor_role(const std::string& entity_name);

}  // namespace fht
