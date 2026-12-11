#pragma once
#include <cstdint>
namespace rainbow {
// Named bone hashes recovered from the shipped data table at RVA 0x3b7bc80.
// See research/aim_bone_catalog.json for exact entry and string addresses.
enum class AimPart { Head, Neck, Chest, Pelvis, Count = 98 };
struct AimPartOption { const char* label; uint32_t hash; };
inline constexpr AimPartOption AimParts[] = {
    {"头部", 0x7c159a2u}, // BONE_HEAD
    {"颈部", 0x8023796du}, // BONE_NECK
    {"胸部", 0x1630abf4u}, // BONE_SPINE2
    {"骨盆", 0xded10611u}, // BONE_HIPS
    {"上腹部", 0x8f39fa4eu}, // BONE_SPINE1
    {"腰部", 0x530ec1cbu}, // BONE_SPINE
    {"左肩", 0x2d4660a8u}, // BONE_LEFTSHOULDER
    {"右肩", 0xf60647e5u}, // BONE_RIGHTSHOULDER
    {"左上臂", 0xeb830adau}, // BONE_LEFTARM
    {"右上臂", 0x6bb3f727u}, // BONE_RIGHTARM
    {"左肘／前臂", 0x89b93a80u}, // BONE_LEFTFOREARM
    {"右肘／前臂", 0x7257a1aau}, // BONE_RIGHTFOREARM
    {"左手／手腕", 0xb675f36cu}, // BONE_LEFTHAND
    {"右手／手腕", 0x75f94d30u}, // BONE_RIGHTHAND
    {"左大腿", 0x176183f0u}, // BONE_LEFTUPLEG
    {"右大腿", 0x757f1291u}, // BONE_RIGHTUPLEG
    {"左膝／小腿", 0x60df401u}, // BONE_LEFTLEG
    {"右膝／小腿", 0x863d09fcu}, // BONE_RIGHTLEG
    {"左脚／脚踝", 0x58988870u}, // BONE_LEFTFOOT
    {"右脚／脚踝", 0x9b14362cu}, // BONE_RIGHTFOOT
    {"左脚趾", 0xb95094e1u}, // BONE_LEFTTOEBASE
    {"右脚趾", 0x42be0fcbu}, // BONE_RIGHTTOEBASE
    {"左拇指 第1节", 0x78f4e1acu}, // BONE_LEFTHANDTHUMB1
    {"左拇指 第2节", 0xe1fdb016u}, // BONE_LEFTHANDTHUMB2
    {"左拇指 第3节", 0x96fa8080u}, // BONE_LEFTHANDTHUMB3
    {"左食指 第1节", 0x1e679ed0u}, // BONE_LEFTHANDINDEX1
    {"左食指 第2节", 0x876ecf6au}, // BONE_LEFTHANDINDEX2
    {"左食指 第3节", 0xf069fffcu}, // BONE_LEFTHANDINDEX3
    {"左中指 第1节", 0x911fbacfu}, // BONE_LEFTHANDMIDDLE1
    {"左中指 第2节", 0x816eb75u}, // BONE_LEFTHANDMIDDLE2
    {"左中指 第3节", 0x7f11dbe3u}, // BONE_LEFTHANDMIDDLE3
    {"左无名指 第1节", 0xd34048cfu}, // BONE_LEFTHANDRING1
    {"左无名指 第2节", 0x4a491975u}, // BONE_LEFTHANDRING2
    {"左无名指 第3节", 0x3d4e29e3u}, // BONE_LEFTHANDRING3
    {"左小指 第1节", 0xf4a6edbcu}, // BONE_LEFTHANDPINKY1
    {"左小指 第2节", 0x6dafbc06u}, // BONE_LEFTHANDPINKY2
    {"左小指 第3节", 0x1aa88c90u}, // BONE_LEFTHANDPINKY3
    {"右拇指 第1节", 0x9829becfu}, // BONE_RIGHTHANDTHUMB1
    {"右拇指 第2节", 0x120ef75u}, // BONE_RIGHTHANDTHUMB2
    {"右拇指 第3节", 0x7627dfe3u}, // BONE_RIGHTHANDTHUMB3
    {"右食指 第1节", 0xfebac1b3u}, // BONE_RIGHTHANDINDEX1
    {"右食指 第2节", 0x67b39009u}, // BONE_RIGHTHANDINDEX2
    {"右食指 第3节", 0x10b4a09fu}, // BONE_RIGHTHANDINDEX3
    {"右中指 第1节", 0x45445772u}, // BONE_RIGHTHANDMIDDLE1
    {"右中指 第2节", 0xdc4d06c8u}, // BONE_RIGHTHANDMIDDLE2
    {"右中指 第3节", 0xab4a365eu}, // BONE_RIGHTHANDMIDDLE3
    {"右无名指 第1节", 0xdbf635c5u}, // BONE_RIGHTHANDRING1
    {"右无名指 第2节", 0x42ff647fu}, // BONE_RIGHTHANDRING2
    {"右无名指 第3节", 0x35f854e9u}, // BONE_RIGHTHANDRING3
    {"右小指 第1节", 0x147bb2dfu}, // BONE_RIGHTHANDPINKY1
    {"右小指 第2节", 0x8d72e365u}, // BONE_RIGHTHANDPINKY2
    {"右小指 第3节", 0xfa75d3f3u}, // BONE_RIGHTHANDPINKY3
    {"面部：TEMPLE_R", 0xdfff7b8du}, // BONE_FX_TEMPLE_R
    {"面部：TEMPLE_L", 0x25f046eeu}, // BONE_FX_TEMPLE_L
    {"面部：NOSE_R", 0x40498122u}, // BONE_FX_NOSE_R
    {"面部：NOSE_M", 0xcd418cd7u}, // BONE_FX_NOSE_M
    {"面部：NOSE_L", 0xba46bc41u}, // BONE_FX_NOSE_L
    {"面部：MOUTH_UR", 0x5e0f376eu}, // BONE_FX_MOUTH_UR
    {"面部：MOUTH_UL", 0xa4000a0du}, // BONE_FX_MOUTH_UL
    {"面部：MOUTH_U", 0xdea4100cu}, // BONE_FX_MOUTH_U
    {"面部：MOUTH_R", 0x40c085afu}, // BONE_FX_MOUTH_R
    {"面部：MOUTH_L", 0xbacfb8ccu}, // BONE_FX_MOUTH_L
    {"面部：JAW_R1", 0xa363c4ebu}, // BONE_FX_JAW_R1
    {"面部：JAW_M", 0x5da6e280u}, // BONE_FX_JAW_M
    {"面部：TONGUE", 0x942592d4u}, // BONE_FX_TONGUE
    {"面部：MOUTH_DR", 0xdd6147eu}, // BONE_FX_MOUTH_DR
    {"面部：MOUTH_DL", 0xf7d9291du}, // BONE_FX_MOUTH_DL
    {"面部：MOUTH_D", 0xb41430feu}, // BONE_FX_MOUTH_D
    {"面部：JAW_R2", 0x3a6a9551u}, // BONE_FX_JAW_R2
    {"面部：JAW_L2", 0xee2baa8eu}, // BONE_FX_JAW_L2
    {"面部：CHIN_R", 0x7d0616f6u}, // BONE_FX_CHIN_R
    {"面部：CHIN_M", 0xf00e1b03u}, // BONE_FX_CHIN_M
    {"面部：CHIN_L", 0x87092b95u}, // BONE_FX_CHIN_L
    {"面部：JAW_L1", 0x7722fb34u}, // BONE_FX_JAW_L1
    {"面部：EYELID_RU", 0xfddd5cd4u}, // BONE_FX_EYELID_RU
    {"面部：EYELID_RD", 0x976d7c26u}, // BONE_FX_EYELID_RD
    {"面部：EYELID_LU", 0x299c630bu}, // BONE_FX_EYELID_LU
    {"面部：EYELID_LD", 0x432c43f9u}, // BONE_FX_EYELID_LD
    {"面部：EYEBROW_R2", 0xf7774fcdu}, // BONE_FX_EYEBROW_R2
    {"面部：EYEBROW_R1", 0x6e7e1e77u}, // BONE_FX_EYEBROW_R1
    {"面部：EYEBROW_M", 0x977aed75u}, // BONE_FX_EYEBROW_M
    {"面部：EYEBROW_L2", 0x23367012u}, // BONE_FX_EYEBROW_L2
    {"面部：EYEBROW_L1", 0xba3f21a8u}, // BONE_FX_EYEBROW_L1
    {"面部：EYE_R", 0xd8f170cau}, // BONE_FX_EYE_R
    {"面部：EYE_L", 0x22fe4da9u}, // BONE_FX_EYE_L
    {"面部：EAR_R", 0x5435ba4fu}, // BONE_FX_EAR_R
    {"面部：EAR_L", 0xae3a872cu}, // BONE_FX_EAR_L
    {"面部：CHEEK_R4", 0x29515a3fu}, // BONE_FX_CHEEK_R4
    {"面部：CHEEK_R3", 0xb735cf9cu}, // BONE_FX_CHEEK_R3
    {"面部：CHEEK_R2", 0xc032ff0au}, // BONE_FX_CHEEK_R2
    {"面部：CHEEK_R1", 0x593baeb0u}, // BONE_FX_CHEEK_R1
    {"面部：CHEEK_L4", 0xfd1065e0u}, // BONE_FX_CHEEK_L4
    {"面部：CHEEK_L3", 0x6374f043u}, // BONE_FX_CHEEK_L3
    {"面部：CHEEK_L2", 0x1473c0d5u}, // BONE_FX_CHEEK_L2
    {"面部：CHEEK_L1", 0x8d7a916fu}, // BONE_FX_CHEEK_L1
    {"面部：THROAT", 0x76c700fcu}, // BONE_FX_THROAT
    {"面部：TEETH_DOWN", 0x9e64f428u}, // BONE_FX_TEETH_DOWN
    {"面部：CHIN_UP", 0x99e55949u}, // BONE_FX_CHIN_UP
};
inline constexpr int AimSelectablePartCount = 22;
inline constexpr bool IsAimSelectablePart(AimPart part) {
    const int index=static_cast<int>(part);
    return index>=0 && index<AimSelectablePartCount;
}
static_assert(sizeof(AimParts)/sizeof(AimParts[0]) == static_cast<unsigned>(AimPart::Count));
}
