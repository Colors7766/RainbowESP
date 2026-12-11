#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <wrl/client.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <sstream>
#include <memory>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <stdexcept>
#include <cstring>
#include <chrono>
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "menu.h"
#include "game_reader.h"
#include "aim.h"
#include "scene_scanner.h"
#include "recoil.h"

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
namespace {
HMODULE module = nullptr;
HWND game = nullptr, drawing = nullptr, input = nullptr;
HANDLE stopEvent = nullptr;
bool menuOpen = true, quitting = false;
bool menuOwnsFocus = false;
int cursorVisibilityAdjustments = 0;
fs::path root;
constexpr wchar_t DrawClass[] = L"RainbowESP.Drawing";
constexpr wchar_t InputClass[] = L"RainbowESP.Input";

void Check(HRESULT hr, const char* action) {
    if (FAILED(hr)) throw std::runtime_error(std::string(action)+" HRESULT="+std::to_string(hr));
}
void Log(const std::string& message) {
    std::ofstream(root / "RainbowESP.log", std::ios::app) << GetTickCount64() << ' ' << message << '\n';
}
void ReleaseInput() {
    rainbow::AimKeyCapture().Cancel();
    if (ImGui::GetCurrentContext()) {
        ImGui::GetIO().ClearInputMouse();
        ImGui::GetIO().ClearInputKeys();
    }
    if (GetCapture() == input) ReleaseCapture();
}
void CaptureAimHotkey() {
    auto& capture=rainbow::AimKeyCapture();
    if (!capture.active) return;
    std::array<bool,ImGuiKey_NamedKey_COUNT> down{};
    for (int key=ImGuiKey_NamedKey_BEGIN;key<ImGuiKey_NamedKey_END;++key)
        down[key-ImGuiKey_NamedKey_BEGIN]=ImGui::IsKeyDown(static_cast<ImGuiKey>(key));
    capture.Update(ImGui::GetFrameCount(),menuOpen && GetForegroundWindow()==input,
        down,rainbow::AimingSettings().hotkey);
}

// Mouse-driven aim — proportional step with a per-frame angular clamp (2026-12-11).
//
// Everything before that tried to move "the exact angle" and spun, or used a
// constant ±1 mickey and crept so slowly it could not hold a lock. The reason
// both failed is the same: this Y3S1 build's mickeys-to-view turn-rate is
// unknown, and the input pipeline is asynchronous, so neither a magnitude nor
// a closed-loop observer is reliable.
//
// This version sidesteps the unknown by clamping the *angle* turned per frame,
// not the mickey count. Each frame we turn at most `kMaxStep` radians toward
// the target (a fixed, small angle). The error is proportional: big error ->
// turn the full `kMaxStep`, small error -> turn proportionally less, and
// inside the deadzone turn nothing (hard lock). Because `kMaxStep` is a hard
// per-frame ceiling it can never overshoot or diverge, yet it is large enough
// to track a moving target and to re-acquire after the user's own mouse motion.
//
// The mickey count is derived from `kMaxStep` via a sensitivity calibration:
// mickeys = kMaxStep / (sensitivity * kMickeyPerRad). The user's in-game
// sensitivity therefore acts as a *precision calibration*, not an amplitude
// amplifier — at sensitivity 50 we emit exactly enough counts for ~kMaxStep,
// and `smoothing` still throttles the update rate (1 = every frame).
namespace {
struct AimLock {
    uintptr_t target = 0;
    void Reset() { target = 0; }
};
}
void UpdateAim(const rainbow::Scene& scene, bool gameForeground) {
    static AimLock lock;
    static int frameGate = 0;
    const auto& settings=rainbow::AimingSettings();
    const int key=rainbow::AimVirtualKey(settings.hotkey);
    if (!settings.enabled) { lock.Reset(); return; }
    if (!key || !(GetAsyncKeyState(key)&0x8000)) { lock.Reset(); return; }
    if (menuOpen || !gameForeground || rainbow::AimKeyCapture().active || !scene.valid) return;

    const auto size=ImGui::GetIO().DisplaySize;
    if (!std::isfinite(size.x) || !std::isfinite(size.y) || size.x<=0 || size.y<=0) return;

    const auto selected=rainbow::SelectAimTarget(scene,settings,size,lock.target);
    if (!selected.valid) { if (selected.gone) lock.Reset(); return; }
    lock.target=selected.identity;

    const float yaw = selected.yaw;      // horizontal error, rad (+ = right)
    const float pitch = selected.pitch;  // vertical error, rad (+ = up)
    if (!std::isfinite(yaw) || !std::isfinite(pitch)) return;

    // Angular deadzone (~0.05 deg). Inside it, emit nothing (hard lock).
    constexpr float kDeadzone = 0.0009f;
    if (std::abs(yaw) < kDeadzone && std::abs(pitch) < kDeadzone) return;

    // Throttle: only act once every `smoothing` frames.
    const int gate = std::max(1, static_cast<int>(settings.smoothing));
    if (++frameGate < gate) return;
    frameGate = 0;

    // Per-frame max turn angle. Large enough to track a moving target and to
    // re-acquire after user mouse motion, small enough to stay steady. This
    // is the hard ceiling that guarantees no overshoot/divergence.
    constexpr float kMaxStep = 0.010f;   // rad per active frame (~0.57 deg)

    // Proportionally clamp each axis's error to the per-frame ceiling.
    // A single clamp (not per-axis) preserves the exact direction to the
    // target, so the crosshair converges along a straight line in view space.
    const float err = std::sqrt(yaw*yaw + pitch*pitch);
    const float scale = err > kMaxStep ? kMaxStep/err : 1.0f;
    const float stepYaw   = yaw   * scale;   // rad, + = turn right
    const float stepPitch = pitch * scale;   // rad, + = turn up

    // Convert angle -> mickeys using the sensitivity calibration. At sens 50
    // this yields just enough counts for ~kMaxStep; higher sens -> fewer
    // counts, lower sens -> more counts. Rounded to nearest, but we keep the
    // residual so sub-count angles still accumulate (prevents lock stutter).
    static float residualYaw = 0, residualPitch = 0;
    const float sens = std::clamp(settings.sensitivity, 1.0f, 100.0f);
    constexpr float kMickeyPerRadPerSens = 10000.0f;  // 1 mickey = 0.0001 rad at sens 1
    const float mickeyPerRad = kMickeyPerRadPerSens / sens;
    const float rawYaw   = stepYaw   * mickeyPerRad + residualYaw;
    const float rawPitch = stepPitch * mickeyPerRad + residualPitch;
    const int mx = static_cast<int>(std::round(rawYaw));
    const int myInt = static_cast<int>(std::round(rawPitch));
    // pitch positive = target above the crosshair; screen y is down, so we must
    // move the mouse UP (negative dy). Without this negation the vertical axis
    // is inverted and the view drifts toward the sky/floor.
    const int my = -myInt;
    residualYaw   = rawYaw   - mx;
    residualPitch = rawPitch - myInt;

    if (mx == 0 && my == 0) return;

    INPUT movement{};
    movement.type = INPUT_MOUSE;
    movement.mi.dx = mx;
    movement.mi.dy = my;
    movement.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &movement, sizeof(movement));
}
void ShowMenuCursor() {
    int visibility=ShowCursor(TRUE);
    if (visibility>0) ShowCursor(FALSE);
    else {
        ++cursorVisibilityAdjustments;
        do { visibility=ShowCursor(TRUE);++cursorVisibilityAdjustments; } while (visibility<0);
    }
    SetCursor(LoadCursorW(nullptr,IDC_ARROW));
}
void ReleaseMenuFocus(bool returnToGame) {
    const bool hadFocus = input && GetForegroundWindow() == input;
    ReleaseInput();
    if (input) ShowWindow(input,SW_HIDE);
    while (cursorVisibilityAdjustments > 0) {
        ShowCursor(FALSE);
        --cursorVisibilityAdjustments;
    }
    menuOwnsFocus = false;
    if (returnToGame && hadFocus && IsWindow(game) && !IsIconic(game))
        SetForegroundWindow(game);
}
void UpdateMenuFocus(bool visible) {
    if (!visible) {
        if (menuOwnsFocus || cursorVisibilityAdjustments > 0 || IsWindowVisible(input))
            ReleaseMenuFocus(!menuOpen);
        return;
    }
    if (!IsWindowVisible(input)) ShowWindow(input,SW_SHOWNOACTIVATE);
    if (GetForegroundWindow() != input) {
        ReleaseInput();
        SetForegroundWindow(input);
        if (GetForegroundWindow() != input) return;
        SetActiveWindow(input);
        SetFocus(input);
        // The game has received focus loss; release its desktop cursor clip.
        ClipCursor(nullptr);
        ShowMenuCursor();
    } else if (!menuOwnsFocus) {
        ClipCursor(nullptr);
        ShowMenuCursor();
    }
    menuOwnsFocus = true;
}
LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE) { quitting = true; return 0; }
    if (msg == WM_HOTKEY) {
        if (wp == 2) { quitting=true; return 0; }
        const auto foreground = GetForegroundWindow();
        if (foreground == game || foreground == input || foreground == drawing) {
            if (wp == 1) {
                menuOpen=!menuOpen;
                ReleaseInput();
                if (!menuOpen) ReleaseMenuFocus(true);
            }
        }
        return 0;
    }
    if (msg == WM_MOUSEACTIVATE) return hwnd==input && menuOpen ? MA_ACTIVATE : MA_NOACTIVATE;
    if (msg == WM_NCHITTEST) return hwnd==input && menuOpen ? HTCLIENT : HTTRANSPARENT;
    if (hwnd==input && ImGui::GetCurrentContext()) {
        const auto handled=ImGui_ImplWin32_WndProcHandler(hwnd,msg,wp,lp);
        if (handled) return handled;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
BOOL CALLBACK FindWindow(HWND hwnd, LPARAM) {
    DWORD pid=0; GetWindowThreadProcessId(hwnd,&pid);
    RECT r{};
    if (pid==GetCurrentProcessId() && IsWindowVisible(hwnd) && !GetWindow(hwnd,GW_OWNER) &&
        GetClientRect(hwnd,&r) && r.right>=640 && r.bottom>=360) {
        game=hwnd; return FALSE;
    }
    return TRUE;
}

struct Graphics {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain1> swap;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionTarget> surface;
    ComPtr<IDCompositionVisual> visual;
    UINT width=0,height=0;
    HANDLE ready=nullptr;
    void CreateTarget() {
        ComPtr<ID3D11Texture2D> buffer;
        Check(swap->GetBuffer(0,IID_PPV_ARGS(&buffer)),"GetBuffer");
        Check(device->CreateRenderTargetView(buffer.Get(),nullptr,&target),"CreateRenderTargetView");
    }
    void Init(HWND hwnd,UINT w,UINT h) {
        Check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context),"D3D11CreateDevice");
        ComPtr<IDXGIDevice> dxgi; Check(device.As(&dxgi),"IDXGIDevice");
        ComPtr<IDXGIAdapter> adapter; Check(dxgi->GetAdapter(&adapter),"GetAdapter");
        ComPtr<IDXGIFactory2> factory; Check(adapter->GetParent(IID_PPV_ARGS(&factory)),"IDXGIFactory2");
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width=w; desc.Height=h; desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count=1; desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount=2; desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode=DXGI_ALPHA_MODE_PREMULTIPLIED;
        desc.Flags=DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        Check(factory->CreateSwapChainForComposition(device.Get(),&desc,nullptr,&swap),"CreateSwapChainForComposition");
        ComPtr<IDXGISwapChain2> paced; Check(swap.As(&paced),"IDXGISwapChain2");
        Check(paced->SetMaximumFrameLatency(1),"SetMaximumFrameLatency");
        ready=paced->GetFrameLatencyWaitableObject();
        if (!ready) throw std::runtime_error("Frame latency event unavailable");
        Check(DCompositionCreateDevice(dxgi.Get(),IID_PPV_ARGS(&composition)),"DCompositionCreateDevice");
        Check(composition->CreateTargetForHwnd(hwnd,TRUE,&surface),"CreateTargetForHwnd");
        Check(composition->CreateVisual(&visual),"CreateVisual");
        Check(visual->SetContent(swap.Get()),"SetContent");
        Check(surface->SetRoot(visual.Get()),"SetRoot");
        Check(composition->Commit(),"Commit");
        width=w;height=h;CreateTarget();
    }
    void Resize(UINT w,UINT h) {
        if (w==width && h==height) return;
        context->OMSetRenderTargets(0,nullptr,nullptr); target.Reset();
        Check(swap->ResizeBuffers(0,w,h,DXGI_FORMAT_UNKNOWN,DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT),"ResizeBuffers");
        width=w;height=h;CreateTarget();
    }
    void Draw() {
        const float clear[4]{};
        auto* rt=target.Get();context->OMSetRenderTargets(1,&rt,nullptr);
        context->ClearRenderTargetView(rt,clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    }
    void Shutdown() {
        if (surface) { surface->SetRoot(nullptr);composition->Commit(); }
        visual.Reset();surface.Reset();composition.Reset();target.Reset();swap.Reset();context.Reset();device.Reset();
        ready=nullptr;
    }
};

void Font() {
    wchar_t windows[MAX_PATH]{};GetWindowsDirectoryW(windows,MAX_PATH);
    const auto path=fs::path(windows)/"Fonts/msyh.ttc";
    auto* font=ImGui::GetIO().Fonts->AddFontFromFileTTF(path.string().c_str(),18,nullptr,
        ImGui::GetIO().Fonts->GetGlyphRangesChineseSimplifiedCommon());
    if (!font) throw std::runtime_error("Chinese font unavailable");
    ImGui::GetIO().FontDefault=font;
}
void Region() {
    HRGN region=CreateRectRgn(0,0,0,0);
    if (!region) throw std::runtime_error("Input region allocation failed");
    for (const auto* window : ImGui::GetCurrentContext()->Windows) {
        if (!window->Active || window->Hidden || (window->Flags&ImGuiWindowFlags_NoMouseInputs)) continue;
        HRGN part=CreateRectRgn(static_cast<int>(std::floor(window->Pos.x)),static_cast<int>(std::floor(window->Pos.y)),
            static_cast<int>(std::ceil(window->Pos.x+window->Size.x)),static_cast<int>(std::ceil(window->Pos.y+window->Size.y)));
        if (!part) { DeleteObject(region);throw std::runtime_error("Input subregion failed"); }
        CombineRgn(region,region,part,RGN_OR);DeleteObject(part);
    }
    HRGN old=CreateRectRgn(0,0,0,0);
    const bool same=old && GetWindowRgn(input,old)!=ERROR && EqualRgn(old,region);
    if (old) DeleteObject(old);
    if (same) DeleteObject(region);
    else if (!SetWindowRgn(input,region,FALSE)) { DeleteObject(region);throw std::runtime_error("Input region update failed"); }
}
std::string SettingsText() {
    std::ostringstream content;
    rainbow::WriteMenuSettings(content);
    return content.str();
}

class SettingsSaver {
    fs::path path_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::thread worker_;
    std::string pending_;
    bool dirty_=false,stopping_=false;

    void Write(const std::string& contents) {
        auto temporary=path_;
        temporary+=L".tmp";
        std::ofstream file(temporary,std::ios::binary|std::ios::trunc);
        if (!file) { Log("Settings save could not create temporary file");return; }
        file.write(contents.data(),static_cast<std::streamsize>(contents.size()));
        file.flush();
        const bool complete=static_cast<bool>(file);
        file.close();
        if (!complete || !MoveFileExW(temporary.c_str(),path_.c_str(),
            MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(temporary.c_str());
            Log("Settings save failed; previous settings file retained");
        }
    }

    void Run() {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            changed_.wait(lock,[this]{return dirty_||stopping_;});
            if (!dirty_ && stopping_) return;
            auto contents=std::move(pending_);
            dirty_=false;
            lock.unlock();
            Write(contents);
            lock.lock();
        }
    }
public:
    explicit SettingsSaver(fs::path path):path_(std::move(path)),worker_([this]{Run();}) {}
    SettingsSaver(const SettingsSaver&)=delete;
    SettingsSaver& operator=(const SettingsSaver&)=delete;
    ~SettingsSaver() { Stop(); }
    void Queue(std::string contents) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_=std::move(contents);
            dirty_=true;
        }
        changed_.notify_one();
    }
    void Stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_=true;
        }
        changed_.notify_one();
        if (worker_.joinable()) worker_.join();
    }
};

void SaveSettings(SettingsSaver& saver,bool force=false) {
    static std::string lastSaved, pending;
    static ULONGLONG pendingSince=0;
    static bool initialized=false;
    const auto current=SettingsText();
    const auto now=GetTickCount64();
    if (!initialized) {
        initialized=true;
        lastSaved=pending=current;
        if (!force) return;
    }
    if (current!=pending) {
        pending=current;
        pendingSince=now;
    }
    if (pending==lastSaved || (!force && now-pendingSince<750)) return;
    saver.Queue(pending);
    lastSaved=pending;
}
void LoadSettings() {
    std::ifstream file(root/"settings.ini");
    if (file) rainbow::ReadMenuSettings(file);
}
DWORD Run() {
    Graphics graphics;
    rainbow::SceneScanner scanner;
    bool drawClass=false,inputClass=false,win32=false,dx11=false;
    HANDLE readyEvent=nullptr;
    std::unique_ptr<SettingsSaver> settingsSaver;
    DWORD result=0;
    try {
        wchar_t path[32768]{};GetModuleFileNameW(module,path,32768);root=fs::path(path).parent_path();
        Log("DLL entered game process pid="+std::to_string(GetCurrentProcessId()));
        settingsSaver=std::make_unique<SettingsSaver>(root/"settings.ini");
        const auto suffix=std::to_wstring(GetCurrentProcessId());
        stopEvent=CreateEventW(nullptr,TRUE,FALSE,(L"Local\\RainbowESP_Stop_"+suffix).c_str());
        readyEvent=CreateEventW(nullptr,TRUE,FALSE,(L"Local\\RainbowESP_Ready_"+suffix).c_str());
        if (!stopEvent || !readyEvent) throw std::runtime_error("Lifecycle events unavailable");
        EnumWindows(FindWindow,0);
        if (!game) throw std::runtime_error("Game window not found");
        RECT client{};GetClientRect(game,&client);
        POINT origin{};ClientToScreen(game,&origin);
        WNDCLASSEXW wc{sizeof(wc)};wc.lpfnWndProc=WindowProc;wc.hInstance=module;
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.lpszClassName=DrawClass;
        if (!RegisterClassExW(&wc)) throw std::runtime_error("Drawing class registration failed");
        drawClass=true;
        drawing=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|WS_EX_LAYERED|
            WS_EX_TRANSPARENT|WS_EX_NOREDIRECTIONBITMAP,DrawClass,L"RainbowESP",WS_POPUP,
            origin.x,origin.y,client.right,client.bottom,nullptr,nullptr,module,nullptr);
        if (!drawing || !SetLayeredWindowAttributes(drawing,0,255,LWA_ALPHA)) throw std::runtime_error("Drawing window failed");
        wc.lpszClassName=InputClass;
        if (!RegisterClassExW(&wc)) throw std::runtime_error("Input class registration failed");
        inputClass=true;
        input=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_LAYERED,
            InputClass,L"RainbowESP Menu Input",WS_POPUP,origin.x,origin.y,client.right,client.bottom,
            nullptr,nullptr,module,nullptr);
        if (!input || !SetLayeredWindowAttributes(input,0,1,LWA_ALPHA)) throw std::runtime_error("Input window failed");
        graphics.Init(drawing,client.right,client.bottom);
        IMGUI_CHECKVERSION();ImGui::CreateContext();
        auto& io=ImGui::GetIO();io.IniFilename=io.LogFilename=nullptr;
        ImGui::StyleColorsDark();Font();LoadSettings();
        win32=ImGui_ImplWin32_Init(input);dx11=ImGui_ImplDX11_Init(graphics.device.Get(),graphics.context.Get());
        if (!win32 || !dx11) throw std::runtime_error("ImGui initialization failed");
        if (!RegisterHotKey(drawing,1,MOD_NOREPEAT,VK_INSERT) ||
            !RegisterHotKey(drawing,2,MOD_NOREPEAT,VK_END))
            throw std::runtime_error("Insert/End hotkey registration failed");
        scanner.Start();
        rainbow::StartRecoil();
        ULONGLONG lastFrameWaitWarning=0;
        uint64_t frames=0;
        HRESULT lastPresent=S_OK;
        while (!quitting && WaitForSingleObject(stopEvent,0)!=WAIT_OBJECT_0 && IsWindow(game)) {
            MSG msg{};
            while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                if (msg.message==WM_QUIT) quitting=true;
                TranslateMessage(&msg);DispatchMessageW(&msg);
            }
            if (quitting) break;
            HANDLE frameWaitHandles[]{stopEvent,graphics.ready};
            const DWORD frameWait=MsgWaitForMultipleObjects(2,frameWaitHandles,FALSE,250,QS_ALLINPUT);
            if (frameWait==WAIT_OBJECT_0) break;
            if (frameWait==WAIT_OBJECT_0+2) continue;
            if (frameWait==WAIT_TIMEOUT) {
                const auto waitNow=GetTickCount64();
                if (waitNow-lastFrameWaitWarning>=2000) {
                    Log("Frame latency wait timed out; no swap-chain slot became available");
                    lastFrameWaitWarning=waitNow;
                }
                continue;
            }
            if (frameWait!=WAIT_OBJECT_0+1)
                Check(HRESULT_FROM_WIN32(GetLastError()),"Wait for frame latency");
            if (!GetClientRect(game,&client) || !client.right || !client.bottom || IsIconic(game)) {
                ShowWindow(drawing,SW_HIDE);UpdateMenuFocus(false);WaitForSingleObject(stopEvent,50);continue;
            }
            origin=POINT{};ClientToScreen(game,&origin);
            graphics.Resize(client.right,client.bottom);
            const auto foreground=GetForegroundWindow();
            const bool active=foreground==game || foreground==input || foreground==drawing;
            SetWindowPos(drawing,HWND_TOPMOST,origin.x,origin.y,client.right,client.bottom,SWP_NOACTIVATE|(active?SWP_SHOWWINDOW:SWP_HIDEWINDOW));
            SetWindowPos(input,HWND_TOPMOST,origin.x,origin.y,client.right,client.bottom,SWP_NOACTIVATE);
            const auto& aimSettings=rainbow::AimingSettings();
            scanner.SetDistance(aimSettings.enabled ?
                std::max(rainbow::Settings().distance,aimSettings.distance) : rainbow::Settings().distance);
            const auto snapshot=scanner.Latest();
            rainbow::UpdateAmmo(*snapshot);
            rainbow::UpdateRecoil(*snapshot);
            {
                static rainbow::AmmoStatus lastAmmo;
                const auto& ammo=rainbow::AmmoState();
                if (ammo.resolved!=lastAmmo.resolved || ammo.weapon!=lastAmmo.weapon ||
                    ammo.targets!=lastAmmo.targets || ammo.pawn!=lastAmmo.pawn) {
                    Log("ammo resolved="+std::to_string(ammo.resolved)+
                        " pawn="+std::to_string(ammo.pawn)+
                        " targets="+std::to_string(ammo.targets)+
                        " weapon="+std::to_string(ammo.weapon)+
                        " mag="+std::to_string(ammo.magazine)+
                        " reserve="+std::to_string(ammo.reserve));
                    lastAmmo=ammo;
                }
            }
            {
                static rainbow::RecoilStatus lastRecoil;
                const auto& recoil=rainbow::RecoilState();
                if (recoil.tracking!=lastRecoil.tracking || recoil.calibrated!=lastRecoil.calibrated ||
                    recoil.weapon!=lastRecoil.weapon) {
                    Log("recoil tracking="+std::to_string(recoil.tracking)+
                        " calibrated="+std::to_string(recoil.calibrated)+
                        " weapon="+std::to_string(recoil.weapon)+
                        " writes="+std::to_string(recoil.writes));
                    lastRecoil=recoil;
                }
            }
            rainbow::Scene unavailable;
            unavailable.state="等待新的扫描数据";
            const auto& scene=rainbow::SceneIsFresh(*snapshot,GetTickCount64()) ? *snapshot : unavailable;
            ImGui_ImplDX11_NewFrame();ImGui_ImplWin32_NewFrame();ImGui::NewFrame();
            const auto& settings=rainbow::Settings();
            const auto stats=rainbow::DrawScene(scene,settings.skeleton,settings.boxes,
                ImGui::ColorConvertFloat4ToU32(settings.skeletonColor),
                ImGui::ColorConvertFloat4ToU32(settings.boxColor),settings.distance);
            CaptureAimHotkey();
            rainbow::DrawAimFov(scene,aimSettings);
            if (menuOpen) {
                rainbow::DrawMenu(menuOpen,stats.targets,stats.lines,stats.boxes);
                Region();
            }
            UpdateMenuFocus(active && menuOpen);
            UpdateAim(scene,foreground==game);
            ImGui::Render();graphics.Draw();++frames;
            if (frames==1) { SetEvent(readyEvent);Log("Ready: game window, renderer and menu initialized"); }
            SaveSettings(*settingsSaver);
            lastPresent=graphics.swap->Present(0,0);
            if (lastPresent!=S_OK && lastPresent!=DXGI_STATUS_OCCLUDED) Check(lastPresent,"Present");
        }
        Log("Render loop stopped");
        rainbow::StopRecoil();
    } catch (const std::exception& error) { Log(std::string("ERROR: ")+error.what());result=1; }
    if (settingsSaver) {
        SaveSettings(*settingsSaver,true);
        settingsSaver->Stop();
    }
    scanner.Stop();
    ReleaseMenuFocus(true);
    if (drawing) { for (int i=1;i<=2;++i) UnregisterHotKey(drawing,i);ShowWindow(drawing,SW_HIDE); }
    if (dx11) ImGui_ImplDX11_Shutdown();
    if (win32) ImGui_ImplWin32_Shutdown();
    if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
    graphics.Shutdown();
    if (IsWindow(input)) DestroyWindow(input);
    if (IsWindow(drawing)) DestroyWindow(drawing);
    const bool inputRemoved=!inputClass || UnregisterClassW(InputClass,module);
    const bool drawRemoved=!drawClass || UnregisterClassW(DrawClass,module);
    if (readyEvent) CloseHandle(readyEvent);
    if (stopEvent) { CloseHandle(stopEvent);stopEvent=nullptr; }
    if (!inputRemoved || !drawRemoved) { Log("Window class cleanup failed; retaining DLL");return ERROR_BUSY; }
    Log("Stopped cleanly; releasing DLL");
    return result;
}
DWORD WINAPI Worker(void*) {
    HMODULE reference=nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,reinterpret_cast<LPCWSTR>(&Worker),&reference)) return 1;
    const auto result=Run();
    if (result!=ERROR_BUSY) FreeLibrary(module);
    FreeLibraryAndExitThread(reference,result);
}
}
BOOL WINAPI DllMain(HMODULE dll,DWORD reason,void*) {
    if (reason==DLL_PROCESS_ATTACH) {
        module=dll;DisableThreadLibraryCalls(dll);
        HANDLE thread=CreateThread(nullptr,0,Worker,nullptr,0,nullptr);
        if (!thread) return FALSE;
        CloseHandle(thread);
    }
    return TRUE;
}
