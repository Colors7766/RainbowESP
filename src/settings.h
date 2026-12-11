#pragma once
#include <algorithm>
#include <cmath>
#include <istream>
#include <ostream>
#include <sstream>
#include <string>
#include "imgui.h"
#include "aim_parts.h"
#include "hotkey.h"

namespace rainbow {
struct EspSettings {
    bool skeleton = true;
    bool boxes = true;
    float distance = 200.0f;
    ImVec4 skeletonColor{75.0f/255.0f, 1.0f, 125.0f/255.0f, 1.0f};
    ImVec4 boxColor{1.0f, 151.0f/255.0f, 67.0f/255.0f, 1.0f};
};

struct AimSettings {
    bool enabled = false;
    AimPart part = AimPart::Head;
    ImGuiKey hotkey = ImGuiKey_MouseRight;
    float fov = 30.0f;
    bool showFov = false;
    float distance = 200.0f;
    float smoothing = 1.0f;
    float sensitivity = 50.0f;   // in-game mouse sensitivity (1..100), drives the mickey conversion
};

struct AmmoSettings {
    bool infinite = false;       // 无限弹药：把备弹锁在 reserve
    bool noReload = false;       // 无需装填：把弹夹锁在 magazine
    int reserve = 999;
    int magazine = 99;
};

struct RecoilSettings {
    bool noRecoil = false;       // 无后座：把武器后坐力偏移持续压回 0
};

inline EspSettings& Settings() {
    static EspSettings settings;
    return settings;
}

inline AimSettings& AimingSettings() {
    static AimSettings settings;
    return settings;
}

inline AmmoSettings& AmmoConfig() {
    static AmmoSettings settings;
    return settings;
}

inline RecoilSettings& RecoilConfig() {
    static RecoilSettings settings;
    return settings;
}

// Keep the original first line readable by older menu builds.
inline void WriteMenuSettings(std::ostream& file) {
    const auto& esp = Settings();
    const auto& aim = AimingSettings();
    const auto& ammo = AmmoConfig();
    const auto precision = file.precision(9);
    file << esp.skeleton << ' ' << esp.boxes << ' ' << esp.distance << '\n'
         << "aim_v5 " << aim.enabled << ' ' << static_cast<int>(aim.part) << ' '
         << static_cast<int>(aim.hotkey) << ' ' << aim.fov << ' ' << aim.showFov << ' '
         << aim.distance << ' ' << aim.smoothing << ' ' << aim.sensitivity << '\n'
         << "ammo_v1 " << ammo.infinite << ' ' << ammo.noReload << ' '
         << ammo.reserve << ' ' << ammo.magazine << '\n'
         << "recoil_v1 " << RecoilConfig().noRecoil << '\n'
         << "esp_colors_v1 " << esp.skeletonColor.x << ' ' << esp.skeletonColor.y << ' '
         << esp.skeletonColor.z << ' ' << esp.skeletonColor.w << ' '
         << esp.boxColor.x << ' ' << esp.boxColor.y << ' ' << esp.boxColor.z << ' ' << esp.boxColor.w << '\n';
    file.precision(precision);
}

inline void ReadMenuSettings(std::istream& file) {
    EspSettings esp;
    if (!(file >> esp.skeleton >> esp.boxes >> esp.distance) || !std::isfinite(esp.distance)) return;
    esp.distance = std::clamp(esp.distance, 10.0f, 500.0f);
    Settings() = esp;

    std::string line;
    while (std::getline(file, line)) {
        std::istringstream record(line);
        std::string version;
        if (!(record >> version)) continue;
        if (version == "aim_v1" || version == "aim_v2" || version == "aim_v3" || version == "aim_v5") {
            AimSettings aim;
            int part = 0, key = 0;
            if (!(record >> aim.enabled >> part >> key >> aim.fov >> aim.showFov
                         >> aim.distance)) continue;
            if (version == "aim_v1") {
                float legacyValue = 0;
                if (!(record >> legacyValue) || !std::isfinite(legacyValue)) continue;
                aim.smoothing = legacyValue;
            } else if (version == "aim_v3") {
                if (!(record >> aim.smoothing)) continue;
            } else if (version == "aim_v5") {
                if (!(record >> aim.smoothing >> aim.sensitivity)) continue;
            }
            if (part < 0 || part >= static_cast<int>(AimPart::Count) ||
                !IsAimKey(static_cast<ImGuiKey>(key)) || !std::isfinite(aim.fov) ||
                !std::isfinite(aim.distance) || !std::isfinite(aim.smoothing) ||
                !std::isfinite(aim.sensitivity)) continue;
            aim.part = IsAimSelectablePart(static_cast<AimPart>(part)) ?
                static_cast<AimPart>(part) : AimPart::Head;
            aim.hotkey = static_cast<ImGuiKey>(key);
            aim.fov = std::clamp(aim.fov, 1.0f, 180.0f);
            aim.distance = std::clamp(aim.distance, 10.0f, 500.0f);
            aim.smoothing = std::clamp(aim.smoothing, 1.0f, 30.0f);
            aim.sensitivity = std::clamp(aim.sensitivity, 1.0f, 100.0f);
            AimingSettings() = aim;
        } else if (version == "ammo_v1") {
            AmmoSettings ammo;
            int infinite = 0, noReload = 0;
            if (!(record >> infinite >> noReload >> ammo.reserve >> ammo.magazine)) continue;
            ammo.infinite = infinite != 0;
            ammo.noReload = noReload != 0;
            ammo.reserve = std::clamp(ammo.reserve, 0, 9999);
            ammo.magazine = std::clamp(ammo.magazine, 0, 999);
            AmmoConfig() = ammo;
        } else if (version == "recoil_v1") {
            int noRecoil = 0;
            if (!(record >> noRecoil)) continue;
            RecoilConfig().noRecoil = noRecoil != 0;
        } else if (version == "esp_colors_v1") {
            float rgba[8]{};
            bool valid = true;
            for (float& value : rgba) {
                if (!(record >> value) || !std::isfinite(value)) { valid = false; break; }
                value = std::clamp(value, 0.0f, 1.0f);
            }
            if (valid) {
                Settings().skeletonColor = ImVec4(rgba[0], rgba[1], rgba[2], rgba[3]);
                Settings().boxColor = ImVec4(rgba[4], rgba[5], rgba[6], rgba[7]);
            }
        }
    }
}
}
