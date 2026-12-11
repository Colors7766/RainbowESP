#pragma once
#include <limits>
#include "game_reader.h"
#include "settings.h"

namespace rainbow {
struct AimTarget {
    uintptr_t identity = 0;
    ImVec2 pixel{};
    Vec3 world{};        // world-space position of the locked bone
    float angle = 0;
    float distance = 0;  // metres from camera
    float yaw = 0;       // horizontal angle from camera forward (radians, + = right)
    float pitch = 0;     // vertical angle from camera forward (radians, + = up)
    bool valid = false;
    bool gone = false;
};
inline float AimHalfAngle(const AimSettings& settings) {
    return std::clamp(settings.fov,1.0f,179.8f)*0.00872664626f;
}
inline ImVec2 AimFovRadii(const Scene& scene, const AimSettings& settings, ImVec2 size) {
    const float tangent=std::tan(AimHalfAngle(settings));
    return {size.x*0.5f*scene.projectionScaleX*tangent,
            size.y*0.5f*scene.projectionScaleY*tangent};
}
inline AimTarget SelectAimTarget(const Scene& scene, const AimSettings& settings,
                                 ImVec2 size, uintptr_t previous=0) {
    AimTarget best{};
    best.identity=previous;
    if (!scene.valid || !std::isfinite(settings.fov) || !std::isfinite(settings.distance) ||
        settings.distance<=0 || settings.part<AimPart::Head || settings.part>=AimPart::Count) return best;
    // A dead operator loses its skeleton: the actor entity may briefly remain
    // in the roster, but it stops appearing in scene.actors (which only holds
    // entities whose bones could be read). Detect death by the disappearance of
    // the locked target's bones, not just its roster entry, so the aim switches
    // to the nearest surviving enemy as soon as the corpse's skeleton is gone.
    if (previous) {
        const bool inRoster = !scene.actorRoster.empty() &&
            std::find(scene.actorRoster.begin(),scene.actorRoster.end(),previous)!=scene.actorRoster.end();
        const bool hasBones = std::any_of(scene.actors.begin(),scene.actors.end(),
            [previous](const ActorPose& a){ return a.identity==previous; });
        if (!inRoster || !hasBones) {
            best.gone=true;
            return best;
        }
    }
    float bestPixelDistance=std::numeric_limits<float>::infinity();
    const auto hash=AimParts[static_cast<int>(settings.part)].hash;
    for (const auto& actor : scene.actors) {
        if (previous && actor.identity!=previous) continue;
        const int index=NamedBone(actor,hash);
        if (index<0) continue;
        const auto& bone=actor.bones[index];
        if (!std::isfinite(bone.w) || std::abs(bone.w-1.0f)>0.01f) continue;
        const auto point=bone.position;
        const float distance=GameReader::Distance(point,scene.camera);
        if (!std::isfinite(distance) || distance<0.1f || distance>settings.distance) continue;
        const Vec3 d{point.x-scene.camera.x,point.y-scene.camera.y,point.z-scene.camera.z};
        const auto dot=[&](Vec3 v){return d.x*v.x+d.y*v.y+d.z*v.z;};
        const float forward=dot(scene.forward),right=dot(scene.right),up=dot(scene.up);
        if (!std::isfinite(forward) || forward<=0) continue;
        const float angle=std::atan2(std::sqrt(right*right+up*up),forward);
        if (!std::isfinite(angle) || (!previous && angle>AimHalfAngle(settings))) continue;
        // Per-axis angles in camera space: yaw (horizontal) and pitch (vertical).
        const float yaw=std::atan2(right,forward);
        const float pitch=std::atan2(up,forward);
        ImVec2 pixel{};
        if (!Project(scene,point,size,pixel)) continue;
        if (!previous && (pixel.x<0 || pixel.y<0 || pixel.x>size.x || pixel.y>size.y)) continue;
        AimTarget candidate{actor.identity,pixel,point,angle,distance,yaw,pitch,true};
        if (previous) return candidate;
        const float dx=pixel.x-size.x*0.5f,dy=pixel.y-size.y*0.5f;
        const float pixelDistance=dx*dx+dy*dy;
        if (std::isfinite(pixelDistance) && pixelDistance<bestPixelDistance) {
            best=candidate;bestPixelDistance=pixelDistance;
        }
    }
    return best;
}

inline void DrawAimFov(const Scene& scene, const AimSettings& settings) {
    if (!scene.valid || !settings.showFov || !std::isfinite(settings.fov)) return;
    const auto size=ImGui::GetIO().DisplaySize;
    const auto radii=AimFovRadii(scene,settings,size);
    if (!std::isfinite(radii.x) || !std::isfinite(radii.y) || radii.x<=0 || radii.y<=0) return;
    auto* draw=ImGui::GetBackgroundDrawList();
    draw->PushClipRect(ImVec2(0,0),size,true);
    constexpr int segments=128;
    ImVec2 points[segments]{};
    for (int i=0;i<segments;++i) {
        const float angle=6.28318530718f*static_cast<float>(i)/segments;
        points[i]={size.x*0.5f+radii.x*std::cos(angle),size.y*0.5f+radii.y*std::sin(angle)};
    }
    draw->AddPolyline(points,segments,IM_COL32(0,0,0,180),ImDrawFlags_Closed,3.0f);
    draw->AddPolyline(points,segments,IM_COL32(240,240,240,220),ImDrawFlags_Closed,1.0f);
    draw->PopClipRect();
}
}
