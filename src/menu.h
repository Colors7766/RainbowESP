#pragma once
#include <cfloat>
#include "imgui.h"
#include "settings.h"
#include "ammo.h"

namespace rainbow {
inline void DrawOtherPage() {
    auto& ammo = AmmoConfig();
    ImGui::Spacing();
    ImGui::Checkbox("无限子弹", &ammo.infinite);
    ImGui::Checkbox("无需装填", &ammo.noReload);
    ImGui::Checkbox("无后座", &RecoilConfig().noRecoil);
}

inline void DrawAimPage() {
    auto& settings = AimingSettings();
    ImGui::Spacing();
    ImGui::Checkbox("自瞄开关", &settings.enabled);
    ImGui::Separator();

    if (!IsAimSelectablePart(settings.part)) settings.part=AimPart::Head;
    int selectedPart = static_cast<int>(settings.part);
    ImGui::SetNextItemWidth(280);
    if (ImGui::BeginCombo("锁定部位", AimParts[selectedPart].label)) {
        for (int part=0; part<static_cast<int>(AimSelectablePartCount); ++part) {
            if (ImGui::Selectable(AimParts[part].label, selectedPart==part))
                settings.part=static_cast<AimPart>(part);
            if (selectedPart==part) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    auto& capture = AimKeyCapture();
    const std::string keyText = capture.active ? "请按下热键…##aim_key" :
        std::string(AimKeyLabel(settings.hotkey))+"##aim_key";
    if (ImGui::Button(keyText.c_str(),ImVec2(280,0))) capture.Begin(ImGui::GetFrameCount());
    ImGui::SameLine(); ImGui::TextUnformatted("自瞄热键");
    if (capture.active) ImGui::TextDisabled("Esc 取消，Backspace 清除；Insert / End 保留");

    ImGui::SetNextItemWidth(280);
    ImGui::SliderFloat("自瞄 FOV", &settings.fov, 1.0f, 180.0f, "%.0f°", ImGuiSliderFlags_AlwaysClamp);
    ImGui::Checkbox("显示 FOV", &settings.showFov);
    ImGui::Separator();

    ImGui::SetNextItemWidth(280);
    ImGui::SliderFloat("自瞄距离", &settings.distance, 10.0f, 500.0f, "%.0f 米", ImGuiSliderFlags_AlwaysClamp);

    ImGui::SetNextItemWidth(280);
    ImGui::SliderFloat("瞄准射击灵敏度", &settings.sensitivity, 1.0f, 100.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::TextDisabled("必须与游戏内「选项→控制→瞄准射击」一致，否则准星会过冲或跟不上");

    ImGui::SetNextItemWidth(280);
    ImGui::SliderFloat("自瞄平滑度", &settings.smoothing, 1.0f, 30.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);

    ImGui::Separator();
}

inline void DrawMenu(bool& open, unsigned targets, unsigned lines, unsigned boxes) {
    ImGui::SetNextWindowPos(ImVec2(45, 60), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(470, 360), ImVec2(FLT_MAX, FLT_MAX));
    ImGui::SetNextWindowSize(ImVec2(470, 360), ImGuiCond_FirstUseEver);
    constexpr auto flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("RainbowESP", &open, flags)) {
        if (ImGui::BeginTabBar("功能分页")) {
            if (ImGui::BeginTabItem("透视")) {
                auto& settings = Settings();
                ImGui::Spacing();
                ImGui::Checkbox("骨骼透视", &settings.skeleton);
                ImGui::SameLine(220);
                ImGui::Checkbox("方框透视", &settings.boxes);
                constexpr auto colorFlags = ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar;
                ImGui::ColorEdit4("骨骼颜色", &settings.skeletonColor.x, colorFlags);
                ImGui::SameLine(220);
                ImGui::ColorEdit4("方框颜色", &settings.boxColor.x, colorFlags);
                ImGui::SetNextItemWidth(280);
                ImGui::SliderFloat("透视距离", &settings.distance, 10, 500, "%.0f 米");
                ImGui::Separator();
                ImGui::Text("目标：%u   骨骼线：%u   方框：%u", targets, lines, boxes);
                ImGui::TextDisabled("Insert 菜单    End 卸载");
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("自瞄")) {
                DrawAimPage();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("其他")) {
                DrawOtherPage();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}
}
