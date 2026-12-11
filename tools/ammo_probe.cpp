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
