#pragma once

// =============================================================================
// forest3d — Embedded GLSL 4.50 Shaders
// =============================================================================
// All shaders live inline so neither CMake nor qmake6/iLand depends on runtime
// shader file paths. Uses GL_TEXTURE_2D_ARRAY (no bindless texture dependency).
// =============================================================================

namespace forest3d::shaders {

// -----------------------------------------------------------------------------
// Shared definitions: GPU structs, octahedral math, dithering, sky/fog, CSM
// -----------------------------------------------------------------------------
static constexpr const char* kCommonGlsl = R"GLSL(
#define PI 3.14159265359

#define TREE_FLAG_STATE_MASK       0x0003u
#define TREE_FLAG_DECAY_SHIFT      2u
#define TREE_FLAG_DECAY_MASK       0x001Cu
#define TREE_FLAG_REASON_SHIFT     5u
#define TREE_FLAG_REASON_MASK      0x00E0u
#define TREE_FLAG_WOOD_ONLY        (1u << 8)
#define TREE_FLAG_CONFORM_TERRAIN  (1u << 9)
#define TREE_FLAG_SELECTED         (1u << 10)
#define TREE_FLAG_TINT_SHIFT       11u
#define TREE_FLAG_TINT_MASK        0xF800u

#define PROTO_OPEN_CANOPY          (1u << 0)
#define PROTO_CONIFER              (1u << 1)
#define PROTO_BROADLEAF            (1u << 2)
#define PROTO_DECIDUOUS            (1u << 3)
#define PROTO_BROKEN_TOP           (1u << 4)
#define PROTO_ROOT_PLATE           (1u << 5)
#define PROTO_PROCEDURAL           (1u << 6)
#define PROTO_HAS_IMPOSTOR         (1u << 7)
#define PROTO_SHALLOW_CULL         (1u << 8)
#define PROTO_CONFORM_TERRAIN      (1u << 9)

#define MAT_DOUBLE_SIDED           (1u << 0)
#define MAT_ALPHA_TEST             (1u << 1)
#define MAT_IS_WOOD                (1u << 2)
#define MAT_IS_FOLIAGE             (1u << 3)
#define MAT_IS_UNDERSTORY          (1u << 4)
#define MAT_TINTABLE               (1u << 5)

#define CAT_TREE                   0u
#define CAT_SAPLING                1u
#define CAT_DEAD_STANDING          2u
#define CAT_DEAD_LYING             3u
#define CAT_UNDERSTORY             4u

struct GpuTileHeader {
    vec4  originCount;   // xyz = origin, w = uintBitsToFloat(instance_offset)
    vec4  extentCount;   // xyz = extent, w = uintBitsToFloat(instance_count)
};

// Matches 16-byte TreeInstance packed as 4 uints
struct GpuTreeInstance {
    uvec4 data;
};

struct GpuPrototype {
    vec4  aabbMin;        // xyz = aabb_min, w = nominal_height
    vec4  aabbMax;        // xyz = aabb_max, w = crown_radius
    vec4  lodDistances;   // LOD0->1, LOD1->2, LOD2->3, maxCull
    vec4  impSphere;      // xyz = sphere_center, w = sphere_radius
    vec4  impParams;      // x = alpha_cutoff, y = grid_size, z = depth_range, w = tile_px
    uvec4 meta;           // x = species_id, y = category|(decay<<8)|(variant_flags<<16),
                          // z = impAlbLayer | (impAlbBucket<<16), w = impNrmLayer | (impNrmBucket<<16)
};

struct GpuSubmesh {
    vec4  uvBounds;       // xy = uv_min, zw = uv_max
    uvec4 info;           // x = material_id, y = prototype_id, z = lod, w = role
};

struct GpuMaterial {
    vec4  baseColor;      // linear RGBA
    vec4  params;         // x = alpha_cutoff, y = roughness, z = translucency, w = uintBitsToFloat(flags)
    uvec4 texInfo;        // x = texArrayId (0=1024rep, 1=1024clamp, 2=512clamp, 0xFFFFFFFF=none), y = layer, z=0, w=0
};

struct GpuSpecies {
    vec4  autumnTint;     // rgb = linear peak autumn tint, w = flags
};

struct GpuPft {
    uvec4 protoIds0;      // size states 0..3
    uvec4 protoIds1;      // size states 4..7
    vec4  heights0;       // heights 0..3
    vec4  heights1;       // heights 4..7
    vec4  params;         // x = density_per_m2, y = max_render_dist, z = uintBitsToFloat(num_size_states), w = uintBitsToFloat(pft_id)
    vec4  groundTint;     // linear rgba
};

// Unpack 16-byte TreeInstance from uvec4
void unpackTreeInstance(uvec4 d,
                        out vec3 qPos,
                        out float heightM,
                        out float radiusM,
                        out uint modelId,
                        out float yawRad,
                        out float aux01,
                        out uint flags) {
    uint qx = d.x & 0xFFFFu;
    uint qy = (d.x >> 16u) & 0xFFFFu;
    uint qz = d.y & 0xFFFFu;
    qPos = vec3(float(qx), float(qy), float(qz)) / 65535.0;

    uint hHalf = (d.y >> 16u) & 0xFFFFu;
    uint rHalf = d.z & 0xFFFFu;
    heightM = unpackHalf2x16(hHalf).x;
    radiusM = unpackHalf2x16(rHalf).x;

    modelId = (d.z >> 16u) & 0xFFFFu;
    uint yawU8 = d.w & 0xFFu;
    uint auxU8 = (d.w >> 8u) & 0xFFu;
    yawRad = (float(yawU8) / 256.0) * (2.0 * PI);
    aux01  = float(auxU8) / 255.0;
    flags  = (d.w >> 16u) & 0xFFFFu;
}

// Binary search tile header for instance index `instIdx`
uint findTileIndex(uint instIdx, uint tileCount) {
    return 0u; // overridden in shaders with SSBO binding
}

// Hemi-octahedral grid UV (s, t) in [0, 1]^2 -> unit upper-hemisphere direction (y >= 0)
vec3 hemiOctGridToDir(vec2 st) {
    float tx = st.x - st.y;
    float tz = st.x + st.y - 1.0;
    float ty = max(0.0, 1.0 - abs(tx) - abs(tz));
    return normalize(vec3(tx, ty, tz));
}

// Inverse: unit upper-hemisphere direction (y >= 0) -> (s, t) in [0, 1]^2
vec2 dirToHemiOctGrid(vec3 d) {
    float y = max(0.0, d.y);
    float l1 = abs(d.x) + y + abs(d.z) + 1e-12;
    float ox = d.x / l1;
    float oz = d.z / l1;
    return vec2(0.5 * (ox + oz + 1.0), 0.5 * (oz - ox + 1.0));
}

// Interleaved gradient noise (smooth, temporally stable Bayer-like dither)
float ignDither(vec2 fragXY) {
    return fract(52.9829189 * fract(dot(fragXY, vec2(0.06711056, 0.00583715))));
}

// Compute seasonal factor in [0, 1] for deciduous autumn tint and winter leaf-off
void computeSeasonFactors(float dayOfYear, out float autumnAmt, out float winterLeafOff) {
    // Peak autumn around day 290 (mid October), onset ~255, leaf drop ~315..330
    float aUp   = smoothstep(245.0, 288.0, dayOfYear);
    float aDown = 1.0 - smoothstep(308.0, 338.0, dayOfYear);
    autumnAmt = aUp * aDown;
    winterLeafOff = (dayOfYear >= 325.0 || dayOfYear <= 90.0) ? 1.0 :
                    smoothstep(308.0, 325.0, dayOfYear) * (1.0 - smoothstep(90.0, 118.0, dayOfYear));
}

// Analytical sky radiance for a view direction & sun direction (linear HDR)
vec3 evalSkyRadiance(vec3 dir, vec3 sunDir, float turbidity) {
    vec3 d = normalize(dir);
    vec3 s = normalize(sunDir);
    float elev = clamp(d.y, -0.05, 1.0);
    float sunElev = clamp(s.y, -0.05, 1.0);
    float mu = max(dot(d, s), 0.0);
    float t = clamp(turbidity, 0.0, 1.5);

    // Day/golden-hour color shift driven by sun elevation
    float dayT = smoothstep(0.0, 0.35, sunElev);
    vec3 zenithDay   = mix(vec3(0.09, 0.24, 0.64), vec3(0.24, 0.36, 0.56), clamp(t * 0.55, 0.0, 1.0));
    vec3 horizonDay  = mix(vec3(0.50, 0.66, 0.86), vec3(0.74, 0.76, 0.78), clamp(t * 0.65, 0.0, 1.0));
    vec3 zenithDusk  = vec3(0.06, 0.10, 0.25);
    vec3 horizonDusk = vec3(0.85, 0.42, 0.20);

    vec3 zenith  = mix(zenithDusk, zenithDay, dayT);
    vec3 horizon = mix(horizonDusk, horizonDay, dayT);

    float hPow = mix(4.2, 2.2, clamp(t * 0.75, 0.0, 1.0));
    float hFade = pow(1.0 - clamp(elev, 0.0, 1.0), hPow);
    vec3 sky = mix(zenith, horizon, hFade);

    // Mie forward scattering aureole around the sun (scales with turbidity)
    float mieScale = mix(0.65, 1.85, clamp(t, 0.0, 1.2));
    float mie = (pow(mu, 10.0) * 0.32 + pow(mu, 160.0) * 1.4) * mieScale;
    vec3 sunCol = mix(vec3(1.0, 0.48, 0.20), vec3(1.0, 0.96, 0.88), dayT);
    sky += sunCol * mie * (0.4 + 0.6 * dayT);

    // Crisp sun disc
    float disc = smoothstep(0.99945, 0.99982, mu);
    sky += sunCol * disc * 18.0;

    return sky * mix(0.28, 1.05, smoothstep(-0.08, 0.25, sunElev));
}

// Compute sun direct color & ambient hemisphere colors
void evalSunColors(vec3 sunDir,
                   float sunIntensity,
                   float ambientIntensity,
                   float turbidity,
                   out vec3 sunColor,
                   out vec3 skyAmbient,
                   out vec3 groundAmbient) {
    float dayT = smoothstep(0.0, 0.35, sunDir.y);
    float t = clamp(turbidity, 0.0, 1.5);
    vec3 directDay = mix(vec3(3.15, 2.95, 2.65), vec3(3.05, 2.82, 2.48), clamp(t * 0.45, 0.0, 1.0));
    sunColor      = mix(vec3(2.8, 1.35, 0.60), directDay, dayT) * smoothstep(-0.04, 0.14, sunDir.y) * max(sunIntensity, 0.0);
    skyAmbient    = mix(vec3(0.20, 0.21, 0.28), vec3(0.42, 0.49, 0.58), dayT) * max(ambientIntensity, 0.0);
    groundAmbient = mix(vec3(0.10, 0.09, 0.07), vec3(0.20, 0.19, 0.15), dayT) * max(ambientIntensity, 0.0);
}

// Apply subtle warm/cool foliage grading shift
vec3 applyFoliageWarmth(vec3 rgb, float warmth) {
    float w = clamp(warmth, -1.0, 1.0);
    return max(rgb * vec3(1.0 + w * 0.25, 1.0 + w * 0.06, 1.0 - w * 0.25), vec3(0.0));
}

// Height-exponential aerial perspective haze
vec3 applyAerialFog(vec3 color,
                    vec3 worldPos,
                    vec3 camPos,
                    vec3 sunDir,
                    float fogDensity,
                    float fogHeightFalloff,
                    float turbidity) {
    vec3 toFrag = worldPos - camPos;
    float dist = length(toFrag);
    if (dist < 1.0 || fogDensity <= 0.0) return color;
    vec3 dir = toFrag / dist;
    float hAvg = 0.5 * (camPos.y + worldPos.y);
    float falloff = 0.00045 * max(fogHeightFalloff, 0.0);
    float heightAtten = exp(-max(hAvg - 800.0, 0.0) * falloff);
    float fogFactor = 1.0 - exp(-dist * fogDensity * mix(0.45, 1.0, heightAtten));
    fogFactor = clamp(fogFactor, 0.0, 0.94);

    vec3 fogSky = evalSkyRadiance(normalize(vec3(dir.x, max(dir.y, 0.04), dir.z)), sunDir, turbidity);
    return mix(color, fogSky, fogFactor);
}

// Apply species/autumn/deadwood/beetle/decay/variation/palette tint to linear albedo
vec3 applyTreeTint(vec3 albedo,
                   vec3 autumnRgb,
                   uint protoMetaY,
                   uint instFlags,
                   float aux01,
                   bool isFoliage,
                   bool isTintable,
                   float seasonDay,
                   vec4 paletteTint,
                   float tintStrength,
                   float tintFoliageWeight,
                   float tintWoodWeight,
                   bool dimUnselected) {
    uint lifeState   = instFlags & TREE_FLAG_STATE_MASK;
    uint decayClass  = (instFlags & TREE_FLAG_DECAY_MASK) >> TREE_FLAG_DECAY_SHIFT;
    uint deathReason = (instFlags & TREE_FLAG_REASON_MASK) >> TREE_FLAG_REASON_SHIFT;
    uint variantFl   = (protoMetaY >> 16u) & 0xFFFFu;

    // Subtle per-instance brightness/warmth variation
    float varLight = mix(0.88, 1.13, aux01);
    float varWarm  = mix(0.95, 1.06, fract(aux01 * 7.13));
    albedo *= vec3(varLight * varWarm, varLight, varLight / varWarm);

    // Phenology: deciduous autumn shift (incl. Larix)
    float autumnAmt = 0.0;
    float winterOff = 0.0;
    computeSeasonFactors(seasonDay, autumnAmt, winterOff);
    if (isFoliage && isTintable && lifeState == 0u && (variantFl & PROTO_DECIDUOUS) != 0u && autumnAmt > 0.001) {
        float shift = clamp(autumnAmt * mix(0.65, 1.15, aux01), 0.0, 1.0);
        albedo = mix(albedo, autumnRgb * (0.75 + 0.5 * aux01), shift * 0.88);
    }

    // Deadwood / bark beetle / fire / decay desaturation
    if (lifeState == 1u || lifeState == 2u || lifeState == 3u) {
        float luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
        float dT = clamp(float(decayClass) / 5.0, 0.0, 1.0);
        if (deathReason == 2u) {
            // Bark beetle: red needles early, weathered grey later
            vec3 beetleCol = mix(vec3(0.46, 0.16, 0.06), vec3(0.30, 0.29, 0.27), smoothstep(1.0, 3.0, float(decayClass)));
            albedo = mix(albedo, beetleCol * (0.6 + luma * 1.4), isFoliage ? 0.90 : 0.45);
        } else if (deathReason == 4u) {
            // Wildfire scorch
            albedo *= mix(0.28, 0.48, dT);
        } else {
            // Natural weathering & silver-grey snag/log patina
            vec3 weathered = mix(vec3(0.34, 0.28, 0.22), vec3(0.33, 0.32, 0.29), dT);
            albedo = mix(albedo, weathered * (0.75 + luma), mix(0.25, 0.65, dT));
        }
    }

    // Per-instance 32-slot GPU color over-tinting (species display color or expression ramp)
    uint tintId = (instFlags & TREE_FLAG_TINT_MASK) >> TREE_FLAG_TINT_SHIFT;
    if (tintId > 0u && tintStrength > 0.001 && paletteTint.a > 0.001) {
        float w = isFoliage ? tintFoliageWeight : tintWoodWeight;
        float eff = clamp(tintStrength * w * paletteTint.a, 0.0, 1.0);
        float luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
        float shadeFactor = clamp(luma * 4.2 + 0.22, 0.22, 1.45);
        albedo = mix(albedo, paletteTint.rgb * shadeFactor, eff);
    }

    // Picking / UI selection highlight (with optional dimming of non-matching trees)
    if ((instFlags & TREE_FLAG_SELECTED) != 0u) {
        albedo = mix(albedo, vec3(1.0, 0.78, 0.18), 0.45);
    } else if (dimUnselected) {
        float dl = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
        albedo = mix(albedo, vec3(dl) * 0.42, 0.75);
    }
    return albedo;
}

// Reconstruct exact instance transform (matching standing tree/snag/understory and +X lying log)
void computeInstanceBasis(vec3 worldPos,
                          float heightM,
                          float radiusM,
                          float yawRad,
                          uint instFlags,
                          GpuPrototype proto,
                          vec3 terrainNormal,
                          out vec3 scale,
                          out vec3 axisX,
                          out vec3 axisY,
                          out vec3 axisZ) {
    uint cat = proto.meta.y & 0xFFu;
    float nomH = max(proto.aabbMin.w, 0.05);
    float nomR = max(proto.aabbMax.w, 0.05);
    float cy = cos(yawRad);
    float sy = sin(yawRad);

    if (cat == CAT_DEAD_LYING) {
        float sx = clamp(heightM / nomH, 0.25, 3.5);
        float sr = clamp(radiusM / nomR, 0.40, 4.5);
        scale = vec3(sx, sr, sr);
        vec3 fwd = vec3(cy, 0.0, sy);
        if ((instFlags & TREE_FLAG_CONFORM_TERRAIN) != 0u) {
            vec3 n = normalize(terrainNormal);
            axisX = normalize(fwd - n * dot(fwd, n));
            axisY = n;
            axisZ = normalize(cross(axisX, axisY));
        } else {
            axisX = fwd;
            axisY = vec3(0.0, 1.0, 0.0);
            axisZ = vec3(-sy, 0.0, cy);
        }
    } else {
        float sY = clamp(heightM / nomH, 0.12, 4.0);
        float sXZ = sY;
        if (cat == CAT_DEAD_STANDING) {
            if (radiusM > 0.05) {
                sXZ = clamp(radiusM / nomR, 0.75 * sY, 1.20 * sY);
            }
        } else if (cat == CAT_UNDERSTORY) {
            sXZ = clamp(radiusM / nomR, 0.45, 3.0);
        } else if (radiusM > 0.05) {
            sXZ = clamp(radiusM / nomR, 0.55 * sY, 1.48 * sY);
        }
        scale = vec3(sXZ, sY, sXZ);
        axisX = vec3(cy, 0.0, -sy);
        axisY = vec3(0.0, 1.0, 0.0);
        axisZ = vec3(sy, 0.0, cy);
    }
}

// Exact half-texel DEM height sampling matching CPU TerrainData::sampleHeight()
float sampleDemHeight(sampler2D hTex, vec2 uv01) {
    vec2 sz = max(vec2(textureSize(hTex, 0)), vec2(2.0));
    vec2 tc = (clamp(uv01, vec2(0.0), vec2(1.0)) * (sz - 1.0) + 0.5) / sz;
    return texture(hTex, tc).r;
}

// Compute 3-cascade CSM shadow visibility (4-tap PCF)
float sampleCsmShadow(sampler2DArrayShadow csmTex,
                      mat4 csmMat[3],
                      vec4 csmSplits,
                      vec3 worldPos,
                      vec3 worldNorm,
                      vec3 sunDir,
                      float viewDepth,
                      bool enabled) {
    if (!enabled) return 1.0;
    int cascade = 2;
    if (viewDepth < csmSplits.x) cascade = 0;
    else if (viewDepth < csmSplits.y) cascade = 1;
    else if (viewDepth > csmSplits.z) return 1.0;

    float ndl = max(dot(worldNorm, sunDir), 0.0);
    float normBias = (cascade == 0 ? 0.14 : (cascade == 1 ? 0.35 : 0.90)) * (1.0 - ndl * 0.65);
    vec4 sc = csmMat[cascade] * vec4(worldPos + worldNorm * normBias, 1.0);
    vec3 proj = sc.xyz / max(sc.w, 1e-6);
    proj = proj * 0.5 + 0.5;
    if (proj.x <= 0.002 || proj.x >= 0.998 || proj.y <= 0.002 || proj.y >= 0.998 || proj.z > 0.999) {
        return 1.0;
    }

    float zBias = (cascade == 0 ? 0.00055 : (cascade == 1 ? 0.00095 : 0.0018));
    float refZ = proj.z - zBias;
    float texel = 1.0 / float(textureSize(csmTex, 0).x);
    float s = 0.0;
    s += texture(csmTex, vec4(proj.xy + vec2(-0.5, -0.5) * texel, float(cascade), refZ));
    s += texture(csmTex, vec4(proj.xy + vec2( 0.5, -0.5) * texel, float(cascade), refZ));
    s += texture(csmTex, vec4(proj.xy + vec2(-0.5,  0.5) * texel, float(cascade), refZ));
    s += texture(csmTex, vec4(proj.xy + vec2( 0.5,  0.5) * texel, float(cascade), refZ));
    s *= 0.25;

    float fade = 1.0 - smoothstep(csmSplits.z * 0.85, csmSplits.z, viewDepth);
    return mix(1.0, s, fade);
}
)GLSL";

// -----------------------------------------------------------------------------
// Terrain Shaders (heightfield patches with skirts, multi-biome blending, overlay)
// -----------------------------------------------------------------------------
static constexpr const char* kTerrainVS = R"GLSL(
#version 450 core
layout(location = 0) in vec2 aGridUV;    // [0..1]^2 within patch (skirt vertices carry negative y tag in aSkirt)
layout(location = 1) in float aSkirt;

layout(binding = 7) uniform sampler2D uHeightTex;

uniform mat4  uViewProj;
uniform vec2  uWorldSize;      // (worldWidth, worldDepth)
uniform vec4  uPatchRect;      // xy = patch world origin (x, z), zw = patch world size (w, d)
uniform float uSkirtDepth;

invariant gl_Position;

out vec3  vWorldPos;
out vec2  vWorldUV;
out float vViewDepth;

void main() {
    vec2 wxz = uPatchRect.xy + aGridUV * uPatchRect.zw;
    wxz = clamp(wxz, vec2(0.0), uWorldSize);
    vec2 uv = wxz / max(uWorldSize, vec2(1.0));
    float h = sampleDemHeight(uHeightTex, uv) - aSkirt * uSkirtDepth;
    vec3 wp = vec3(wxz.x, h, wxz.y);
    vec4 clip = uViewProj * vec4(wp, 1.0);
    gl_Position = clip;
    vWorldPos = wp;
    vWorldUV = uv;
    vViewDepth = clip.w;
}
)GLSL";

static constexpr const char* kTerrainFS = R"GLSL(
#version 450 core
in vec3  vWorldPos;
in vec2  vWorldUV;
in float vViewDepth;

layout(binding = 7)  uniform sampler2D uHeightTex;
layout(binding = 8)  uniform sampler2DArrayShadow uCsmTex;
layout(binding = 10) uniform usampler2D uUnderstoryTex;
layout(binding = 11) uniform usampler2D uSaplingTex;
layout(binding = 12) uniform sampler2D uGrassTex;
layout(binding = 13) uniform sampler2D uGrassDryTex;
layout(binding = 14) uniform sampler2D uRockTex;
layout(binding = 15) uniform sampler2D uRockNormalTex;
layout(binding = 16) uniform sampler2D uOverlayTex;

layout(std430, binding = 5) readonly buffer SpeciesBuf { GpuSpecies species[]; };
layout(std430, binding = 6) readonly buffer PftBuf { GpuPft pfts[]; };

uniform vec3  uCamPos;
uniform vec3  uSunDir;
uniform vec2  uWorldSize;
uniform vec2  uElevRange;       // minElev, maxElev
uniform float uFogDensity;
uniform float uOverlayOpacity;
uniform int   uHasUnderstory;
uniform int   uHasSaplings;
uniform float uSaplingDist;
uniform int   uShadowsEnabled;
uniform mat4  uCsmMat[3];
uniform vec4  uCsmSplits;
uniform int   uUseProceduralTex;
uniform float uSeasonDay;
uniform float uSunIntensity;
uniform float uAmbientIntensity;
uniform float uShadowStrength;
uniform float uSkyTurbidity;
uniform float uFoliageWarmth;
uniform vec4  uTintPalette[32];
uniform float uTintStrength;
uniform uint  uSpeciesTintId[64];

layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outNormalRough;

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

vec3 computeTerrainNormal(vec2 uv) {
    vec2 texSz = max(vec2(textureSize(uHeightTex, 0)), vec2(2.0));
    vec2 du = vec2(1.0 / (texSz.x - 1.0), 0.0);
    vec2 dv = vec2(0.0, 1.0 / (texSz.y - 1.0));
    float hL = sampleDemHeight(uHeightTex, uv - du);
    float hR = sampleDemHeight(uHeightTex, uv + du);
    float hD = sampleDemHeight(uHeightTex, uv - dv);
    float hU = sampleDemHeight(uHeightTex, uv + dv);
    float sx = max(uWorldSize.x / (texSz.x - 1.0), 0.5);
    float sz = max(uWorldSize.y / (texSz.y - 1.0), 0.5);
    return normalize(vec3((hL - hR) / (2.0 * sx), 1.0, (hD - hU) / (2.0 * sz)));
}

void main() {
    vec3 N = computeTerrainNormal(vWorldUV);
    float slope = 1.0 - clamp(N.y, 0.0, 1.0);
    float elevSpan = max(uElevRange.y - uElevRange.x, 1.0);
    float elevNorm = clamp((vWorldPos.y - uElevRange.x) / elevSpan, 0.0, 1.0);

    // Multi-scale macro variation to eliminate visible tiling
    float macro1 = vnoise(vWorldPos.xz * 0.0045);
    float macro2 = vnoise(vWorldPos.xz * 0.023 + 17.3);
    float micro  = vnoise(vWorldPos.xz * 0.14 + 3.1);

    vec2 uvClose = vWorldPos.xz * 0.08;
    vec2 uvFar   = vWorldPos.xz * 0.015;

    vec3 grassCol, dryCol, rockCol;
    if (uUseProceduralTex != 0) {
        grassCol = mix(vec3(0.065, 0.115, 0.032), vec3(0.11, 0.16, 0.048), macro2 * 0.6 + micro * 0.4);
        dryCol   = mix(vec3(0.16, 0.145, 0.072), vec3(0.22, 0.19, 0.095), micro);
        rockCol  = mix(vec3(0.17, 0.165, 0.155), vec3(0.28, 0.27, 0.255), macro2 * 0.5 + micro * 0.5);
    } else {
        vec3 g0 = texture(uGrassTex, uvClose).rgb;
        vec3 g1 = texture(uGrassTex, uvFar).rgb;
        grassCol = mix(g0, g1, 0.42);
        dryCol   = mix(texture(uGrassDryTex, uvClose).rgb, texture(uGrassDryTex, uvFar).rgb, 0.40);
        rockCol  = mix(texture(uRockTex, uvClose * 0.75).rgb, texture(uRockTex, uvFar * 0.85).rgb, 0.45);

        // Subtle rock detail normal perturbation on steeper slopes
        float rockMaskN = smoothstep(0.12, 0.34, slope);
        if (rockMaskN > 0.02) {
            vec3 tn = texture(uRockNormalTex, uvClose * 0.75).rgb * 2.0 - 1.0;
            N = normalize(N + vec3(tn.x, 0.0, tn.y) * rockMaskN * 0.35);
        }
    }

    // Autumnal forest floor warmth
    float autumnAmt = 0.0, winterOff = 0.0;
    computeSeasonFactors(uSeasonDay, autumnAmt, winterOff);
    grassCol = mix(grassCol, dryCol * vec3(1.05, 0.88, 0.62), autumnAmt * 0.42);

    // Elevation + slope biome blending
    vec3 albedo = mix(grassCol, dryCol, smoothstep(0.32, 0.68, macro1 * 0.75 + elevNorm * 0.55));
    float alpineRock = smoothstep(0.58, 0.82, elevNorm + (macro1 - 0.5) * 0.22);
    float steepRock  = smoothstep(0.16, 0.36, slope);
    float rockW = clamp(max(steepRock, alpineRock), 0.0, 1.0);
    albedo = mix(albedo, rockCol, rockW);

    // Subtle snow caps on highest alpine peaks (only when terrain actually has alpine range)
    if (uElevRange.y > 1900.0 && elevSpan > 500.0) {
        float snowLine = smoothstep(2050.0, 2320.0, vWorldPos.y + (macro1 - 0.5) * 140.0) * (1.0 - smoothstep(0.30, 0.50, slope));
        albedo = mix(albedo, vec3(0.76, 0.80, 0.86), snowLine * 0.88);
    }

    // Darken moist valley floor slightly & apply subtle macro contrast
    albedo *= mix(0.84, 1.12, macro2 * 0.55 + macro1 * 0.45);

    // Far-field understory PFT ground tinting + LIF shade from 2x2 m UnderstoryCell grid (bilinearly smoothed)
    float usMatteW = 0.0;
    if (uHasUnderstory != 0) {
        ivec2 gSz = textureSize(uUnderstoryTex, 0);
        int stepPx = (vViewDepth > 500.0) ? 2 : 1;
        vec2 gp = vWorldUV * vec2(gSz) - 0.5;
        vec2 cellF = floor(gp / float(stepPx)) * float(stepPx);
        ivec2 c0 = clamp(ivec2(cellF), ivec2(0), gSz - ivec2(1));
        ivec2 c1 = clamp(c0 + ivec2(stepPx), ivec2(0), gSz - ivec2(1));
        vec2 gf = clamp((gp - vec2(c0)) / float(stepPx), 0.0, 1.0);

        float lifSum = 0.0;
        vec3  tintSum = vec3(0.0);
        float covSum = 0.0;
        float customSum = 0.0;
        float weights[4] = float[](
            (1.0 - gf.x) * (1.0 - gf.y),
            gf.x * (1.0 - gf.y),
            (1.0 - gf.x) * gf.y,
            gf.x * gf.y
        );
        ivec2 coords[4] = ivec2[](
            ivec2(c0.x, c0.y),
            ivec2(c1.x, c0.y),
            ivec2(c0.x, c1.y),
            ivec2(c1.x, c1.y)
        );
        for (int k = 0; k < 4; ++k) {
            uvec2 cell = texelFetch(uUnderstoryTex, coords[k], 0).rg;
            uint cellFlags = (cell.y >> 24u) & 0xFFu;
            bool valid = (cellFlags & 1u) != 0u;
            float lif = valid ? (float((cell.y >> 16u) & 0xFFu) / 255.0) : 1.0;
            lifSum += lif * weights[k];
            if (valid) {
                uint lArr[3];
                lArr[0] = cell.x & 0xFFFFu;
                lArr[1] = (cell.x >> 16u) & 0xFFFFu;
                lArr[2] = cell.y & 0xFFFFu;
                vec3  cellTintSum = vec3(0.0);
                float cellCovRaw = 0.0;
                float cellCustom = 0.0;
                for (int li = 0; li < 3; ++li) {
                    uint lPacked = lArr[li];
                    uint pftId = lPacked & 0x3Fu;
                    float cover = float((lPacked >> 9u) & 0x7Fu) / 127.0;
                    if (pftId > 0u && pftId <= uint(pfts.length()) && cover > 0.005) {
                        vec4 gt = pfts[pftId - 1u].groundTint;
                        cellTintSum += gt.rgb * cover;
                        cellCovRaw  += cover;
                        cellCustom   = max(cellCustom, gt.a);
                    }
                }
                if (cellCovRaw > 0.001) {
                    float effCellCov = clamp(cellCovRaw, 0.0, 1.0);
                    tintSum   += (cellTintSum / cellCovRaw) * (effCellCov * weights[k]);
                    covSum    += effCellCov * weights[k];
                    customSum += cellCustom * effCellCov * weights[k];
                }
            }
        }
        if (covSum > 0.001) {
            float customAmt = clamp(customSum / covSum, 0.0, 1.0);
            vec3 baseUsTint = tintSum / covSum;
            if (customAmt < 0.5) {
                baseUsTint = applyFoliageWarmth(baseUsTint, uFoliageWarmth) * 0.80;
            }
            // Multi-scale dappled bush-clump texture + self-shadowing crevices matching 3D bushes
            float usFine  = vnoise(vWorldPos.xz * 0.65 + 3.7);
            float usFineX = vnoise((vWorldPos.xz + vec2(0.45, 0.0)) * 0.65 + 3.7);
            float usFineZ = vnoise((vWorldPos.xz + vec2(0.0, 0.45)) * 0.65 + 3.7);
            float usMed   = vnoise(vWorldPos.xz * 0.22 + 11.2);
            float usBump  = smoothstep(0.14, 0.86, usFine * 0.58 + usMed * 0.42);
            float usShade = mix(mix(0.44, 0.62, customAmt), mix(1.08, 1.18, customAmt), usBump);
            vec3 pftTint  = baseUsTint * usShade;

            float visCov = 1.0 - exp(-covSum * 3.2);
            float distTint = smoothstep(16.0, 130.0, vViewDepth);
            float usBlend = clamp(visCov * mix(0.42, mix(0.90, 0.94, customAmt), distTint), 0.0, 0.94);
            albedo = mix(albedo, pftTint, usBlend);
            usMatteW = clamp(usBlend, 0.0, 1.0);

            // Subtle dappled normal relief so sunlit distant gaps read as vegetated canopy instead of flat paint
            float reliefW = usBlend * smoothstep(25.0, 100.0, vViewDepth) * 0.34;
            N = normalize(N + vec3(usFine - usFineX, 0.0, usFine - usFineZ) * reliefW);
        }
        // Subtle sub-canopy floor darkening based on iLand LIF (invalid cells default to 1.0)
        albedo *= mix(0.68, 1.04, lifSum);
    }

    // Seamless far-field & small-regeneration canopy tinting from 2x2 m SaplingCellGPU grid.
    // Small seedlings (< 0.25 m) never spawn 3D trees but tint gently at all distances;
    // taller saplings (>= 0.25 m) blend smoothly into a textured regeneration carpet as 3D stems thin out.
    float regenMatteW = 0.0;
    if (uHasSaplings != 0) {
        ivec2 sSz = textureSize(uSaplingTex, 0);
        int stepPx = (vViewDepth > 600.0) ? 2 : 1;
        vec2 gp = vWorldUV * vec2(sSz) - 0.5;
        vec2 cellF = floor(gp / float(stepPx)) * float(stepPx);
        ivec2 c0 = clamp(ivec2(cellF), ivec2(0), sSz - ivec2(1));
        ivec2 c1 = clamp(c0 + ivec2(stepPx), ivec2(0), sSz - ivec2(1));
        vec2 gf = clamp((gp - vec2(c0)) / float(stepPx), 0.0, 1.0);

        float weights[4] = float[](
            (1.0 - gf.x) * (1.0 - gf.y),
            gf.x * (1.0 - gf.y),
            (1.0 - gf.x) * gf.y,
            gf.x * gf.y
        );
        ivec2 coords[4] = ivec2[](
            ivec2(c0.x, c0.y),
            ivec2(c1.x, c0.y),
            ivec2(c0.x, c1.y),
            ivec2(c1.x, c1.y)
        );

        float smallRaw = 0.0;
        float tallRaw  = 0.0;
        vec3  colSum   = vec3(0.0);
        float colW     = 0.0;
        for (int k = 0; k < 4; ++k) {
            uvec2 raw = texelFetch(uSaplingTex, coords[k], 0).rg;
            if ((raw.x | raw.y) == 0u) continue;
            uint sArr[4];
            sArr[0] = raw.x & 0xFFFFu;
            sArr[1] = (raw.x >> 16u) & 0xFFFFu;
            sArr[2] = raw.y & 0xFFFFu;
            sArr[3] = (raw.y >> 16u) & 0xFFFFu;
            float w = weights[k];
            for (int si = 0; si < 4; ++si) {
                uint pk = sArr[si];
                if (pk == 0u) continue;
                uint sp1 = pk & 0x3Fu;
                if (sp1 == 0u) continue;
                float hM = float((pk >> 6u) & 0x7Fu) * 0.05;
                if (hM <= 0.0) continue;
                bool isDense = (pk >> 15u) != 0u;

                float slotCov;
                if (hM < 0.25) {
                    slotCov = 0.18;
                    smallRaw += slotCov * w;
                } else {
                    slotCov = mix(0.28, 0.62, clamp((hM - 0.25) / 2.5, 0.0, 1.0)) + (isDense ? 0.15 : 0.0);
                    tallRaw += slotCov * w;
                }

                uint spIdx = sp1 - 1u;
                uint spFlags = (spIdx < uint(species.length())) ? uint(species[spIdx].autumnTint.w) : 0u;
                bool isConifer = (spFlags & PROTO_CONIFER) != 0u;
                bool isDecid   = (spFlags & PROTO_DECIDUOUS) != 0u;
                vec3 folCol = isConifer ? vec3(0.044, 0.098, 0.024) : vec3(0.072, 0.140, 0.030);
                if (isDecid && autumnAmt > 0.001) {
                    vec3 autRgb = (spIdx < uint(species.length())) ? species[spIdx].autumnTint.rgb : vec3(0.75, 0.42, 0.12);
                    folCol = mix(folCol, autRgb * 0.72, autumnAmt * 0.85);
                }
                if (isDecid && winterOff > 0.001) {
                    folCol = mix(folCol, vec3(0.11, 0.085, 0.060), winterOff * 0.78);
                }
                folCol = applyFoliageWarmth(folCol, uFoliageWarmth);

                if (uTintStrength > 0.001 && spIdx < 64u) {
                    uint tintId = uSpeciesTintId[spIdx] & 0x1Fu;
                    if (tintId > 0u && tintId < 32u && uTintPalette[tintId].a > 0.001) {
                        folCol = mix(folCol, uTintPalette[tintId].rgb * 0.55,
                                     clamp(uTintStrength * uTintPalette[tintId].a, 0.0, 1.0));
                    }
                }
                colSum += folCol * (slotCov * w);
                colW   += slotCov * w;
            }
        }

        if (colW > 1e-4) {
            float smallCov = 1.0 - exp(-smallRaw);
            float tallCov  = 1.0 - exp(-tallRaw * 1.15);
            float clumpFine = vnoise(vWorldPos.xz * 0.48 + 7.1);
            float clumpMed  = vnoise(vWorldPos.xz * 0.16 + 19.4);
            float canopyShade = mix(0.66, 1.24, clumpFine * 0.55 + clumpMed * 0.45);
            vec3 regenAlbedo = (colSum / colW) * canopyShade;

            float smallBlend = clamp(smallCov, 0.0, 1.0) * mix(0.32, 0.58, clumpFine * 0.5 + 0.5);
            float farRamp = smoothstep(160.0, max(uSaplingDist, 220.0), vViewDepth);
            float tallBlend = clamp(tallCov, 0.0, 1.0) * mix(0.22, 0.86, farRamp);
            float totalBlend = clamp(max(smallBlend, tallBlend), 0.0, 0.90);
            albedo = mix(albedo, regenAlbedo, totalBlend);
            regenMatteW = clamp(tallBlend, 0.0, 1.0);
        }
    }

    // Optional 2D GIS overlay draping
    if (uOverlayOpacity > 0.001) {
        vec4 ov = texture(uOverlayTex, vWorldUV);
        albedo = mix(albedo, ov.rgb, ov.a * uOverlayOpacity);
    }

    // Lighting
    vec3 sunCol, skyAmb, gndAmb;
    evalSunColors(uSunDir, uSunIntensity, uAmbientIntensity, uSkyTurbidity, sunCol, skyAmb, gndAmb);
    float ndl = max(dot(N, uSunDir), 0.0);
    float shadowRaw = sampleCsmShadow(uCsmTex, uCsmMat, uCsmSplits, vWorldPos, N, uSunDir, vViewDepth, uShadowsEnabled != 0);
    float shadow = mix(1.0, shadowRaw, clamp(uShadowStrength, 0.0, 1.0));
    vec3 amb = mix(gndAmb, skyAmb, N.y * 0.5 + 0.5);
    vec3 color = albedo * (amb + sunCol * ndl * shadow);

    outColor = vec4(color, 1.0);
    float terrainRough = max(mix(0.92, 0.78, rockW), max(regenMatteW * 0.92, usMatteW * 0.90));
    outNormalRough = vec4(N * 0.5 + 0.5, terrainRough);
}
)GLSL";

// -----------------------------------------------------------------------------
// Hi-Z Depth Pyramid Build (Compute)
// -----------------------------------------------------------------------------
static constexpr const char* kHiZBuildCS = R"GLSL(
#version 450 core
layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

layout(binding = 0, r32f) writeonly uniform image2D uDstMip;
layout(binding = 9) uniform sampler2D uSrcDepth;
uniform ivec2 uDstSize;
uniform ivec2 uSrcSize;
uniform int   uSrcLevel;

void main() {
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    if (gid.x >= uDstSize.x || gid.y >= uDstSize.y) return;

    ivec2 p = gid * 2;
    ivec2 maxP = uSrcSize - ivec2(1);
    float d0 = texelFetch(uSrcDepth, clamp(p + ivec2(0, 0), ivec2(0), maxP), uSrcLevel).r;
    float d1 = texelFetch(uSrcDepth, clamp(p + ivec2(1, 0), ivec2(0), maxP), uSrcLevel).r;
    float d2 = texelFetch(uSrcDepth, clamp(p + ivec2(0, 1), ivec2(0), maxP), uSrcLevel).r;
    float d3 = texelFetch(uSrcDepth, clamp(p + ivec2(1, 1), ivec2(0), maxP), uSrcLevel).r;
    // Handle odd dimensions defensively
    float dMax = max(max(d0, d1), max(d2, d3));
    if (uDstSize.x * 2 < uSrcSize.x && gid.x == uDstSize.x - 1) {
        dMax = max(dMax, texelFetch(uSrcDepth, clamp(p + ivec2(2, 0), ivec2(0), maxP), uSrcLevel).r);
        dMax = max(dMax, texelFetch(uSrcDepth, clamp(p + ivec2(2, 1), ivec2(0), maxP), uSrcLevel).r);
    }
    if (uDstSize.y * 2 < uSrcSize.y && gid.y == uDstSize.y - 1) {
        dMax = max(dMax, texelFetch(uSrcDepth, clamp(p + ivec2(0, 2), ivec2(0), maxP), uSrcLevel).r);
        dMax = max(dMax, texelFetch(uSrcDepth, clamp(p + ivec2(1, 2), ivec2(0), maxP), uSrcLevel).r);
    }
    imageStore(uDstMip, gid, vec4(dMax, 0.0, 0.0, 0.0));
}
)GLSL";

static constexpr const char* kHiZCopyCS = R"GLSL(
#version 450 core
layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

layout(binding = 0, r32f) writeonly uniform image2D uDstMip;
layout(binding = 19) uniform sampler2D uDepthTex;
uniform ivec2 uDstSize;
uniform ivec2 uDepthSize;

void main() {
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    if (gid.x >= uDstSize.x || gid.y >= uDstSize.y) return;
    vec2 uv0 = vec2(gid) / vec2(uDstSize);
    vec2 uv1 = vec2(gid + ivec2(1)) / vec2(uDstSize);
    ivec2 s0 = clamp(ivec2(floor(uv0 * vec2(uDepthSize))), ivec2(0), uDepthSize - 1);
    ivec2 s1 = clamp(ivec2(ceil(uv1 * vec2(uDepthSize))) - 1, s0, uDepthSize - 1);
    float dMax = 0.0;
    for (int y = s0.y; y <= min(s1.y, s0.y + 3); ++y) {
        for (int x = s0.x; x <= min(s1.x, s0.x + 3); ++x) {
            dMax = max(dMax, texelFetch(uDepthTex, ivec2(x, y), 0).r);
        }
    }
    imageStore(uDstMip, gid, vec4(dMax, 0.0, 0.0, 0.0));
}
)GLSL";

// -----------------------------------------------------------------------------
// Near-Camera 2x2 m Understory & Sapling Procedural Scatter (Compute)
// -----------------------------------------------------------------------------
static constexpr const char* kScatterGridCS = R"GLSL(
#version 450 core
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(binding = 7)  uniform sampler2D uHeightTex;
layout(binding = 10) uniform usampler2D uUnderstoryTex;
layout(binding = 11) uniform usampler2D uSaplingTex;

layout(std430, binding = 1) buffer InstanceBuf { GpuTreeInstance instances[]; };
layout(std430, binding = 2) readonly buffer ProtoBuf { GpuPrototype protos[]; };
layout(std430, binding = 6) readonly buffer PftBuf { GpuPft pfts[]; };
layout(std430, binding = 15) buffer ScatterCounterBuf { uint scatterCount[]; };

uniform uint  uBaseScatterIdx;
uniform uint  uMaxScatterCount;
uniform vec2  uWorldSize;
uniform vec3  uCamPos;
uniform int   uGridMode;         // 0 = understory, 1 = saplings
uniform ivec2 uGridOrigin;       // starting cell index in grid
uniform ivec2 uGridExtent;       // dispatch cell count (x, y)
uniform ivec2 uGridSize;         // full texture size
uniform float uCellSize;
uniform float uMaxDist;
uniform float uScatterBoxR;
uniform uint  uProtoCount;
uniform vec4  uFrustumPlanes[6];
uniform uint  uSpeciesTintId[64];

bool scatterSphereInFrustum(vec3 c, float r) {
    for (int i = 0; i < 6; ++i) {
        if (dot(uFrustumPlanes[i].xyz, c) + uFrustumPlanes[i].w < -r) return false;
    }
    return true;
}

uint hashU(uint x) {
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

float hashF(uint x) {
    return float(hashU(x) & 0xFFFFFFu) / 16777216.0;
}

void emitScattered(vec3 wp, float heightM, float radiusM, uint modelId, uint seed, uint flags) {
    if (modelId >= uProtoCount) return;
    vec3 d3 = wp - uCamPos;
    if (dot(d3, d3) > uMaxDist * uMaxDist) return;
    float boxR = uScatterBoxR + 16.0;
    vec3 rel = (wp - (uCamPos - vec3(boxR))) / (2.0 * boxR);
    if (any(lessThan(rel, vec3(0.0))) || any(greaterThan(rel, vec3(1.0)))) return;

    uint slot = atomicAdd(scatterCount[0], 1u);
    if (slot >= uMaxScatterCount) return;

    uint qx = uint(round(rel.x * 65535.0));
    uint qy = uint(round(rel.y * 65535.0));
    uint qz = uint(round(rel.z * 65535.0));
    uint hH = packHalf2x16(vec2(heightM, 0.0)) & 0xFFFFu;
    uint rH = packHalf2x16(vec2(radiusM, 0.0)) & 0xFFFFu;
    uint yaw = hashU(seed ^ 0x9E3779B9u) & 0xFFu;
    uint aux = (hashU(seed ^ 0x85EBCA6Bu) >> 8u) & 0xFFu;

    uvec4 d;
    d.x = qx | (qy << 16u);
    d.y = qz | (hH << 16u);
    d.z = rH | ((modelId & 0xFFFFu) << 16u);
    d.w = yaw | (aux << 8u) | (flags << 16u);
    instances[uBaseScatterIdx + slot].data = d;
}

void main() {
    ivec2 local = ivec2(gl_GlobalInvocationID.xy);
    if (local.x >= uGridExtent.x || local.y >= uGridExtent.y) return;
    ivec2 cell = uGridOrigin + local;
    if (cell.x < 0 || cell.y < 0 || cell.x >= uGridSize.x || cell.y >= uGridSize.y) return;

    vec2 cellCenterXZ = (vec2(cell) + 0.5) * uCellSize;
    float d2 = dot(cellCenterXZ - uCamPos.xz, cellCenterXZ - uCamPos.xz);
    if (d2 > uMaxDist * uMaxDist) return;

    uint baseSeed = hashU(uint(cell.x) * 73856093u ^ uint(cell.y) * 19349663u ^ uint(uGridMode + 1));

    if (uGridMode == 0) {
        // UnderstoryCell: 3 packed (pft_id:6, size_state:3, cover:7) layers
        uvec2 raw = texelFetch(uUnderstoryTex, cell, 0).rg;
        if ((raw.x | (raw.y & 0xFFFFu)) == 0u) return;
        uint cellFlags = (raw.y >> 24u) & 0xFFu;
        if ((cellFlags & 1u) == 0u) return;

        float wyCell = sampleDemHeight(uHeightTex, cellCenterXZ / max(uWorldSize, vec2(1.0)));
        float dist3 = length(vec3(cellCenterXZ.x, wyCell, cellCenterXZ.y) - uCamPos);
        if (dist3 > uMaxDist) return;
        if (dist3 > 20.0 && !scatterSphereInFrustum(vec3(cellCenterXZ.x, wyCell + 2.0, cellCenterXZ.y), uCellSize * 2.0 + 4.0)) return;

        uint lArr[3];
        lArr[0] = raw.x & 0xFFFFu;
        lArr[1] = (raw.x >> 16u) & 0xFFFFu;
        lArr[2] = raw.y & 0xFFFFu;

        const vec2 kQuadrants[4] = vec2[](
            vec2(-0.25, -0.25),
            vec2( 0.25, -0.25),
            vec2(-0.25,  0.25),
            vec2( 0.25,  0.25)
        );
        const vec2 kGrid10[10] = vec2[](
            vec2(-0.28, -0.28), vec2( 0.28,  0.28),
            vec2( 0.28, -0.28), vec2(-0.28,  0.28),
            vec2( 0.00,  0.00), vec2( 0.00, -0.34),
            vec2( 0.00,  0.34), vec2(-0.34,  0.00),
            vec2( 0.34,  0.00), vec2(-0.14,  0.14)
        );
        uint scorched = ((cellFlags & 2u) != 0u) ? 1u : 0u;

        for (int li = 0; li < 3; ++li) {
            uint packedL = lArr[li];
            uint pftId = packedL & 0x3Fu;
            if (pftId == 0u || pftId > uint(pfts.length())) continue;
            uint szState = (packedL >> 6u) & 0x7u;
            float cover = float((packedL >> 9u) & 0x7Fu) / 127.0;
            if (cover < 0.04) continue;

            GpuPft pft = pfts[pftId - 1u];
            float pftMaxD = min(max(pft.params.y, 45.0), uMaxDist);
            if (dist3 >= pftMaxD) continue;

            uint nSz = floatBitsToUint(pft.params.z);
            uint sIdx = min(szState, max(nSz, 1u) - 1u);
            uint protoId = (sIdx < 4u) ? pft.protoIds0[sIdx] : pft.protoIds1[sIdx - 4u];
            if (protoId == 0xFFFFu || protoId >= uProtoCount) continue;

            float nomH = (sIdx < 4u) ? pft.heights0[sIdx] : pft.heights1[sIdx - 4u];
            float protoNomH = max(protos[protoId].aabbMin.w, 0.1);
            bool isTallShrub = (nomH >= 1.25);
            int maxClumps = isTallShrub ? ((li == 0) ? 2 : 1) : ((li == 0) ? 10 : ((li == 1) ? 6 : 4));
            float expected = isTallShrub
                ? clamp(cover * 2.0, 0.35, float(maxClumps))
                : ((li == 0)
                    ? mix(2.4, 10.0, pow(cover, 0.70))
                    : ((li == 1)
                        ? mix(1.4, 6.0, pow(cover, 0.72))
                        : mix(1.0, 4.0, pow(cover, 0.75))));

            uint qRot = hashU(baseSeed ^ uint(li * 1315423911u)) % 10u;
            float thinComp = mix(1.0, 1.42, smoothstep(pftMaxD * 0.22, pftMaxD * 0.72, dist3));

            for (int ci = 0; ci < maxClumps; ++ci) {
                uint cSeed = hashU(baseSeed ^ uint(li * 2654435761u) ^ uint(ci * 1597334677u));
                if (isTallShrub) {
                    if (ci == 0) {
                        if (hashF(cSeed) > clamp(cover * 2.6 + 0.15, 0.35, 1.0)) continue;
                    } else {
                        if (cover <= 0.5 || float(ci) + hashF(cSeed) >= expected) continue;
                    }
                } else {
                    if (ci > 0 && float(ci) + hashF(cSeed) >= expected) continue;
                }

                float dMin, dMax;
                if (isTallShrub) {
                    dMin = (ci == 0) ? (pftMaxD * 0.72) : (pftMaxD * 0.38);
                    dMax = (ci == 0) ? pftMaxD : (pftMaxD * 0.70);
                } else if (ci == 0) {
                    dMin = pftMaxD * 0.68;
                    dMax = pftMaxD;
                } else if (ci == 1) {
                    dMin = pftMaxD * 0.48;
                    dMax = pftMaxD * 0.84;
                } else if (ci == 2 || ci == 3) {
                    dMin = pftMaxD * 0.28;
                    dMax = pftMaxD * 0.62;
                } else {
                    dMin = pftMaxD * 0.14;
                    dMax = pftMaxD * 0.40;
                }
                float bandW = max((dMax - dMin) * 0.55, 8.0);
                float dEnd = mix(min(dMin + bandW, dMax), dMax, hashF(cSeed + 5u));
                float dStart = max(dMin, dEnd - bandW);
                if (dist3 >= dEnd) continue;
                float appear = 1.0 - smoothstep(dStart, dEnd, dist3);
                if (appear <= 0.01) continue;

                vec2 jit;
                if (isTallShrub) {
                    if (maxClumps == 1) {
                        jit = (vec2(hashF(cSeed + 1u), hashF(cSeed + 2u)) - 0.5) * uCellSize * 0.78;
                    } else {
                        jit = kQuadrants[(uint(ci) + qRot) & 3u] * uCellSize +
                              (vec2(hashF(cSeed + 1u), hashF(cSeed + 2u)) - 0.5) * uCellSize * 0.36;
                    }
                } else {
                    jit = kGrid10[(uint(ci) + qRot) % 10u] * uCellSize +
                          (vec2(hashF(cSeed + 1u), hashF(cSeed + 2u)) - 0.5) * uCellSize * 0.32;
                    jit = clamp(jit, vec2(-0.48 * uCellSize), vec2(0.48 * uCellSize));
                }
                vec2 wxz = cellCenterXZ + jit;
                if (wxz.x < 0.0 || wxz.y < 0.0 || wxz.x > uWorldSize.x || wxz.y > uWorldSize.y) continue;
                float wy = sampleDemHeight(uHeightTex, wxz / max(uWorldSize, vec2(1.0)));

                float hDraw, rDraw, ySink;
                if (isTallShrub) {
                    hDraw = nomH * mix(0.85, 1.14, hashF(cSeed + 3u));
                    rDraw = protos[protoId].aabbMax.w * (hDraw / protoNomH) * 1.24 * mix(0.92, 1.15, cover) * thinComp;
                    ySink = (hDraw >= 1.4) ? (hDraw * 0.10) : 0.03;
                } else {
                    float effH = max(nomH, 0.20);
                    hDraw = effH * mix(0.76, 1.18, hashF(cSeed + 3u));
                    float baseMatR = max(protos[protoId].aabbMax.w * (hDraw / protoNomH), mix(0.36, 0.58, cover));
                    rDraw = baseMatR * mix(0.88, 1.16, hashF(cSeed + 4u)) * thinComp;
                    ySink = (hDraw < 0.50) ? -0.01 : 0.01;
                }
                uint fade6 = uint(clamp(round(appear * 63.0), 1.0, 63.0));
                uint fl = scorched | (fade6 << 2u) | ((pftId & 0x3Fu) << 8u);
                emitScattered(vec3(wxz.x, wy - ySink, wxz.y), hDraw, rDraw, protoId, cSeed, fl);
            }
        }
    } else {
        // SaplingCellGPU: 4 packed (species_id:6, height_5cm:7, aux:3) Reineke stem slots
        uvec2 raw = texelFetch(uSaplingTex, cell, 0).rg;
        if ((raw.x | raw.y) == 0u) return;

        float wyCell = sampleDemHeight(uHeightTex, cellCenterXZ / max(uWorldSize, vec2(1.0)));
        float dist3 = length(vec3(cellCenterXZ.x, wyCell, cellCenterXZ.y) - uCamPos);
        if (dist3 > uMaxDist) return;
        if (dist3 > 95.0 && !scatterSphereInFrustum(vec3(cellCenterXZ.x, wyCell + 2.0, cellCenterXZ.y), uCellSize * 2.5 + 4.0)) return;

        uint sArr[4];
        sArr[0] = raw.x & 0xFFFFu;
        sArr[1] = (raw.x >> 16u) & 0xFFFFu;
        sArr[2] = raw.y & 0xFFFFu;
        sArr[3] = (raw.y >> 16u) & 0xFFFFu;

        // Count 3D-eligible saplings (>= 0.25 m); small seedlings tint terrain only.
        int n3d = 0;
        for (int si = 0; si < 4; ++si) {
            uint pk = sArr[si];
            if (pk == 0u) continue;
            uint sp1 = pk & 0x3Fu;
            float hM = float((pk >> 6u) & 0x7Fu) * 0.05;
            if (sp1 > 0u && hM >= 0.25) ++n3d;
        }
        if (n3d == 0) return;

        const vec2 kQuadrants[4] = vec2[](
            vec2(-0.25, -0.25),
            vec2( 0.25, -0.25),
            vec2(-0.25,  0.25),
            vec2( 0.25,  0.25)
        );
        float thinComp = (n3d > 1) ? mix(1.0, 1.32, smoothstep(150.0, 320.0, dist3)) : 1.0;
        float farComp  = mix(1.0, 1.35, smoothstep(260.0, uMaxDist, dist3));
        uint qRot = baseSeed & 3u;

        uint lastSpTarget = 0xFFFFFFFFu;
        uint lastH5 = 0xFFFFFFFFu;
        uint lastProto = 0xFFFFFFFFu;

        for (int si = 0; si < 4; ++si) {
            uint pk = sArr[si];
            if (pk == 0u) continue;
            uint sp1 = pk & 0x3Fu;
            if (sp1 == 0u) continue;
            uint h5 = (pk >> 6u) & 0x7Fu;
            float hM = float(h5) * 0.05;
            if (hM < 0.25) continue;

            uint seed = hashU(baseSeed ^ uint(si * 1597334677u));
            float dMin, dMax, bandW;
            if (si == 0) {
                dMin = 360.0; dMax = uMaxDist; bandW = 60.0;
            } else if (si == 1) {
                dMin = 210.0; dMax = 340.0; bandW = 55.0;
            } else if (si == 2) {
                dMin = 170.0; dMax = 280.0; bandW = 50.0;
            } else {
                dMin = 140.0; dMax = 230.0; bandW = 45.0;
            }
            float dEnd = mix(min(dMin + bandW, dMax), dMax, hashF(seed));
            float dStart = max(dMin, dEnd - bandW);
            if (dist3 >= dEnd) continue;
            float appear = 1.0 - smoothstep(dStart, dEnd, dist3);
            if (appear <= 0.01) continue;

            uint spTarget = sp1 - 1u;
            uint bestProto = 0xFFFFFFFFu;
            if (spTarget == lastSpTarget && h5 == lastH5) {
                bestProto = lastProto;
            } else {
                float bestDiff = 1e9;
                // First prefer well-crowned sapling prototypes (avoid sparse twig-only models)
                for (uint p = 0u; p < uProtoCount; ++p) {
                    if (protos[p].meta.x == spTarget && (protos[p].meta.y & 0xFFu) == CAT_SAPLING) {
                        float nomH = max(protos[p].aabbMin.w, 0.1);
                        float crRatio = protos[p].aabbMax.w / nomH;
                        if (crRatio < 0.24) continue;
                        float diff = abs(nomH - hM);
                        if (diff < bestDiff) { bestDiff = diff; bestProto = p; }
                    }
                }
                if (bestProto == 0xFFFFFFFFu) {
                    for (uint p = 0u; p < uProtoCount; ++p) {
                        if (protos[p].meta.x == spTarget && (protos[p].meta.y & 0xFFu) == CAT_SAPLING) {
                            float diff = abs(protos[p].aabbMin.w - hM);
                            if (diff < bestDiff) { bestDiff = diff; bestProto = p; }
                        }
                    }
                }
                lastSpTarget = spTarget;
                lastH5 = h5;
                lastProto = bestProto;
            }
            if (bestProto == 0xFFFFFFFFu) continue;

            vec2 jit;
            if (n3d == 1) {
                jit = (vec2(hashF(seed + 1u), hashF(seed + 2u)) - 0.5) * uCellSize * 0.76;
            } else {
                uint qIdx = (uint(si) + qRot) & 3u;
                vec2 fine = (vec2(hashF(seed + 1u), hashF(seed + 2u)) - 0.5) * uCellSize * 0.32;
                jit = kQuadrants[qIdx] * uCellSize + fine;
            }
            vec2 wxz = cellCenterXZ + jit;
            if (wxz.x < 0.0 || wxz.y < 0.0 || wxz.x > uWorldSize.x || wxz.y > uWorldSize.y) continue;
            float wy = sampleDemHeight(uHeightTex, wxz / max(uWorldSize, vec2(1.0)));
            float hDraw = (si == 0)
                ? clamp(hM * mix(0.95, 1.05, hashF(seed + 3u)), 0.30, 4.2)
                : clamp(hM * mix(0.86, 1.10, hashF(seed + 3u)), 0.30, 4.2);
            float smallBush = mix(1.38, 1.0, smoothstep(0.25, 1.05, hDraw));
            float rM = protos[bestProto].aabbMax.w * (hDraw / max(protos[bestProto].aabbMin.w, 0.2)) * smallBush * thinComp * farComp;
            uint tintId = (spTarget < 64u) ? (uSpeciesTintId[spTarget] & 0x1Fu) : 0u;
            uint fade6 = uint(clamp(round(appear * 63.0), 1.0, 63.0));
            uint sapFlags = (tintId << TREE_FLAG_TINT_SHIFT) | (fade6 << 2u);
            emitScattered(vec3(wxz.x, wy - 0.03, wxz.y), hDraw, rM, bestProto, seed, sapFlags);
        }
    }
}
)GLSL";

// -----------------------------------------------------------------------------
// GPU Frustum + Hi-Z Culling & Distance LOD Selection (Compute Pass 1)
// -----------------------------------------------------------------------------
static constexpr const char* kCullCountCS = R"GLSL(
#version 450 core
layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

layout(binding = 9) uniform sampler2D uHiZTex;

layout(std430, binding = 0)  readonly buffer TileBuf { GpuTileHeader tiles[]; };
layout(std430, binding = 1)  readonly buffer InstanceBuf { GpuTreeInstance instances[]; };
layout(std430, binding = 2)  readonly buffer ProtoBuf { GpuPrototype protos[]; };
layout(std430, binding = 7)  buffer ProtoLodCountBuf { uint protoLodCount[]; };
layout(std430, binding = 14) buffer CullScratchBuf { uint cullScratch[]; };
layout(std430, binding = 15) readonly buffer ScatterCounterBuf { uint scatterCounter[]; };

uniform uint  uStaticCount;
uniform uint  uTileCount;
uniform uint  uBaseScatterIdx;
uniform uint  uMaxScatterCount;
uniform uint  uProtoCount;
uniform mat4  uViewProj;
uniform vec4  uFrustumPlanes[6];
uniform vec3  uCamPos;
uniform vec2  uScatterBoxParams; // x = understory boxR, y = sapling boxR
uniform vec3  uScatterCamUnderstory;
uniform vec3  uScatterCamSapling;
uniform uint  uSaplingScatterBase;
uniform float uLodBias;
uniform int   uForceLod;         // -1 = auto, 0..3 = force
uniform int   uEnableHiZ;
uniform int   uEnableTrees;
uniform int   uEnableSaplings;
uniform int   uEnableDeadStanding;
uniform int   uEnableDeadLying;
uniform int   uEnableUnderstory;
uniform float uSeasonDay;
uniform ivec2 uHiZSize;
uniform int   uHiZMipCount;
uniform float uProjScaleY;
uniform float uMaxTreeDist;

uint findTile(uint idx) {
    uint lo = 0u;
    uint hi = uTileCount;
    while (lo + 1u < hi) {
        uint mid = (lo + hi) >> 1u;
        uint off = floatBitsToUint(tiles[mid].originCount.w);
        if (idx >= off) lo = mid;
        else hi = mid;
    }
    return lo;
}

vec3 decodeInstanceWorldPos(uint idx, vec3 qPos) {
    if (idx < uStaticCount) {
        uint ti = findTile(idx);
        vec3 orig = tiles[ti].originCount.xyz;
        vec3 ext  = tiles[ti].extentCount.xyz;
        return orig + qPos * ext;
    }
    // Scattered near-camera instance encoded relative to scatter camera box
    bool isSap = (idx >= uSaplingScatterBase);
    vec3 cam = isSap ? uScatterCamSapling : uScatterCamUnderstory;
    float boxR = (isSap ? uScatterBoxParams.y : uScatterBoxParams.x) + 16.0;
    return (cam - vec3(boxR)) + qPos * (2.0 * boxR);
}

bool sphereInFrustum(vec3 c, float r) {
    for (int i = 0; i < 6; ++i) {
        if (dot(uFrustumPlanes[i].xyz, c) + uFrustumPlanes[i].w < -r) {
            return false;
        }
    }
    return true;
}

bool isOccludedByHiZ(vec3 c, float r) {
    if (uEnableHiZ == 0) return false;
    vec4 clipC = uViewProj * vec4(c, 1.0);
    if (clipC.w <= r + 1.0) return false;  // Straddles near plane: never cull

    // Project bounding sphere corners conservatively (8 corners of cube)
    vec2 ndcMin = vec2( 2.0);
    vec2 ndcMax = vec2(-2.0);
    float zMin = 1.0;
    for (int i = 0; i < 8; ++i) {
        vec3 corner = c + vec3(
            ((i & 1) != 0 ? r : -r),
            ((i & 2) != 0 ? r : -r),
            ((i & 4) != 0 ? r : -r)
        );
        vec4 p = uViewProj * vec4(corner, 1.0);
        if (p.w <= 0.1) return false;
        vec3 ndc = p.xyz / p.w;
        ndcMin = min(ndcMin, ndc.xy);
        ndcMax = max(ndcMax, ndc.xy);
        zMin = min(zMin, ndc.z);
    }
    float depthNearest = clamp(zMin * 0.5 + 0.5, 0.0, 1.0);
    vec2 uvMin = clamp(ndcMin * 0.5 + 0.5, 0.0, 1.0);
    vec2 uvMax = clamp(ndcMax * 0.5 + 0.5, 0.0, 1.0);

    vec2 pxSize = (uvMax - uvMin) * vec2(uHiZSize);
    float maxDim = max(pxSize.x, pxSize.y);
    int mip = clamp(int(ceil(log2(max(maxDim, 1.0)))), 0, uHiZMipCount - 1);
    float d0 = textureLod(uHiZTex, vec2(uvMin.x, uvMin.y), float(mip)).r;
    float d1 = textureLod(uHiZTex, vec2(uvMax.x, uvMin.y), float(mip)).r;
    float d2 = textureLod(uHiZTex, vec2(uvMin.x, uvMax.y), float(mip)).r;
    float d3 = textureLod(uHiZTex, vec2(uvMax.x, uvMax.y), float(mip)).r;
    float hizMax = max(max(d0, d1), max(d2, d3));
    return depthNearest > (hizMax + 0.0025);
}

void main() {
    uint gid = gl_GlobalInvocationID.x;
    uint scatCount = min(scatterCounter[0], uMaxScatterCount);
    uint idx;
    if (gid < uStaticCount) {
        idx = gid;
    } else if (gid - uStaticCount < scatCount) {
        idx = uBaseScatterIdx + (gid - uStaticCount);
    } else {
        return;
    }

    cullScratch[gid] = 0u;

    vec3 qPos;
    float hM, rM, yaw, aux;
    uint modelId, flags;
    unpackTreeInstance(instances[idx].data, qPos, hM, rM, modelId, yaw, aux, flags);
    if (modelId >= uProtoCount) return;

    GpuPrototype proto = protos[modelId];
    uint cat = proto.meta.y & 0xFFu;
    if (uEnableTrees == 0 && cat == CAT_TREE) return;
    if (uEnableSaplings == 0 && cat == CAT_SAPLING) return;
    if (uEnableDeadStanding == 0 && cat == CAT_DEAD_STANDING) return;
    if (uEnableDeadLying == 0 && cat == CAT_DEAD_LYING) return;
    if (uEnableUnderstory == 0 && cat == CAT_UNDERSTORY) return;

    vec3 wp = decodeInstanceWorldPos(idx, qPos);
    float nomH = max(proto.aabbMin.w, 0.05);
    float scaleH = hM / nomH;
    vec3 sphC;
    float sphR;
    if (cat == CAT_DEAD_LYING) {
        sphC = wp + vec3(cos(yaw), 0.0, sin(yaw)) * (hM * 0.5) + vec3(0.0, rM, 0.0);
        sphR = hM * 0.62 + rM;
    } else {
        sphC = wp + proto.impSphere.xyz * scaleH;
        sphR = max(proto.impSphere.w * scaleH, max(hM * 0.65, rM * 1.15));
    }

    if (!sphereInFrustum(sphC, sphR)) return;

    float dist = length(sphC - uCamPos);
    vec4 lodDist = proto.lodDistances * max(uLodBias, 0.25);
    if (cat == CAT_SAPLING) {
        lodDist.w = max(lodDist.w, mix(340.0, 560.0, clamp(hM / 3.5, 0.0, 1.0)) * max(uLodBias, 0.5));
    } else if (((proto.meta.y >> 16u) & PROTO_SHALLOW_CULL) == 0u && proto.lodDistances.w >= 10000.0) {
        lodDist.w = max(lodDist.w, uMaxTreeDist);
    }
    if (uForceLod < 0 && dist > lodDist.w + sphR) return;

    // Hi-Z ridge occlusion (skip on very close trees, terrain-hugging saplings < 280 m, & low understory clumps)
    if (cat != CAT_UNDERSTORY && !(cat == CAT_SAPLING && dist < 280.0) && !(dist < 140.0 && sphR < 2.5) && dist > max(sphR * 3.0, 28.0) && isOccludedByHiZ(sphC, sphR * 1.05)) return;

    // LOD selection with 18% dithered crossfade overlap zone
    bool hasImp = ((proto.meta.y >> 16u) & PROTO_HAS_IMPOSTOR) != 0u;
    if (cat == CAT_DEAD_LYING) {
        hasImp = false;
        lodDist.w = min(lodDist.w, 380.0);
    }
    uint lod0 = 0u;
    uint lod1 = 0u;
    bool dual = false;
    float fade0 = 1.0;
    float fade1 = 0.0;

    if (uForceLod >= 0) {
        lod0 = uint(clamp(uForceLod, 0, hasImp ? 3 : 2));
    } else {
        if (dist < lodDist.x) {
            lod0 = 0u;
            float b0 = lodDist.x * 0.82;
            if (dist > b0) {
                dual = true; lod1 = 1u;
                fade1 = (dist - b0) / max(lodDist.x - b0, 1.0);
                fade0 = 1.0 - fade1;
            }
        } else if (dist < lodDist.y) {
            lod0 = 1u;
            float b1 = lodDist.y * 0.82;
            if (dist > b1) {
                dual = true; lod1 = 2u;
                fade1 = (dist - b1) / max(lodDist.y - b1, 1.0);
                fade0 = 1.0 - fade1;
            }
        } else if (dist < lodDist.z || !hasImp) {
            lod0 = 2u;
            if (hasImp) {
                float b2 = lodDist.z * 0.82;
                if (dist > b2) {
                    dual = true; lod1 = 3u;
                    fade1 = (dist - b2) / max(lodDist.z - b2, 1.0);
                    fade0 = 1.0 - fade1;
                }
            }
        } else {
            lod0 = 3u;
        }
    }

    // Smooth sub-pixel far-impostor fade-out (avoid hard pop)
    if (uForceLod < 0 && lod0 == 3u && !dual) {
        float pxDiam = (2.0 * sphR / max(dist, 1.0)) * uProjScaleY;
        if (pxDiam < 0.75) return;
        fade0 *= smoothstep(0.75, 2.0, pxDiam);
    }

    // Distance fade-out near maxCull for understory/shallow-cull assets and saplings
    if (uForceLod < 0 && ((lod0 == 2u && !hasImp) || cat == CAT_SAPLING || cat == CAT_UNDERSTORY)) {
        float distFade = 1.0 - smoothstep(lodDist.w * 0.78, lodDist.w, dist);
        fade0 *= distFade;
        if (dual) fade1 *= distFade;
    }

    // Smooth per-stem fade carried from kScatterGridCS in bits 2..7 of living sapling/understory flags
    if ((cat == CAT_SAPLING || cat == CAT_UNDERSTORY) && idx >= uBaseScatterIdx) {
        uint fade6 = (flags >> 2u) & 0x3Fu;
        float scatFade = (fade6 > 0u) ? (float(fade6) / 63.0) : 1.0;
        fade0 *= scatFade;
        if (dual) fade1 *= scatFade;
    }

    if (fade0 <= 0.005 && (!dual || fade1 <= 0.005)) return;

    atomicAdd(protoLodCount[modelId * 4u + lod0], 1u);
    if (dual) atomicAdd(protoLodCount[modelId * 4u + lod1], 1u);

    uint f0u = uint(clamp(round(fade0 * 255.0), 0.0, 255.0));
    uint f1u = uint(clamp(round(fade1 * 255.0), 0.0, 255.0));
    uint packedCull = (1u << 31u)
                | (lod0 & 0x3u)
                | ((dual ? 1u : 0u) << 2u)
                | ((lod1 & 0x3u) << 3u)
                | (f0u << 8u)
                | (f1u << 16u);
    cullScratch[gid] = packedCull;
}
)GLSL";

// -----------------------------------------------------------------------------
// Prefix Sum & Indirect Draw Command Builder (Single workgroup, 1024 threads)
// -----------------------------------------------------------------------------
static constexpr const char* kPrefixSumCS = R"GLSL(
#version 450 core
layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

struct DrawElementsIndirectCommand {
    uint count;
    uint instanceCount;
    uint firstIndex;
    uint baseVertex;
    uint baseInstance;
};

struct DrawArraysIndirectCommand {
    uint count;
    uint instanceCount;
    uint first;
    uint baseInstance;
};

layout(std430, binding = 3)  readonly buffer SubmeshBuf { GpuSubmesh submeshes[]; };
layout(std430, binding = 7)  buffer ProtoLodCountBuf { uint protoLodCount[]; };
layout(std430, binding = 8)  buffer ProtoLodOffsetBuf { uint protoLodOffset[]; };
layout(std430, binding = 9)  buffer ProtoLodCursorBuf { uint protoLodCursor[]; };
layout(std430, binding = 12) buffer IndirectCmdBuf { DrawElementsIndirectCommand cmds[]; };
layout(std430, binding = 13) buffer ImpostorCmdBuf { DrawArraysIndirectCommand impCmd; };

uniform uint uProtoCount;
uniform uint uSubmeshCount;
uniform uint uMaxVisibleInstances;
uniform uint uMaxVisibleImpostors;

void main() {
    uint geomOffset = 0u;
    uint impOffset  = 0u;
    for (uint p = 0u; p < uProtoCount; ++p) {
        for (uint l = 0u; l < 4u; ++l) {
            uint b = p * 4u + l;
            uint c = protoLodCount[b];
            if (l < 3u) {
                uint clampedOff = min(geomOffset, uMaxVisibleInstances);
                uint avail = (clampedOff < uMaxVisibleInstances) ? (uMaxVisibleInstances - clampedOff) : 0u;
                uint clampedC = min(c, avail);
                protoLodOffset[b] = clampedOff;
                protoLodCount[b]  = clampedC;
                protoLodCursor[b] = 0u;
                geomOffset += clampedC;
            } else {
                uint clampedOff = min(impOffset, uMaxVisibleImpostors);
                uint avail = (clampedOff < uMaxVisibleImpostors) ? (uMaxVisibleImpostors - clampedOff) : 0u;
                uint clampedC = min(c, avail);
                protoLodOffset[b] = clampedOff;
                protoLodCount[b]  = clampedC;
                protoLodCursor[b] = 0u;
                impOffset += clampedC;
            }
        }
    }

    for (uint s = 0u; s < uSubmeshCount; ++s) {
        GpuSubmesh sm = submeshes[s];
        uint p = sm.info.y;
        uint l = sm.info.z;
        uint b = p * 4u + l;
        cmds[s].instanceCount = (l < 3u) ? protoLodCount[b] : 0u;
        cmds[s].baseInstance  = (l < 3u) ? protoLodOffset[b] : 0u;
    }

    impCmd.count         = 6u;
    impCmd.instanceCount = min(impOffset, uMaxVisibleImpostors);
    impCmd.first         = 0u;
    impCmd.baseInstance  = 0u;
}
)GLSL";

// -----------------------------------------------------------------------------
// Compact Visible Instances & Impostors (Compute Pass 3)
// -----------------------------------------------------------------------------
static constexpr const char* kCullScatterCS = R"GLSL(
#version 450 core
layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

layout(std430, binding = 1)  readonly buffer InstanceBuf { GpuTreeInstance instances[]; };
layout(std430, binding = 8)  readonly buffer ProtoLodOffsetBuf { uint protoLodOffset[]; };
layout(std430, binding = 9)  buffer ProtoLodCursorBuf { uint protoLodCursor[]; };
layout(std430, binding = 10) writeonly buffer VisibleInstBuf { uvec2 visInst[]; };
layout(std430, binding = 11) writeonly buffer VisibleImpBuf { uvec2 visImp[]; };
layout(std430, binding = 14) readonly buffer CullScratchBuf { uint cullScratch[]; };
layout(std430, binding = 15) readonly buffer ScatterCounterBuf { uint scatterCounter[]; };

uniform uint uStaticCount;
uniform uint uBaseScatterIdx;
uniform uint uMaxScatterCount;
uniform uint uMaxVisibleInstances;
uniform uint uMaxVisibleImpostors;

void main() {
    uint gid = gl_GlobalInvocationID.x;
    uint scatCount = min(scatterCounter[0], uMaxScatterCount);
    uint idx;
    if (gid < uStaticCount) idx = gid;
    else if (gid - uStaticCount < scatCount) idx = uBaseScatterIdx + (gid - uStaticCount);
    else return;

    uint packedCull = cullScratch[gid];
    if ((packedCull & (1u << 31u)) == 0u) return;

    uint modelId = (instances[idx].data.z >> 16u) & 0xFFFFu;
    uint lod0 = packedCull & 0x3u;
    bool dual = ((packedCull >> 2u) & 1u) != 0u;
    uint lod1 = (packedCull >> 3u) & 0x3u;
    uint f0u  = (packedCull >> 8u) & 0xFFu;
    uint f1u  = (packedCull >> 16u) & 0xFFu;

    // Bit 8 of meta: 0 = fade IN (keep if ign < f), 1 = fade OUT (keep if ign >= 1-f)
    {
        uint b = modelId * 4u + lod0;
        uint cur = atomicAdd(protoLodCursor[b], 1u);
        uint dst = protoLodOffset[b] + cur;
        uint meta = f0u | (dual ? 0x100u : 0u);  // primary fades OUT when dual
        if (lod0 < 3u) {
            if (dst < uMaxVisibleInstances) visInst[dst] = uvec2(idx, meta);
        } else {
            if (dst < uMaxVisibleImpostors) visImp[dst] = uvec2(idx, meta);
        }
    }
    if (dual) {
        uint b = modelId * 4u + lod1;
        uint cur = atomicAdd(protoLodCursor[b], 1u);
        uint dst = protoLodOffset[b] + cur;
        uint meta = f1u;  // secondary fades IN (complement of primary)
        if (lod1 < 3u) {
            if (dst < uMaxVisibleInstances) visInst[dst] = uvec2(idx, meta);
        } else {
            if (dst < uMaxVisibleImpostors) visImp[dst] = uvec2(idx, meta);
        }
    }
}
)GLSL";

// -----------------------------------------------------------------------------
// LOD 0-2 Tree / Deadwood / Sapling / Understory Geometry Pass
// -----------------------------------------------------------------------------
static constexpr const char* kTreeGeomVS = R"GLSL(
#version 450 core
#extension GL_ARB_shader_draw_parameters : require

layout(location = 0) in uvec3 aPosU16;      // UNORM16 in prototype [aabb_min, aabb_max]
layout(location = 1) in uvec2 aUvU16;       // UNORM16 in submesh [uv_min, uv_max]
layout(location = 2) in vec3  aNormalS8;    // SNORM8 normalized
layout(location = 3) in float aAO;          // UNORM8
layout(location = 4) in float aWindWeight;  // UNORM8
layout(location = 5) in uint  aRoleFlags;   // low 4 bits = SubmeshRole

layout(binding = 7) uniform sampler2D uHeightTex;

layout(std430, binding = 0)  readonly buffer TileBuf { GpuTileHeader tiles[]; };
layout(std430, binding = 1)  readonly buffer InstanceBuf { GpuTreeInstance instances[]; };
layout(std430, binding = 2)  readonly buffer ProtoBuf { GpuPrototype protos[]; };
layout(std430, binding = 3)  readonly buffer SubmeshBuf { GpuSubmesh submeshes[]; };
layout(std430, binding = 4)  readonly buffer MatBuf { GpuMaterial mats[]; };
layout(std430, binding = 10) readonly buffer VisibleInstBuf { uvec2 visInst[]; };

uniform mat4  uViewProj;
uniform vec2  uWorldSize;
uniform uint  uStaticCount;
uniform uint  uTileCount;
uniform uint  uSaplingScatterBase;
uniform vec2  uScatterBoxParams;
uniform vec3  uScatterCamUnderstory;
uniform vec3  uScatterCamSapling;
uniform float uTimeSec;
uniform float uWindStrength;
uniform float uSeasonDay;
uniform int   uDrawIdOffset;

out vec3  vWorldPos;
out vec3  vWorldNormal;
out vec3  vSphereNormal;
out vec2  vUV;
out float vAO;
out float vViewDepth;
flat out uint  vMatId;
flat out uint  vProtoId;
flat out uint  vInstFlags;
flat out float vAux01;
flat out uint  vFadeMeta;
flat out uint  vSubmeshRole;

uint findTile(uint idx) {
    uint lo = 0u;
    uint hi = uTileCount;
    while (lo + 1u < hi) {
        uint mid = (lo + hi) >> 1u;
        uint off = floatBitsToUint(tiles[mid].originCount.w);
        if (idx >= off) lo = mid;
        else hi = mid;
    }
    return lo;
}

vec3 decodeInstanceWorldPos(uint idx, vec3 qPos) {
    if (idx < uStaticCount) {
        uint ti = findTile(idx);
        return tiles[ti].originCount.xyz + qPos * tiles[ti].extentCount.xyz;
    }
    bool isSap = (idx >= uSaplingScatterBase);
    vec3 cam = isSap ? uScatterCamSapling : uScatterCamUnderstory;
    float boxR = (isSap ? uScatterBoxParams.y : uScatterBoxParams.x) + 16.0;
    return (cam - vec3(boxR)) + qPos * (2.0 * boxR);
}

vec3 sampleTerrainNormal(vec2 wxz) {
    vec2 uv = clamp(wxz / max(uWorldSize, vec2(1.0)), 0.0, 1.0);
    vec2 texSz = max(vec2(textureSize(uHeightTex, 0)), vec2(2.0));
    vec2 du = vec2(1.0 / (texSz.x - 1.0), 0.0);
    vec2 dv = vec2(0.0, 1.0 / (texSz.y - 1.0));
    float hL = sampleDemHeight(uHeightTex, uv - du);
    float hR = sampleDemHeight(uHeightTex, uv + du);
    float hD = sampleDemHeight(uHeightTex, uv - dv);
    float hU = sampleDemHeight(uHeightTex, uv + dv);
    float sx = max(uWorldSize.x / (texSz.x - 1.0), 0.5);
    float sz = max(uWorldSize.y / (texSz.y - 1.0), 0.5);
    return normalize(vec3((hL - hR) / (2.0 * sx), 1.0, (hD - hU) / (2.0 * sz)));
}

void main() {
    uint submeshIdx = uint(uDrawIdOffset + gl_DrawIDARB);
    GpuSubmesh sm = submeshes[submeshIdx];
    GpuMaterial mat = mats[sm.info.x];
    GpuPrototype proto = protos[sm.info.y];

    uint visIdx = uint(gl_BaseInstanceARB + gl_InstanceID);
    uvec2 vi = visInst[visIdx];
    uint instIdx = vi.x;

    vec3 qPos;
    float hM, rM, yaw, aux;
    uint modelId, flags;
    unpackTreeInstance(instances[instIdx].data, qPos, hM, rM, modelId, yaw, aux, flags);

    // Skip foliage submeshes for winter deciduous or defoliated trees
    uint matFlags = floatBitsToUint(mat.params.w);
    bool isFol = (matFlags & MAT_IS_FOLIAGE) != 0u;
    uint variantFl = (proto.meta.y >> 16u) & 0xFFFFu;
    float autumnAmt = 0.0, winterOff = 0.0;
    computeSeasonFactors(uSeasonDay, autumnAmt, winterOff);
    uint protoCatVS = proto.meta.y & 0xFFu;
    bool woodOnly = (protoCatVS != CAT_UNDERSTORY) && ((flags & TREE_FLAG_WOOD_ONLY) != 0u);
    bool hideWinterLeaves = isFol && (variantFl & PROTO_DECIDUOUS) != 0u &&
                            (protoCatVS != CAT_UNDERSTORY) &&
                            (flags & TREE_FLAG_STATE_MASK) == 0u &&
                            winterOff > 0.72 &&
                            (aux < winterOff);
    if (isFol && (woodOnly || hideWinterLeaves)) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    vec3 wpBase = decodeInstanceWorldPos(instIdx, qPos);
    vec3 tNorm = vec3(0.0, 1.0, 0.0);
    if ((flags & TREE_FLAG_CONFORM_TERRAIN) != 0u && (proto.meta.y & 0xFFu) == CAT_DEAD_LYING) {
        tNorm = sampleTerrainNormal(wpBase.xz);
    }

    vec3 scale, axX, axY, axZ;
    computeInstanceBasis(wpBase, hM, rM, yaw, flags, proto, tNorm, scale, axX, axY, axZ);

    vec3 lp = mix(proto.aabbMin.xyz, proto.aabbMax.xyz, vec3(aPosU16) / 65535.0);
    vec3 ln = normalize(aNormalS8 + vec3(0.0, 1e-5, 0.0));

    // World position & normal
    vec3 sp = lp * scale;
    vec3 wp = wpBase + axX * sp.x + axY * sp.y + axZ * sp.z;

    // Gentle multi-frequency wind sway (skip deadwood; synchronized wood+foliage main sway, tiny leaf-only flutter)
    uint protoCat = proto.meta.y & 0xFFu;
    if (protoCat != CAT_DEAD_STANDING && protoCat != CAT_DEAD_LYING &&
        uWindStrength > 0.001 && aWindWeight > 0.005) {
        float phase = wpBase.x * 0.13 + wpBase.z * 0.17 + aux * 6.2831;
        float swayX = sin(uTimeSec * 1.15 + phase) * 0.65 + sin(uTimeSec * 2.3 + phase * 1.7) * 0.35;
        float swayZ = cos(uTimeSec * 0.92 + phase * 1.3) * 0.60;
        float amp = uWindStrength * aWindWeight * min(hM * 0.045, 0.65);
        wp.x += swayX * amp;
        wp.z += swayZ * amp;
        if (isFol) {
            float flutter = sin(uTimeSec * 3.8 + lp.x * 2.1 + lp.z * 1.9 + phase);
            float fAmp = uWindStrength * aWindWeight * 0.015;
            wp.x += flutter * fAmp;
            wp.z += cos(uTimeSec * 3.4 + lp.z * 2.3 + phase) * fAmp;
        }
    }

    vec3 wn = normalize(axX * (ln.x / max(scale.x, 0.01))
                      + axY * (ln.y / max(scale.y, 0.01))
                      + axZ * (ln.z / max(scale.z, 0.01)));

    vec3 sc = proto.impSphere.xyz * scale;
    vec3 worldCenter = wpBase + axX * sc.x + axY * sc.y + axZ * sc.z;

    vec4 clip = uViewProj * vec4(wp, 1.0);
    gl_Position = clip;
    vWorldPos = wp;
    vWorldNormal = wn;
    vSphereNormal = normalize(wp - worldCenter + vec3(0.0, 1e-4, 0.0));
    vUV = mix(sm.uvBounds.xy, sm.uvBounds.zw, vec2(aUvU16) / 65535.0);
    vAO = aAO;
    vViewDepth = clip.w;
    vMatId = sm.info.x;
    vProtoId = sm.info.y;
    vInstFlags = flags;
    vAux01 = aux;
    vFadeMeta = vi.y;
    vSubmeshRole = sm.info.w;
}
)GLSL";

static constexpr const char* kTreeGeomFS = R"GLSL(
#version 450 core
in vec3  vWorldPos;
in vec3  vWorldNormal;
in vec3  vSphereNormal;
in vec2  vUV;
in float vAO;
in float vViewDepth;
flat in uint  vMatId;
flat in uint  vProtoId;
flat in uint  vInstFlags;
flat in float vAux01;
flat in uint  vFadeMeta;
flat in uint  vSubmeshRole;

layout(binding = 0) uniform sampler2DArray uMat1024Repeat;
layout(binding = 1) uniform sampler2DArray uMat1024Clamp;
layout(binding = 2) uniform sampler2DArray uMat512Clamp;
layout(binding = 8) uniform sampler2DArrayShadow uCsmTex;

layout(std430, binding = 2) readonly buffer ProtoBuf { GpuPrototype protos[]; };
layout(std430, binding = 4) readonly buffer MatBuf { GpuMaterial mats[]; };
layout(std430, binding = 5) readonly buffer SpeciesBuf { GpuSpecies species[]; };
layout(std430, binding = 6) readonly buffer PftBuf { GpuPft pfts[]; };

uniform vec3  uCamPos;
uniform vec3  uSunDir;
uniform float uSeasonDay;
uniform int   uShadowsEnabled;
uniform mat4  uCsmMat[3];
uniform vec4  uCsmSplits;
uniform int   uIsAlphaPass;
uniform float uSunIntensity;
uniform float uAmbientIntensity;
uniform float uShadowStrength;
uniform float uSkyTurbidity;
uniform float uFoliageWarmth;
uniform vec4  uTintPalette[32];
uniform float uTintStrength;
uniform float uTintFoliageWeight;
uniform float uTintWoodWeight;
uniform int   uDimUnselected;

layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outNormalRough;

void main() {
    // Dithered LOD crossfade (complementary split so transitions never punch holes)
    float fade01 = float(vFadeMeta & 0xFFu) / 255.0;
    if (fade01 < 0.995) {
        float d = ignDither(gl_FragCoord.xy);
        bool isFadeOut = (vFadeMeta & 0x100u) != 0u;
        if (isFadeOut) {
            if (d < (1.0 - fade01)) discard;
        } else {
            if (d >= fade01) discard;
        }
    }

    GpuMaterial mat = mats[vMatId];
    uint matFlags = floatBitsToUint(mat.params.w);
    bool isFol = (matFlags & (MAT_IS_FOLIAGE | MAT_IS_UNDERSTORY)) != 0u;
    float lodBiasTex = isFol ? -0.85 : 0.0;
    vec4 tex = vec4(1.0);
    if (mat.texInfo.x == 0u) {
        tex = texture(uMat1024Repeat, vec3(vUV, float(mat.texInfo.y)), lodBiasTex);
    } else if (mat.texInfo.x == 1u) {
        tex = texture(uMat1024Clamp, vec3(vUV, float(mat.texInfo.y)), lodBiasTex);
    } else if (mat.texInfo.x == 2u) {
        tex = texture(uMat512Clamp, vec3(vUV, float(mat.texInfo.y)), lodBiasTex);
    }

    float alpha = tex.a * mat.baseColor.a;
    bool isCrownSlice = (vSubmeshRole == 6u);
    if (isCrownSlice) {
        // Grazing-angle fade hides edge-on tilted/vertical slices from sharp side or overhead views
        vec3 geoN = normalize(cross(dFdx(vWorldPos), dFdy(vWorldPos)) + vec3(0.0, 1e-6, 0.0));
        float viewFacing = abs(dot(geoN, normalize(uCamPos - vWorldPos)));
        alpha *= smoothstep(0.18, 0.46, viewFacing);
    }
    if (uIsAlphaPass != 0 && mat.params.x > 0.0) {
        uint protoCat = protos[vProtoId].meta.y & 0xFFu;
        float cutoffScale = isCrownSlice
            ? 0.80
            : (isFol
                ? ((protoCat == CAT_SAPLING)
                    ? mix(0.46, 0.24, smoothstep(15.0, 110.0, vViewDepth))
                    : ((protoCat == CAT_UNDERSTORY)
                        ? mix(0.48, 0.24, smoothstep(12.0, 90.0, vViewDepth))
                        : mix(0.62, 0.28, smoothstep(25.0, 140.0, vViewDepth))))
                : 1.0);
        float effCutoff = mat.params.x * cutoffScale;
        if (alpha < effCutoff) {
            discard;
        }
    }

    // Match impostor baker's AO shading exactly so LOD2->LOD3 luminance matches seamlessly
    float aoShade = mix(0.62, 1.0, clamp(vAO, 0.0, 1.0));
    vec3 albedo = tex.rgb * mat.baseColor.rgb * aoShade;

    GpuPrototype proto = protos[vProtoId];
    uint protoCat = proto.meta.y & 0xFFu;
    if (protoCat == CAT_UNDERSTORY) {
        float varLight = mix(0.88, 1.12, vAux01);
        float varWarm  = mix(0.96, 1.05, fract(vAux01 * 7.13));
        albedo *= vec3(varLight * varWarm, varLight, varLight / varWarm);
        if ((vInstFlags & 1u) != 0u) {
            albedo *= 0.35;
        }
        uint pftId = (vInstFlags >> 8u) & 0x3Fu;
        if (pftId > 0u && pftId <= uint(pfts.length())) {
            vec4 pTint = pfts[pftId - 1u].groundTint;
            if (pTint.a > 0.001) {
                float luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
                float shadeFactor = clamp(luma * 4.2 + 0.22, 0.22, 1.45);
                float tintW = isFol ? 0.80 : 0.35;
                albedo = mix(albedo, pTint.rgb * shadeFactor, clamp(pTint.a * tintW, 0.0, 0.92));
            }
        }
    } else {
        uint spId = proto.meta.x;
        vec3 autumnRgb = (spId < uint(species.length())) ? species[spId].autumnTint.rgb : vec3(0.75, 0.42, 0.12);
        bool isTint = (matFlags & MAT_TINTABLE) != 0u;
        uint tintId = (vInstFlags & TREE_FLAG_TINT_MASK) >> TREE_FLAG_TINT_SHIFT;
        vec4 palTint = (tintId > 0u && tintId < 32u) ? uTintPalette[tintId] : vec4(0.0);
        albedo = applyTreeTint(albedo, autumnRgb, proto.meta.y, vInstFlags, vAux01, isFol, isTint, uSeasonDay,
                               palTint, uTintStrength, uTintFoliageWeight, uTintWoodWeight, uDimUnselected != 0);
    }
    if (isFol) {
        albedo = applyFoliageWarmth(albedo, uFoliageWarmth);
    }

    vec3 N = normalize(vWorldNormal);
    if (isCrownSlice) {
        // Keep smooth outward crown-ellipsoid normal on all slices (never flip back-facing slice normals)
        N = normalize(vSphereNormal);
    } else {
        if (!gl_FrontFacing && (matFlags & MAT_DOUBLE_SIDED) != 0u) N = -N;
        if (isFol) {
            N = normalize(mix(N, normalize(vSphereNormal), 0.45));
        }
    }
    vec3 V = normalize(uCamPos - vWorldPos);

    vec3 sunCol, skyAmb, gndAmb;
    evalSunColors(uSunDir, uSunIntensity, uAmbientIntensity, uSkyTurbidity, sunCol, skyAmb, gndAmb);
    float shadowRaw = sampleCsmShadow(uCsmTex, uCsmMat, uCsmSplits, vWorldPos, N, uSunDir, vViewDepth, uShadowsEnabled != 0);
    float shadow = mix(1.0, shadowRaw, clamp(uShadowStrength, 0.0, 1.0));
    if (isCrownSlice) {
        // Soften intersecting-slice self-shadowing slightly while keeping LOD 1/2 shadow contrast matched
        shadow = mix(0.36, 1.0, shadow);
    }

    float ndl = max(dot(N, uSunDir), 0.0);
    // Smooth wrap diffuse for both foliage (matched with kImpostorFS) and cylindrical bark stems
    float wrapNdl = isFol ? max((dot(N, uSunDir) + 0.35) / 1.35, 0.0)
                          : max((dot(N, uSunDir) + 0.15) / 1.15, 0.0);
    float backLit = isFol ? pow(clamp(dot(V, -uSunDir), 0.0, 1.0), 3.0) * 0.35 : 0.0;

    // aoShade is already baked into albedo above; avoid double-darkening ambient relative to LOD3 impostors
    vec3 amb = mix(gndAmb, skyAmb, N.y * 0.5 + 0.5);
    vec3 color = albedo * (amb + sunCol * (wrapNdl * shadow + backLit * mix(0.35, 1.0, shadow)));

    // Subtle sheen/specular on bark/leaves (matched with kImpostorFS)
    vec3 H = normalize(V + uSunDir);
    float specPow = isFol ? 18.0 : 12.0;
    float specStr = isFol ? 0.05 : 0.03;
    color += sunCol * pow(max(dot(N, H), 0.0), specPow) * specStr * shadow * ndl;

    outColor = vec4(color, 1.0);
    outNormalRough = vec4(N * 0.5 + 0.5, mat.params.y);
}
)GLSL";

// -----------------------------------------------------------------------------
// Shadow Map Tree Pass (Cascaded Shadow Maps)
// -----------------------------------------------------------------------------
static constexpr const char* kShadowTreeVS = R"GLSL(
#version 450 core
#extension GL_ARB_shader_draw_parameters : require

layout(location = 0) in uvec3 aPosU16;
layout(location = 1) in uvec2 aUvU16;

layout(std430, binding = 0)  readonly buffer TileBuf { GpuTileHeader tiles[]; };
layout(std430, binding = 1)  readonly buffer InstanceBuf { GpuTreeInstance instances[]; };
layout(std430, binding = 2)  readonly buffer ProtoBuf { GpuPrototype protos[]; };
layout(std430, binding = 3)  readonly buffer SubmeshBuf { GpuSubmesh submeshes[]; };
layout(std430, binding = 4)  readonly buffer MatBuf { GpuMaterial mats[]; };
layout(std430, binding = 10) readonly buffer VisibleInstBuf { uvec2 visInst[]; };

uniform mat4 uLightViewProj;
uniform uint uStaticCount;
uniform uint uTileCount;
uniform uint uSaplingScatterBase;
uniform vec2 uScatterBoxParams;
uniform vec3 uScatterCamUnderstory;
uniform vec3 uScatterCamSapling;
uniform int  uDrawIdOffset;

out vec2 vUV;
flat out uint vMatId;
flat out uint vFadeMeta;

uint findTile(uint idx) {
    uint lo = 0u, hi = uTileCount;
    while (lo + 1u < hi) {
        uint mid = (lo + hi) >> 1u;
        if (idx >= floatBitsToUint(tiles[mid].originCount.w)) lo = mid;
        else hi = mid;
    }
    return lo;
}

vec3 decodePos(uint idx, vec3 qPos) {
    if (idx < uStaticCount) {
        uint ti = findTile(idx);
        return tiles[ti].originCount.xyz + qPos * tiles[ti].extentCount.xyz;
    }
    bool isSap = (idx >= uSaplingScatterBase);
    vec3 cam = isSap ? uScatterCamSapling : uScatterCamUnderstory;
    float boxR = (isSap ? uScatterBoxParams.y : uScatterBoxParams.x) + 16.0;
    return (cam - vec3(boxR)) + qPos * (2.0 * boxR);
}

void main() {
    uint submeshIdx = uint(uDrawIdOffset + gl_DrawIDARB);
    GpuSubmesh sm = submeshes[submeshIdx];
    GpuPrototype proto = protos[sm.info.y];
    uvec2 vi = visInst[uint(gl_BaseInstanceARB + gl_InstanceID)];
    uint instIdx = vi.x;

    vec3 qPos;
    float hM, rM, yaw, aux;
    uint modelId, flags;
    unpackTreeInstance(instances[instIdx].data, qPos, hM, rM, modelId, yaw, aux, flags);

    GpuMaterial mat = mats[sm.info.x];
    uint matFlags = floatBitsToUint(mat.params.w);
    uint protoCatS = proto.meta.y & 0xFFu;
    if ((matFlags & MAT_IS_FOLIAGE) != 0u && protoCatS != CAT_UNDERSTORY && (flags & TREE_FLAG_WOOD_ONLY) != 0u) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    vec3 wpBase = decodePos(instIdx, qPos);
    vec3 scale, axX, axY, axZ;
    computeInstanceBasis(wpBase, hM, rM, yaw, flags, proto, vec3(0.0, 1.0, 0.0), scale, axX, axY, axZ);
    vec3 lp = mix(proto.aabbMin.xyz, proto.aabbMax.xyz, vec3(aPosU16) / 65535.0);
    vec3 sp = lp * scale;
    vec3 wp = wpBase + axX * sp.x + axY * sp.y + axZ * sp.z;

    gl_Position = uLightViewProj * vec4(wp, 1.0);
    vUV = mix(sm.uvBounds.xy, sm.uvBounds.zw, vec2(aUvU16) / 65535.0);
    vMatId = sm.info.x;
    vFadeMeta = vi.y;
}
)GLSL";

static constexpr const char* kShadowTreeFS = R"GLSL(
#version 450 core
in vec2 vUV;
flat in uint vMatId;
flat in uint vFadeMeta;

layout(binding = 0) uniform sampler2DArray uMat1024Repeat;
layout(binding = 1) uniform sampler2DArray uMat1024Clamp;
layout(binding = 2) uniform sampler2DArray uMat512Clamp;
layout(std430, binding = 4) readonly buffer MatBuf { GpuMaterial mats[]; };
uniform int uIsAlphaPass;

void main() {
    float fade01 = float(vFadeMeta & 0xFFu) / 255.0;
    if (fade01 < 0.995) {
        float d = ignDither(gl_FragCoord.xy);
        bool isFadeOut = (vFadeMeta & 0x100u) != 0u;
        if (isFadeOut) {
            if (d < (1.0 - fade01)) discard;
        } else {
            if (d >= fade01) discard;
        }
    }
    if (uIsAlphaPass != 0) {
        GpuMaterial mat = mats[vMatId];
        if (mat.params.x > 0.0) {
            float a = 1.0;
            if (mat.texInfo.x == 0u) a = texture(uMat1024Repeat, vec3(vUV, float(mat.texInfo.y)), -0.85).a;
            else if (mat.texInfo.x == 1u) a = texture(uMat1024Clamp, vec3(vUV, float(mat.texInfo.y)), -0.85).a;
            else if (mat.texInfo.x == 2u) a = texture(uMat512Clamp, vec3(vUV, float(mat.texInfo.y)), -0.85).a;
            if (a * mat.baseColor.a < mat.params.x * 0.55) discard;
        }
    }
}
)GLSL";

static constexpr const char* kShadowTerrainVS = R"GLSL(
#version 450 core
layout(location = 0) in vec2 aGridUV;
layout(location = 1) in float aSkirt;

layout(binding = 7) uniform sampler2D uHeightTex;

uniform mat4  uLightViewProj;
uniform vec2  uWorldSize;
uniform vec4  uPatchRect;
uniform float uSkirtDepth;

invariant gl_Position;

void main() {
    vec2 wxz = uPatchRect.xy + aGridUV * uPatchRect.zw;
    wxz = clamp(wxz, vec2(0.0), uWorldSize);
    vec2 uv = wxz / max(uWorldSize, vec2(1.0));
    float h = sampleDemHeight(uHeightTex, uv) - aSkirt * uSkirtDepth;
    vec3 wp = vec3(wxz.x, h, wxz.y);
    vec4 clip = uLightViewProj * vec4(wp, 1.0);
    gl_Position = clip;
}
)GLSL";

static constexpr const char* kShadowTerrainFS = R"GLSL(
#version 450 core
void main() {}
)GLSL";

// -----------------------------------------------------------------------------
// LOD 3 8x8 Hemisphere Octahedral Impostor Pass (3-view blend + depth parallax)
// -----------------------------------------------------------------------------
static constexpr const char* kImpostorVS = R"GLSL(
#version 450 core

layout(std430, binding = 0)  readonly buffer TileBuf { GpuTileHeader tiles[]; };
layout(std430, binding = 1)  readonly buffer InstanceBuf { GpuTreeInstance instances[]; };
layout(std430, binding = 2)  readonly buffer ProtoBuf { GpuPrototype protos[]; };
layout(std430, binding = 11) readonly buffer VisibleImpBuf { uvec2 visImp[]; };

uniform mat4 uViewProj;
uniform vec3 uCamPos;
uniform vec3 uCamRight;
uniform vec3 uCamUp;
uniform uint uStaticCount;
uniform uint uTileCount;
uniform uint uSaplingScatterBase;
uniform vec2 uScatterBoxParams;
uniform vec3 uScatterCamUnderstory;
uniform vec3 uScatterCamSapling;

out vec3 vLocalFragPos;
out vec3 vLocalCamPos;
out vec3 vWorldCenter;
out vec3 vScale;
out vec3 vAxisX;
out vec3 vAxisY;
out vec3 vAxisZ;
out float vCamDist;
flat out uint  vProtoId;
flat out uint  vInstFlags;
flat out float vAux01;
flat out uint  vFadeMeta;

uint findTile(uint idx) {
    uint lo = 0u, hi = uTileCount;
    while (lo + 1u < hi) {
        uint mid = (lo + hi) >> 1u;
        if (idx >= floatBitsToUint(tiles[mid].originCount.w)) lo = mid;
        else hi = mid;
    }
    return lo;
}

vec3 decodePos(uint idx, vec3 qPos) {
    if (idx < uStaticCount) {
        uint ti = findTile(idx);
        return tiles[ti].originCount.xyz + qPos * tiles[ti].extentCount.xyz;
    }
    bool isSap = (idx >= uSaplingScatterBase);
    vec3 cam = isSap ? uScatterCamSapling : uScatterCamUnderstory;
    float boxR = (isSap ? uScatterBoxParams.y : uScatterBoxParams.x) + 16.0;
    return (cam - vec3(boxR)) + qPos * (2.0 * boxR);
}

void main() {
    const vec2 corners[6] = vec2[](
        vec2(-1.0, -1.0), vec2( 1.0, -1.0), vec2( 1.0,  1.0),
        vec2(-1.0, -1.0), vec2( 1.0,  1.0), vec2(-1.0,  1.0)
    );
    vec2 c = corners[gl_VertexID];

    uvec2 vi = visImp[gl_InstanceID];
    uint instIdx = vi.x;

    vec3 qPos;
    float hM, rM, yaw, aux;
    uint modelId, flags;
    unpackTreeInstance(instances[instIdx].data, qPos, hM, rM, modelId, yaw, aux, flags);

    GpuPrototype proto = protos[modelId];
    vec3 wpBase = decodePos(instIdx, qPos);
    vec3 scale, axX, axY, axZ;
    computeInstanceBasis(wpBase, hM, rM, yaw, flags, proto, vec3(0.0, 1.0, 0.0), scale, axX, axY, axZ);

    vec3 localCenter = proto.impSphere.xyz;
    float localR     = proto.impSphere.w;
    vec3 sc = localCenter * scale;
    vec3 worldCenter = wpBase + axX * sc.x + axY * sc.y + axZ * sc.z;
    float camDist = length(uCamPos - worldCenter);
    float padScale = mix(1.12, 1.03, smoothstep(350.0, 900.0, camDist));
    float worldR = localR * max(scale.x, max(scale.y, scale.z)) * padScale;

    // Camera-facing billboard quad tightly enclosing the scaled bounding sphere
    vec3 toCam = normalize(uCamPos - worldCenter);
    vec3 right = normalize(cross(vec3(0.0, 1.0, 0.0), toCam));
    if (length(right) < 1e-4) right = uCamRight;
    vec3 up = normalize(cross(toCam, right));

    vec3 wp = worldCenter + right * (c.x * worldR) + up * (c.y * worldR);
    gl_Position = uViewProj * vec4(wp, 1.0);

    // Express fragment & camera positions in prototype local unscaled space
    vec3 dW = wp - worldCenter;
    vLocalFragPos = localCenter + vec3(dot(dW, axX) / scale.x, dot(dW, axY) / scale.y, dot(dW, axZ) / scale.z);
    vec3 dC = uCamPos - worldCenter;
    vLocalCamPos  = localCenter + vec3(dot(dC, axX) / scale.x, dot(dC, axY) / scale.y, dot(dC, axZ) / scale.z);

    vWorldCenter = worldCenter;
    vScale = scale;
    vAxisX = axX;
    vAxisY = axY;
    vAxisZ = axZ;
    vCamDist = camDist;
    vProtoId = modelId;
    vInstFlags = flags;
    vAux01 = aux;
    vFadeMeta = vi.y;
}
)GLSL";

static constexpr const char* kImpostorFS = R"GLSL(
#version 450 core
in vec3 vLocalFragPos;
in vec3 vLocalCamPos;
in vec3 vWorldCenter;
in vec3 vScale;
in vec3 vAxisX;
in vec3 vAxisY;
in vec3 vAxisZ;
in float vCamDist;
flat in uint  vProtoId;
flat in uint  vInstFlags;
flat in float vAux01;
flat in uint  vFadeMeta;

layout(binding = 3) uniform sampler2DArray uImp1024Alb;
layout(binding = 4) uniform sampler2DArray uImp1024Nrm;
layout(binding = 5) uniform sampler2DArray uImp512Alb;
layout(binding = 6) uniform sampler2DArray uImp512Nrm;
layout(binding = 8) uniform sampler2DArrayShadow uCsmTex;

layout(std430, binding = 2) readonly buffer ProtoBuf { GpuPrototype protos[]; };
layout(std430, binding = 5) readonly buffer SpeciesBuf { GpuSpecies species[]; };
layout(std430, binding = 6) readonly buffer PftBuf { GpuPft pfts[]; };

uniform mat4  uViewProj;
uniform vec3  uCamPos;
uniform vec3  uSunDir;
uniform float uSeasonDay;
uniform int   uShadowsEnabled;
uniform mat4  uCsmMat[3];
uniform vec4  uCsmSplits;
uniform float uSunIntensity;
uniform float uAmbientIntensity;
uniform float uShadowStrength;
uniform float uSkyTurbidity;
uniform float uFoliageWarmth;
uniform vec4  uTintPalette[32];
uniform float uTintStrength;
uniform float uTintFoliageWeight;
uniform float uTintWoodWeight;
uniform int   uDimUnselected;

layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outNormalRough;

// Exact match to makeOrthoLookAt() in tools/bake_native.cpp
void buildCellBasis(vec3 viewDir, out vec3 right, out vec3 up, out vec3 fwd) {
    fwd = -viewDir;  // center - eye
    vec3 upHint = (viewDir.y > 0.995) ? vec3(0.0, 0.0, -1.0) : vec3(0.0, 1.0, 0.0);
    right = cross(fwd, upHint);
    if (length(right) < 1e-5) right = cross(fwd, vec3(0.0, 0.0, -1.0));
    right = normalize(right);
    up = cross(right, fwd);
}

void sampleCell(ivec2 cell,
                int gridSize,
                float tilePx,
                uint bucket,
                uint albLayer,
                uint nrmLayer,
                vec3 center,
                float R,
                vec3 rel,
                vec3 rd,
                out vec4 alb,
                out vec3 nrm,
                out float depthVal) {
    vec2 st = vec2(cell) / float(gridSize - 1);
    vec3 cellDir = hemiOctGridToDir(st);
    vec3 right, up, fwd;
    buildCellBasis(cellDir, right, up, fwd);

    vec2 uv0 = vec2(dot(rel, right), dot(rel, up)) / max(R, 1e-4) * 0.5 + 0.5;
    float edgePad = 0.032;
    vec2 uv0c = clamp(uv0, vec2(edgePad), vec2(1.0 - edgePad));
    vec2 atlasUV0 = (vec2(cell) + uv0c) / float(gridSize);
    float mipEst = clamp(log2(max(max(length(dFdx(uv0)), length(dFdy(uv0))) * tilePx, 1.0)) - 0.5, 0.0, 2.5);

    // First depth tap for parallax refinement (0 = closest +R*cellDir, 1 = farthest -R*cellDir)
    float d0 = (bucket == 0u) ? textureLod(uImp1024Nrm, vec3(atlasUV0, float(nrmLayer)), mipEst).a
                              : textureLod(uImp512Nrm,  vec3(atlasUV0, float(nrmLayer)), mipEst).a;
    float sOff = (1.0 - 2.0 * d0) * R;
    float denom = dot(rd, cellDir);
    float tPar = (denom < -0.10) ? clamp((sOff - dot(rel, cellDir)) / denom, -R * 0.55, R * 0.55) : 0.0;
    vec3 pPar = rel + rd * tPar;
    vec2 uv1 = vec2(dot(pPar, right), dot(pPar, up)) / max(R, 1e-4) * 0.5 + 0.5;

    // Fade to zero outside the safe tile interior bounds (prevents cross-cell bleed)
    if (uv1.x < edgePad || uv1.x > (1.0 - edgePad) || uv1.y < edgePad || uv1.y > (1.0 - edgePad)) {
        alb = vec4(0.0);
        nrm = cellDir;
        depthVal = 0.5;
        return;
    }

    vec2 uv1c = clamp(uv1, vec2(edgePad), vec2(1.0 - edgePad));
    vec2 atlasUV1 = (vec2(cell) + uv1c) / float(gridSize);
    vec4 nd;
    if (bucket == 0u) {
        alb = textureLod(uImp1024Alb, vec3(atlasUV1, float(albLayer)), mipEst);
        nd  = textureLod(uImp1024Nrm, vec3(atlasUV1, float(nrmLayer)), mipEst);
    } else {
        alb = textureLod(uImp512Alb, vec3(atlasUV1, float(albLayer)), mipEst);
        nd  = textureLod(uImp512Nrm, vec3(atlasUV1, float(nrmLayer)), mipEst);
    }
    nrm = normalize(nd.rgb * 2.0 - 1.0);
    depthVal = nd.a;
}

void sampleCellNoParallax(ivec2 cell,
                          int gridSize,
                          float tilePx,
                          uint bucket,
                          uint albLayer,
                          uint nrmLayer,
                          float R,
                          vec3 rel,
                          out vec4 alb,
                          out vec3 nrm,
                          out float depthVal) {
    vec2 st = vec2(cell) / float(gridSize - 1);
    vec3 cellDir = hemiOctGridToDir(st);
    vec3 right, up, fwd;
    buildCellBasis(cellDir, right, up, fwd);

    vec2 uv0 = vec2(dot(rel, right), dot(rel, up)) / max(R, 1e-4) * 0.5 + 0.5;
    float edgePad = 0.032;
    if (uv0.x < edgePad || uv0.x > (1.0 - edgePad) || uv0.y < edgePad || uv0.y > (1.0 - edgePad)) {
        alb = vec4(0.0);
        nrm = cellDir;
        depthVal = 0.5;
        return;
    }

    vec2 uv0c = clamp(uv0, vec2(edgePad), vec2(1.0 - edgePad));
    vec2 atlasUV = (vec2(cell) + uv0c) / float(gridSize);
    float mipEst = clamp(log2(max(max(length(dFdx(uv0)), length(dFdy(uv0))) * tilePx, 1.0)) - 0.5, 0.0, 2.5);
    vec4 nd;
    if (bucket == 0u) {
        alb = textureLod(uImp1024Alb, vec3(atlasUV, float(albLayer)), mipEst);
        nd  = textureLod(uImp1024Nrm, vec3(atlasUV, float(nrmLayer)), mipEst);
    } else {
        alb = textureLod(uImp512Alb, vec3(atlasUV, float(albLayer)), mipEst);
        nd  = textureLod(uImp512Nrm, vec3(atlasUV, float(nrmLayer)), mipEst);
    }
    nrm = normalize(nd.rgb * 2.0 - 1.0);
    depthVal = nd.a;
}

void main() {
    float fade01 = float(vFadeMeta & 0xFFu) / 255.0;
    if (fade01 < 0.995) {
        float d = ignDither(gl_FragCoord.xy);
        bool isFadeOut = (vFadeMeta & 0x100u) != 0u;
        if (isFadeOut) {
            if (d < (1.0 - fade01)) discard;
        } else {
            if (d >= fade01) discard;
        }
    }

    GpuPrototype proto = protos[vProtoId];
    vec3 center = proto.impSphere.xyz;
    float R     = proto.impSphere.w;
    int gridSize = int(proto.impParams.y);
    float tilePx = proto.impParams.w;
    uint albLayer  = proto.meta.z & 0xFFFFu;
    uint bucket    = (proto.meta.z >> 16u) & 0xFFFFu;
    uint nrmLayer  = proto.meta.w & 0xFFFFu;

    vec3 rel = vLocalFragPos - center;
    vec3 rd  = normalize(vLocalFragPos - vLocalCamPos);
    vec3 viewLocal = normalize(vLocalCamPos - center);
    if (viewLocal.y < 0.0) viewLocal = normalize(vec3(viewLocal.x, 0.0, viewLocal.z));

    vec2 st = clamp(dirToHemiOctGrid(viewLocal), 0.0, 0.9999);
    vec2 gPos = st * float(gridSize - 1);

    float cutoff = max(proto.impParams.x * 0.85, 0.36);
    vec3 albedo;
    vec3 localN;
    float dAvg;

    if (vCamDist >= 1700.0) {
        // Tier 3: 1-view nearest octahedral cell (2 taps total)
        ivec2 cNear = clamp(ivec2(round(gPos)), ivec2(0), ivec2(gridSize - 1));
        vec4 aN;
        vec3 nN;
        float dN;
        sampleCellNoParallax(cNear, gridSize, tilePx, bucket, albLayer, nrmLayer, R, rel, aN, nN, dN);
        if (aN.a < cutoff) discard;
        albedo = aN.rgb;
        localN = nN;
        dAvg   = dN;
    } else {
        ivec2 c0 = clamp(ivec2(floor(gPos)), ivec2(0), ivec2(gridSize - 2));
        vec2 f = clamp(gPos - vec2(c0), 0.0, 1.0);

        // Enclosing triangle barycentric weights across the 3 nearest octahedral views
        ivec2 c1, c2;
        float w0, w1, w2;
        if (f.x + f.y <= 1.0) {
            c1 = c0 + ivec2(1, 0);
            c2 = c0 + ivec2(0, 1);
            w0 = 1.0 - f.x - f.y;
            w1 = f.x;
            w2 = f.y;
        } else {
            c0 = c0 + ivec2(1, 1);
            c1 = c0 + ivec2(-1, 0);
            c2 = c0 + ivec2(0, -1);
            w0 = f.x + f.y - 1.0;
            w1 = 1.0 - f.y;
            w2 = 1.0 - f.x;
        }

        vec4 a0, a1, a2;
        vec3 n0, n1, n2;
        float d0, d1, d2;
        if (vCamDist < 900.0) {
            // Tier 1: full 3-view barycentric blend + depth parallax (9 taps)
            sampleCell(c0, gridSize, tilePx, bucket, albLayer, nrmLayer, center, R, rel, rd, a0, n0, d0);
            sampleCell(c1, gridSize, tilePx, bucket, albLayer, nrmLayer, center, R, rel, rd, a1, n1, d1);
            sampleCell(c2, gridSize, tilePx, bucket, albLayer, nrmLayer, center, R, rel, rd, a2, n2, d2);
        } else {
            // Tier 2: 3-view barycentric blend without parallax pre-tap (6 taps)
            sampleCellNoParallax(c0, gridSize, tilePx, bucket, albLayer, nrmLayer, R, rel, a0, n0, d0);
            sampleCellNoParallax(c1, gridSize, tilePx, bucket, albLayer, nrmLayer, R, rel, a1, n1, d1);
            sampleCellNoParallax(c2, gridSize, tilePx, bucket, albLayer, nrmLayer, R, rel, a2, n2, d2);
        }

        float alpha = a0.a * w0 + a1.a * w1 + a2.a * w2;
        if (alpha < cutoff) discard;

        float wa0 = w0 * a0.a;
        float wa1 = w1 * a1.a;
        float wa2 = w2 * a2.a;
        float wSum = max(wa0 + wa1 + wa2, 1e-5);
        albedo = (a0.rgb * wa0 + a1.rgb * wa1 + a2.rgb * wa2) / wSum;
        localN = normalize(n0 * wa0 + n1 * wa1 + n2 * wa2 + vec3(0.0, 1e-4, 0.0));
        dAvg   = (d0 * wa0 + d1 * wa1 + d2 * wa2) / wSum;
    }

    // Transform normal & depth-offset world hit back to world space
    vec3 worldN = normalize(vAxisX * localN.x + vAxisY * localN.y + vAxisZ * localN.z);
    float sWorld = (1.0 - 2.0 * dAvg) * R * max(vScale.x, max(vScale.y, vScale.z)) * 0.55;
    vec3 hitWorld = vWorldCenter + (vAxisX * (rel.x * vScale.x) + vAxisY * (rel.y * vScale.y) + vAxisZ * (rel.z * vScale.z))
                  + normalize(uCamPos - vWorldCenter) * clamp(sWorld, -R * vScale.y * 0.35, R * vScale.y * 0.35);

    vec4 clipHit = uViewProj * vec4(hitWorld, 1.0);
    gl_FragDepth = clamp((clipHit.z / max(clipHit.w, 1e-5)) * 0.5 + 0.5, 0.0, 1.0);

    uint spId = proto.meta.x;
    vec3 autumnRgb = (spId < uint(species.length())) ? species[spId].autumnTint.rgb : vec3(0.75, 0.42, 0.12);
    uint cat = proto.meta.y & 0xFFu;
    bool isFol = (cat == CAT_TREE || cat == CAT_SAPLING || cat == CAT_UNDERSTORY);
    if (cat == CAT_UNDERSTORY) {
        float varLight = mix(0.88, 1.12, vAux01);
        float varWarm  = mix(0.96, 1.05, fract(vAux01 * 7.13));
        albedo *= vec3(varLight * varWarm, varLight, varLight / varWarm);
        if ((vInstFlags & 1u) != 0u) {
            albedo *= 0.35;
        }
        uint pftId = (vInstFlags >> 8u) & 0x3Fu;
        if (pftId > 0u && pftId <= uint(pfts.length())) {
            vec4 pTint = pfts[pftId - 1u].groundTint;
            if (pTint.a > 0.001) {
                float luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
                float shadeFactor = clamp(luma * 4.2 + 0.22, 0.22, 1.45);
                float tintW = isFol ? 0.80 : 0.35;
                albedo = mix(albedo, pTint.rgb * shadeFactor, clamp(pTint.a * tintW, 0.0, 0.92));
            }
        }
    } else {
        uint tintId = (vInstFlags & TREE_FLAG_TINT_MASK) >> TREE_FLAG_TINT_SHIFT;
        vec4 palTint = (tintId > 0u && tintId < 32u) ? uTintPalette[tintId] : vec4(0.0);
        albedo = applyTreeTint(albedo, autumnRgb, proto.meta.y, vInstFlags, vAux01, isFol, isFol, uSeasonDay,
                               palTint, uTintStrength, uTintFoliageWeight, uTintWoodWeight, uDimUnselected != 0);
    }
    if (isFol) {
        albedo = applyFoliageWarmth(albedo, uFoliageWarmth);
    }

    vec3 sunCol, skyAmb, gndAmb;
    evalSunColors(uSunDir, uSunIntensity, uAmbientIntensity, uSkyTurbidity, sunCol, skyAmb, gndAmb);
    float shadowRaw = sampleCsmShadow(uCsmTex, uCsmMat, uCsmSplits, hitWorld, worldN, uSunDir, clipHit.w, uShadowsEnabled != 0);
    float shadow = mix(1.0, shadowRaw, clamp(uShadowStrength, 0.0, 1.0));
    float ndl = max(dot(worldN, uSunDir), 0.0);
    float wrapNdl = max((dot(worldN, uSunDir) + 0.35) / 1.35, 0.0);
    vec3 V = normalize(uCamPos - hitWorld);
    float backLit = isFol ? pow(clamp(dot(V, -uSunDir), 0.0, 1.0), 3.0) * 0.35 : 0.0;
    vec3 amb = mix(gndAmb, skyAmb, worldN.y * 0.5 + 0.5);
    vec3 color = albedo * (amb + sunCol * (wrapNdl * shadow + backLit * mix(0.35, 1.0, shadow)));
    vec3 H = normalize(V + uSunDir);
    color += sunCol * pow(max(dot(worldN, H), 0.0), 18.0) * 0.05 * shadow * ndl;

    outColor = vec4(color, 1.0);
    outNormalRough = vec4(worldN * 0.5 + 0.5, 0.65);
}
)GLSL";

// -----------------------------------------------------------------------------
// Fullscreen Triangle VS (used by SSAO, blur, sky, composite)
// -----------------------------------------------------------------------------
static constexpr const char* kFullscreenVS = R"GLSL(
#version 450 core
out vec2 vUV;
void main() {
    vec2 pos = vec2((gl_VertexID == 1) ? 3.0 : -1.0,
                    (gl_VertexID == 2) ? 3.0 : -1.0);
    vUV = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)GLSL";

// -----------------------------------------------------------------------------
// Half-Res SSAO / GTAO-lite Pass + Bilateral Blur
// -----------------------------------------------------------------------------
static constexpr const char* kSsaoFS = R"GLSL(
#version 450 core
in vec2 vUV;
layout(binding = 18) uniform sampler2D uNormalTex;
layout(binding = 19) uniform sampler2D uDepthTex;

uniform mat4  uInvProj;
uniform mat4  uProj;
uniform mat4  uView;
uniform float uRadius;
uniform vec2  uNoiseScale;
uniform float uFrameSeed;

out float outAO;

vec3 reconstructViewPos(vec2 uv, float depth) {
    vec4 ndc = vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec4 vp = uInvProj * ndc;
    return vp.xyz / max(vp.w, 1e-6);
}

void main() {
    float depth = texture(uDepthTex, vUV).r;
    if (depth >= 0.9999995) {
        outAO = 1.0;
        return;
    }

    vec3 posV = reconstructViewPos(vUV, depth);
    vec3 nW = normalize(texture(uNormalTex, vUV).rgb * 2.0 - 1.0);
    vec3 nV = normalize(mat3(uView) * nW);

    // Build TBN rotated by interleaved gradient noise
    float ang = fract(ignDither(gl_FragCoord.xy) + uFrameSeed) * 6.2831853;
    vec3 randDir = vec3(cos(ang), sin(ang), 0.0);
    vec3 tangent = normalize(randDir - nV * dot(randDir, nV));
    vec3 bitangent = cross(nV, tangent);
    mat3 tbn = mat3(tangent, bitangent, nV);

    // Scale radius mildly with distance so both canopy interiors and ridges get grounded AO
    float effRadius = clamp(uRadius * (1.0 + abs(posV.z) * 0.008), 0.8, 12.0);
    const vec3 kSamples[12] = vec3[](
        vec3( 0.25,  0.10, 0.35), vec3(-0.30,  0.18, 0.40),
        vec3( 0.14, -0.32, 0.30), vec3(-0.18, -0.26, 0.55),
        vec3( 0.58,  0.22, 0.42), vec3(-0.55,  0.28, 0.32),
        vec3( 0.36, -0.56, 0.48), vec3(-0.42, -0.50, 0.25),
        vec3( 0.82, -0.15, 0.38), vec3(-0.80,  0.08, 0.44),
        vec3( 0.12,  0.84, 0.36), vec3(-0.16, -0.82, 0.42)
    );

    float occ = 0.0;
    for (int i = 0; i < 12; ++i) {
        vec3 sp = posV + (tbn * kSamples[i]) * effRadius;
        vec4 off = uProj * vec4(sp, 1.0);
        vec2 suv = (off.xy / max(off.w, 1e-6)) * 0.5 + 0.5;
        if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0) continue;
        float sd = texture(uDepthTex, suv).r;
        vec3 samplePos = reconstructViewPos(suv, sd);
        float rangeCheck = smoothstep(0.0, 1.0, effRadius / max(abs(posV.z - samplePos.z), 1e-3));
        if (samplePos.z >= sp.z + 0.08) {
            occ += rangeCheck;
        }
    }
    outAO = clamp(1.0 - (occ / 12.0) * 0.72, 0.28, 1.0);
}
)GLSL";

static constexpr const char* kSsaoBlurFS = R"GLSL(
#version 450 core
in vec2 vUV;
layout(binding = 20) uniform sampler2D uAoTex;
layout(binding = 19) uniform sampler2D uDepthTex;
uniform vec2 uTexelDir;
out float outAO;

void main() {
    float centerD = texture(uDepthTex, vUV).r;
    float sum = 0.0;
    float wSum = 0.0;
    for (int i = -2; i <= 2; ++i) {
        vec2 uv = clamp(vUV + uTexelDir * float(i), 0.0, 1.0);
        float d = texture(uDepthTex, uv).r;
        float a = texture(uAoTex, uv).r;
        float w = exp(-float(i * i) * 0.28) * exp(-abs(d - centerD) * 400.0);
        sum += a * w;
        wSum += w;
    }
    outAO = (wSum > 0.0) ? (sum / wSum) : 1.0;
}
)GLSL";

// -----------------------------------------------------------------------------
// Composite: Sky dome + SSAO + Aerial Fog + ACES Filmic Tonemapping + sRGB
// -----------------------------------------------------------------------------
static constexpr const char* kCompositeFS = R"GLSL(
#version 450 core
in vec2 vUV;

layout(binding = 17) uniform sampler2D uHdrTex;
layout(binding = 19) uniform sampler2D uDepthTex;
layout(binding = 20) uniform sampler2D uAoTex;

uniform mat4  uInvViewProj;
uniform vec3  uCamPos;
uniform vec3  uSunDir;
uniform float uFogDensity;
uniform float uExposure;
uniform float uContrast;
uniform float uSaturation;
uniform float uSsaoStrength;
uniform float uSkyTurbidity;
uniform float uFogHeightFalloff;
uniform int   uSsaoEnabled;
uniform int   uOutputLinearHdr;

out vec4 outFinal;

vec3 acesFilm(vec3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

vec3 applyGrade(vec3 c, float contrast, float saturation) {
    // Contrast around mid-grey 0.5 in post-ACES space
    c = clamp((c - 0.5) * contrast + 0.5, 0.0, 1.0);
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    return clamp(mix(vec3(luma), c, saturation), 0.0, 1.0);
}

vec3 linearToSrgb(vec3 c) {
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(max(c, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055;
    return mix(lo, hi, step(vec3(0.0031308), c));
}

void main() {
    vec4 hdr = texture(uHdrTex, vUV);
    float depth = texture(uDepthTex, vUV).r;
    vec4 ndc = vec4(vUV * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec4 wp4 = uInvViewProj * ndc;
    vec3 wp = wp4.xyz / max(wp4.w, 1e-6);

    vec3 color;
    if (hdr.a < 0.5) {
        vec3 rayDir = normalize(wp - uCamPos);
        color = evalSkyRadiance(rayDir, uSunDir, uSkyTurbidity);
    } else {
        color = hdr.rgb;
        if (uSsaoEnabled != 0) {
            float ao = texture(uAoTex, vUV).r;
            color *= mix(1.0, ao, clamp(uSsaoStrength, 0.0, 1.0));
        }
        color = applyAerialFog(color, wp, uCamPos, uSunDir, uFogDensity, uFogHeightFalloff, uSkyTurbidity);
    }

    if (uOutputLinearHdr != 0) {
        outFinal = vec4(max(color, vec3(0.0)), 1.0);
        return;
    }

    color = acesFilm(color * uExposure);
    color = linearToSrgb(color);
    color = applyGrade(color, uContrast, uSaturation);
    outFinal = vec4(color, 1.0);
}
)GLSL";

// -----------------------------------------------------------------------------
// High-Quality Still Accumulation Tone-Map Pass
// -----------------------------------------------------------------------------
static constexpr const char* kToneMapAccumFS = R"GLSL(
#version 450 core
in vec2 vUV;

layout(binding = 17) uniform sampler2D uAccumTex;

uniform float uSampleCount;
uniform float uExposure;
uniform float uContrast;
uniform float uSaturation;

out vec4 outFinal;

vec3 acesFilm(vec3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

vec3 applyGrade(vec3 c, float contrast, float saturation) {
    c = clamp((c - 0.5) * contrast + 0.5, 0.0, 1.0);
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    return clamp(mix(vec3(luma), c, saturation), 0.0, 1.0);
}

vec3 linearToSrgb(vec3 c) {
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(max(c, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055;
    return mix(lo, hi, step(vec3(0.0031308), c));
}

void main() {
    vec3 color = texture(uAccumTex, vUV).rgb / max(uSampleCount, 1.0);
    color = acesFilm(color * uExposure);
    color = linearToSrgb(color);
    color = applyGrade(color, uContrast, uSaturation);
    outFinal = vec4(color, 1.0);
}
)GLSL";

}  // namespace forest3d::shaders
