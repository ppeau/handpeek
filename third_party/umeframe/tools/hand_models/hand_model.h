// A hand model in memory, ready for hand_skin and fht_handview: from a built-in header (hand_models.h) or loaded from
// a rigged glTF binary (.glb) of your own, e.g. tools/extract_lab_hands.py's lab_hands.glb.
//
// A .glb is read like tools/convert_hand_model.py reads a glTF: its skin's joints are matched to the OpenXR hand
// joints by name (Valve's hand skeleton, as in The Lab and SteamVR's samples, or Ultraleap's), weights on other
// joints go to the wrist, the rig's joints as modeled come from the inverse bind matrices, centimeters and
// millimeters are noticed, and which hand it is comes from where its thumb sits. Each primitive becomes a part with
// its material's color, color texture (embedded JPEG or PNG) and glow (emissive).
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <regex>
#include <string>
#include <vector>

#include "common/json.h"
#include "hand_models.h"

namespace hand_models {

struct Part {
    uint32_t first = 0, count = 0;     // in the index list
    int texture = -1;                  // into Loaded::textures, -1 = none (white)
    float color[3] = {1, 1, 1};
    float emissive[3] = {0, 0, 0};     // glow, added unlit
};

struct Loaded {
    std::string name;
    std::vector<float> vertex;       // 17 floats a vertex: position, normal, u v, wrist fade, 4 joints, 4 weights
    std::vector<uint32_t> index;
    float bind[26][3] = {};          // the rig's joints as modeled, OpenXR order
    bool right = false;              // modeled as a right hand
    std::vector<std::vector<unsigned char>> textures;  // encoded images (JPEG / PNG)
    std::vector<Part> parts;
    // Valve's hand skeleton (The Lab, SteamVR's samples): each bone's frame as modeled, SteamVR bone order 1-25
    // (= the OpenXR joint numbers here), column-major, meters. With it the hand can follow the skeleton SteamVR gives
    // games, as they draw it, instead of being fitted to the joints.
    bool rig = false;
    float bind_matrix[26][16] = {};
    int verts() const { return static_cast<int>(vertex.size() / 17); }
};

inline Loaded from_builtin(const Model& m) {
    Loaded l;
    l.name = m.name;
    l.vertex.assign(m.vertex, m.vertex + size_t(m.verts) * 17);
    l.index.assign(m.index, m.index + m.indices);
    std::memcpy(l.bind, m.bind, sizeof(l.bind));
    l.right = m.right;
    if (m.bind_matrix) {
        l.rig = true;
        std::memcpy(l.bind_matrix, m.bind_matrix, sizeof(l.bind_matrix));
    }
    Part p;
    p.count = static_cast<uint32_t>(m.indices);
    if (m.texture) {
        l.textures.emplace_back(m.texture, m.texture + m.texture_bytes);
        p.texture = 0;
    }
    l.parts.push_back(p);
    return l;
}

// Skin joint name -> OpenXR joint (fht/hand.h order), -1 = not a hand joint (its weights go to the wrist).
inline int openxr_joint(const std::string& raw) {
    static const char* fingers[4] = {"index", "middle", "ring", "pinky"};
    static const int base[4] = {6, 11, 16, 21};
    // Valve: wrist_r, finger_thumb_0_r, finger_index_meta_r, finger_index_2_r, finger_index_r_end, finger_index_r_aux
    std::string n = std::regex_replace(raw, std::regex("_[lr](?=_end$|_aux$|$)"), "");
    if (n == "Root" || n == "wrist") return 1;
    if (n == "finger_thumb_0") return 2;
    if (n == "finger_thumb_1") return 3;
    if (n == "finger_thumb_2" || n == "finger_thumb_aux") return 4;
    if (n == "finger_thumb_end") return 5;
    for (int f = 0; f < 4; ++f) {
        std::string p = std::string("finger_") + fingers[f] + "_";
        if (n == p + "meta") return base[f];
        for (int k = 0; k < 3; ++k)
            if (n == p + std::to_string(k)) return base[f] + 1 + k;
        if (n == p + "end") return base[f] + 4;
        if (n == p + "aux") return base[f] + 3;
    }
    // Ultraleap: Wrist, Elbow, thumb_meta/a/b/end, <finger>_meta/a/b/c/end
    if (raw == "Wrist" || raw == "Elbow") return 1;
    static const char* tsuf[4] = {"meta", "a", "b", "end"};
    for (int k = 0; k < 4; ++k)
        if (raw == std::string("thumb_") + tsuf[k]) return 2 + k;
    static const char* fsuf[5] = {"meta", "a", "b", "c", "end"};
    for (int f = 0; f < 4; ++f)
        for (int k = 0; k < 5; ++k)
            if (raw == std::string(fingers[f]) + "_" + fsuf[k]) return base[f] + k;
    return -1;
}

namespace glb_detail {
using fht::json::Value;

struct Reader {
    const Value& g;
    const std::vector<unsigned char>& bin;
    std::string err;

    // An accessor's numbers as floats (normalized integers scaled to 0..1), count x components.
    bool floats(int i, int want_comp, std::vector<float>& out, int* count = nullptr) {
        const Value& a = g["accessors"][size_t(i)];
        const Value& bv = g["bufferViews"][size_t(a["bufferView"].number(-1))];
        if (!a.is_object() || !bv.is_object()) { err = "bad accessor"; return false; }
        std::string type = a["type"].string();
        int comp = type == "SCALAR" ? 1 : type == "VEC2" ? 2 : type == "VEC3" ? 3 : type == "VEC4" ? 4 : type == "MAT4" ? 16 : 0;
        if (comp != want_comp) { err = "accessor " + std::to_string(i) + " is " + type; return false; }
        int ct = int(a["componentType"].number());
        size_t esz = ct == 5126 || ct == 5125 ? 4 : ct == 5123 || ct == 5122 ? 2 : 1;
        size_t n = size_t(a["count"].number());
        size_t stride = size_t(bv["byteStride"].number(0));
        if (!stride) stride = esz * comp;
        size_t off = size_t(bv["byteOffset"].number(0)) + size_t(a["byteOffset"].number(0));
        if (n && off + (n - 1) * stride + esz * comp > bin.size()) { err = "accessor past the data"; return false; }
        bool norm = a["normalized"].type == Value::Type::Bool && a["normalized"].b;
        out.resize(n * comp);
        for (size_t e = 0; e < n; ++e)
            for (int c = 0; c < comp; ++c) {
                const unsigned char* p = bin.data() + off + e * stride + c * esz;
                float v = 0;
                if (ct == 5126) std::memcpy(&v, p, 4);
                else if (ct == 5125) { uint32_t u; std::memcpy(&u, p, 4); v = float(u); }
                else if (ct == 5123) { uint16_t u; std::memcpy(&u, p, 2); v = norm ? u / 65535.0f : float(u); }
                else if (ct == 5121) { v = norm ? p[0] / 255.0f : float(p[0]); }
                else { err = "unsupported number type"; return false; }
                out[e * comp + c] = v;
            }
        if (count) *count = int(n);
        return true;
    }
    bool indices(int i, std::vector<uint32_t>& out) {
        std::vector<float> f;
        if (!floats(i, 1, f)) return false;
        out.resize(f.size());
        for (size_t k = 0; k < f.size(); ++k) out[k] = uint32_t(f[k]);
        return true;
    }
    bool view_bytes(int v, std::vector<unsigned char>& out) {
        const Value& bv = g["bufferViews"][size_t(v)];
        size_t off = size_t(bv["byteOffset"].number(0)), len = size_t(bv["byteLength"].number(0));
        if (off + len > bin.size()) { err = "image past the data"; return false; }
        out.assign(bin.begin() + off, bin.begin() + off + len);
        return true;
    }
};

// Inverse of an affine 4x4 (column-major, as glTF stores it).
inline void inverse_affine(const float* m, float* out) {
    double r[3][3], t[3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) r[i][j] = m[j * 4 + i];
        t[i] = m[12 + i];
    }
    double det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                 r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    for (int k = 0; k < 16; ++k) out[k] = (k % 5 == 0) ? 1.0f : 0.0f;
    if (std::fabs(det) < 1e-12) return;
    double inv[3][3];
    inv[0][0] = (r[1][1] * r[2][2] - r[1][2] * r[2][1]) / det;
    inv[0][1] = (r[0][2] * r[2][1] - r[0][1] * r[2][2]) / det;
    inv[0][2] = (r[0][1] * r[1][2] - r[0][2] * r[1][1]) / det;
    inv[1][0] = (r[1][2] * r[2][0] - r[1][0] * r[2][2]) / det;
    inv[1][1] = (r[0][0] * r[2][2] - r[0][2] * r[2][0]) / det;
    inv[1][2] = (r[0][2] * r[1][0] - r[0][0] * r[1][2]) / det;
    inv[2][0] = (r[1][0] * r[2][1] - r[1][1] * r[2][0]) / det;
    inv[2][1] = (r[0][1] * r[2][0] - r[0][0] * r[2][1]) / det;
    inv[2][2] = (r[0][0] * r[1][1] - r[0][1] * r[1][0]) / det;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) out[j * 4 + i] = float(inv[i][j]);
        out[12 + i] = float(-(inv[i][0] * t[0] + inv[i][1] * t[1] + inv[i][2] * t[2]));
    }
}

// Inverse of an affine 4x4 (column-major, as glTF stores it): the translation of the inverse.
inline std::array<float, 3> inverse_translation(const float* m) {
    // M = [R t; 0 1] -> M^-1 translation = -R^-1 t
    double r[3][3], t[3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) r[i][j] = m[j * 4 + i];
        t[i] = m[12 + i];
    }
    double det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                 r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    if (std::fabs(det) < 1e-12) return {0, 0, 0};
    double inv[3][3];
    inv[0][0] = (r[1][1] * r[2][2] - r[1][2] * r[2][1]) / det;
    inv[0][1] = (r[0][2] * r[2][1] - r[0][1] * r[2][2]) / det;
    inv[0][2] = (r[0][1] * r[1][2] - r[0][2] * r[1][1]) / det;
    inv[1][0] = (r[1][2] * r[2][0] - r[1][0] * r[2][2]) / det;
    inv[1][1] = (r[0][0] * r[2][2] - r[0][2] * r[2][0]) / det;
    inv[1][2] = (r[0][2] * r[1][0] - r[0][0] * r[1][2]) / det;
    inv[2][0] = (r[1][0] * r[2][1] - r[1][1] * r[2][0]) / det;
    inv[2][1] = (r[0][1] * r[2][0] - r[0][0] * r[2][1]) / det;
    inv[2][2] = (r[0][0] * r[1][1] - r[0][1] * r[1][0]) / det;
    std::array<float, 3> o{};
    for (int i = 0; i < 3; ++i) o[i] = float(-(inv[i][0] * t[0] + inv[i][1] * t[1] + inv[i][2] * t[2]));
    return o;
}
}  // namespace glb_detail

// Load a .glb hand model (see the top of this file). False + err if it can't be used.
inline bool load_glb(const std::string& path, Loaded& out, std::string& err) {
    using namespace glb_detail;
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "can't open " + path; return false; }
    std::vector<unsigned char> file((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto u32 = [&](size_t at) { uint32_t v = 0; if (at + 4 <= file.size()) std::memcpy(&v, &file[at], 4); return v; };
    if (file.size() < 20 || u32(0) != 0x46546C67 || u32(4) != 2) { err = "not a glTF binary (.glb)"; return false; }
    std::string js;
    std::vector<unsigned char> bin;
    for (size_t at = 12; at + 8 <= file.size();) {
        uint32_t len = u32(at), type = u32(at + 4);
        if (at + 8 + len > file.size()) { err = "truncated file"; return false; }
        if (type == 0x4E4F534A) js.assign(file.begin() + at + 8, file.begin() + at + 8 + len);
        else if (type == 0x004E4942) bin.assign(file.begin() + at + 8, file.begin() + at + 8 + len);
        at += 8 + len;
    }
    Value g;
    if (!fht::json::parse(js, g, err)) return false;
    Reader rd{g, bin, ""};
    // The skinned mesh: the first node with both a mesh and a skin.
    int mesh = -1, skin = -1;
    for (size_t i = 0; i < g["nodes"].size(); ++i) {
        const Value& n = g["nodes"][i];
        if (n["mesh"].is_number() && n["skin"].is_number()) {
            mesh = int(n["mesh"].number());
            skin = int(n["skin"].number());
            break;
        }
    }
    if (mesh < 0) { err = "no skinned mesh (a node with a mesh and a skin)"; return false; }
    const Value& sk = g["skins"][size_t(skin)];
    std::vector<int> to_xr;
    std::vector<std::string> names;
    for (size_t i = 0; i < sk["joints"].size(); ++i) {
        std::string nm = g["nodes"][size_t(sk["joints"][i].number())]["name"].string();
        names.push_back(nm);
        to_xr.push_back(openxr_joint(nm));
    }
    std::vector<float> ibm;
    if (!rd.floats(int(sk["inverseBindMatrices"].number(-1)), 16, ibm)) { err = "skin: " + rd.err; return false; }
    bool have[26] = {};
    int valve_names = 0;
    for (size_t i = 0; i < names.size(); ++i) {
        int j = to_xr[i];
        const std::string& nm = names[i];
        bool helper = nm == "Root" || nm == "Elbow" || (nm.size() > 4 && nm.compare(nm.size() - 4, 4, "_aux") == 0);
        if (j < 1 || helper || (i + 1) * 16 > ibm.size()) continue;
        auto t = inverse_translation(&ibm[i * 16]);
        std::memcpy(out.bind[j], t.data(), sizeof(t));
        inverse_affine(&ibm[i * 16], out.bind_matrix[j]);
        have[j] = true;
        if (nm.rfind("finger_", 0) == 0 || nm.rfind("wrist", 0) == 0) ++valve_names;
    }
    out.rig = valve_names >= 25;
    std::string missing;
    for (int j = 1; j < 26; ++j)
        if (!have[j]) missing += (missing.empty() ? "" : ", ") + std::to_string(j);
    if (!missing.empty()) {
        std::string all;
        for (auto& n : names) all += (all.empty() ? "" : " ") + n;
        err = "the skin's joints don't name a whole hand (missing OpenXR joints " + missing + "); joints: " + all;
        return false;
    }
    // Units: the wrist to the middle knuckle is 7-11 cm on a hand.
    auto dist = [&](int a, int b) {
        float d = 0;
        for (int k = 0; k < 3; ++k) d += (out.bind[a][k] - out.bind[b][k]) * (out.bind[a][k] - out.bind[b][k]);
        return std::sqrt(d);
    };
    float L = dist(1, 12), scale = L > 20 ? 0.001f : (L > 1 ? 0.01f : 1.0f);
    for (auto& b : out.bind)
        for (float& x : b) x *= scale;
    for (auto& m : out.bind_matrix)
        for (int k = 12; k < 15; ++k) m[k] *= scale;
    for (int k = 0; k < 3; ++k) out.bind[0][k] = (out.bind[1][k] + out.bind[12][k]) / 2;

    // Primitives -> parts; primitives sharing their vertices (the same POSITION accessor) share them here too.
    std::map<int, uint32_t> vbase;
    const Value& prims = g["meshes"][size_t(mesh)]["primitives"];
    for (size_t pi = 0; pi < prims.size(); ++pi) {
        const Value& pr = prims[pi];
        const Value& at = pr["attributes"];
        if (pr["mode"].number(4) != 4) continue;  // triangles only
        int pos_acc = int(at["POSITION"].number(-1));
        uint32_t base;
        auto it = vbase.find(pos_acc);
        if (it != vbase.end()) {
            base = it->second;
        } else {
            std::vector<float> P, N, UV, J, W;
            int n = 0;
            if (!rd.floats(pos_acc, 3, P, &n)) { err = "POSITION: " + rd.err; return false; }
            if (!at["NORMAL"].is_number() || !rd.floats(int(at["NORMAL"].number()), 3, N)) { err = "needs normals"; return false; }
            if (at["TEXCOORD_0"].is_number() && !rd.floats(int(at["TEXCOORD_0"].number()), 2, UV)) { err = rd.err; return false; }
            if (!at["JOINTS_0"].is_number() || !rd.floats(int(at["JOINTS_0"].number()), 4, J) ||
                !at["WEIGHTS_0"].is_number() || !rd.floats(int(at["WEIGHTS_0"].number()), 4, W)) {
                err = "needs skin weights (JOINTS_0, WEIGHTS_0)";
                return false;
            }
            base = static_cast<uint32_t>(out.verts());
            vbase[pos_acc] = base;
            for (int v = 0; v < n; ++v) {
                // Weights onto OpenXR joints (unknown joints onto the wrist), the biggest four, normalized.
                std::map<int, float> w;
                for (int k = 0; k < 4; ++k) {
                    float wt = W[v * 4 + k];
                    if (wt <= 0) continue;
                    size_t ji = size_t(J[v * 4 + k]);
                    int x = ji < to_xr.size() && to_xr[ji] >= 1 ? to_xr[ji] : 1;
                    w[x] += wt;
                }
                std::vector<std::pair<float, int>> top;
                for (auto& [x, wt] : w) top.push_back({wt, x});
                std::sort(top.rbegin(), top.rend());
                if (top.size() > 4) top.resize(4);
                if (top.empty()) top.push_back({1.0f, 1});
                float sum = 0;
                for (auto& t : top) sum += t.first;
                float rec[17] = {P[v * 3] * scale, P[v * 3 + 1] * scale, P[v * 3 + 2] * scale, N[v * 3], N[v * 3 + 1],
                                 N[v * 3 + 2], UV.empty() ? 0 : UV[v * 2], UV.empty() ? 0 : UV[v * 2 + 1], 1.0f};
                for (size_t k = 0; k < top.size(); ++k) {
                    rec[9 + k] = float(top[k].second);
                    rec[13 + k] = top[k].first / sum;
                }
                out.vertex.insert(out.vertex.end(), rec, rec + 17);
            }
        }
        Part part;
        part.first = static_cast<uint32_t>(out.index.size());
        std::vector<uint32_t> ix;
        if (pr["indices"].is_number()) {
            if (!rd.indices(int(pr["indices"].number()), ix)) { err = "indices: " + rd.err; return false; }
        } else {
            for (uint32_t i = 0; i < uint32_t(out.verts()) - base; ++i) ix.push_back(i);
        }
        for (uint32_t i : ix) out.index.push_back(base + i);
        part.count = static_cast<uint32_t>(ix.size());
        // Material: color, color texture, glow.
        if (pr["material"].is_number()) {
            const Value& m = g["materials"][size_t(pr["material"].number())];
            const Value& pbr = m["pbrMetallicRoughness"];
            for (int k = 0; k < 3; ++k) {
                part.color[k] = float(pbr["baseColorFactor"][size_t(k)].number(1));
                part.emissive[k] = float(m["emissiveFactor"][size_t(k)].number(0));
            }
            if (pbr["baseColorTexture"].is_object()) {
                const Value& tex = g["textures"][size_t(pbr["baseColorTexture"]["index"].number(-1))];
                const Value& img = g["images"][size_t(tex["source"].number(-1))];
                std::vector<unsigned char> bytes;
                if (img["bufferView"].is_number() && rd.view_bytes(int(img["bufferView"].number()), bytes)) {
                    part.texture = static_cast<int>(out.textures.size());
                    out.textures.push_back(std::move(bytes));
                }
            }
        }
        out.parts.push_back(part);
    }
    if (out.index.empty()) { err = "no triangles"; return false; }
    // Which hand: on a left hand the thumb sits on the side cross(forward, index -> little knuckle) points to.
    auto sub = [&](int a, int b) { return std::array<float, 3>{out.bind[a][0] - out.bind[b][0], out.bind[a][1] - out.bind[b][1], out.bind[a][2] - out.bind[b][2]}; };
    auto fwd = sub(12, 1), across = sub(7, 22), thumb = sub(5, 1);
    std::array<float, 3> c{fwd[1] * across[2] - fwd[2] * across[1], fwd[2] * across[0] - fwd[0] * across[2],
                           fwd[0] * across[1] - fwd[1] * across[0]};
    out.right = c[0] * thumb[0] + c[1] * thumb[1] + c[2] * thumb[2] < 0;
    return true;
}

}  // namespace hand_models
