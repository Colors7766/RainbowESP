#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>
#include "ammo.h"
#include "game_reader.h"
#include "settings.h"

// Recoil remover.
//
// The weapon object carries the recoil state the view is built from. +0x32C is
// the dominant one: it rests at exactly 0.0 and grows monotonically with every
// shot. One full magazine drove it to 0.5236 rad while the camera quaternion
// rotated 33.12 degrees, so the field and the visible kick are the same number.
//
// Zeroing only that field leaves a faint kick, and the reason is measurable: a
// probe run that forced all six of {0x32C, 0x320, 0x328, 0x330, 0x280, 0x2FC}
// produced no recoil at all, while 0x32C alone did not. +0x280 ramps 1.001 ->
// 3.000 across a burst and +0x2FC drops 0.4028 -> 0.01, so both ride along with
// the shot and still feed the camera.
//
// Where the write happens matters as much as what it writes. From a second
// process the game simply rewrites the field: at 64 Hz the recoil stayed at its
// full 0.52 rad and the only visible effect was the crosshair snapping back once
// after the burst; in a tight cross-process loop the value flapped between 0 and
// the game's value fast enough that the camera visibly vibrated. Inside the game
// process a store costs a nanosecond instead of a syscall, so a dedicated thread
// holds the fields at rest values almost continuously and the view stays steady.
namespace rainbow {
inline constexpr uint32_t kWeaponRecoilOffset = 0x32C;

// Held at these offsets every batch. 0x32C/0x320/0x328/0x330 all rest at 0.0 on
// every weapon seen so far; 0x280 and 0x2FC rest at weapon-specific values, so
// they are captured from the live object while it is idle instead of hardcoded.
inline constexpr uint32_t kRecoilOffsets[] = {0x32C, 0x320, 0x328, 0x330, 0x280, 0x2FC};
inline constexpr size_t kRecoilFieldCount = sizeof(kRecoilOffsets) / sizeof(kRecoilOffsets[0]);

struct RecoilStatus {
    bool tracking = false;
    bool calibrated = false;
    uintptr_t weapon = 0;
    uint64_t writes = 0;
    float hold[kRecoilFieldCount]{};
};

inline RecoilStatus& RecoilState() { static RecoilStatus status; return status; }

namespace recoil_detail {
inline std::atomic<uintptr_t>& Target() { static std::atomic<uintptr_t> target{0}; return target; }
inline std::atomic<bool>& Enabled() { static std::atomic<bool> enabled{false}; return enabled; }
inline std::atomic<bool>& Running() { static std::atomic<bool> running{false}; return running; }
inline std::atomic<uint64_t>& Writes() { static std::atomic<uint64_t> writes{0}; return writes; }

// Floats published to the writer thread as raw bits so the handoff is a plain
// atomic store and never a torn float.
inline std::atomic<uint32_t>* HoldBits() {
    static std::atomic<uint32_t> bits[kRecoilFieldCount] = {};
    return bits;
}
inline void PublishHold(size_t index, float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    HoldBits()[index].store(bits, std::memory_order_relaxed);
}
inline float ReadHold(size_t index) {
    const uint32_t bits = HoldBits()[index].load(std::memory_order_relaxed);
    float value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline DWORD WINAPI Loop(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (Running().load(std::memory_order_relaxed)) {
        if (!Enabled().load(std::memory_order_relaxed)) { Sleep(20); continue; }
        const uintptr_t weapon = Target().load(std::memory_order_relaxed);
        if (!weapon) { Sleep(20); continue; }
        // Re-validate before every batch: the weapon object is freed on death and
        // on weapon swap, and writing into recycled heap would corrupt whatever
        // took its place.
        if (!ammo_detail::IsWeapon(weapon)) { Target().store(0); Sleep(20); continue; }
        volatile float* slot[kRecoilFieldCount]{};
        float hold[kRecoilFieldCount]{};
        for (size_t i = 0; i < kRecoilFieldCount; ++i) {
            slot[i] = reinterpret_cast<volatile float*>(weapon + kRecoilOffsets[i]);
            hold[i] = ReadHold(i);
        }
        // volatile keeps the compiler from collapsing the batch into one store.
        for (int n = 0; n < 20000; ++n)
            for (size_t i = 0; i < kRecoilFieldCount; ++i) *slot[i] = hold[i];
        Writes().fetch_add(20000 * kRecoilFieldCount, std::memory_order_relaxed);
    }
    return 0;
}
}

inline void StartRecoil() {
    if (recoil_detail::Running().exchange(true)) return;
    const HANDLE thread = CreateThread(nullptr, 0, recoil_detail::Loop, nullptr, 0, nullptr);
    if (thread) CloseHandle(thread);
    else recoil_detail::Running().store(false);
}

inline void StopRecoil() {
    recoil_detail::Running().store(false);
    Sleep(30);
}

// Called once per frame. Only resolves the weapon and publishes the hold values;
// the writing itself never happens on the render thread.
inline void UpdateRecoil(const Scene& scene) {
    auto& status = RecoilState();
    const auto& config = RecoilConfig();
    recoil_detail::Enabled().store(config.noRecoil, std::memory_order_relaxed);
    status.writes = recoil_detail::Writes().load(std::memory_order_relaxed);

    if (!config.noRecoil || !scene.pawn) {
        recoil_detail::Target().store(0, std::memory_order_relaxed);
        status.tracking = false;
        status.weapon = 0;
        return;
    }

    static const std::vector<uint32_t> equippedChain(std::begin(kEquippedChain),
        std::end(kEquippedChain));
    uintptr_t weapon = ammo_detail::Follow(scene.pawn, equippedChain);
    if (!ammo_detail::IsWeapon(weapon)) weapon = 0;
    recoil_detail::Target().store(weapon, std::memory_order_relaxed);
    status.tracking = weapon != 0;
    status.weapon = weapon;
    if (!weapon) return;

    // Fields that rest at zero are published once and never change.
    static bool zerosPublished = false;
    if (!zerosPublished) {
        for (size_t i = 0; i < kRecoilFieldCount; ++i) {
            if (kRecoilOffsets[i] == 0x280 || kRecoilOffsets[i] == 0x2FC) continue;
            recoil_detail::PublishHold(i, 0.0f);
            status.hold[i] = 0.0f;
        }
        zerosPublished = true;
    }

    // 0x280 and 0x2FC only read cleanly while the weapon is idle, so they are
    // sampled then and refreshed on every weapon swap.
    static uintptr_t calibratedFor = 0;
    if (calibratedFor != weapon) {
        float recoil = 1.0f, ramp = 1.0f;
        const bool idle = ammo_detail::ReadValue(weapon + kWeaponRecoilOffset, recoil) &&
            ammo_detail::ReadValue(weapon + 0x280, ramp) && recoil < 0.001f && ramp < 1.05f;
        if (idle) {
            float accuracy = 0.0f;
            ammo_detail::ReadValue(weapon + 0x2FC, accuracy);
            for (size_t i = 0; i < kRecoilFieldCount; ++i) {
                if (kRecoilOffsets[i] == 0x280) { recoil_detail::PublishHold(i, ramp); status.hold[i] = ramp; }
                else if (kRecoilOffsets[i] == 0x2FC) { recoil_detail::PublishHold(i, accuracy); status.hold[i] = accuracy; }
            }
            calibratedFor = weapon;
            status.calibrated = true;
        }
    }
}
}
