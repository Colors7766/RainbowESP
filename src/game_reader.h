#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>
#include "imgui.h"

namespace rainbow {
struct Vec3 { float x, y, z; };
struct BonePose { Vec3 position; float w; float rotation[4]; };
static_assert(sizeof(BonePose) == 32);
struct ActorPose {
    uintptr_t identity = 0;
    Vec3 origin{};
    std::vector<BonePose> bones;
    std::vector<int16_t> parents;
    std::vector<int16_t> boneIds;
    std::vector<uint32_t> boneHashes;
};
struct Scene {
    Vec3 camera{};
    Vec3 right{}, up{}, forward{};
    std::array<float, 16> worldToClip{};
    float verticalFov = 0;
    float projectionScaleY = 0;
    float projectionScaleX = 0;
    uintptr_t renderCamera = 0;
    uintptr_t pawn = 0;          // local pawn, re-resolved every session
    std::vector<uintptr_t> actorRoster;
    std::vector<ActorPose> actors;
    const char* state = "等待游戏数据";
    unsigned listed = 0;
    uint64_t capturedAt = 0;
    uint64_t sequence = 0;
    bool valid = false;
};

// Consecutive matrices consumed by the engine's WorldToScreen path:
// camera + 0x140: world-to-clip, +0x180: projection, +0x1c0: view-to-world.
struct RenderCameraData {
    std::array<float, 16> worldToClip{}, projection{}, viewToWorld{};
};
static_assert(sizeof(RenderCameraData) == 0xc0);

inline bool DecodeRenderCamera(const RenderCameraData& data, Scene& scene) {
    for (const auto* matrix : {&data.worldToClip, &data.projection, &data.viewToWorld})
        for (const float value : *matrix)
            if (!std::isfinite(value)) return false;
    if (data.projection[0] <= 0 || data.projection[5] <= 0 ||
        std::abs(data.projection[11] + 1.0f) > 0.001f ||
        std::abs(data.projection[15]) > 0.001f ||
        std::abs(data.viewToWorld[15] - 1.0f) > 0.001f) return false;

    // Reject a partial frame update: inverse(view) * (view * projection)
    // must reproduce the projection matrix from the same camera snapshot.
    for (size_t row = 0; row < 4; ++row)
        for (size_t column = 0; column < 4; ++column) {
            double value = 0;
            for (size_t k = 0; k < 4; ++k)
                value += static_cast<double>(data.viewToWorld[row*4+k]) *
                    data.worldToClip[k*4+column];
            if (std::abs(value - data.projection[row*4+column]) > 0.02) return false;
        }
    const Vec3 camera{data.viewToWorld[12], data.viewToWorld[13], data.viewToWorld[14]};
    if (std::abs(camera.x) >= 100000 || std::abs(camera.y) >= 100000 ||
        std::abs(camera.z) >= 100000) return false;
    scene.camera = camera;
    scene.right = {data.viewToWorld[0],data.viewToWorld[1],data.viewToWorld[2]};
    scene.up = {data.viewToWorld[4],data.viewToWorld[5],data.viewToWorld[6]};
    scene.forward = {-data.viewToWorld[8],-data.viewToWorld[9],-data.viewToWorld[10]};
    scene.worldToClip = data.worldToClip;
    scene.projectionScaleY = data.projection[5];
    scene.projectionScaleX = data.projection[0];
    scene.verticalFov = 2.0f * std::atan(1.0f / data.projection[5]);
    return true;
}

// Layout verified against the currently running Y3S1 Chimera build.
// All reads are from the DLL's own process. Unknown layouts fail closed.
class GameReader {
    uintptr_t base_ = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uintptr_t cachedController_ = 0;
    uint64_t lastControllerDiscovery_ = 0;
    template<typename T> static bool Read(uintptr_t address, T& value) {
        SIZE_T bytes = 0;
        return address >= 0x10000 && ReadProcessMemory(GetCurrentProcess(),
            reinterpret_cast<void*>(address), &value, sizeof(T), &bytes) && bytes == sizeof(T);
    }
    static bool Bytes(uintptr_t address, void* buffer, size_t size) {
        SIZE_T bytes = 0;
        return address >= 0x10000 && ReadProcessMemory(GetCurrentProcess(),
            reinterpret_cast<void*>(address), buffer, size, &bytes) && bytes == size;
    }
    static uintptr_t Pointer(uintptr_t address) {
        uintptr_t value = 0; Read(address, value); return value;
    }
    static float ReadFloat(uintptr_t address) {
        float value = 0.0f; Read(address, value); return value;
    }
    static uint32_t Count(uintptr_t address) {
        uint32_t value = 0; Read(address, value); return value & 0x3fffffff;
    }
    static bool Finite(Vec3 p) {
        return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
            std::abs(p.x) < 100000 && std::abs(p.y) < 100000 && std::abs(p.z) < 100000;
    }
    bool ValidController(uintptr_t controller) const {
        return controller && Pointer(controller)==base_+0x31195b8;
    }
    bool OwnController(uintptr_t controller,const uintptr_t* actors,uint32_t count) const {
        if (!ValidController(controller)) return false;
        const auto actor=Pointer(controller+0x20);
        const auto camera=Pointer(controller+0x90);
        return actor && Pointer(actor)==base_+0x3118858 &&
            std::find(actors,actors+count,actor)!=actors+count &&
            camera && Pointer(camera)==base_+0x311b590;
    }
    uintptr_t DiscoverLocalController(const uintptr_t* actors,uint32_t count) const {
        IMAGE_DOS_HEADER dos{};
        if (!Read(base_,dos) || dos.e_magic!=IMAGE_DOS_SIGNATURE || dos.e_lfanew<=0 ||
            static_cast<uint32_t>(dos.e_lfanew)>0x100000) return 0;
        const auto ntAddress=base_+static_cast<uint32_t>(dos.e_lfanew);
        DWORD signature=0;
        IMAGE_FILE_HEADER file{};
        if (!Read(ntAddress,signature) || signature!=IMAGE_NT_SIGNATURE ||
            !Read(ntAddress+sizeof(signature),file) || !file.NumberOfSections ||
            file.NumberOfSections>96) return 0;
        IMAGE_OPTIONAL_HEADER64 optional{};
        if (!Read(ntAddress+sizeof(signature)+sizeof(file),optional) ||
            optional.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC || !optional.SizeOfImage) return 0;
        const auto sectionAddress=ntAddress+sizeof(signature)+sizeof(file)+file.SizeOfOptionalHeader;
        for (uint16_t i=0;i<file.NumberOfSections;++i) {
            IMAGE_SECTION_HEADER section{};
            if (!Read(sectionAddress+static_cast<uintptr_t>(i)*sizeof(section),section)) return 0;
            if (!(section.Characteristics&IMAGE_SCN_MEM_WRITE)) continue;
            const uint32_t size=section.Misc.VirtualSize ? section.Misc.VirtualSize : section.SizeOfRawData;
            if (!size || section.VirtualAddress>=optional.SizeOfImage ||
                size>optional.SizeOfImage-section.VirtualAddress) continue;
            std::vector<uint8_t> bytes(size);
            if (!Bytes(base_+section.VirtualAddress,bytes.data(),bytes.size())) continue;
            const auto address=base_+section.VirtualAddress;
            const size_t alignment=static_cast<size_t>((8-(address&7))&7);
            for (size_t offset=alignment;offset+sizeof(uintptr_t)<=bytes.size();offset+=sizeof(uintptr_t)) {
                uintptr_t candidate=0;
                std::memcpy(&candidate,bytes.data()+offset,sizeof(candidate));
                if (candidate<0x100000000ull || candidate>=0x0000800000000000ull) continue;
                if (!OwnController(candidate,actors,count)) continue;
                if (Pointer(address+offset)!=candidate || !OwnController(candidate,actors,count)) continue;
                return candidate;
            }
        }
        return 0;
    }
    uintptr_t LocalController(const uintptr_t* actors,uint32_t count) {
        if (OwnController(cachedController_,actors,count)) return cachedController_;
        const auto now=GetTickCount64();
        if (now-lastControllerDiscovery_<500) return 0;
        lastControllerDiscovery_=now;
        cachedController_=DiscoverLocalController(actors,count);
        return cachedController_;
    }
public:
    static float Distance(Vec3 a, Vec3 b) {
        const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
        return std::sqrt(x*x + y*y + z*z);
    }
    Scene Capture(float maxDistance) {
        Scene out;
        char name[14]{};
        if (!Bytes(Pointer(base_ + 0x4919c80), name, sizeof(name)) ||
            std::memcmp(name, "R6GameManager", 13) != 0) {
            out.state = "游戏版本不匹配，已停止读取"; return out;
        }
        const auto manager = Pointer(base_ + 0x4a8be58);
        if (Pointer(manager) != base_ + 0x3101d98) return out;
        std::array<uintptr_t,128> actors{};
        uint32_t count=0;
        bool listReady=false;
        for (unsigned attempt=0;attempt<3;++attempt) {
            const auto list=Pointer(manager+0xc8);
            count=Count(manager+0xd0);
            if (!list || count>actors.size() ||
                (count && !Bytes(list,actors.data(),count*sizeof(uintptr_t)))) continue;
            if (Pointer(manager+0xc8)!=list || Count(manager+0xd0)!=count) continue;
            listReady=true;break;
        }
        if (!listReady) { out.state="角色列表正在更新";return out; }
        // Engine script interpreter RVA 0x318753 -> 0x839c90 uses this
        // exact chain and camera + 0x140 for WorldToScreen. The player
        // camera manager's +0x230 value is not the final projection.
        // Decoded first: the camera identifies the local pawn even when the
        // controller chain is not linked (operator select, warm-up, spectator).
        for (unsigned attempt=0; attempt<3; ++attempt) {
            const auto renderRoot = Pointer(base_ + 0x4a22b00);
            const auto renderContext = Pointer(renderRoot + 0x48);
            const auto camera = Pointer(renderContext + 0x130);
            RenderCameraData data{};
            if (!renderRoot || !renderContext || !camera ||
                !Read(camera + 0x140, data) ||
                Pointer(base_ + 0x4a22b00) != renderRoot ||
                Pointer(renderRoot + 0x48) != renderContext ||
                Pointer(renderContext + 0x130) != camera || !DecodeRenderCamera(data, out)) continue;
            out.renderCamera = camera;
            break;
        }
        if (!out.renderCamera) { out.state = "等待有效渲染相机"; return out; }
        // The local pawn is the actor whose feet sit under the render camera.
        // Used as the ammo anchor and as a fallback when the controller is gone.
        {
            float nearest = 4.0f;
            for (uint32_t i = 0; i < count; ++i) {
                const auto candidate = actors[i];
                if (!candidate || Pointer(candidate) != base_ + 0x3118858) continue;
                const auto candidateEntity = Pointer(candidate + 0x18);
                Vec3 candidateOrigin{};
                if (!Read(candidateEntity + 0x50, candidateOrigin) || !Finite(candidateOrigin)) continue;
                const float distance = Distance(candidateOrigin, out.camera);
                if (distance < nearest) { nearest = distance; out.pawn = candidate; }
            }
        }
        const auto local=LocalController(actors.data(),count);
        if (!local) { out.state="等待本地角色";return out; }
        {
            const auto earlyPawn = Pointer(local + 0x20);
            if (earlyPawn && Pointer(earlyPawn) == base_ + 0x3118858) out.pawn = earlyPawn;
        }
        const auto ownActor = Pointer(local + 0x20);
        if (!ownActor || Pointer(ownActor) != base_ + 0x3118858) {
            out.state = "等待本地 Pawn"; return out;
        }
        const auto localCamera = Pointer(local + 0x90);
        if (!localCamera || Pointer(localCamera) != base_ + 0x311b590) {
            out.state = "等待本地相机管理器"; return out;
        }
        if (std::find(actors.begin(),actors.begin()+count,ownActor)==actors.begin()+count) {
            out.state="等待本地角色";return out;
        }
        out.actorRoster.assign(actors.begin(),actors.begin()+count);
        out.listed = count;
        for (uint32_t a = 0; a < count; ++a) {
            const auto actor = actors[a];
            if (!actor || actor == ownActor || Pointer(actor) != base_ + 0x3118858) continue;
            const auto entity = Pointer(actor + 0x18);
            Vec3 origin{};
            if (!Read(entity + 0x50, origin) || !Finite(origin) ||
                Distance(origin, out.camera) > maxDistance) continue;
            const auto componentCount = Count(entity + 0xb0);
            if (!componentCount || componentCount > 96) continue;
            std::array<uintptr_t, 96> components{};
            if (!Bytes(Pointer(entity + 0xa8), components.data(), componentCount * sizeof(uintptr_t))) continue;
            uintptr_t skeleton = 0;
            for (uint32_t i=0; i<componentCount; ++i)
                if (Pointer(components[i]) == base_ + 0x2ceb330) { skeleton = components[i]; break; }
            if (!skeleton) continue;
            for (unsigned attempt=0; attempt<3; ++attempt) {
                const auto pose = Pointer(skeleton + 0x230);
                const auto resource = Pointer(pose + 0x78);
                const auto boneCount = Count(resource + 0x60);
                if (boneCount < 8 || boneCount > 256) continue;
                const auto positions = Pointer(pose + 0x88);
                const auto hierarchy = Pointer(resource + 0x98);
                ActorPose item;
                item.identity = actor;
                item.origin = origin;
                item.bones.resize(boneCount);
                item.parents.resize(boneCount);
                item.boneIds.resize(boneCount);
                item.boneHashes.resize(boneCount);
                std::array<unsigned char, 256 * 28> descriptors{};
                if (!Bytes(positions, item.bones.data(), boneCount * sizeof(BonePose)) ||
                    !Bytes(hierarchy, descriptors.data(), boneCount * 28)) continue;
                unsigned valid = 0;
                for (uint32_t i=0; i<boneCount; ++i) {
                    std::memcpy(&item.parents[i], descriptors.data() + i*28, sizeof(int16_t));
                    std::memcpy(&item.boneIds[i], descriptors.data() + i*28 + 2, sizeof(int16_t));
                    std::memcpy(&item.boneHashes[i], descriptors.data() + i*28 + 20, sizeof(uint32_t));
                    const auto& bone = item.bones[i];
                    if (Finite(bone.position) && std::abs(bone.w-1.0f)<0.01f &&
                        Distance(bone.position, origin)<4.0f) ++valid;
                }
                // Read again to reject a buffer/resource rotation during the snapshot.
                if (valid < boneCount * 3 / 4 || Pointer(pose + 0x88) != positions ||
                    Pointer(pose + 0x78) != resource || Pointer(skeleton+0x230)!=pose ||
                    Pointer(resource+0x98)!=hierarchy || Count(resource+0x60)!=boneCount) continue;
                out.actors.push_back(std::move(item));
                break;
            }
        }
        out.valid = true;
        out.state = "游戏数据已连接，渲染投影已连接";
        return out;
    }
};

inline bool Project(const Scene& scene, Vec3 point, ImVec2 size, ImVec2& pixel,
                    float* clipDepth = nullptr) {
    if (!std::isfinite(size.x) || !std::isfinite(size.y) || size.x <= 0 || size.y <= 0) return false;
    const auto& m = scene.worldToClip;
    // Match engine RVA 0x839be0: [x y z 1] * worldToClip, then divide by w.
    const float x = point.x*m[0] + point.y*m[4] + point.z*m[8] + m[12];
    const float y = point.x*m[1] + point.y*m[5] + point.z*m[9] + m[13];
    const float w = point.x*m[3] + point.y*m[7] + point.z*m[11] + m[15];
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || w < 0.1f) return false;
    if (clipDepth) *clipDepth = w;
    pixel = {(1.0f+x/w)*size.x*0.5f, (1.0f-y/w)*size.y*0.5f};
    return std::isfinite(pixel.x) && std::isfinite(pixel.y) &&
        std::abs(pixel.x)<size.x*8 && std::abs(pixel.y)<size.y*8;
}
struct RenderStats { unsigned targets=0, lines=0, boxes=0; };
inline int NamedBone(const ActorPose& actor, uint32_t hash) {
    int result = -1;
    if (actor.boneHashes.size() != actor.bones.size()) return result;
    for (size_t i = 0; i < actor.boneHashes.size(); ++i) {
        if (actor.boneHashes[i] != hash) continue;
        if (result >= 0) return -1;
        result = static_cast<int>(i);
    }
    return result;
}
inline bool BonePath(const ActorPose& actor, int parent, int childId, int& child) {
    child=-1;
    if (parent<0 || parent>=static_cast<int>(actor.bones.size())) return false;
    for (size_t i=0;i<actor.bones.size();++i) {
        if (actor.parents[i]!=parent || actor.boneIds[i]!=childId) continue;
        if (child>=0) return false;
        child=static_cast<int>(i);
    }
    return child>=0;
}
inline bool BoneChain(const ActorPose& actor, const int* ids, size_t count,
                      std::vector<int>& chain, std::vector<std::pair<int,int>>& links) {
    chain.clear();
    for (size_t i=0;i<actor.boneIds.size();++i) {
        if (actor.boneIds[i]!=ids[0]) continue;
        if (chain.size()) return false;
        chain.push_back(static_cast<int>(i));
    }
    if (chain.empty()) return false;
    for (size_t n=1;n<count;++n) {
        int child=-1;
        if (!BonePath(actor,chain.back(),ids[n],child)) return false;
        chain.push_back(child);
    }
    for (size_t i=1;i<chain.size();++i) links.emplace_back(chain[i-1],chain[i]);
    return true;
}
inline RenderStats DrawScene(const Scene& scene, bool skeleton, bool boxes,
                             ImU32 skeletonColor, ImU32 boxColor, float maxDistance) {
    RenderStats stats;
    if (!scene.valid) return stats;
    const auto size = ImGui::GetIO().DisplaySize;
    auto* draw = ImGui::GetBackgroundDrawList();
    const ImU32 skeletonOutline = IM_COL32(0,0,0,((skeletonColor>>24)&0xff)*200/255);
    const ImU32 boxOutline = IM_COL32(0,0,0,((boxColor>>24)&0xff)*220/255);
    draw->PushClipRect(ImVec2(0,0), size, true);
    for (const auto& actor : scene.actors) {
        if (GameReader::Distance(actor.origin,scene.camera)>maxDistance) continue;
        ImVec2 low(size.x*8, size.y*8), high(-size.x*8, -size.y*8);
        bool any = false;
        std::vector<ImVec2> pixels(actor.bones.size());
        std::vector<bool> projected(actor.bones.size());
        for (size_t i=0; i<actor.bones.size(); ++i)
            projected[i] = Project(scene, actor.bones[i].position, size, pixels[i]);
        std::array<int,21> bodyBones{};
        bodyBones.fill(-1);
        for (size_t part=0;part<bodyBones.size();++part)
            bodyBones[part]=NamedBone(actor,AimParts[part].hash);
        std::vector<std::pair<int,int>> links;
        std::vector<int> chain;
        constexpr int torso[]{99,81,80,78};
        const bool hasTorso=BoneChain(actor,torso,std::size(torso),chain,links);
        const int headIndex=bodyBones[0], neckIndex=bodyBones[1];
        const bool hasHeadChain=neckIndex>=0 && headIndex>=0 &&
            actor.parents[headIndex]==neckIndex;
        if (hasTorso) {
            // Y3S1 biped hierarchy: hips 99 -> spine 81/80/78; the two
            // shoulder branches share ID 24 and terminate at hand ID 0.
            const int spine2=chain.back();
            // Name hashes from the shipped BONE_NECK/BONE_HEAD table.
            // The root's elevated ID-0 marker is not the animated head.
            if (hasHeadChain && actor.parents[neckIndex]==spine2)
                links.emplace_back(spine2,neckIndex);

            for (const int shoulder : {bodyBones[6],bodyBones[7]}) {
                if (shoulder<0 || actor.parents[shoulder]!=spine2) continue;
                int current=shoulder;
                links.emplace_back(spine2,current);
                for (const int id : {15,7,2,1,0}) {
                    int next=-1;
                    if (!BonePath(actor,current,id,next)) break;
                    links.emplace_back(current,next);current=next;
                }
            }

            const int hips=chain.front();
            for (const int thigh : {bodyBones[14],bodyBones[15]}) {
                if (thigh<0 || actor.parents[thigh]!=hips) continue;
                int knee=-1,ankle=-1,foot=-1;
                if (!BonePath(actor,thigh,2,knee) || !BonePath(actor,knee,1,ankle) ||
                    !BonePath(actor,ankle,0,foot)) continue;
                links.emplace_back(hips,thigh);links.emplace_back(thigh,knee);
                links.emplace_back(knee,ankle);links.emplace_back(ankle,foot);
            }
        }
        // If the standard torso chain is absent, draw only edges whose exact
        // named body-bone endpoints are present and have the recorded parent.
        if (links.empty()) {
            for (const int child : bodyBones) {
                if (child<0) continue;
                const int parent=actor.parents[child];
                if (parent<0 || parent>=static_cast<int>(actor.bones.size())) continue;
                if (std::find(bodyBones.begin(),bodyBones.end(),parent)==bodyBones.end()) continue;
                links.emplace_back(parent,child);
            }
        }
        // Draw only the humanoid core chains. Hand, finger, facial and socket bones are omitted.
        for (const auto& link : links) {
            const int child=link.second,parent=link.first;
            if (!projected[child] || !projected[parent]) continue;
            const float distance=GameReader::Distance(actor.bones[child].position,actor.bones[parent].position);
            if (!std::isfinite(distance)||distance<0.035f||distance>1.15f) continue;
            const auto& p=pixels[child]; const auto& q=pixels[parent];
            if ((p.x<0 && q.x<0) || (p.x>size.x && q.x>size.x) ||
                (p.y<0 && q.y<0) || (p.y>size.y && q.y>size.y)) continue;
            any = true;
            for (const auto point : {p,q}) {
                low.x=std::min(low.x,point.x); low.y=std::min(low.y,point.y);
                high.x=std::max(high.x,point.x); high.y=std::max(high.y,point.y);
            }
            if (skeleton) {
                draw->AddLine(p,q,skeletonOutline,3.2f);
                draw->AddLine(p,q,skeletonColor,1.4f);
                ++stats.lines;
            }
        }
        if (!any) continue;
        ++stats.targets;
        if (hasHeadChain && headIndex>=0 && projected[headIndex]) {
            float depth = 0;
            ImVec2 head{};
            if (Project(scene, actor.bones[headIndex].position, size, head, &depth)) {
                const float focal=size.y*0.5f*scene.projectionScaleY;
                const float radius=std::max(focal*0.105f/depth,2.5f);
                low.x=std::min(low.x,head.x-radius);low.y=std::min(low.y,head.y-radius);
                high.x=std::max(high.x,head.x+radius);high.y=std::max(high.y,head.y+radius);
                if (skeleton && neckIndex>=0 && projected[neckIndex]) {
                    const auto neck=pixels[neckIndex];
                    const float dx=neck.x-head.x,dy=neck.y-head.y;
                    const float length=std::sqrt(dx*dx+dy*dy);
                    if (length>radius) {
                        const ImVec2 rim{head.x+dx*radius/length,head.y+dy*radius/length};
                        draw->AddLine(neck,rim,skeletonOutline,3.2f);
                        draw->AddLine(neck,rim,skeletonColor,1.4f);
                        ++stats.lines;
                    }
                }
                if (skeleton) {
                    draw->AddCircle(head,radius,skeletonOutline,24,3.0f);
                    draw->AddCircle(head,radius,skeletonColor,24,1.3f);
                }
            }
        }
        if (boxes && high.y-low.y>3 && high.x-low.x>1) {
            low.x-=3; low.y-=4; high.x+=3; high.y+=3;
            draw->AddRect(low,high,boxOutline,0,0,3.3f);
            draw->AddRect(low,high,boxColor,0,0,1.3f);
            ++stats.boxes;
        }
    }
    draw->PopClipRect();
    return stats;
}
}
