// Read-only memory probe for the ammo feature.
// Confirms what a heap address belongs to and finds a pointer chain from the
// local pawn (which the ESP already re-resolves every session) down to it.
//
// Build: see tools/build_probe.ps1
// Usage: ammo_probe.exe [pid] [hexAddress]
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <cmath>
#include <cctype>

struct Vec3 { float x, y, z; };

static HANDLE g_proc = nullptr;
static uintptr_t g_base = 0, g_baseEnd = 0;
static uintptr_t g_target = 0;

static bool ReadMem(uintptr_t a, void* b, size_t n) {
    if (!a || !n) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(g_proc, (LPCVOID)a, b, n, &got) && got == n;
}
template <class T> static bool Read(uintptr_t a, T& v) { return ReadMem(a, &v, sizeof(T)); }
static uintptr_t Ptr(uintptr_t a) { uintptr_t v = 0; Read(a, v); return v; }

// Region cache: BFS walks objects in near-linear order, so remembering the last
// region removes almost every VirtualQueryEx call.
static uintptr_t g_regBase = 0, g_regEnd = 0;
static DWORD g_regProtect = 0;
static bool Region(uintptr_t a, size_t& avail, DWORD* protect = nullptr) {
    if (!(a >= g_regBase && a < g_regEnd)) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQueryEx(g_proc, (LPCVOID)a, &mbi, sizeof(mbi))) return false;
        g_regBase = (uintptr_t)mbi.BaseAddress;
        g_regEnd = g_regBase + mbi.RegionSize;
        g_regProtect = mbi.Protect;
        if (mbi.State != MEM_COMMIT) return false;
    }
    const DWORD p = g_regProtect & 0xFF;
    if (p == PAGE_NOACCESS || p == PAGE_GUARD) return false;
    avail = g_regEnd - a;
    if (protect) *protect = g_regProtect;
    return true;
}
static bool Readable(uintptr_t a) { size_t avail = 0; return Region(a, avail); }
static bool Writable(uintptr_t a) {
    DWORD p = 0; size_t avail = 0;
    if (!Region(a, avail, &p)) return false;
    p &= 0xFF;
    return p == PAGE_READWRITE || p == PAGE_EXECUTE_READWRITE ||
           p == PAGE_WRITECOPY || p == PAGE_EXECUTE_WRITECOPY;
}

static void DumpInts(uintptr_t center, int before, int after) {
    const uintptr_t start = center - before * 4;
    std::vector<int32_t> values(before + after);
    if (!ReadMem(start, values.data(), values.size() * 4)) {
        std::printf("  (cannot read %d..%d around target)\n", before, after);
        return;
    }
    for (int i = 0; i < before + after; ++i) {
        const uintptr_t a = start + i * 4;
        const char* mark = (a == center) ? "  <== target" : "";
        if (values[i] != 0 || mark[0])
            std::printf("  %016llX  int32=%11d  hex=0x%08X%s\n",
                (unsigned long long)a, values[i], (uint32_t)values[i], mark);
    }
}

struct Node { uintptr_t addr; int depth; };

static uintptr_t FindLocalPawn() {
    const uintptr_t manager = Ptr(g_base + 0x4a8be58);
    const uintptr_t list = Ptr(manager + 0xc8);
    uint32_t n = 0; Read(manager + 0xd0, n); n &= 0x3fffffff;
    if (!list || !n || n > 128) return 0;
    std::vector<uintptr_t> roster(n);
    if (!ReadMem(list, roster.data(), n * sizeof(uintptr_t))) return 0;
    float m[48]{};
    const uintptr_t renderRoot = Ptr(g_base + 0x4a22b00);
    const uintptr_t renderContext = Ptr(renderRoot + 0x48);
    const uintptr_t camera = Ptr(renderContext + 0x130);
    if (!camera || !ReadMem(camera + 0x140, m, sizeof(m))) return 0;
    const Vec3 cam{m[32 + 12], m[32 + 13], m[32 + 14]};
    if (cam.x == 0 && cam.y == 0 && cam.z == 0) return 0;
    uintptr_t best = 0;
    float bestDistance = 4.0f;
    for (uint32_t i = 0; i < n; ++i) {
        const uintptr_t actor = roster[i];
        if (!actor) continue;
        const uintptr_t entity = Ptr(actor + 0x18);
        Vec3 origin{};
        if (!entity || !ReadMem(entity + 0x50, &origin, sizeof(origin))) continue;
        const float dx = origin.x - cam.x, dy = origin.y - cam.y, dz = origin.z - cam.z;
        const float d = std::sqrt(dx*dx + dy*dy + dz*dz);
        if (d < bestDistance) { bestDistance = d; best = actor; }
    }
    return best;
}

int main(int argc, char** argv) {
    DWORD pid = 0;
    if (argc > 1) pid = (DWORD)strtoul(argv[1], nullptr, 0);
    g_target = argc > 2 ? (uintptr_t)strtoull(argv[2], nullptr, 0) : (uintptr_t)0x158893E30ull;
    const bool dumpMode = argc > 3 && !strcmp(argv[3], "dump");
    if (!pid) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32W pe{sizeof(pe)};
        for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
            if (!_wcsicmp(pe.szExeFile, L"RainbowSix.exe")) { pid = pe.th32ProcessID; break; }
        }
        CloseHandle(snap);
    }
    if (!pid) { std::printf("game process not found\n"); return 1; }
    std::printf("pid=%lu target=%016llX\n", (unsigned long)pid, (unsigned long long)g_target);

    g_proc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_VM_WRITE |
        PROCESS_VM_OPERATION, FALSE, pid);
    if (!g_proc) { std::printf("OpenProcess failed %lu\n", GetLastError()); return 1; }

    HANDLE mods = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    MODULEENTRY32W me{sizeof(me)};
    if (Module32FirstW(mods, &me)) { g_base = (uintptr_t)me.modBaseAddr; g_baseEnd = g_base + me.modBaseSize; }
    CloseHandle(mods);
    std::printf("module base=%016llX size=%llX\n", (unsigned long long)g_base,
        (unsigned long long)(g_baseEnd - g_base));

    char name[14]{};
    const uintptr_t namePtr = Ptr(g_base + 0x4919c80);
    if (!ReadMem(namePtr, name, sizeof(name)) || memcmp(name, "R6GameManager", 13) != 0) {
        std::printf("version marker mismatch (read %s)\n", name);
        return 1;
    }
    std::printf("version marker ok\n");

    if (argc > 3 && !strcmp(argv[3], "recoil")) {
        const int seconds = argc > 4 ? atoi(argv[4]) : 20;
        uintptr_t pawn = g_target;
        if (!pawn) {
            std::printf("waiting for a match...\n");
            for (int i = 0; i < 240 && !pawn; ++i) { pawn = FindLocalPawn(); if (!pawn) Sleep(500); }
            if (!pawn) { std::printf("no local pawn\n"); return 1; }
        }
        auto follow = [](uintptr_t base, std::initializer_list<uint32_t> offsets) {
            uintptr_t cur = base;
            for (const uint32_t off : offsets) if (!cur || !Read(cur + off, cur)) return (uintptr_t)0;
            return cur;
        };
        const uintptr_t controller = follow(pawn, {0x30});
        const uintptr_t camera = follow(pawn, {0x30, 0x90});
        const uintptr_t weapon = follow(pawn, {0x30, 0x90, 0xC8});
        std::printf("weapon=%012llX camera=%012llX controller=%012llX\n",
            (unsigned long long)weapon, (unsigned long long)camera,
            (unsigned long long)controller);
        std::printf("aim at a wall, fire 5 slow single shots, DO NOT move the mouse\n");
        const uint32_t wOff[] = {0x080, 0x280, 0x28C, 0x2D0, 0x2D8, 0x2FC, 0x300, 0x304,
                                 0x308, 0x30C, 0x310, 0x314, 0x31C, 0x354, 0x358, 0x500};
        const uint32_t cOff[] = {0x170, 0x174, 0x178, 0x17C, 0x180, 0x184, 0x188, 0x2E0};
        const uint32_t mOff[] = {0x220, 0x224, 0x228, 0x22C, 0x250, 0x254, 0x258, 0x25C};
        constexpr size_t kW = sizeof(wOff) / sizeof(wOff[0]);
        constexpr size_t kC = sizeof(cOff) / sizeof(cOff[0]);
        constexpr size_t kM = sizeof(mOff) / sizeof(mOff[0]);
        float prevW[kW]{}, prevC[kC]{}, prevM[kM]{};
        bool first = true;
        for (int tick = 0; tick < seconds * 20; ++tick) {
            float w[kW]{}, c[kC]{}, m[kM]{};
            for (size_t i = 0; i < kW; ++i) Read(weapon + wOff[i], w[i]);
            for (size_t i = 0; i < kC; ++i) Read(controller + cOff[i], c[i]);
            for (size_t i = 0; i < kM; ++i) Read(camera + mOff[i], m[i]);
            bool changed = first;
            for (size_t i = 0; i < kW && !changed; ++i) if (w[i] != prevW[i]) changed = true;
            for (size_t i = 0; i < kC && !changed; ++i) if (c[i] != prevC[i]) changed = true;
            for (size_t i = 0; i < kM && !changed; ++i) if (m[i] != prevM[i]) changed = true;
            if (changed) {
                int32_t mag = -1; Read(weapon + 0x170, mag);
                std::printf("t=%5.2f mag=%3d |", tick * 0.05f, mag);
                for (size_t i = 0; i < kW; ++i)
                    if (first || w[i] != prevW[i]) std::printf(" w%03X=%.3f", wOff[i], w[i]);
                for (size_t i = 0; i < kC; ++i)
                    if (first || c[i] != prevC[i]) std::printf(" c%03X=%.3f", cOff[i], c[i]);
                for (size_t i = 0; i < kM; ++i)
                    if (first || m[i] != prevM[i]) std::printf(" m%03X=%.3f", mOff[i], m[i]);
                std::printf("\n");
                std::memcpy(prevW, w, sizeof(w));
                std::memcpy(prevC, c, sizeof(c));
                std::memcpy(prevM, m, sizeof(m));
                first = false;
            }
            Sleep(50);
        }
        return 0;
    }
    // spray: keep only fields that are rock-stable while idle but move while firing.
    // Camera matrices and idle sway change constantly, so they drop out; a recoil
    // accumulator is exactly "0 (or a constant) at rest, ramps up per shot".
    if (argc > 3 && !strcmp(argv[3], "spray")) {
        const int seconds = argc > 4 ? atoi(argv[4]) : 25;
        uintptr_t pawn = g_target;
        if (!pawn) {
            std::printf("waiting for a match...\n");
            for (int i = 0; i < 240 && !pawn; ++i) { pawn = FindLocalPawn(); if (!pawn) Sleep(500); }
            if (!pawn) { std::printf("no local pawn\n"); return 1; }
        }
        auto follow = [](uintptr_t base, std::initializer_list<uint32_t> offsets) {
            uintptr_t cur = base;
            for (const uint32_t off : offsets) if (!cur || !Read(cur + off, cur)) return (uintptr_t)0;
            return cur;
        };
        const uintptr_t controller = follow(pawn, {0x30});
        const uintptr_t camera     = follow(pawn, {0x30, 0x90});
        const uintptr_t weapon     = follow(pawn, {0x30, 0x90, 0xC8});
        std::printf("pawn=%012llX weapon=%012llX camera=%012llX controller=%012llX\n",
            (unsigned long long)pawn, (unsigned long long)weapon,
            (unsigned long long)camera, (unsigned long long)controller);
        if (!weapon) { std::printf("no equipped weapon yet (hold the gun in a match)\n"); return 1; }

        struct Reg {
            const char* name;
            uintptr_t base;
            size_t size;
            std::vector<uint32_t> rest;
            std::vector<uint8_t> stable;
        };
        std::vector<Reg> regs = {
            {"weapon",     weapon,     0x800},
            {"controller", controller, 0x600},
            {"camera",     camera,     0x600},
        };
        for (auto& r : regs) {
            size_t avail = 0;
            if (!r.base || !Region(r.base, avail)) { r.size = 0; continue; }
            if (r.size > avail) r.size = avail & ~(size_t)3;
            r.rest.resize(r.size / 4);
            r.stable.assign(r.size / 4, 1);
        }
        std::vector<uint32_t> tmp;
        std::printf("sampling idle state (3 s)...\n");
        for (int s = 0; s < 15; ++s) {
            for (auto& r : regs) {
                if (!r.size) continue;
                tmp.assign(r.size / 4, 0);
                if (!ReadMem(r.base, tmp.data(), r.size)) {
                    std::fill(r.stable.begin(), r.stable.end(), (uint8_t)0);
                    continue;
                }
                if (s == 0) std::copy(tmp.begin(), tmp.end(), r.rest.begin());
                else for (size_t k = 0; k < tmp.size(); ++k)
                    if (tmp[k] != r.rest[k]) r.stable[k] = 0;
            }
            Sleep(200);
        }
        size_t stableCount[3]{};
        for (size_t i = 0; i < regs.size(); ++i)
            for (uint8_t s : regs[i].stable) stableCount[i] += s;
        std::printf("stable words: weapon=%zu/%zu controller=%zu/%zu camera=%zu/%zu\n",
            stableCount[0], regs[0].size / 4, stableCount[1], regs[1].size / 4,
            stableCount[2], regs[2].size / 4);

        struct Cand { int changes = 0; std::vector<uint32_t> seen; };
        std::vector<std::vector<Cand>> cands(regs.size());
        std::vector<std::vector<uint32_t>> last(regs.size());
        for (size_t i = 0; i < regs.size(); ++i) {
            cands[i].resize(regs[i].size / 4);
            last[i] = regs[i].rest;
        }
        std::printf("\n>>> HOLD FIRE INTO A WALL FOR THE WHOLE MAG, DO NOT MOVE THE MOUSE <<<\n");
        std::printf("recording %d s...\n", seconds);
        int32_t mag0 = -1; Read(weapon + 0x170, mag0);
        int32_t magPrev = mag0;
        int shots = 0;
        for (int tick = 0; tick < seconds * 20; ++tick) {
            Sleep(50);
            int32_t mag = -1;
            if (Read(weapon + 0x170, mag) && mag != magPrev) {
                std::printf("  shot %2d  mag %d -> %d\n", ++shots, magPrev, mag);
                magPrev = mag;
            }
            for (size_t i = 0; i < regs.size(); ++i) {
                auto& r = regs[i];
                if (!r.size) continue;
                tmp.assign(r.size / 4, 0);
                if (!ReadMem(r.base, tmp.data(), r.size)) continue;
                for (size_t k = 0; k < tmp.size(); ++k) {
                    if (!r.stable[k] || tmp[k] == last[i][k]) continue;
                    auto& c = cands[i][k];
                    ++c.changes;
                    if (c.seen.size() < 14) c.seen.push_back(tmp[k]);
                    last[i][k] = tmp[k];
                }
            }
        }
        std::printf("\n=== candidates (idle-stable fields that moved while firing) ===\n");
        for (size_t i = 0; i < regs.size(); ++i) {
            std::vector<size_t> order;
            for (size_t k = 0; k < cands[i].size(); ++k)
                if (cands[i][k].changes >= 2) order.push_back(k);
            std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                return cands[i][a].changes > cands[i][b].changes; });
            std::printf("--- %s: %zu candidates ---\n", regs[i].name, order.size());
            for (size_t n = 0; n < order.size() && n < 30; ++n) {
                const size_t k = order[n];
                const uint32_t rv = regs[i].rest[k];
                float rf = 0; std::memcpy(&rf, &rv, 4);
                const auto& c = cands[i][k];
                std::printf("  +0x%03zX changes=%3d rest=%.4f(int %d) :", k * 4, c.changes, rf, (int32_t)rv);
                for (size_t v = 0; v < c.seen.size(); ++v) {
                    float f = 0; std::memcpy(&f, &c.seen[v], 4);
                    std::printf(" %.4f", f);
                }
                std::printf("\n");
            }
        }
        return 0;
    }
    // lock: force fields to fixed values at ~1 kHz and measure how far the view
    // actually drifts. Specs are w<off>=<val> (weapon), c<off>=<val> (controller),
    // m<off>=<val> (camera). The camera quaternion gives an objective recoil read.
    if (argc > 3 && !strcmp(argv[3], "lock")) {
        const int seconds = argc > 4 ? atoi(argv[4]) : 30;
        struct Spec { char kind; uint32_t off; float value; };
        std::vector<Spec> specs;
        for (int i = 5; i < argc; ++i) {
            const char* s = argv[i];
            const char kind = (char)tolower((unsigned char)s[0]);
            char* end = nullptr;
            const uint32_t off = (uint32_t)strtoul(s + 1, &end, 16);
            if (!end || *end != '=') { std::printf("bad spec '%s'\n", s); continue; }
            specs.push_back({kind, off, (float)atof(end + 1)});
        }
        if (specs.empty()) { std::printf("no specs\n"); return 1; }

        auto follow = [](uintptr_t base, std::initializer_list<uint32_t> offsets) {
            uintptr_t cur = base;
            for (const uint32_t off : offsets) if (!cur || !Read(cur + off, cur)) return (uintptr_t)0;
            return cur;
        };
        auto resolve = [&](uintptr_t& weapon, uintptr_t& camera, uintptr_t& controller) {
            uintptr_t pawn = FindLocalPawn();
            if (!pawn) return false;
            controller = follow(pawn, {0x30});
            camera     = follow(pawn, {0x30, 0x90});
            weapon     = follow(pawn, {0x30, 0x90, 0xC8});
            return weapon != 0 && camera != 0;
        };

        uintptr_t weapon = 0, camera = 0, controller = 0;
        std::printf("waiting for a match...\n");
        for (int i = 0; i < 240; ++i) { if (resolve(weapon, camera, controller)) break; Sleep(500); }
        if (!weapon) { std::printf("no equipped weapon\n"); return 1; }
        std::printf("weapon=%012llX camera=%012llX controller=%012llX\n",
            (unsigned long long)weapon, (unsigned long long)camera, (unsigned long long)controller);
        for (const auto& s : specs)
            std::printf("  lock %c+0x%03X = %.4f\n", s.kind, s.off, s.value);

        auto quat = [&](float q[4]) { return ReadMem(camera + 0x220, q, 16); };
        float q0[4]{};
        if (!quat(q0)) { std::printf("cannot read view quaternion\n"); return 1; }
        std::printf("baseline view quat %.4f %.4f %.4f %.4f\n", q0[0], q0[1], q0[2], q0[3]);

        const int32_t mag0 = [] (uintptr_t w) { int32_t v = -1; Read(w + 0x170, v); return v; }(weapon);
        int32_t magPrev = mag0;
        int shots = 0;
        float maxDeg = 0;
        long long writes = 0;
        const auto start = GetTickCount64();
        int tick = 0;
        while ((GetTickCount64() - start) / 1000 < (ULONGLONG)seconds) {
            for (const auto& s : specs) {
                uintptr_t base = s.kind == 'c' ? controller : (s.kind == 'm' ? camera : weapon);
                if (!base) continue;
                if (WriteProcessMemory(g_proc, (LPVOID)(base + s.off), &s.value, 4, nullptr)) ++writes;
            }
            if ((++tick % 50) == 0) {
                int32_t mag = -1;
                if (Read(weapon + 0x170, mag) && mag != magPrev) {
                    std::printf("  shot %2d  mag %d -> %d\n", ++shots, magPrev, mag);
                    magPrev = mag;
                }
                float q[4]{};
                if (quat(q)) {
                    float dot = q[0]*q0[0] + q[1]*q0[1] + q[2]*q0[2] + q[3]*q0[3];
                    if (dot < 0) dot = -dot;
                    if (dot > 1) dot = 1;
                    const float deg = 2.0f * std::acos(dot) * 57.29578f;
                    if (deg > maxDeg) maxDeg = deg;
                    if (deg > 0.5f)
                        std::printf("    view drift %.2f deg\n", deg);
                }
            }
            Sleep(1);
        }
        std::printf("\n--- writes=%lld shots=%d  MAX VIEW DRIFT = %.2f deg ---\n",
            writes, shots, maxDeg);
        return 0;
    }
    // burst: measure recoil per trigger pull without trusting the magazine count
    // (our own DLL pins mag to 99). weapon+0x280 ramps 1.0 -> 3.0 on the first
    // shot of a burst and decays back afterwards, so it segments bursts cleanly.
    // Burst #1 runs unlocked as a baseline; from burst #2 on the given specs are
    // forced at high rate. Same shape of fire, so the two numbers compare.
    if (argc > 3 && !strcmp(argv[3], "burst")) {
        const int seconds = argc > 4 ? atoi(argv[4]) : 60;
        struct Spec { char kind; uint32_t off; float value; };
        std::vector<Spec> specs;
        for (int i = 5; i < argc; ++i) {
            const char* s = argv[i];
            const char kind = (char)tolower((unsigned char)s[0]);
            char* end = nullptr;
            const uint32_t off = (uint32_t)strtoul(s + 1, &end, 16);
            if (!end || *end != '=') { std::printf("bad spec '%s'\n", s); continue; }
            specs.push_back({kind, off, (float)atof(end + 1)});
        }

        auto follow = [](uintptr_t base, std::initializer_list<uint32_t> offsets) {
            uintptr_t cur = base;
            for (const uint32_t off : offsets) if (!cur || !Read(cur + off, cur)) return (uintptr_t)0;
            return cur;
        };
        uintptr_t weapon = 0, camera = 0, controller = 0;
        std::printf("waiting for a match...\n");
        for (int i = 0; i < 240; ++i) {
            const uintptr_t pawn = FindLocalPawn();
            if (pawn) {
                controller = follow(pawn, {0x30});
                camera     = follow(pawn, {0x30, 0x90});
                weapon     = follow(pawn, {0x30, 0x90, 0xC8});
                if (weapon && camera) break;
            }
            Sleep(500);
        }
        if (!weapon) { std::printf("no equipped weapon\n"); return 1; }
        std::printf("weapon=%012llX camera=%012llX\n",
            (unsigned long long)weapon, (unsigned long long)camera);
        std::printf("burst 1 = clean baseline, burst 2+ = forced fields\n");
        for (const auto& s : specs) std::printf("  force %c+0x%03X = %.4f\n", s.kind, s.off, s.value);
        std::printf("\n>>> fire TWO FULL-AUTO MAGS INTO A WALL, mouse untouched <<<\n\n");

        auto quat = [&](float q[4]) { return ReadMem(camera + 0x220, q, 16); };
        float qStart[4]{}, qNow[4]{};
        bool inBurst = false;
        bool burstArmed = false;
        int burstIdx = 0, printed = 0;
        float maxDeg = 0, peak280 = 0, peak32C = 0;
        ULONGLONG lastAbove = 0;
        const auto t0 = GetTickCount64();
        int tickNo = 0;
        while ((GetTickCount64() - t0) / 1000 < (ULONGLONG)seconds) {
            // Pointers get rebuilt between spawns; refresh them while idle so a
            // stale object can never silently produce garbage readings.
            if (!inBurst && (++tickNo % 150) == 0) {
                const uintptr_t pawn = FindLocalPawn();
                if (pawn) {
                    const uintptr_t c2 = follow(pawn, {0x30});
                    const uintptr_t m2 = follow(pawn, {0x30, 0x90});
                    const uintptr_t w2 = follow(pawn, {0x30, 0x90, 0xC8});
                    if (w2 && m2 && w2 != weapon)
                        std::printf("  (weapon moved %012llX -> %012llX)\n",
                            (unsigned long long)weapon, (unsigned long long)w2);
                    if (c2) controller = c2;
                    if (m2) camera = m2;
                    if (w2) weapon = w2;
                }
            }
            float v280 = 0, v32C = 0, v2E0 = 0;
            Read(weapon + 0x280, v280);
            Read(weapon + 0x32C, v32C);
            if (controller) Read(controller + 0x2E0, v2E0);
            // Two independent "trigger is down" signals: weapon+0x280 ramps on the
            // first shot, controller+0x2E0 rises while firing. Either one keeps the
            // burst open, so the detector still works when 0x280 itself is forced.
            const bool active = (v280 > 1.05f) || (v2E0 > 1.005f);
            const bool armed = inBurst && burstArmed;
            if (armed) {
                for (int r = 0; r < 120; ++r) {
                    for (const auto& s : specs) {
                        uintptr_t base = s.kind == 'c' ? controller : (s.kind == 'm' ? camera : weapon);
                        if (base) WriteProcessMemory(g_proc, (LPVOID)(base + s.off), &s.value, 4, nullptr);
                    }
                }
            }
            const ULONGLONG now = GetTickCount64();
            if (!inBurst && active) {
                inBurst = true; ++burstIdx;
                burstArmed = (burstIdx >= 2) && !specs.empty();
                if (!quat(qStart)) { inBurst = false; }
                maxDeg = 0; peak280 = v280; peak32C = v32C; lastAbove = now;
                std::printf("burst %d start%s\n", burstIdx, burstArmed ? "  [fields forced]" : "  [baseline]");
            } else if (inBurst) {
                if (v280 > peak280) peak280 = v280;
                if (v32C > peak32C) peak32C = v32C;
                if (active) lastAbove = now;
                if (quat(qNow)) {
                    float dot = qNow[0]*qStart[0] + qNow[1]*qStart[1] + qNow[2]*qStart[2] + qNow[3]*qStart[3];
                    if (dot < 0) dot = -dot;
                    if (dot > 1) dot = 1;
                    const float deg = 2.0f * std::acos(dot) * 57.29578f;
                    if (deg < 45.0f && deg > maxDeg) maxDeg = deg;
                }
                if (!active && now - lastAbove > 500) {
                    std::printf("burst %d end: MAX VIEW DRIFT = %.2f deg   (peak280=%.3f peak32C=%.4f)%s\n",
                        burstIdx, maxDeg, peak280, peak32C, burstArmed ? "  [fields forced]" : "  [baseline]");
                    ++printed;
                    inBurst = false;
                }
            }
            Sleep(6);
        }
        if (inBurst)
            std::printf("burst %d (still open): drift so far %.2f deg\n", burstIdx, maxDeg);
        std::printf("\n--- %d bursts measured ---\n", printed);
        return 0;
    }
    if (argc > 3 && !strcmp(argv[3], "diff")) {
        const int seconds = argc > 4 ? atoi(argv[4]) : 30;
        uintptr_t pawn = g_target;
        if (!pawn) {
            std::printf("waiting for a match...\n");
            for (int i = 0; i < 240 && !pawn; ++i) { pawn = FindLocalPawn(); if (!pawn) Sleep(500); }
            if (!pawn) { std::printf("no local pawn (not in a match?)\n"); return 1; }
        }
        std::printf("pawn=%012llX\n", (unsigned long long)pawn);
        auto follow = [](uintptr_t base, std::initializer_list<uint32_t> offsets) {
            uintptr_t cur = base;
            for (const uint32_t off : offsets) if (!cur || !Read(cur + off, cur)) return (uintptr_t)0;
            return cur;
        };
        struct Region { const char* name; uintptr_t base; size_t size; };
        Region regions[] = {
            {"weapon",     follow(pawn, {0x30, 0x90, 0xC8}), 0x600},
            {"camera",     follow(pawn, {0x30, 0x90}),       0x400},
            {"controller", follow(pawn, {0x30}),             0x400},
        };
        for (const auto& r : regions)
            std::printf("%s=%012llX\n", r.name, (unsigned long long)r.base);
        struct Slot { int count = 0; int32_t values[16]{}; int n = 0; };
        std::vector<std::vector<Slot>> slots(3);
        std::vector<std::vector<int32_t>> baseline(3);
        for (int i = 0; i < 3; ++i) {
            if (!regions[i].base) continue;
            slots[i].resize(regions[i].size / 4);
            baseline[i].resize(regions[i].size / 4, 0);
            ReadMem(regions[i].base, baseline[i].data(), regions[i].size);
        }
        std::printf("recording %d s -- fire a burst now\n", seconds);
        for (int tick = 0; tick < seconds * 16; ++tick) {
            Sleep(60);
            for (int i = 0; i < 3; ++i) {
                if (!regions[i].base) continue;
                std::vector<int32_t> now(regions[i].size / 4, 0);
                if (!ReadMem(regions[i].base, now.data(), regions[i].size)) continue;
                for (size_t k = 0; k < now.size(); ++k) {
                    if (now[k] == baseline[i][k]) continue;
                    auto& slot = slots[i][k];
                    ++slot.count;
                    if (slot.n < 16) slot.values[slot.n++] = now[k];
                    baseline[i][k] = now[k];
                }
            }
        }
        for (int i = 0; i < 3; ++i) {
            if (!regions[i].base) continue;
            std::vector<size_t> order;
            for (size_t k = 0; k < slots[i].size(); ++k)
                if (slots[i][k].count >= 3) order.push_back(k);
            std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                return slots[i][a].count > slots[i][b].count; });
            std::printf("--- %s: %zu changing slots ---\n", regions[i].name, order.size());
            for (size_t n = 0; n < order.size() && n < 25; ++n) {
                const size_t k = order[n];
                const auto& slot = slots[i][k];
                std::printf("  +0x%03zX changes=%d last=", k * 4, slot.count);
                for (int v = 0; v < slot.n && v < 10; ++v) std::printf(" %d", slot.values[v]);
                std::printf("\n");
            }
        }
        return 0;
    }
    if (argc > 3 && !strcmp(argv[3], "equipped")) {
        const uintptr_t pawn = g_target;
        const int seconds = argc > 4 ? atoi(argv[4]) : 30;
        std::printf("equipped chain from pawn %012llX for %d s\n",
            (unsigned long long)pawn, seconds);
        uintptr_t last = 0;
        for (int tick = 0; tick < seconds * 4; ++tick) {
            uintptr_t cur = pawn;
            bool ok = true;
            for (const uint32_t off : {0x30u, 0x90u, 0xC8u}) {
                if (!cur || !Read(cur + off, cur)) { ok = false; break; }
            }
            if (!ok) { std::printf("  chain broken\n"); break; }
            uintptr_t vt = 0; Read(cur, vt);
            int32_t mag = -1, res = -1;
            Read(cur + 0x170, mag); Read(cur + 0x174, res);
            if (cur != last) {
                std::printf("  EQUIPPED %012llX vt=%012llX%s mag=%d reserve=%d\n",
                    (unsigned long long)cur, (unsigned long long)vt,
                    vt == g_base + 0x30D7658 ? "(weapon)" : "(?)", mag, res);
                last = cur;
            }
            Sleep(250);
        }
        std::printf("--- equipped watch done ---\n");
        return 0;
    }
    if (argc > 3 && !strcmp(argv[3], "watch")) {
        const int seconds = argc > 4 ? atoi(argv[4]) : 20;
        std::vector<uintptr_t> objects;
        uintptr_t addr = 0x10000;
        MEMORY_BASIC_INFORMATION mbi{};
        std::vector<uint8_t> buf(4u << 20);
        while (VirtualQueryEx(g_proc, (LPCVOID)addr, &mbi, sizeof(mbi))) {
            const uintptr_t base = (uintptr_t)mbi.BaseAddress;
            const uintptr_t end = base + mbi.RegionSize;
            const DWORD p = mbi.Protect & 0xFF;
            if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
                (p == PAGE_READWRITE || p == PAGE_EXECUTE_READWRITE || p == PAGE_WRITECOPY)) {
                for (uintptr_t a = base; a + 8 <= end;) {
                    const size_t chunk = (size_t)std::min<uintptr_t>(buf.size(), end - a);
                    SIZE_T got = 0;
                    if (!ReadProcessMemory(g_proc, (LPCVOID)a, buf.data(), chunk, &got) || !got) {
                        a += 0x1000; continue;
                    }
                    for (size_t off = 0; off + 8 <= got; off += 8) {
                        uintptr_t v = 0; std::memcpy(&v, buf.data() + off, 8);
                        if (v != g_base + 0x30D7658) continue;
                        objects.push_back(a + off);
                    }
                    a += got;
                }
            }
            if (end <= addr) break;
            addr = end;
        }
        std::printf("watching %zu weapon objects for %d s -- fire a couple of shots now\n",
            objects.size(), seconds);
        std::vector<int32_t> lastMag(objects.size(), -1), lastRes(objects.size(), -1);
        for (size_t i = 0; i < objects.size(); ++i) {
            Read(objects[i] + 0x170, lastMag[i]);
            Read(objects[i] + 0x174, lastRes[i]);
            std::printf("  %012llX mag=%d reserve=%d\n", (unsigned long long)objects[i],
                lastMag[i], lastRes[i]);
        }
        for (int tick = 0; tick < seconds * 5; ++tick) {
            Sleep(200);
            for (size_t i = 0; i < objects.size(); ++i) {
                int32_t mag = -1, res = -1;
                if (!Read(objects[i] + 0x170, mag) || !Read(objects[i] + 0x174, res)) continue;
                if (mag == lastMag[i] && res == lastRes[i]) continue;
                std::printf("  CHANGED %012llX mag %d -> %d   reserve %d -> %d\n",
                    (unsigned long long)objects[i], lastMag[i], mag, lastRes[i], res);
                lastMag[i] = mag; lastRes[i] = res;
            }
        }
        std::printf("--- watch done ---\n");
        return 0;
    }
    if (argc > 3 && !strcmp(argv[3], "weapons")) {
        const uintptr_t manager = Ptr(g_base + 0x4a8be58);
        const uintptr_t list = Ptr(manager + 0xc8);
        uint32_t n = 0; Read(manager + 0xd0, n); n &= 0x3fffffff;
        if (n > 128) n = 128;
        std::vector<uintptr_t> roster(n);
        if (n && !ReadMem(list, roster.data(), n * sizeof(uintptr_t))) return 1;

        // Local pawn = the actor whose entity origin sits on the render camera.
        float m[48]{};
        const auto renderRoot = Ptr(g_base + 0x4a22b00);
        const auto renderContext = Ptr(renderRoot + 0x48);
        const auto camera = Ptr(renderContext + 0x130);
        Vec3 cam{};
        if (camera && ReadMem(camera + 0x140, m, sizeof(m)))
            cam = {m[32+12], m[32+13], m[32+14]};
        std::printf("camera=(%.1f %.1f %.1f)\n", cam.x, cam.y, cam.z);
        uintptr_t local = 0;
        float best = 1e30f;
        for (uint32_t i = 0; i < n; ++i) {
            const uintptr_t actor = roster[i];
            if (!actor) continue;
            const uintptr_t entity = Ptr(actor + 0x18);
            Vec3 origin{};
            if (!entity || !ReadMem(entity + 0x50, &origin, sizeof(origin))) continue;
            const float dx = origin.x - cam.x, dy = origin.y - cam.y, dz = origin.z - cam.z;
            const float d = std::sqrt(dx*dx + dy*dy + dz*dz);
            std::printf("  actor[%2u]=%012llX origin=(%.1f %.1f %.1f) dist=%.2f\n", i,
                (unsigned long long)actor, origin.x, origin.y, origin.z, d);
            if (d < best) { best = d; local = actor; }
        }
        std::printf("local pawn = %012llX (dist %.2f)\n", (unsigned long long)local, best);
        if (!local) return 1;

        // Every weapon object reachable from the local pawn, shortest chain first.
        struct Node { uintptr_t address; uint32_t parent; uint32_t offset; uint8_t depth; };
        std::vector<Node> nodes;
        std::unordered_map<uintptr_t, uint32_t> seen;
        nodes.push_back({local, UINT32_MAX, 0, 0});
        seen.emplace(local, 0);
        constexpr uint32_t kMaxDepth = 4;
        constexpr size_t kCap = 8000;
        int found = 0;
        for (size_t head = 0; head < nodes.size() && nodes.size() < kCap; ++head) {
            const Node node = nodes[head];
            if (node.depth >= kMaxDepth) continue;
            uint8_t buffer[0x600]{};
            size_t size = sizeof(buffer);
            MEMORY_BASIC_INFORMATION info{};
            if (!VirtualQueryEx(g_proc, (LPCVOID)node.address, &info, sizeof(info))) continue;
            if (info.State != MEM_COMMIT) continue;
            const uintptr_t end = (uintptr_t)info.BaseAddress + info.RegionSize;
            if (end <= node.address) continue;
            size = std::min<size_t>(size, (size_t)(end - node.address));
            SIZE_T got = 0;
            if (!ReadProcessMemory(g_proc, (LPCVOID)node.address, buffer, size, &got) || got < 8) continue;
            for (uint32_t offset = 0; offset + 8 <= got; offset += 8) {
                uintptr_t v = 0; std::memcpy(&v, buffer + offset, 8);
                if (v < 0x10000 || v >= 0x00007FFFFFFFFFFFull || (v & 7)) continue;
                if (seen.count(v)) continue;
                uintptr_t vt = 0; Read(v, vt);
                if (vt == g_base + 0x30D7658) {
                    int32_t mag = -1, res = -1;
                    Read(v + 0x170, mag); Read(v + 0x174, res);
                    std::printf("  WEAPON depth=%d %012llX mag=%d reserve=%d chain:",
                        node.depth + 1, (unsigned long long)v, mag, res);
                    std::vector<uint32_t> rev; rev.push_back(offset);
                    for (uint32_t idx = (uint32_t)head; idx != UINT32_MAX; idx = nodes[idx].parent)
                        if (nodes[idx].parent != UINT32_MAX) rev.push_back(nodes[idx].offset);
                    for (auto it = rev.rbegin(); it != rev.rend(); ++it) std::printf(" +0x%X", *it);
                    std::printf("\n");
                    ++found;
                }
                seen.emplace(v, (uint32_t)nodes.size());
                nodes.push_back({v, (uint32_t)head, offset, (uint8_t)(node.depth + 1)});
            }
        }
        std::printf("--- %d weapons reachable, %zu nodes ---\n", found, nodes.size());
        return 0;
    }
    if (argc > 4 && !strcmp(argv[3], "poke")) {
        const int32_t value = (int32_t)strtol(argv[4], nullptr, 0);
        SIZE_T put = 0;
        const BOOL ok = WriteProcessMemory(g_proc, (LPVOID)g_target, &value, sizeof(value), &put);
        std::printf("poke %016llX = %d -> %s\n", (unsigned long long)g_target, value,
            ok && put == sizeof(value) ? "ok" : "failed");
        return 0;
    }
    if (dumpMode) {
        std::printf("--- dump %016llX (0x%X ints) ---\n",
            (unsigned long long)g_target, 0x400 / 4);
        DumpInts(g_target, 0, 0x400 / 4);
        return 0;
    }
    if (argc > 3 && !strcmp(argv[3], "scanvt")) {
        const uintptr_t vtable = g_base + 0x30D7658;
        std::printf("--- scan for weapon objects vt=%016llX ---\n", (unsigned long long)vtable);
        uintptr_t addr = 0x10000;
        size_t hits = 0;
        std::vector<uint8_t> buf(4u << 20);
        MEMORY_BASIC_INFORMATION mbi{};
        while (VirtualQueryEx(g_proc, (LPCVOID)addr, &mbi, sizeof(mbi))) {
            const uintptr_t regionBase = (uintptr_t)mbi.BaseAddress;
            const uintptr_t regionEnd = regionBase + mbi.RegionSize;
            const DWORD p = mbi.Protect & 0xFF;
            const bool ok = mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
                (p == PAGE_READWRITE || p == PAGE_EXECUTE_READWRITE || p == PAGE_WRITECOPY);
            if (ok) {
                for (uintptr_t a = regionBase; a + 8 <= regionEnd;) {
                    const size_t chunk = (size_t)std::min<uintptr_t>(buf.size(), regionEnd - a);
                    SIZE_T got = 0;
                    if (!ReadProcessMemory(g_proc, (LPCVOID)a, buf.data(), chunk, &got) || !got) {
                        a += 0x1000; continue;
                    }
                    for (size_t off = 0; off + 8 <= got; off += 8) {
                        uintptr_t v = 0; std::memcpy(&v, buf.data() + off, 8);
                        if (v != vtable) continue;
                        const uintptr_t obj = a + off;
                        int32_t mag = -1, reserve = -1;
                        Read(obj + 0x170, mag); Read(obj + 0x174, reserve);
                        if (mag < 0 || mag > 500 || reserve < 0 || reserve > 5000) continue;
                        std::printf("  obj=%012llX mag=%d reserve=%d\n",
                            (unsigned long long)obj, mag, reserve);
                        ++hits;
                    }
                    a += got;
                }
            }
            if (regionEnd <= addr) break;
            addr = regionEnd;
        }
        std::printf("--- %zu weapon objects ---\n", hits);
        return 0;
    }
    if (argc > 3 && !strcmp(argv[3], "ammo")) {
        const uintptr_t manager = Ptr(g_base + 0x4a8be58);
        const uintptr_t list = Ptr(manager + 0xc8);
        uint32_t n = 0; Read(manager + 0xd0, n); n &= 0x3fffffff;
        if (n > 128) n = 128;
        std::vector<uintptr_t> roster(n);
        if (n && !ReadMem(list, roster.data(), n * sizeof(uintptr_t))) return 1;
        std::printf("--- ammo chain per actor (entity+0x158 -> +0x3F8) ---\n");
        for (uint32_t i = 0; i < n; ++i) {
            const uintptr_t actor = roster[i];
            if (!actor) continue;
            const uintptr_t entity = Ptr(actor + 0x18);
            const uintptr_t holder = Ptr(entity + 0x158);
            const uintptr_t weapon = holder ? Ptr(holder + 0x3F8) : 0;
            int32_t mag = -1, reserve = -1;
            uintptr_t vt = weapon ? Ptr(weapon) : 0;
            if (weapon) { Read(weapon + 0x170, mag); Read(weapon + 0x174, reserve); }
            std::printf("  actor[%2u]=%012llX entity=%012llX holder=%012llX weapon=%012llX vt=%012llX(%s) mag=%d reserve=%d\n",
                i, (unsigned long long)actor, (unsigned long long)entity,
                (unsigned long long)holder, (unsigned long long)weapon,
                (unsigned long long)vt, vt == g_base + 0x30D7658 ? "ok" : "??",
                mag, reserve);
        }
        return 0;
    }

    // ---- target sanity -----------------------------------------------------
    size_t avail = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    VirtualQueryEx(g_proc, (LPCVOID)g_target, &mbi, sizeof(mbi));
    std::printf("target region base=%016llX size=%llX protect=0x%lX type=%lu\n",
        (unsigned long long)mbi.BaseAddress, (unsigned long long)mbi.RegionSize,
        mbi.Protect, mbi.Type);
    std::printf("target readable=%d writable=%d\n", (int)Readable(g_target), (int)Writable(g_target));
    std::printf("--- 64 bytes around target ---\n");
    DumpInts(g_target, 8, 24);

    // ---- roster ------------------------------------------------------------
    const uintptr_t manager = Ptr(g_base + 0x4a8be58);
    std::printf("manager=%016llX vtable=%016llX (expect %016llX)\n",
        (unsigned long long)manager, (unsigned long long)Ptr(manager),
        (unsigned long long)(g_base + 0x3101d98));
    const uintptr_t list = Ptr(manager + 0xc8);
    uint32_t count = 0; Read(manager + 0xd0, count); count &= 0x3fffffff;
    std::printf("roster list=%016llX count=%u\n", (unsigned long long)list, count);
    if (count > 128) count = 128;
    std::vector<uintptr_t> actors(count);
    if (count && !ReadMem(list, actors.data(), count * sizeof(uintptr_t))) {
        std::printf("roster read failed\n"); return 1;
    }

    // ---- BFS from every roster pawn ---------------------------------------
    std::printf("--- BFS (depth<=3) ---\n");
    std::unordered_set<uintptr_t> visited;
    std::unordered_map<uintptr_t, std::pair<uintptr_t, int>> parent;  // node -> (parent, field offset)
    std::unordered_map<uintptr_t, int> depthOf;
    std::deque<uintptr_t> queue;
    for (uint32_t i = 0; i < count; ++i) {
        const uintptr_t actor = actors[i];
        if (!actor) continue;
        std::printf("  actor[%u]=%016llX entity=%016llX\n", i,
            (unsigned long long)actor, (unsigned long long)Ptr(actor + 0x18));
        for (uintptr_t start : {actor, Ptr(actor + 0x18)}) {
            if (!start || visited.count(start)) continue;
            visited.insert(start); depthOf[start] = 0; queue.push_back(start);
        }
    }

    constexpr int kMaxDepth = 3;
    constexpr size_t kNodeCap = 120000;
    constexpr size_t kObjBytes = 0x800;
    size_t nodes = 0, hits = 0;
    while (!queue.empty() && nodes < kNodeCap) {
        const uintptr_t a = queue.front(); queue.pop_front();
        const int depth = depthOf[a];
        ++nodes;
        if ((nodes % 20000) == 0) std::printf("  ...%zu nodes, queue=%zu\n", nodes, queue.size());
        size_t avail = 0;
        if (!Region(a, avail)) continue;
        const size_t n = std::min<size_t>(avail, kObjBytes);
        std::vector<uint8_t> buf(n);
        if (!ReadMem(a, buf.data(), n)) continue;
        for (size_t off = 0; off + 8 <= n; off += 8) {
            uintptr_t v = 0;
            std::memcpy(&v, buf.data() + off, 8);
            if (v && v <= g_target && g_target - v < 0x4000 && (v & 3) == 0) {
                // Reconstruct the path back to the roster root.
                std::vector<std::pair<uintptr_t, int>> path;
                uintptr_t cur = a;
                bool rooted = true;
                while (true) {
                    auto it = parent.find(cur);
                    if (it == parent.end()) break;
                    path.push_back({it->second.first, it->second.second});
                    cur = it->second.first;
                    if (path.size() > 8) { rooted = false; break; }
                }
                std::printf("  HIT depth=%d root=%016llX chain:", depth + 1, (unsigned long long)cur);
                for (auto it = path.rbegin(); it != path.rend(); ++it)
                    std::printf(" +0x%X", it->second);
                std::printf(" [%016llX]+0x%X -> %016llX (+0x%llX to target)%s\n",
                    (unsigned long long)a, (unsigned)off, (unsigned long long)v,
                    (unsigned long long)(g_target - v), rooted ? "" : " (unrooted)");
                ++hits;
            }
            if (depth + 1 > kMaxDepth) continue;
            if (v < 0x10000 || v > 0x00007FFFFFFEFFFFull) continue;
            if (v & 7) continue;
            if (v >= g_base && v < g_baseEnd) continue;
            if (visited.count(v)) continue;
            if (!Readable(v)) continue;
            visited.insert(v); depthOf[v] = depth + 1;
            parent[v] = {a, (int)off};
            queue.push_back(v);
        }
    }
    std::printf("--- BFS done: %zu nodes, %zu hits ---\n", nodes, hits);
    return 0;
}
