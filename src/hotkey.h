#pragma once
#include <windows.h>
#include <array>
#include "imgui.h"

namespace rainbow {
inline int AimVirtualKey(ImGuiKey key) {
    if (key >= ImGuiKey_A && key <= ImGuiKey_Z) return 'A' + key-ImGuiKey_A;
    if (key >= ImGuiKey_0 && key <= ImGuiKey_9) return '0' + key-ImGuiKey_0;
    if (key >= ImGuiKey_F1 && key <= ImGuiKey_F24) return VK_F1 + key-ImGuiKey_F1;
    if (key >= ImGuiKey_Keypad0 && key <= ImGuiKey_Keypad9) return VK_NUMPAD0 + key-ImGuiKey_Keypad0;
    switch (key) {
    case ImGuiKey_MouseLeft: return VK_LBUTTON;
    case ImGuiKey_MouseRight: return VK_RBUTTON;
    case ImGuiKey_MouseMiddle: return VK_MBUTTON;
    case ImGuiKey_MouseX1: return VK_XBUTTON1;
    case ImGuiKey_MouseX2: return VK_XBUTTON2;
    case ImGuiKey_Tab: return VK_TAB;
    case ImGuiKey_LeftArrow: return VK_LEFT;
    case ImGuiKey_RightArrow: return VK_RIGHT;
    case ImGuiKey_UpArrow: return VK_UP;
    case ImGuiKey_DownArrow: return VK_DOWN;
    case ImGuiKey_PageUp: return VK_PRIOR;
    case ImGuiKey_PageDown: return VK_NEXT;
    case ImGuiKey_Home: return VK_HOME;
    case ImGuiKey_Delete: return VK_DELETE;
    case ImGuiKey_Space: return VK_SPACE;
    case ImGuiKey_Enter: return VK_RETURN;
    case ImGuiKey_LeftCtrl: return VK_LCONTROL;
    case ImGuiKey_RightCtrl: return VK_RCONTROL;
    case ImGuiKey_LeftShift: return VK_LSHIFT;
    case ImGuiKey_RightShift: return VK_RSHIFT;
    case ImGuiKey_LeftAlt: return VK_LMENU;
    case ImGuiKey_RightAlt: return VK_RMENU;
    case ImGuiKey_Menu: return VK_APPS;
    case ImGuiKey_Apostrophe: return VK_OEM_7;
    case ImGuiKey_Comma: return VK_OEM_COMMA;
    case ImGuiKey_Minus: return VK_OEM_MINUS;
    case ImGuiKey_Period: return VK_OEM_PERIOD;
    case ImGuiKey_Slash: return VK_OEM_2;
    case ImGuiKey_Semicolon: return VK_OEM_1;
    case ImGuiKey_Equal: return VK_OEM_PLUS;
    case ImGuiKey_LeftBracket: return VK_OEM_4;
    case ImGuiKey_Backslash: return VK_OEM_5;
    case ImGuiKey_RightBracket: return VK_OEM_6;
    case ImGuiKey_GraveAccent: return VK_OEM_3;
    case ImGuiKey_CapsLock: return VK_CAPITAL;
    case ImGuiKey_ScrollLock: return VK_SCROLL;
    case ImGuiKey_NumLock: return VK_NUMLOCK;
    case ImGuiKey_PrintScreen: return VK_SNAPSHOT;
    case ImGuiKey_Pause: return VK_PAUSE;
    case ImGuiKey_KeypadDecimal: return VK_DECIMAL;
    case ImGuiKey_KeypadDivide: return VK_DIVIDE;
    case ImGuiKey_KeypadMultiply: return VK_MULTIPLY;
    case ImGuiKey_KeypadSubtract: return VK_SUBTRACT;
    case ImGuiKey_KeypadAdd: return VK_ADD;
    case ImGuiKey_AppBack: return VK_BROWSER_BACK;
    case ImGuiKey_AppForward: return VK_BROWSER_FORWARD;
    case ImGuiKey_Oem102: return VK_OEM_102;
    default: return 0;
    }
}
inline bool IsAimKey(ImGuiKey key) { return key == ImGuiKey_None || AimVirtualKey(key) != 0; }
inline const char* AimKeyLabel(ImGuiKey key) {
    switch (key) {
    case ImGuiKey_None: return "未绑定";
    case ImGuiKey_MouseLeft: return "鼠标左键";
    case ImGuiKey_MouseRight: return "鼠标右键";
    case ImGuiKey_MouseMiddle: return "鼠标中键";
    case ImGuiKey_MouseX1: return "鼠标侧键 1";
    case ImGuiKey_MouseX2: return "鼠标侧键 2";
    default: return IsAimKey(key) ? ImGui::GetKeyName(key) : "未绑定";
    }
}

// Input snapshots make capture testable without keyboard/mouse side effects.
struct HotkeyCapture {
    bool active = false, armed = false;
    int beginFrame = -1;
    void Begin(int frame) { active=true; armed=false; beginFrame=frame; }
    void Cancel() { active=false; armed=false; }
    bool Update(int frame, bool focused, const std::array<bool, ImGuiKey_NamedKey_COUNT>& down,
                ImGuiKey& binding) {
        if (!active) return false;
        if (!focused) { Cancel(); return false; }
        if (frame <= beginFrame) return false;
        const auto pressed = [&](ImGuiKey k) { return down[k-ImGuiKey_NamedKey_BEGIN]; };
        if (pressed(ImGuiKey_Escape)) { Cancel(); return false; }
        if (!armed) {
            for (bool held : down) if (held) return false;
            armed=true;
            return false;
        }
        if (pressed(ImGuiKey_Backspace)) { binding=ImGuiKey_None; Cancel(); return true; }
        for (int k=ImGuiKey_NamedKey_BEGIN; k<ImGuiKey_NamedKey_END; ++k) {
            const auto key=static_cast<ImGuiKey>(k);
            if (IsAimKey(key) && pressed(key)) { binding=key; Cancel(); return true; }
        }
        return false;
    }
};
inline HotkeyCapture& AimKeyCapture() { static HotkeyCapture capture; return capture; }
}
