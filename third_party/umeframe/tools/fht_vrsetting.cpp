// fht_vrsetting: read or change one SteamVR setting while SteamVR runs (through SteamVR's own settings interface, as
// the SteamVR settings page does; editing steamvr.vrsettings by hand is overwritten while SteamVR runs).
//
//   fht_vrsetting SECTION KEY                 print the value (tried as string, number, bool)
//   fht_vrsetting SECTION KEY VALUE           set it: true/false = bool, a whole number = int, a decimal = float,
//                                             anything else = string; --string VALUE forces a string
//   fht_vrsetting SECTION KEY --remove        remove the key (back to the default)
#include <openvr.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s SECTION KEY [VALUE | --string VALUE | --remove]\n", argv[0]);
        return 2;
    }
    vr::EVRInitError ie = vr::VRInitError_None;
    vr::VR_Init(&ie, vr::VRApplication_Utility);
    if (ie != vr::VRInitError_None) {
        std::fprintf(stderr, "SteamVR isn't reachable: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(ie));
        return 1;
    }
    vr::IVRSettings* s = vr::VRSettings();
    const char* sec = argv[1];
    const char* key = argv[2];
    vr::EVRSettingsError e = vr::VRSettingsError_None;
    auto show = [&] {
        char buf[1024] = {};
        vr::EVRSettingsError es = vr::VRSettingsError_None, ei = es, eb = es, ef = es;
        s->GetString(sec, key, buf, sizeof(buf), &es);
        int32_t i = s->GetInt32(sec, key, &ei);
        bool b = s->GetBool(sec, key, &eb);
        float f = s->GetFloat(sec, key, &ef);
        std::printf("%s/%s: string %s | int %s | bool %s | float %s\n", sec, key,
                    es == vr::VRSettingsError_None ? ("\"" + std::string(buf) + "\"").c_str() : s->GetSettingsErrorNameFromEnum(es),
                    ei == vr::VRSettingsError_None ? std::to_string(i).c_str() : s->GetSettingsErrorNameFromEnum(ei),
                    eb == vr::VRSettingsError_None ? (b ? "true" : "false") : s->GetSettingsErrorNameFromEnum(eb),
                    ef == vr::VRSettingsError_None ? std::to_string(f).c_str() : s->GetSettingsErrorNameFromEnum(ef));
    };
    if (argc == 3) {
        show();
    } else if (!std::strcmp(argv[3], "--remove")) {
        s->RemoveKeyInSection(sec, key, &e);
    } else {
        std::string v = argv[3];
        bool force_string = v == "--string";
        if (force_string) v = argc > 4 ? argv[4] : "";
        char* end = nullptr;
        if (!force_string && (v == "true" || v == "false")) {
            s->SetBool(sec, key, v == "true", &e);
        } else if (!force_string && !v.empty() && (std::strtol(v.c_str(), &end, 10), *end == 0)) {
            s->SetInt32(sec, key, static_cast<int32_t>(std::strtol(v.c_str(), nullptr, 10)), &e);
        } else if (!force_string && !v.empty() && (std::strtof(v.c_str(), &end), *end == 0)) {
            s->SetFloat(sec, key, std::strtof(v.c_str(), nullptr), &e);
        } else {
            s->SetString(sec, key, v.c_str(), &e);
        }
    }
    if (e != vr::VRSettingsError_None) std::fprintf(stderr, "error: %s\n", s->GetSettingsErrorNameFromEnum(e));
    else if (argc > 3) show();
    vr::VR_Shutdown();
    return e == vr::VRSettingsError_None ? 0 : 1;
}
