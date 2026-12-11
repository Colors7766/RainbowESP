#pragma once
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>
#include "game_reader.h"
#include "settings.h"

// Ammo locker.
//
// Three hardcoded assumptions have already died on this project: the absolute
// heap address 0x158893E30, a fixed offset chain (entity+0x158 -> +0x3F8), and
// "the first weapon found from the pawn". The engine relinks the pawn's weapon
// through different intermediate objects depending on state, and more than one
// weapon object is reachable from the pawn, so picking one is a guess.
//
// What is stable is the weapon class itself (vtable module + 0x30D7658) and its
// ammo fields (+0x170 magazine, +0x174 reserve, cross-checked on 28 live weapon
// objects: 31/210 rifles, 7/29 pistols).
//
// So: walk the pawn's object graph once per pawn, collect EVERY reachable weapon
// object, and lock all of them. The equipped one is always in that set. The walk
// is resumable and spreads a fixed node budget over frames, so it never stalls
// rendering, and its cost is paid once per pawn instead of once per frame.
namespace rainbow {
inline constexpr uintptr_t kWeaponVtableRva = 0x30D7658u;
inline constexpr uint32_t kWeaponMagazineOffset = 0x170;
inline constexpr uint32_t kWeaponReserveOffset = 0x174;
inline constexpr size_t kMaxWeaponTargets = 8;
// pawn -> controller -> camera manager -> currently equipped weapon. Measured in
// two separate sessions (loadout preview and live match) and it followed the
// equipped slot both times, which is what makes weapon switching work.
inline constexpr uint32_t kEquippedChain[] = {0x30, 0x90, 0xC8};

struct AmmoTarget {
    uintptr_t weapon = 0;
    std::vector<uint32_t> chain;
};

struct AmmoStatus {
    bool resolved = false;
    uintptr_t pawn = 0;
    uintptr_t weapon = 0;
    int magazine = -1;
    int reserve = -1;
    uint32_t targets = 0;
    uint64_t writes = 0;
    const char* state = "等待武器对象";
};

inline AmmoStatus& AmmoState() { static AmmoStatus status; return status; }

namespace ammo_detail {
inline bool Read(uintptr_t address, void* buffer, size_t size) {
    if (address < 0x10000) return false;
    SIZE_T bytes = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address),
        buffer, size, &bytes) && bytes == size;
}
template <typename T> inline bool ReadValue(uintptr_t address, T& value) {
    return Read(address, &value, sizeof(T));
}
inline bool WriteValue(uintptr_t address, const void* value, size_t size) {
    if (address < 0x10000) return false;
    SIZE_T bytes = 0;
    return WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address),
        value, size, &bytes) && bytes == size;
}
inline uintptr_t ModuleBase() { return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)); }
inline bool IsWeapon(uintptr_t object) {
    if (object < 0x10000) return false;
    uintptr_t vtable = 0;
    return ReadValue(object, vtable) && vtable == ModuleBase() + kWeaponVtableRva;
}
inline bool Plausible(int32_t magazine, int32_t reserve) {
    return magazine >= 0 && magazine <= 999 && reserve >= 0 && reserve <= 99999;
}

// Reads as much of the object as the committed region allows. A plain fixed-size
// read fails outright when the allocation ends near a page boundary, which is
// how a discovery walk can lose a node entirely.
inline bool ReadObject(uintptr_t address, uint8_t* buffer, size_t& size) {
    if (address < 0x10000) return false;
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info))) return false;
    if (info.State != MEM_COMMIT) return false;
    const DWORD protect = info.Protect & 0xFF;
    if (protect == PAGE_NOACCESS || protect == PAGE_GUARD) return false;
    const uintptr_t end = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
    if (end <= address) return false;
    size = std::min<size_t>(size, static_cast<size_t>(end - address));
    if (size < 8) return false;
    SIZE_T bytes = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address),
        buffer, size, &bytes) && bytes >= 8;
}

inline uintptr_t Follow(uintptr_t root, const std::vector<uint32_t>& chain) {
    uintptr_t current = root;
    for (const uint32_t offset : chain) {
        if (!current) return 0;
        if (!ReadValue(current + offset, current)) return 0;
        if (current < 0x10000 || current >= 0x00007FFFFFFFFFFFull) return 0;
        if (current & 7) return 0;
    }
    return current;
}

// Resumable breadth-first walk over the pawn's object graph.
class WeaponSearch {
public:
    void Begin(uintptr_t pawn) {
        pawn_ = pawn;
        nodes_.clear();
        seen_.clear();
        found_.clear();
        head_ = 0;
        nodes_.push_back({pawn, UINT32_MAX, 0, 0});
        seen_.emplace(pawn, 0);
        running_ = true;
    }
    void Reset() { running_ = false; pawn_ = 0; nodes_.clear(); seen_.clear(); found_.clear(); head_ = 0; }
    bool Running() const { return running_; }
    uintptr_t Pawn() const { return pawn_; }
    const std::vector<AmmoTarget>& Results() const { return found_; }
    size_t Explored() const { return head_; }

    // Processes at most `budget` nodes. Returns true when the walk is over.
    bool Step(size_t budget) {
        if (!running_) return true;
        constexpr uint32_t kMaxDepth = 3;
        constexpr size_t kNodeCap = 14000;
        constexpr size_t kObjectBytes = 0x600;
        size_t processed = 0;
        while (head_ < nodes_.size() && processed < budget) {
            const SearchNode node = nodes_[head_];
            const uint32_t index = static_cast<uint32_t>(head_);
            ++head_;
            ++processed;
            if (node.depth >= kMaxDepth) continue;
            uint8_t buffer[kObjectBytes]{};
            size_t size = sizeof(buffer);
            if (!ReadObject(node.address, buffer, size)) continue;
            for (uint32_t offset = 0; offset + 8 <= size; offset += 8) {
                uintptr_t value = 0;
                std::memcpy(&value, buffer + offset, 8);
                if (value < 0x10000 || value >= 0x00007FFFFFFFFFFFull || (value & 7)) continue;
                if (seen_.count(value)) continue;
                seen_.emplace(value, static_cast<uint32_t>(nodes_.size()));
                if (IsWeapon(value)) {
                    AmmoTarget target;
                    target.weapon = value;
                    std::vector<uint32_t> reversed;
                    reversed.push_back(offset);
                    for (uint32_t i = index; i != UINT32_MAX; i = nodes_[i].parent)
                        if (nodes_[i].parent != UINT32_MAX) reversed.push_back(nodes_[i].offset);
                    target.chain.assign(reversed.rbegin(), reversed.rend());
                    found_.push_back(std::move(target));
                    if (found_.size() >= kMaxWeaponTargets) { running_ = false; return true; }
                    continue;   // weapons are leaves; nothing useful below them
                }
                if (nodes_.size() < kNodeCap)
                    nodes_.push_back({value, index, offset, static_cast<uint8_t>(node.depth + 1)});
            }
        }
        if (head_ >= nodes_.size()) { running_ = false; return true; }
        return false;
    }

private:
    struct SearchNode { uintptr_t address; uint32_t parent; uint32_t offset; uint8_t depth; };
    bool running_ = false;
    uintptr_t pawn_ = 0;
    std::vector<SearchNode> nodes_;
    std::unordered_map<uintptr_t, uint32_t> seen_;
    std::vector<AmmoTarget> found_;
    size_t head_ = 0;
};
}

// Called once per frame with the newest scan snapshot. Nothing is written unless
// a chain resolves to a live weapon object, so a stale chain can never scribble
// over unrelated memory.
inline void UpdateAmmo(const Scene& scene) {
    auto& status = AmmoState();
    const auto& config = AmmoConfig();
    static uintptr_t pawn = 0;
    static std::vector<AmmoTarget> targets;
    static ammo_detail::WeaponSearch search;
    static uint64_t lastSearch = 0;
    const bool active = config.infinite || config.noReload;
    status.pawn = scene.pawn;

    if (!scene.pawn) {
        pawn = 0;
        targets.clear();
        search.Reset();
        status.resolved = false;
        status.targets = 0;
        status.state = "等待本地角色";
        return;
    }
    if (scene.pawn != pawn) {
        pawn = scene.pawn;
        targets.clear();
        search.Reset();
        lastSearch = 0;
    }
    if (!active) {
        status.resolved = false;
        status.targets = 0;
        status.magazine = status.reserve = -1;
        status.state = "未启用";
        return;
    }

    // Re-resolve cached chains: 2-3 reads each, and it follows a weapon swap or
    // a re-spawn without another search.
    for (auto& target : targets) target.weapon = ammo_detail::Follow(pawn, target.chain);
    targets.erase(std::remove_if(targets.begin(), targets.end(),
        [](const AmmoTarget& target) { return !ammo_detail::IsWeapon(target.weapon); }),
        targets.end());

    // The equipped slot is resolved directly, so switching to the sidearm takes
    // effect on the next frame instead of waiting for another graph walk.
    static const std::vector<uint32_t> equippedChain(std::begin(kEquippedChain),
        std::end(kEquippedChain));
    const uintptr_t equipped = ammo_detail::Follow(pawn, equippedChain);
    const bool haveEquipped = ammo_detail::IsWeapon(equipped);
    if (haveEquipped && std::none_of(targets.begin(), targets.end(),
            [equipped](const AmmoTarget& target) { return target.weapon == equipped; })) {
        if (targets.size() >= kMaxWeaponTargets) targets.pop_back();
        targets.insert(targets.begin(), AmmoTarget{equipped, equippedChain});
    }

    if (!haveEquipped && targets.empty()) {
        if (search.Running() && search.Pawn() == pawn) {
            constexpr size_t kNodesPerFrame = 100;
            if (search.Step(kNodesPerFrame)) {
                targets = search.Results();
                lastSearch = GetTickCount64();
            }
            status.state = "搜索武器中";
        } else {
            const uint64_t now = GetTickCount64();
            if (now - lastSearch >= 2000) {
                lastSearch = now;
                search.Begin(pawn);
            }
            status.state = "准备搜索武器";
        }
    }
    status.targets = static_cast<uint32_t>(targets.size());
    status.weapon = haveEquipped ? equipped : (targets.empty() ? 0 : targets.front().weapon);
    if (!haveEquipped && targets.empty()) {
        status.resolved = false;
        status.magazine = status.reserve = -1;
        return;
    }

    int32_t shownMagazine = -1, shownReserve = -1;
    bool wrote = false, locked = false;
    for (const auto& target : targets) {
        int32_t magazine = -1, reserve = -1;
        if (!ammo_detail::ReadValue(target.weapon + kWeaponMagazineOffset, magazine) ||
            !ammo_detail::ReadValue(target.weapon + kWeaponReserveOffset, reserve) ||
            !ammo_detail::Plausible(magazine, reserve)) continue;
        if (shownMagazine < 0) { shownMagazine = magazine; shownReserve = reserve; }
        if (config.noReload && magazine != config.magazine) {
            const int32_t value = config.magazine;
            if (ammo_detail::WriteValue(target.weapon + kWeaponMagazineOffset, &value, sizeof(value))) {
                magazine = value;
                wrote = true;
            }
        }
        if (config.infinite && reserve != config.reserve) {
            const int32_t value = config.reserve;
            if (ammo_detail::WriteValue(target.weapon + kWeaponReserveOffset, &value, sizeof(value))) {
                reserve = value;
                wrote = true;
            }
        }
        locked = true;
    }
    if (wrote) ++status.writes;
    status.resolved = locked;
    status.magazine = shownMagazine;
    status.reserve = shownReserve;
    status.state = locked ? "已锁定" : "武器数据不可读";
}
}
