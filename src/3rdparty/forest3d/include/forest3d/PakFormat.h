#pragma once

// =============================================================================
// forest3d — Binary Asset Pack Format (trees.pak)
// =============================================================================
// Self-contained, little-endian, versioned binary container storing:
//   - Living canopy trees (>= 4 m, closed & open-canopy variants)
//   - Living saplings (< 4 m, 0.05 m .. 4.0 m)
//   - Dead trees: standing snags (decay classes 1..5, intact / broken / stump)
//   - Dead trees: lying / downed deadwood logs (decay classes 1..5, +X axis,
//                 optional windthrow root plate)
//   - Future 2x2 m understory vegetation (PFTs x size states: grasses, sedges,
//     forbs, ferns, dwarf shrubs, bushes)
//
// Each prototype stores up to 4 LODs:
//   LOD 0 (0 - 40 m):    Decimated wood + stratified intact foliage cards
//   LOD 1 (40 - 150 m):  Simplified trunk/limbs + scaled foliage clusters
//   LOD 2 (150 - 450 m): Lightweight 3D crown slices + trunk core
//   LOD 3 (450 m+):      8x8 hemisphere octahedral impostor atlas
//                        (Albedo+Alpha sRGB BC7 + Normal+Depth linear BC7)
//
// All structs are explicitly padded and static_assert verified so C++17 and
// Python (tools/bake_assets.py) match byte-for-byte.
// =============================================================================

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace forest3d {

// Magic bytes: "F3DP" (Forest3D Pack) in little-endian
constexpr uint32_t PAK_MAGIC = 0x50443346u;
constexpr uint16_t PAK_VERSION_MAJOR = 1;
constexpr uint16_t PAK_VERSION_MINOR = 0;

constexpr uint32_t PAK_MAX_LODS = 4;
constexpr uint32_t PAK_MAX_PFT_SIZE_STATES = 8;
constexpr uint32_t PAK_INVALID_INDEX_U32 = 0xFFFFFFFFu;
constexpr uint16_t PAK_INVALID_INDEX_U16 = 0xFFFFu;

// -----------------------------------------------------------------------------
// Header feature flags
// -----------------------------------------------------------------------------
enum PakHeaderFlags : uint32_t {
    PAK_FLAG_ZSTD_BLOBS        = 1u << 0,
    PAK_FLAG_HAS_DEADWOOD      = 1u << 1,
    PAK_FLAG_HAS_UNDERSTORY    = 1u << 2,
    PAK_FLAG_HAS_SAPLINGS      = 1u << 3,
    PAK_FLAG_BC7_TEXTURES      = 1u << 4,
};

// -----------------------------------------------------------------------------
// Asset & submesh classifications
// -----------------------------------------------------------------------------
enum class AssetCategory : uint8_t {
    Tree         = 0,  // Living tree >= 4.0 m
    Sapling      = 1,  // Living tree <  4.0 m (0.05 m .. 4.0 m)
    DeadStanding = 2,  // Standing deadwood / snag (decay class 1..5)
    DeadLying    = 3,  // Lying / downed deadwood log (canonical +X axis, decay 1..5)
    Understory   = 4,  // 2 m understory PFT x size state (grass, forb, fern, shrub...)
};

enum class SubmeshRole : uint8_t {
    WoodTrunk         = 0,  // Main stem / log body
    WoodBranch        = 1,  // Primary/secondary limbs & twigs
    Foliage           = 2,  // Living leaf / needle alpha-cutout cards
    DeadFoliage       = 3,  // Persistent dead/red needles or dry twigs
    UnderstoryFoliage = 4,  // Grass blades, herb leaves, fern fronds, shrub leaves
    UnderstoryWood    = 5,  // Woody stems of shrubs / dwarf shrubs
    CrownSlice        = 6,  // LOD2 volumetric 3D crown slice cards
    RootPlate         = 7,  // Windthrow upturned root plate on lying logs
};

enum class GrowthForm : uint8_t {
    Grass      = 0,
    Sedge      = 1,
    Forb       = 2,
    Fern       = 3,
    DwarfShrub = 4,
    Shrub      = 5,
    Moss       = 6,
    Litter     = 7,
};

enum class TexFormat : uint8_t {
    RGBA8_UNORM = 0,  // GL_RGBA8
    RGBA8_SRGB  = 1,  // GL_SRGB8_ALPHA8
    BC7_UNORM   = 2,  // GL_COMPRESSED_RGBA_BPTC_UNORM       (0x8E8C)
    BC7_SRGB    = 3,  // GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM (0x8E8D)
    BC3_UNORM   = 4,  // GL_COMPRESSED_RGBA_S3TC_DXT5_EXT    (0x83F3)
    BC3_SRGB    = 5,  // GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT (0x8C4F)
    BC1_SRGB    = 6,  // GL_COMPRESSED_SRGB_S3TC_DXT1_EXT    (0x8C4C)
};

enum class TexUsage : uint8_t {
    BarkAlbedo          = 0,
    FoliageAlbedoAlpha  = 1,
    ImpostorAlbedoAlpha = 2,
    ImpostorNormalDepth = 3,
    UnderstoryAlbedo    = 4,
    NormalMap           = 5,
};

enum TexFlags : uint8_t {
    TEX_FLAG_WRAP_REPEAT   = 1u << 0,  // Repeat wrap (bark); otherwise clamp-to-edge
    TEX_FLAG_PREMULTIPLIED = 1u << 1,
};

enum class CompressionCodec : uint8_t {
    None = 0,
    Zstd = 1,
};

enum class IndexFormat : uint8_t {
    UInt16 = 0,
    UInt32 = 1,
};

enum PrototypeFlags : uint16_t {
    PROTO_OPEN_CANOPY       = 1u << 0,  // Open-grown (-o) crown architecture
    PROTO_CONIFER           = 1u << 1,
    PROTO_BROADLEAF         = 1u << 2,
    PROTO_DECIDUOUS         = 1u << 3,  // Sheds foliage / autumn color shift (incl. Larix)
    PROTO_BROKEN_TOP        = 1u << 4,  // Snapped standing snag
    PROTO_ROOT_PLATE        = 1u << 5,  // Windthrow log with upturned root plate
    PROTO_PROCEDURAL        = 1u << 6,  // Procedurally synthesized archetype
    PROTO_HAS_IMPOSTOR      = 1u << 7,  // LOD3 octahedral impostor atlas present
    PROTO_SHALLOW_CULL      = 1u << 8,  // Cull completely beyond lod_distances[3]
    PROTO_CONFORM_TERRAIN   = 1u << 9,  // Default to conforming pitch/roll to terrain normal
};

enum MaterialFlags : uint32_t {
    MAT_DOUBLE_SIDED  = 1u << 0,
    MAT_ALPHA_TEST    = 1u << 1,
    MAT_IS_WOOD       = 1u << 2,
    MAT_IS_FOLIAGE    = 1u << 3,
    MAT_IS_UNDERSTORY = 1u << 4,
    MAT_TINTABLE      = 1u << 5,  // Eligible for phenology / autumn / beetle tinting
};

enum ImpostorFlags : uint16_t {
    IMPOSTOR_HEMI_OCTAHEDRAL = 1u << 0,  // Upper hemisphere octahedral grid (standard)
    IMPOSTOR_FULL_OCTAHEDRAL = 1u << 1,  // Full sphere octahedral grid
};

// -----------------------------------------------------------------------------
// Compact 16-Byte Quantized Vertex
// -----------------------------------------------------------------------------
// Position is UNORM16 mapped linearly into the prototype's [aabb_min, aabb_max]
// (~0.6 mm precision on a 40 m spruce; ~0.006 mm on a 0.4 m sapling).
// UV is UNORM16 mapped linearly into the submesh's [uv_min, uv_max] (preserves
// both [0, 1] foliage cards and wrapping trunk bark UVs with high precision).
// Normal is SNORM8 unit vector.
// ao: baked radial/vertical canopy ambient occlusion (0 = deep core, 255 = outer).
// wind_weight: vertex sway amplitude (0 = root collar, 255 = crown/blade tip).
// role_flags: low 4 bits = SubmeshRole, high 4 bits = translucency / custom.
// -----------------------------------------------------------------------------
struct PakVertex {
    uint16_t px;
    uint16_t py;
    uint16_t pz;
    uint16_t u;
    uint16_t v;
    int8_t   nx;
    int8_t   ny;
    int8_t   nz;
    uint8_t  ao;
    uint8_t  wind_weight;
    uint8_t  role_flags;
};
static_assert(sizeof(PakVertex) == 16, "PakVertex must be exactly 16 bytes");

// -----------------------------------------------------------------------------
// File Header (128 bytes)
// -----------------------------------------------------------------------------
struct PakHeader {
    uint32_t magic;
    uint16_t version_major;
    uint16_t version_minor;
    uint32_t header_size;
    uint32_t flags;

    uint32_t species_count;
    uint32_t pft_count;
    uint32_t prototype_count;
    uint32_t submesh_count;

    uint32_t material_count;
    uint32_t texture_count;
    uint32_t blob_count;
    uint32_t reserved0;

    uint64_t species_offset;
    uint64_t pft_offset;
    uint64_t prototype_offset;
    uint64_t submesh_offset;
    uint64_t material_offset;
    uint64_t texture_offset;
    uint64_t blob_offset;
    uint64_t data_offset;
    uint64_t total_file_size;
    uint64_t table_checksum;  // FNV-1a 64-bit hash over all metadata tables
};
static_assert(sizeof(PakHeader) == 128, "PakHeader must be exactly 128 bytes");

// -----------------------------------------------------------------------------
// Species Catalog Entry (64 bytes)
// -----------------------------------------------------------------------------
struct PakSpeciesDesc {
    char     code[8];                    // Canonical iLand 4-char code (e.g. "piab", "fasy")
    char     name[32];                   // Botanical name (e.g. "PiceaAbies")
    uint16_t species_id;
    uint16_t flags;                      // PrototypeFlags (CONIFER/BROADLEAF/DECIDUOUS)
    uint16_t living_proto_start;         // Contiguous range in prototype table (saplings + trees)
    uint16_t living_proto_count;
    uint16_t dead_standing_proto_start;  // Fallback or species-specific standing snags
    uint16_t dead_standing_proto_count;
    uint16_t dead_lying_proto_start;     // Fallback or species-specific lying logs
    uint16_t dead_lying_proto_count;
    uint8_t  autumn_tint_rgb[3];         // Peak autumn foliage color (for deciduous species)
    uint8_t  pad[5];
};
static_assert(sizeof(PakSpeciesDesc) == 64, "PakSpeciesDesc must be exactly 64 bytes");

// -----------------------------------------------------------------------------
// Understory PFT Catalog Entry (128 bytes)
// -----------------------------------------------------------------------------
// Maps (pft_id, size_state) on iLand's 2x2 m understory grid -> PrototypeDesc.
// Supports grasses, sedges, forbs, ferns, dwarf shrubs, bushes, moss, etc.
// -----------------------------------------------------------------------------
struct PakUnderstoryPftDesc {
    uint16_t pft_id;                     // 1-based PFT ID (1..63, matching UnderstoryCell; 0 = empty)
    uint8_t  growth_form;                // GrowthForm
    uint8_t  num_size_states;            // 1..PAK_MAX_PFT_SIZE_STATES
    char     code[16];                   // e.g. "grass", "forb", "fern", "dwarf_shrub", "shrub"
    char     name[32];                   // Human-readable label
    uint16_t prototype_ids[PAK_MAX_PFT_SIZE_STATES];       // PAK_INVALID_INDEX_U16 if unused
    float    size_state_heights[PAK_MAX_PFT_SIZE_STATES];  // Nominal height (m) per size state
    float    density_per_m2;             // Base clump/plant density at 100% cover
    float    max_render_dist;            // Fade-out distance (m) for 3D scatter
    uint8_t  ground_tint_rgba[4];        // Far-field terrain tint color (beyond max_render_dist)
    uint32_t flags;                      // Material/wind/season flags
    uint32_t reserved[3];
};
static_assert(sizeof(PakUnderstoryPftDesc) == 128, "PakUnderstoryPftDesc must be exactly 128 bytes");

// -----------------------------------------------------------------------------
// Material Entry (48 bytes)
// -----------------------------------------------------------------------------
struct PakMaterialDesc {
    uint32_t albedo_tex_id;   // Index into PakTextureDesc table, or PAK_INVALID_INDEX_U32
    uint32_t normal_tex_id;   // Optional normal map texture index, or PAK_INVALID_INDEX_U32
    float    base_color[4];   // Linear RGBA multiplier / untextured fallback
    float    alpha_cutoff;    // 0.0 for opaque bark; ~0.45 for alpha-cutout foliage
    float    roughness;       // 0.85 bark, 0.55 foliage
    float    translucency;    // Backlight subsurface transmission (0 bark, 0.35-0.65 leaf/grass)
    uint32_t flags;           // MaterialFlags
    uint32_t reserved[2];
};
static_assert(sizeof(PakMaterialDesc) == 48, "PakMaterialDesc must be exactly 48 bytes");

// -----------------------------------------------------------------------------
// Per-LOD Geometry Range (16 bytes)
// -----------------------------------------------------------------------------
struct PakLodRange {
    uint32_t submesh_start;
    uint32_t submesh_count;
    uint32_t total_verts;
    uint32_t total_tris;
};
static_assert(sizeof(PakLodRange) == 16, "PakLodRange must be exactly 16 bytes");

// -----------------------------------------------------------------------------
// LOD 3 Octahedral Impostor Metadata (48 bytes)
// -----------------------------------------------------------------------------
struct PakImpostorDesc {
    uint32_t albedo_alpha_tex_id;  // PAK_INVALID_INDEX_U32 if absent
    uint32_t normal_depth_tex_id;  // PAK_INVALID_INDEX_U32 if absent
    uint16_t grid_size;            // e.g. 8 for 8x8 hemisphere views (64 views)
    uint16_t flags;                // ImpostorFlags
    float    sphere_center[3];     // Prototype local-space center of bounding sphere
    float    sphere_radius;        // Orthographic half-extent in local meters
    float    depth_range;          // 2.0 * sphere_radius (depth channel scale)
    float    alpha_cutoff;         // Recommended cutout threshold (e.g. 0.45)
    uint32_t pad[3];
};
static_assert(sizeof(PakImpostorDesc) == 48, "PakImpostorDesc must be exactly 48 bytes");

// -----------------------------------------------------------------------------
// Prototype Descriptor (256 bytes)
// -----------------------------------------------------------------------------
// Unified descriptor for living trees, saplings (<4m), standing snags, lying
// logs, and understory PFT size-state archetypes.
// Coordinate conventions:
//   - Standing trees, saplings, snags, understory: +Y is UP, base at Y = 0.
//   - Lying logs (AssetCategory::DeadLying): root/butt end at (0, 0, 0),
//     trunk extends along +X, bottom of log rests on Y = 0.
// -----------------------------------------------------------------------------
struct PakPrototypeDesc {
    char     name[48];              // Unique prototype name
    char     species_code[8];       // Species or PFT code
    uint16_t prototype_id;
    uint16_t species_id;            // 0-based index into PakSpeciesDesc, or PAK_INVALID_INDEX_U16
    uint16_t pft_id;                // 1-based PFT ID (matching PakUnderstoryPftDesc::pft_id & UnderstoryCell; table idx = pft_id - 1), or PAK_INVALID_INDEX_U16
    uint16_t variant_flags;         // PrototypeFlags
    uint8_t  category;              // AssetCategory
    uint8_t  decay_class;           // 0 = alive; 1..5 = iLand decay classes I..V
    uint8_t  size_state;            // 0..7 for Understory PFT size state
    uint8_t  lod_count;             // Number of valid LOD entries (1..4)

    float    nominal_height;        // m (tree height, or log length for DeadLying)
    float    crown_radius;          // m (crown radius, or stem radius for DeadLying)
    float    crown_base_height;     // m (base of live crown; 0 for logs/understory)
    float    dbh_cm;                // Stem diameter at 1.3 m (cm) or butt diameter for logs
    float    aabb_min[3];           // Tight local AABB min (used for PakVertex dequantization)
    float    aabb_max[3];           // Tight local AABB max (used for PakVertex dequantization)
    float    lod_distances[PAK_MAX_LODS];  // Switch distances: [LOD0->1, LOD1->2, LOD2->3, maxCull]

    PakLodRange     lods[PAK_MAX_LODS];    // 64 bytes
    PakImpostorDesc impostor;              // 48 bytes
    uint32_t        reserved[5];           // 20 bytes
};
static_assert(sizeof(PakPrototypeDesc) == 256, "PakPrototypeDesc must be exactly 256 bytes");

// -----------------------------------------------------------------------------
// Submesh Descriptor (48 bytes)
// -----------------------------------------------------------------------------
struct PakSubmeshDesc {
    uint32_t material_id;
    uint32_t blob_id;              // PakBlobDesc holding vertex + index payload
    uint32_t vertex_byte_offset;   // Offset in decompressed blob (aligned to 16 B)
    uint32_t index_byte_offset;    // Offset in decompressed blob (aligned to 4 B)
    uint32_t vertex_count;
    uint32_t index_count;
    float    uv_min[2];            // UV dequantization lower bound
    float    uv_max[2];            // UV dequantization upper bound
    uint8_t  role;                 // SubmeshRole
    uint8_t  index_format;         // IndexFormat (UInt16 or UInt32)
    uint16_t flags;                // Reserved submesh flags
    uint32_t reserved;
};
static_assert(sizeof(PakSubmeshDesc) == 48, "PakSubmeshDesc must be exactly 48 bytes");

// -----------------------------------------------------------------------------
// Texture Descriptor (32 bytes)
// -----------------------------------------------------------------------------
// Mip levels 0..(mip_count-1) are stored back-to-back in the referenced blob,
// down to 1x1 using OpenGL logical mip dimensions max(1, w>>m) x max(1, h>>m).
// For BCn formats, each mip occupies ((mw+3)/4) * ((mh+3)/4) * blockBytes
// (already 8- or 16-byte aligned; pass logical (mw, mh) to glCompressedTexImage2D).
// -----------------------------------------------------------------------------
struct PakTextureDesc {
    uint32_t blob_id;
    uint16_t width;
    uint16_t height;
    uint8_t  format;               // TexFormat
    uint8_t  mip_count;
    uint8_t  usage;                // TexUsage
    uint8_t  flags;                // TexFlags
    uint32_t uncompressed_size;    // Exact byte size of all concatenated mip levels
    char     name[16];             // Short identifier for debugging
};
static_assert(sizeof(PakTextureDesc) == 32, "PakTextureDesc must be exactly 32 bytes");

// -----------------------------------------------------------------------------
// Payload Blob Descriptor (24 bytes)
// -----------------------------------------------------------------------------
struct PakBlobDesc {
    uint64_t file_offset;
    uint32_t compressed_size;
    uint32_t uncompressed_size;
    uint8_t  codec;                // CompressionCodec
    uint8_t  pad[3];
    uint32_t crc32;                // IEEE 802.3 CRC32 of uncompressed payload
};
static_assert(sizeof(PakBlobDesc) == 24, "PakBlobDesc must be exactly 24 bytes");

// =============================================================================
// Shared Mathematical Helpers (exact match with baker & GLSL shaders)
// =============================================================================

// Hemi-octahedral grid UV (s, t) in [0, 1]^2 -> unit upper-hemisphere vector (y >= 0).
inline void hemiOctahedralGridToDir(float s, float t, float& outX, float& outY, float& outZ) noexcept {
    const float tx = s - t;
    const float tz = s + t - 1.0f;
    const float ty = std::fmax(0.0f, 1.0f - std::fabs(tx) - std::fabs(tz));
    const float invLen = 1.0f / std::sqrt(tx * tx + ty * ty + tz * tz + 1e-12f);
    outX = tx * invLen;
    outY = ty * invLen;
    outZ = tz * invLen;
}

// Inverse: unit upper-hemisphere direction (y >= 0) -> hemi-octahedral (s, t) in [0, 1]^2.
inline void dirToHemiOctahedralGrid(float dx, float dy, float dz, float& outS, float& outT) noexcept {
    const float y = std::fmax(0.0f, dy);
    const float l1 = std::fabs(dx) + y + std::fabs(dz) + 1e-12f;
    const float ox = dx / l1;
    const float oz = dz / l1;
    outS = 0.5f * (ox + oz + 1.0f);
    outT = 0.5f * (oz - ox + 1.0f);
}

// Compute expected byte size of a single mip level for a TexFormat.
inline uint32_t calcMipByteSize(TexFormat fmt, uint32_t width, uint32_t height) noexcept {
    const uint32_t w = width > 0 ? width : 1u;
    const uint32_t h = height > 0 ? height : 1u;
    switch (fmt) {
        case TexFormat::RGBA8_UNORM:
        case TexFormat::RGBA8_SRGB:
            return w * h * 4u;
        case TexFormat::BC1_SRGB: {
            const uint32_t bx = (w + 3u) / 4u;
            const uint32_t by = (h + 3u) / 4u;
            return bx * by * 8u;
        }
        case TexFormat::BC3_UNORM:
        case TexFormat::BC3_SRGB:
        case TexFormat::BC7_UNORM:
        case TexFormat::BC7_SRGB: {
            const uint32_t bx = (w + 3u) / 4u;
            const uint32_t by = (h + 3u) / 4u;
            return bx * by * 16u;
        }
    }
    return 0u;
}

// FNV-1a 64-bit hash (matches tools/bake_assets.py table_checksum).
inline uint64_t fnv1a64(const void* data, size_t len, uint64_t seed = 14695981039346656037ull) noexcept {
    const auto* bytes = static_cast<const uint8_t*>(data);
    uint64_t h = seed;
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ull;
    }
    return h;
}

}  // namespace forest3d
