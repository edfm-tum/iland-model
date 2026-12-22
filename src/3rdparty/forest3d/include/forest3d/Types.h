#pragma once

// =============================================================================
// forest3d — Core Runtime GPU & Scene Data Types
// =============================================================================
// Compact, cache-aligned structs shared between C++ host code, iLand/EcoViz
// adapters, and OpenGL 4.5 SSBO / texture compute shaders.
// =============================================================================

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace forest3d {

// -----------------------------------------------------------------------------
// IEEE 754 binary16 (float16) conversion helpers (portable, branch-minimal)
// -----------------------------------------------------------------------------
inline uint16_t floatToHalf(float value) noexcept {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = (bits >> 16) & 0x8000u;
    int32_t exp = static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x007FFFFFu;

    if (exp <= 0) {
        if (exp < -10) return static_cast<uint16_t>(sign);
        mant = (mant | 0x00800000u) >> (1 - exp);
        return static_cast<uint16_t>(sign | ((mant + 0x00001000u) >> 13));
    }
    if (exp >= 31) {
        if (((bits >> 23) & 0xFFu) == 0xFFu && mant != 0) {
            return static_cast<uint16_t>(sign | 0x7E00u | (mant >> 13));  // NaN
        }
        return static_cast<uint16_t>(sign | 0x7C00u);  // Inf
    }
    // Use '+' (not '|') so mantissa round-up overflow carries cleanly into exponent
    // (and into 0x7C00 Inf when exp == 30).
    const uint32_t rounded = (static_cast<uint32_t>(exp) << 10) + ((mant + 0x00001000u) >> 13);
    return static_cast<uint16_t>(sign | rounded);
}

inline float halfToFloat(uint16_t h) noexcept {
    const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t out = 0;

    if (exp == 0) {
        if (mant == 0) {
            out = sign;
        } else {
            exp = 127 - 14;
            while ((mant & 0x0400u) == 0) {
                mant <<= 1;
                --exp;
            }
            mant &= 0x03FFu;
            out = sign | (exp << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        out = sign | 0x7F800000u | (mant << 13);
    } else {
        out = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
    }

    float f = 0.0f;
    std::memcpy(&f, &out, sizeof(f));
    return f;
}

// -----------------------------------------------------------------------------
// Tree / Deadwood / Sapling Instance State Enums (mirroring iLand DeadTree)
// -----------------------------------------------------------------------------
enum class LifeState : uint8_t {
    Alive        = 0,  // Living tree or sapling
    DeadStanding = 1,  // Standing snag (iLand DeadTree::isStanding() == true)
    DeadLying    = 2,  // Downed / fallen log (iLand DeadTree::isStanding() == false)
    Stump        = 3,  // Cut or heavily decayed stump
};

enum class DeathReason : uint8_t {
    None       = 0,
    Normal     = 1,  // Background / competition mortality
    BarkBeetle = 2,  // Bark beetle (red -> grey stage)
    Wind       = 3,  // Windthrow / snap (eligible for root-plate log)
    Fire       = 4,  // Wildfire (scorched / charred tint)
    Management = 5,  // Harvest / thinning / cut stump
};

enum TreeFlagMasks : uint16_t {
    TREE_FLAG_STATE_MASK       = 0x0003u,  // bits 0..1: LifeState
    TREE_FLAG_DECAY_SHIFT      = 2u,       // bits 2..4: decay class (0=alive, 1..5=iLand I..V)
    TREE_FLAG_DECAY_MASK       = 0x001Cu,
    TREE_FLAG_REASON_SHIFT     = 5u,       // bits 5..7: DeathReason (0..5)
    TREE_FLAG_REASON_MASK      = 0x00E0u,
    TREE_FLAG_WOOD_ONLY        = 1u << 8,  // Skip foliage submeshes (winter deciduous / defoliated)
    TREE_FLAG_CONFORM_TERRAIN  = 1u << 9,  // Align pitch/roll to terrain normal (lying logs)
    TREE_FLAG_SELECTED         = 1u << 10, // Picking / UI highlight
    TREE_FLAG_TINT_SHIFT       = 11u,      // bits 11..15: 5-bit tint palette ID (0..31)
    TREE_FLAG_TINT_MASK        = 0xF800u,
};

inline uint16_t packTreeFlags(LifeState state,
                              uint8_t decayClass = 0,
                              DeathReason reason = DeathReason::None,
                              bool woodOnly = false,
                              bool conformTerrain = false,
                              bool selected = false,
                              uint8_t tintId = 0) noexcept {
    uint16_t f = static_cast<uint16_t>(static_cast<uint8_t>(state) & 0x3u);
    f |= static_cast<uint16_t>((decayClass & 0x7u) << TREE_FLAG_DECAY_SHIFT);
    f |= static_cast<uint16_t>((static_cast<uint8_t>(reason) & 0x7u) << TREE_FLAG_REASON_SHIFT);
    if (woodOnly)       f |= TREE_FLAG_WOOD_ONLY;
    if (conformTerrain) f |= TREE_FLAG_CONFORM_TERRAIN;
    if (selected)       f |= TREE_FLAG_SELECTED;
    f |= static_cast<uint16_t>((tintId & 0x1Fu) << TREE_FLAG_TINT_SHIFT);
    return f;
}

inline LifeState   treeFlagLifeState(uint16_t f)   noexcept { return static_cast<LifeState>(f & TREE_FLAG_STATE_MASK); }
inline uint8_t     treeFlagDecayClass(uint16_t f)  noexcept { return static_cast<uint8_t>((f & TREE_FLAG_DECAY_MASK) >> TREE_FLAG_DECAY_SHIFT); }
inline DeathReason treeFlagDeathReason(uint16_t f) noexcept { return static_cast<DeathReason>((f & TREE_FLAG_REASON_MASK) >> TREE_FLAG_REASON_SHIFT); }
inline uint8_t     treeFlagTintId(uint16_t f)      noexcept { return static_cast<uint8_t>((f & TREE_FLAG_TINT_MASK) >> TREE_FLAG_TINT_SHIFT); }

// Pack 8-bit sRGB RGBA channels into canonical 0xRRGGBBAA uint32 for ForestRenderer::setTintPalette().
inline constexpr uint32_t packTintRgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255u) noexcept {
    return (static_cast<uint32_t>(r) << 24u) |
           (static_cast<uint32_t>(g) << 16u) |
           (static_cast<uint32_t>(b) << 8u)  |
           static_cast<uint32_t>(a);
}

// -----------------------------------------------------------------------------
// Compact 16-Byte GPU Instance (Tree, Sapling, Standing Snag, or Lying Log)
// -----------------------------------------------------------------------------
// 1.14M instances = 18.24 MB in a single GPU SSBO (< 5 ms upload).
// Coordinates (qx, qy, qz) are tile-local UNORM16 mapped via TreeTileHeader
// (sub-centimeter precision on 500 m spatial tiles).
// For standing trees / saplings / snags:
//   height_f16 = vertical height (m), radius_f16 = crown radius (m),
//   yaw_u8 = Y-axis rotation (0..255 -> 0..2pi), aux_u8 = lean / variation.
// For lying logs (LifeState::DeadLying):
//   height_f16 = log length (m), radius_f16 = butt stem radius (m),
//   yaw_u8 = fall direction azimuth (0..255 -> 0..2pi), aux_u8 = roll / sink depth.
// -----------------------------------------------------------------------------
struct TreeInstance {
    uint16_t qx;
    uint16_t qy;
    uint16_t qz;
    uint16_t height_f16;
    uint16_t radius_f16;
    uint16_t model_id;   // Prototype index in PakPrototypeDesc (0..65535)
    uint8_t  yaw_u8;     // Azimuth rotation [0..255] -> [0..360 deg)
    uint8_t  aux_u8;     // Lean angle / fall roll / per-instance color variation
    uint16_t flags;      // TreeFlagMasks
};
static_assert(sizeof(TreeInstance) == 16, "TreeInstance must be exactly 16 bytes");

// -----------------------------------------------------------------------------
// Tile Spatial Quantization Header (32 bytes, GPU UBO/SSBO compatible)
// -----------------------------------------------------------------------------
struct TreeTileHeader {
    float    origin[3];        // Tile world-space minimum corner (x, y, z)
    float    extent[3];        // Tile world-space size (sx, sy, sz)
    uint32_t instance_offset;  // Start index in flat TreeInstance SSBO
    uint32_t instance_count;   // Number of TreeInstances in this tile
};
static_assert(sizeof(TreeTileHeader) == 32, "TreeTileHeader must be exactly 32 bytes");

inline uint16_t quantizeCoord16(float value, float origin, float extent) noexcept {
    if (extent <= 1e-6f) return 0;
    const float t = std::clamp((value - origin) / extent, 0.0f, 1.0f);
    return static_cast<uint16_t>(std::lround(t * 65535.0f));
}

inline float dequantizeCoord16(uint16_t q, float origin, float extent) noexcept {
    return origin + (static_cast<float>(q) / 65535.0f) * extent;
}

// -----------------------------------------------------------------------------
// 2x2 m Understory Cell (8 bytes -> GL_RG32UI 2D Texture)
// -----------------------------------------------------------------------------
// Supports up to 3 co-occurring understory Plant Functional Types (PFTs) per
// 2x2 m cell (e.g., short grass + fern + deciduous bush), each carrying:
//   - pft_id     (6 bits: 0 = empty, 1..63 -> PakUnderstoryPftDesc)
//   - size_state (3 bits: 0..7 size / development state)
//   - cover      (7 bits: 0..127 -> 0..100% fractional cover)
// Plus local 2 m light availability (LIF, 0..255) and cell flags.
//
// Memory footprint for 2,500 ha (2500 x 2500 cells at 2 m): 50 MB VRAM.
// Current iLand GrassCover maps cleanly to layer 0 via fromLegacyGrassCover().
// -----------------------------------------------------------------------------
struct UnderstoryCell {
    uint16_t layers[3];  // 3 co-occurring (pft_id:6, size_state:3, cover:7) layers
    uint8_t  lif_u8;     // iLand 2 m LIF light level (0..255 -> 0.0..1.0)
    uint8_t  flags_u8;   // Cell flags (bit0=valid, bit1=scorched, bit2=wet, bit3=litter)
};
static_assert(sizeof(UnderstoryCell) == 8, "UnderstoryCell must be exactly 8 bytes");

enum UnderstoryCellFlags : uint8_t {
    UNDERSTORY_CELL_VALID    = 1u << 0,
    UNDERSTORY_CELL_SCORCHED = 1u << 1,
    UNDERSTORY_CELL_WET      = 1u << 2,
    UNDERSTORY_CELL_LITTER   = 1u << 3,
};

inline uint16_t packUnderstoryLayer(uint8_t pftId, uint8_t sizeState, float cover01) noexcept {
    if (pftId == 0 || !std::isfinite(cover01)) return 0;
    const uint16_t p = static_cast<uint16_t>(std::min<uint8_t>(pftId, 63u));
    const uint16_t s = static_cast<uint16_t>(std::min<uint8_t>(sizeState, 7u));
    const uint16_t c = static_cast<uint16_t>(std::lround(std::clamp(cover01, 0.0f, 1.0f) * 127.0f)) & 0x7Fu;
    return static_cast<uint16_t>(p | (s << 6) | (c << 9));
}

inline void unpackUnderstoryLayer(uint16_t packed, uint8_t& pftId, uint8_t& sizeState, float& cover01) noexcept {
    pftId     = static_cast<uint8_t>(packed & 0x3Fu);
    sizeState = static_cast<uint8_t>((packed >> 6) & 0x07u);
    cover01   = static_cast<float>((packed >> 9) & 0x7Fu) / 127.0f;
}

// Adapter for iLand's current 2 m GrassCover (single scalar 0..1) into UnderstoryCell.
inline UnderstoryCell makeLegacyGrassCell(float grassCover01, float lif01, uint8_t grassPftId = 1) noexcept {
    UnderstoryCell cell{};
    cell.lif_u8 = static_cast<uint8_t>(std::lround(std::clamp(lif01, 0.0f, 1.0f) * 255.0f));
    cell.flags_u8 = UNDERSTORY_CELL_VALID;
    if (grassCover01 > 0.02f) {
        const uint8_t sz = (grassCover01 < 0.35f) ? 0u : ((grassCover01 < 0.70f) ? 1u : 2u);
        cell.layers[0] = packUnderstoryLayer(grassPftId, sz, grassCover01);
    }
    return cell;
}

// 8-step nominal height ladders (size_state 0..7) mapped onto the 3 baked pak prototypes (S0, S1, S2).
// Base pak PFT IDs: 1=grass, 2=sedge, 3=forb, 4=fern, 5=dwarf_shrub, 6=shrub.
inline const float* understorySizeStateHeights(uint8_t basePakPftId) noexcept {
    static constexpr float kGrass[8]      = {0.12f, 0.22f, 0.35f, 0.50f, 0.70f, 0.90f, 1.15f, 1.40f};
    static constexpr float kSedge[8]      = {0.12f, 0.20f, 0.32f, 0.45f, 0.60f, 0.78f, 1.00f, 1.25f};
    static constexpr float kForb[8]       = {0.12f, 0.22f, 0.35f, 0.50f, 0.70f, 0.95f, 1.25f, 1.60f};
    static constexpr float kFern[8]       = {0.15f, 0.28f, 0.45f, 0.65f, 0.90f, 1.15f, 1.45f, 1.80f};
    static constexpr float kDwarfShrub[8] = {0.12f, 0.22f, 0.35f, 0.50f, 0.68f, 0.88f, 1.10f, 1.35f};
    static constexpr float kShrub[8]      = {0.25f, 0.55f, 0.95f, 1.45f, 2.00f, 2.60f, 3.25f, 3.95f};
    switch (basePakPftId) {
    case 2: return kSedge;
    case 3: return kForb;
    case 4: return kFern;
    case 5: return kDwarfShrub;
    case 6: return kShrub;
    default: return kGrass;
    }
}

inline uint8_t understorySizeStateToPakSlot(uint8_t sizeState, uint8_t numPakStates) noexcept {
    if (numPakStates <= 1u) return 0u;
    if (numPakStates == 2u) return (sizeState < 4u) ? 0u : 1u;
    // Map 0..1 -> S0, 2..3 -> S1, 4..7 -> S2 (clamped to numPakStates - 1)
    const uint8_t s = (sizeState < 2u) ? 0u : ((sizeState < 4u) ? 1u : 2u);
    return std::min<uint8_t>(s, static_cast<uint8_t>(numPakStates - 1u));
}

inline uint8_t quantizeUnderstorySizeState(uint8_t basePakPftId, float heightM) noexcept {
    const float* h = understorySizeStateHeights(basePakPftId);
    uint8_t best = 0u;
    float bestErr = std::fabs(heightM - h[0]);
    for (uint8_t i = 1u; i < 8u; ++i) {
        const float err = std::fabs(heightM - h[i]);
        if (err < bestErr) {
            bestErr = err;
            best = i;
        }
    }
    return best;
}

// Runtime understory PFT descriptor mapping a 1-based cell pft_id (1..63) to a baked archetype
// with optional sRGB tint color and render distance overrides.
struct UnderstoryPftEntry {
    uint8_t basePakPftId          = 1;     // 1-based PakUnderstoryPftDesc index (1=grass..6=shrub)
    bool    hasColorOverride      = false;
    uint8_t colorRgba[4]          = {0, 0, 0, 0}; // sRGB tint color when hasColorOverride == true
    float   maxRenderDistOverride = 0.0f;  // <= 0 uses base archetype max_render_dist
};

// -----------------------------------------------------------------------------
// 2x2 m Sapling Regeneration Cell (8 bytes -> GL_RG32UI 2D Texture)
// -----------------------------------------------------------------------------
// Mirrors iLand's 2x2 m SaplingCell (up to 4 dominant cohorts < 4.0 m per cell).
// Each 16-bit slot packs:
//   - species_id (6 bits: 0 = empty, 1..63 -> PakSpeciesDesc + 1)
//   - height_5cm (7 bits: 0..127 -> 0.00..6.35 m in 5 cm increments)
//   - aux_flags  (3 bits: bit0=sprout, bit1=browsed, bit2=dense_cohort)
// GPU compute shader scatters sapling prototypes (AssetCategory::Sapling) from
// trees.pak within camera range (~150-300 m) using zero per-sapling CPU RAM.
// -----------------------------------------------------------------------------
#ifdef slots
#  pragma push_macro("slots")
#  undef slots
#  define F3D_RESTORE_SLOTS_MACRO 1
#endif
struct SaplingCellGPU {
    uint16_t slots[4];
    uint16_t& slot(int i) noexcept { return slots[i]; }
    uint16_t  slot(int i) const noexcept { return slots[i]; }
};
#ifdef F3D_RESTORE_SLOTS_MACRO
#  pragma pop_macro("slots")
#  undef F3D_RESTORE_SLOTS_MACRO
#endif
static_assert(sizeof(SaplingCellGPU) == 8, "SaplingCellGPU must be exactly 8 bytes");

inline uint16_t packSaplingSlot(uint8_t speciesId1Based,
                                float heightMeters,
                                bool isSprout = false,
                                bool isBrowsed = false,
                                bool isDense = false) noexcept {
    if (speciesId1Based == 0 || !std::isfinite(heightMeters) || heightMeters <= 0.0f) return 0;
    const uint16_t sp = static_cast<uint16_t>(std::min<uint8_t>(speciesId1Based, 63u));
    const uint16_t h5 = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(std::lround(heightMeters * 20.0f)), 1, 127));
    uint16_t fl = 0;
    if (isSprout)  fl |= 1u;
    if (isBrowsed) fl |= 2u;
    if (isDense)   fl |= 4u;
    return static_cast<uint16_t>(sp | (h5 << 6) | (fl << 13));
}

inline void unpackSaplingSlot(uint16_t packed,
                              uint8_t& speciesId1Based,
                              float& heightMeters,
                              uint8_t& auxFlags) noexcept {
    speciesId1Based = static_cast<uint8_t>(packed & 0x3Fu);
    heightMeters    = static_cast<float>((packed >> 6) & 0x7Fu) * 0.05f;
    auxFlags        = static_cast<uint8_t>((packed >> 13) & 0x07u);
}

// -----------------------------------------------------------------------------
// Camera Keyframe & Render Settings (used by ForestRenderer & viewer)
// -----------------------------------------------------------------------------
struct CameraKeyframe {
    float time_sec    = 0.0f;
    float pos[3]      = {0.0f, 50.0f, 100.0f};
    float target[3]   = {0.0f, 0.0f, 0.0f};
    float fov_deg     = 50.0f;
};

struct RenderSettings {
    float sun_azimuth_deg   = 145.0f;
    float sun_elevation_deg = 38.0f;
    float fog_density       = 0.00012f;
    float wind_strength     = 0.35f;
    float season_day_of_yr  = 180.0f;  // 1..365 (drives autumn tint & deciduous leaf-off)
    float lod_bias          = 1.35f;
    bool  enable_shadows       = true;
    bool  enable_ssao          = true;
    bool  enable_trees         = true;
    bool  enable_saplings      = true;
    bool  enable_dead_standing = true;
    bool  enable_dead_lying    = true;
    bool  enable_understory    = true;
    bool  enable_deadwood      = true;  // Master deadwood switch (combined with enable_dead_standing / enable_dead_lying)

    // Per-instance 32-slot GPU color over-tinting (TreeInstance::flags tintId 1..31)
    float tint_strength            = 0.0f;   // 0.0 = natural, 1.0 = full over-tint
    float tint_foliage_weight      = 1.0f;   // Multiplier applied to foliage & impostor canopies
    float tint_wood_weight         = 0.35f;  // Multiplier applied to trunks, branches & deadwood
    bool  highlight_dim_unselected = false;  // Dim & desaturate instances without TREE_FLAG_SELECTED

    // Extended atmosphere, lighting & grading controls
    float exposure          = 1.0f;
    float contrast          = 1.0f;
    float saturation        = 1.05f;
    float sun_intensity     = 1.0f;
    float ambient_intensity = 1.0f;
    float shadow_strength   = 0.85f;
    float ssao_strength     = 0.45f;
    float sky_turbidity     = 0.35f;
    float fog_height_falloff = 1.0f;
    float foliage_warmth    = 0.0f;
};

}  // namespace forest3d
