#include "forest3d/ForestRenderer.h"

#include "GlLoader.h"
#include "Shaders.h"

#include <QFileInfo>
#include <QImage>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace forest3d {

namespace {

constexpr uint32_t kMaxScatterInstances = 520000u;
constexpr uint32_t kMinVisibleGeomCap   = 524288u;
constexpr uint32_t kMinVisibleImpCap    = 524288u;
constexpr int      kDefaultCsmSize      = 2048;
constexpr int      kCsmCascades         = 3;
constexpr float    kUnderstoryDist      = 120.0f;
constexpr float    kSaplingDist         = 480.0f;
constexpr float    kScatterBoxRadius    = 500.0f;  // 1032 m cube -> ~1.57 cm quantization

float haltonSeq(int index, int base) noexcept {
    float f = 1.0f;
    float r = 0.0f;
    int i = index;
    while (i > 0) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(i % base);
        i /= base;
    }
    return r;
}

struct FrameParams {
    float jitterX = 0.0f;
    float jitterY = 0.0f;
    float sunAzOffsetDeg = 0.0f;
    float sunElOffsetDeg = 0.0f;
    float frameSeed = 0.0f;
    float csmRangeScale = 1.0f;
    float minTerrainPatchSize = 32.0f;
    bool  outputLinearHdr = false;
    int   viewportW = 0;
    int   viewportH = 0;
};

// GPU std430 structs (exact match to kCommonGlsl)
struct GpuTileHeader {
    float    origin[3];
    uint32_t instanceOffset;
    float    extent[3];
    uint32_t instanceCount;
};
static_assert(sizeof(GpuTileHeader) == 32);

struct GpuPrototype {
    float    aabbMin[3];
    float    nominalHeight;
    float    aabbMax[3];
    float    crownRadius;
    float    lodDistances[4];
    float    impSphereCenter[3];
    float    impSphereRadius;
    float    impParams[4];  // alphaCutoff, gridSize, depthRange, tilePx
    uint32_t meta[4];       // speciesId, cat|decay<<8|varFlags<<16, impAlbLayer|bucket<<16, impNrmLayer|bucket<<16
};

struct GpuSubmesh {
    float    uvBounds[4];
    uint32_t info[4];       // materialId, prototypeId, lod, role
};

struct GpuMaterial {
    float    baseColor[4];
    float    alphaCutoff;
    float    roughness;
    float    translucency;
    uint32_t flags;
    uint32_t texInfo[4];    // texArrayId, layer, 0, 0
};

struct GpuSpecies {
    float autumnTint[4];
};

struct GpuPft {
    uint32_t protoIds[8];
    float    heights[8];
    float    densityPerM2;
    float    maxRenderDist;
    uint32_t numSizeStates;
    uint32_t pftId;
    float    groundTint[4];
};

struct DrawElementsIndirectCommand {
    uint32_t count;
    uint32_t instanceCount;
    uint32_t firstIndex;
    uint32_t baseVertex;
    uint32_t baseInstance;
};

struct DrawArraysIndirectCommand {
    uint32_t count;
    uint32_t instanceCount;
    uint32_t first;
    uint32_t baseInstance;
};

float srgbToLinear(float c) noexcept {
    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

GLenum pakTexFormatToGl(TexFormat fmt) noexcept {
    switch (fmt) {
        case TexFormat::RGBA8_UNORM: return GL_RGBA8;
        case TexFormat::RGBA8_SRGB:  return GL_SRGB8_ALPHA8;
        case TexFormat::BC7_UNORM:   return GL_COMPRESSED_RGBA_BPTC_UNORM;
        case TexFormat::BC7_SRGB:    return GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM;
        case TexFormat::BC3_UNORM:   return GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
        case TexFormat::BC3_SRGB:    return GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT;
        case TexFormat::BC1_SRGB:    return GL_COMPRESSED_SRGB_S3TC_DXT1_EXT;
    }
    return GL_RGBA8;
}

bool isCompressedFormat(TexFormat fmt) noexcept {
    return fmt != TexFormat::RGBA8_UNORM && fmt != TexFormat::RGBA8_SRGB;
}

// Splice kCommonGlsl right after #version / #extension lines so GLSL 4.50 stays valid.
std::string injectCommonGlsl(const char* src) {
    std::string s(src);
    size_t insertPos = 0;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t nl = s.find('\n', pos);
        if (nl == std::string::npos) nl = s.size();
        std::string line = s.substr(pos, nl - pos);
        size_t start = line.find_first_not_of(" \t\r");
        if (start == std::string::npos) {
            pos = nl + 1;
            continue;
        }
        if (line.compare(start, 8, "#version") == 0 ||
            line.compare(start, 10, "#extension") == 0) {
            insertPos = std::min(nl + 1, s.size());
            pos = insertPos;
            continue;
        }
        break;
    }
    return s.substr(0, insertPos) + "\n" + shaders::kCommonGlsl + "\n" + s.substr(insertPos);
}

GLuint compileShader(const GlApi& gl, GLenum type, const char* rawSrc, bool withCommon, std::string* outError, const char* label) {
    const std::string src = withCommon ? injectCommonGlsl(rawSrc) : std::string(rawSrc);
    const char* cstr = src.c_str();
    const GLuint sh = gl.createShader(type);
    gl.shaderSource(sh, 1, &cstr, nullptr);
    gl.compileShader(sh);
    GLint ok = 0;
    gl.getShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint logLen = 0;
        gl.getShaderiv(sh, GL_INFO_LOG_LENGTH, &logLen);
        std::string log(static_cast<size_t>(std::max(logLen, 1)), '\0');
        gl.getShaderInfoLog(sh, logLen, nullptr, &log[0]);
        gl.deleteShader(sh);
        if (outError) *outError = std::string("Shader compile failed (") + label + "): " + log;
        return 0;
    }
    return sh;
}

GLuint linkProgram(const GlApi& gl, std::initializer_list<GLuint> shs, std::string* outError, const char* label) {
    GLuint prog = gl.createProgram();
    for (GLuint s : shs) gl.attachShader(prog, s);
    gl.linkProgram(prog);
    GLint ok = 0;
    gl.getProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLint logLen = 0;
        gl.getProgramiv(prog, GL_INFO_LOG_LENGTH, &logLen);
        std::string log(static_cast<size_t>(std::max(logLen, 1)), '\0');
        gl.getProgramInfoLog(prog, logLen, nullptr, &log[0]);
        gl.deleteProgram(prog);
        if (outError) *outError = std::string("Program link failed (") + label + "): " + log;
        return 0;
    }
    return prog;
}

GLuint buildGfxProg(const GlApi& gl, const char* vsSrc, const char* fsSrc, const char* label, std::string* outError) {
    GLuint vs = compileShader(gl, GL_VERTEX_SHADER, vsSrc, true, outError, label);
    if (!vs) return 0;
    GLuint fs = compileShader(gl, GL_FRAGMENT_SHADER, fsSrc, true, outError, label);
    if (!fs) { gl.deleteShader(vs); return 0; }
    GLuint prog = linkProgram(gl, {vs, fs}, outError, label);
    gl.deleteShader(vs);
    gl.deleteShader(fs);
    return prog;
}

GLuint buildCompProg(const GlApi& gl, const char* csSrc, const char* label, std::string* outError) {
    GLuint cs = compileShader(gl, GL_COMPUTE_SHADER, csSrc, true, outError, label);
    if (!cs) return 0;
    GLuint prog = linkProgram(gl, {cs}, outError, label);
    gl.deleteShader(cs);
    return prog;
}

void extractFrustumPlanes(const glm::mat4& vp, glm::vec4 planes[6]) {
    // Gribb-Hartmann extraction from column-major VP matrix
    const glm::vec4 r0(vp[0][0], vp[1][0], vp[2][0], vp[3][0]);
    const glm::vec4 r1(vp[0][1], vp[1][1], vp[2][1], vp[3][1]);
    const glm::vec4 r2(vp[0][2], vp[1][2], vp[2][2], vp[3][2]);
    const glm::vec4 r3(vp[0][3], vp[1][3], vp[2][3], vp[3][3]);
    planes[0] = r3 + r0;  // left
    planes[1] = r3 - r0;  // right
    planes[2] = r3 + r1;  // bottom
    planes[3] = r3 - r1;  // top
    planes[4] = r3 + r2;  // near
    planes[5] = r3 - r2;  // far
    for (int i = 0; i < 6; ++i) {
        const float len = glm::length(glm::vec3(planes[i]));
        if (len > 1e-6f) planes[i] /= len;
    }
}

bool aabbInFrustum(const glm::vec4 planes[6], const glm::vec3& mn, const glm::vec3& mx) {
    for (int i = 0; i < 6; ++i) {
        const glm::vec3 p(
            planes[i].x >= 0.0f ? mx.x : mn.x,
            planes[i].y >= 0.0f ? mx.y : mn.y,
            planes[i].z >= 0.0f ? mx.z : mn.z
        );
        if (glm::dot(glm::vec3(planes[i]), p) + planes[i].w < 0.0f) return false;
    }
    return true;
}

glm::vec3 sunDirectionFromAngles(float azDeg, float elDeg) {
    const float az = glm::radians(azDeg);
    const float el = glm::radians(elDeg);
    return glm::normalize(glm::vec3(
        std::cos(el) * std::sin(az),
        std::sin(el),
        std::cos(el) * std::cos(az)
    ));
}

GLuint uploadImage2D(const GlApi& gl, const QImage& srcImg, bool srgb, bool repeat) {
    if (srcImg.isNull()) return 0;
    QImage img = srcImg.convertToFormat(QImage::Format_RGBA8888);
    if (img.width() > 1024 || img.height() > 1024) {
        img = img.scaled(1024, 1024, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    const GLint intFmt = srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8;
    glTexImage2D(GL_TEXTURE_2D, 0, intFmt, img.width(), img.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, img.constBits());
    gl.generateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    return tex;
}

struct TexArrayBucket {
    GLuint    tex = 0;
    uint32_t  layers = 0;
    uint32_t  width = 0;
    uint32_t  height = 0;
    uint32_t  mips = 0;
    TexFormat format = TexFormat::BC7_SRGB;
    uint64_t  vramBytes = 0;
};

void uploadTexArrayBucket(const GlApi& gl,
                          TexArrayBucket& bucket,
                          const std::vector<const LoadedTexture*>& list,
                          bool isSrgbFallback) {
    if (list.empty()) return;
    const auto& first = list[0]->desc;
    bucket.width  = first.width;
    bucket.height = first.height;
    bucket.mips   = first.mip_count;
    bucket.format = static_cast<TexFormat>(first.format);
    bucket.layers = static_cast<uint32_t>(list.size());
    (void)isSrgbFallback;

    const GLenum internalFmt = pakTexFormatToGl(bucket.format);
    glGenTextures(1, &bucket.tex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, bucket.tex);
    gl.texStorage3D(GL_TEXTURE_2D_ARRAY,
                    static_cast<GLsizei>(bucket.mips),
                    internalFmt,
                    static_cast<GLsizei>(bucket.width),
                    static_cast<GLsizei>(bucket.height),
                    static_cast<GLsizei>(bucket.layers));

    const bool compressed = isCompressedFormat(bucket.format);
    uint64_t bytes = 0;
    for (uint32_t layer = 0; layer < bucket.layers; ++layer) {
        const auto& lt = *list[layer];
        size_t off = 0;
        for (uint32_t m = 0; m < bucket.mips; ++m) {
            const uint32_t mw = std::max(1u, bucket.width >> m);
            const uint32_t mh = std::max(1u, bucket.height >> m);
            const uint32_t sz = calcMipByteSize(bucket.format, mw, mh);
            if (off + sz > lt.data.size()) break;
            if (compressed) {
                gl.compressedTexSubImage3D(GL_TEXTURE_2D_ARRAY,
                                           static_cast<GLint>(m),
                                           0, 0, static_cast<GLint>(layer),
                                           static_cast<GLsizei>(mw),
                                           static_cast<GLsizei>(mh),
                                           1,
                                           internalFmt,
                                           static_cast<GLsizei>(sz),
                                           lt.data.data() + off);
            } else {
                gl.texSubImage3D(GL_TEXTURE_2D_ARRAY,
                                 static_cast<GLint>(m),
                                 0, 0, static_cast<GLint>(layer),
                                 static_cast<GLsizei>(mw),
                                 static_cast<GLsizei>(mh),
                                 1,
                                 GL_RGBA,
                                 GL_UNSIGNED_BYTE,
                                 lt.data.data() + off);
            }
            off += sz;
            bytes += sz;
        }
    }
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(bucket.mips - 1));
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    bucket.vramBytes = bytes;
}

enum TimerPass : int {
    kTimerTerrain  = 0,
    kTimerHiZ      = 1,
    kTimerCull     = 2,
    kTimerShadow   = 3,
    kTimerTreeGeom = 4,
    kTimerImpostor = 5,
    kTimerSsao     = 6,
    kTimerSkyPost  = 7,
    kTimerCount    = 8,
};

}  // namespace

// =============================================================================
// ForestRenderer::Impl
// =============================================================================

struct ForestRenderer::Impl {
    GlApi         gl;
    SpeciesMapper mapper;
    RenderSettings settings;
    FrameStats    stats;
    TerrainData   terrainData;
    int           forceLod = -1;
    std::string   terrainTexDir;

    // Programs
    GLuint progTerrain       = 0;
    GLuint progHiZCopy       = 0;
    GLuint progHiZBuild      = 0;
    GLuint progScatterGrid   = 0;
    GLuint progCullCount     = 0;
    GLuint progPrefixSum     = 0;
    GLuint progCullScatter   = 0;
    GLuint progTreeGeom      = 0;
    GLuint progShadowTree    = 0;
    GLuint progShadowTerrain = 0;
    GLuint progImpostor      = 0;
    GLuint progSsao          = 0;
    GLuint progSsaoBlur      = 0;
    GLuint progComposite     = 0;
    GLuint progToneMapAccum  = 0;

    // Samplers
    GLuint samplerRepeatAniso = 0;
    GLuint samplerClampAniso  = 0;
    GLuint samplerClampLinear = 0;
    GLuint samplerNearest     = 0;
    GLuint samplerCsm         = 0;

    // Shared empty VAO for impostors / fullscreen triangle
    GLuint vaoEmpty = 0;

    // Tree asset pack GPU resources
    GLuint vaoTrees = 0;
    GLuint vboTrees = 0;
    GLuint eboTrees = 0;
    TexArrayBucket texMat1024;
    TexArrayBucket texMat512;
    TexArrayBucket texImp1024Alb;
    TexArrayBucket texImp1024Nrm;
    TexArrayBucket texImp512Alb;
    TexArrayBucket texImp512Nrm;

    GLuint ssboProtos   = 0;
    GLuint ssboSubmeshes = 0;
    GLuint ssboMats     = 0;
    GLuint ssboSpecies  = 0;
    GLuint ssboPfts     = 0;
    GLuint ssboLodCount = 0;
    GLuint ssboLodOffset = 0;
    GLuint ssboLodCursor = 0;
    GLuint ssboIndirectCmds = 0;
    GLuint ssboImpostorCmd  = 0;
    GLuint ssboScatterCounter = 0;

    uint32_t protoCount = 0;
    uint32_t submeshCount = 0;
    uint32_t opaqueSubmeshCount = 0;
    uint32_t alphaSubmeshCount = 0;
    uint32_t pftCount = 0;

    // Instance buffers
    GLuint ssboTiles = 0;
    GLuint ssboInstances = 0;
    GLuint ssboCullScratch = 0;
    GLuint ssboVisInst = 0;
    GLuint ssboVisImp = 0;
    uint32_t tileCount = 0;
    uint32_t staticInstanceCount = 0;
    uint32_t instanceCapacity = 0;
    uint32_t visInstCapacity = 0;
    uint32_t visImpCapacity = 0;
    uint64_t vramInstances = 0;

    // Terrain GPU resources
    GLuint vaoTerrain = 0;
    GLuint vboTerrain = 0;
    GLuint eboTerrain = 0;
    GLsizei terrainIndexCount = 0;
    GLuint texHeight = 0;
    GLuint texGrass = 0;
    GLuint texGrassDry = 0;
    GLuint texRock = 0;
    GLuint texRockNormal = 0;
    GLuint texOverlay = 0;
    float  overlayOpacity = 0.0f;
    bool   useProceduralTerrainTex = true;
    int    terrainTexW = 0, terrainTexH = 0;
    uint64_t vramTerrain = 0;

    // 2x2 m Understory & Sapling GPU grids
    GLuint texUnderstoryGrid = 0;
    GLuint texSaplingGrid = 0;
    int    understoryW = 0, understoryH = 0;
    float  understoryCellSize = 2.0f;
    float  maxUnderstoryRenderDist = kUnderstoryDist;
    std::vector<GpuPft>             baseGpuPfts;
    std::vector<UnderstoryPftEntry> runtimePftTable;
    int    saplingW = 0, saplingH = 0;
    float  saplingCellSize = 2.0f;
    uint64_t vramGrids = 0;

    // Render targets (HDR G-Buffer, Hi-Z, CSM, SSAO)
    int    rtWidth = 0, rtHeight = 0;
    GLuint fboHdr = 0;
    GLuint texHdrColor = 0;
    GLuint texGBufNormal = 0;
    GLuint texHdrDepth = 0;

    int    hizW = 0, hizH = 0, hizMips = 0;
    GLuint texHiZ = 0;

    GLuint fboCsm = 0;
    GLuint texCsm = 0;
    int    csmSize = kDefaultCsmSize;

    int    ssaoW = 0, ssaoH = 0;
    GLuint fboSsao = 0, fboSsaoBlur = 0;
    GLuint texSsao = 0, texSsaoBlur = 0;
    uint64_t vramRenderTargets = 0;

    // Offscreen RGBA8 capture FBO (cached for screenshots & offline video export)
    int    captureW = 0, captureH = 0;
    GLuint fboCapture = 0;
    GLuint texCapture = 0;

    // 32-slot linear RGB tint palette + 64-entry sapling species tint table
    std::array<glm::vec4, 32> tintPaletteLinear{};
    std::array<uint32_t, 64>  saplingSpeciesTintIds{};

    // GPU timer queries (double-buffered for async interactive profiling)
    GLuint timerQueries[2][kTimerCount]{};
    int    queryFrame = 0;
    bool   queryPrimed = false;

    void createSamplers() {
        gl.genSamplers(1, &samplerRepeatAniso);
        gl.samplerParameteri(samplerRepeatAniso, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        gl.samplerParameteri(samplerRepeatAniso, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl.samplerParameteri(samplerRepeatAniso, GL_TEXTURE_WRAP_S, GL_REPEAT);
        gl.samplerParameteri(samplerRepeatAniso, GL_TEXTURE_WRAP_T, GL_REPEAT);
        if (gl.hasAnisotropy) gl.samplerParameterf(samplerRepeatAniso, GL_TEXTURE_MAX_ANISOTROPY_EXT, gl.maxAnisotropy);

        gl.genSamplers(1, &samplerClampAniso);
        gl.samplerParameteri(samplerClampAniso, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        gl.samplerParameteri(samplerClampAniso, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl.samplerParameteri(samplerClampAniso, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.samplerParameteri(samplerClampAniso, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (gl.hasAnisotropy) gl.samplerParameterf(samplerClampAniso, GL_TEXTURE_MAX_ANISOTROPY_EXT, gl.maxAnisotropy);

        gl.genSamplers(1, &samplerClampLinear);
        gl.samplerParameteri(samplerClampLinear, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl.samplerParameteri(samplerClampLinear, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl.samplerParameteri(samplerClampLinear, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.samplerParameteri(samplerClampLinear, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        gl.genSamplers(1, &samplerNearest);
        gl.samplerParameteri(samplerNearest, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
        gl.samplerParameteri(samplerNearest, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.samplerParameteri(samplerNearest, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.samplerParameteri(samplerNearest, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        gl.genSamplers(1, &samplerCsm);
        gl.samplerParameteri(samplerCsm, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl.samplerParameteri(samplerCsm, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl.samplerParameteri(samplerCsm, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
        gl.samplerParameteri(samplerCsm, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
        const float border[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        gl.samplerParameterfv(samplerCsm, GL_TEXTURE_BORDER_COLOR, border);
        gl.samplerParameteri(samplerCsm, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        gl.samplerParameteri(samplerCsm, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    }

    void buildTerrainPatchMesh() {
        constexpr int N = 32;
        struct TVert { float u, v, skirt; };
        std::vector<TVert> verts;
        std::vector<uint32_t> idx;
        verts.reserve((N + 1) * (N + 1) + 4 * (N + 1));

        for (int z = 0; z <= N; ++z) {
            for (int x = 0; x <= N; ++x) {
                verts.push_back({static_cast<float>(x) / N, static_cast<float>(z) / N, 0.0f});
            }
        }
        auto gridIdx = [](int x, int z) { return static_cast<uint32_t>(z * (N + 1) + x); };
        for (int z = 0; z < N; ++z) {
            for (int x = 0; x < N; ++x) {
                uint32_t a = gridIdx(x, z);
                uint32_t b = gridIdx(x + 1, z);
                uint32_t c = gridIdx(x, z + 1);
                uint32_t d = gridIdx(x + 1, z + 1);
                idx.push_back(a); idx.push_back(c); idx.push_back(b);
                idx.push_back(b); idx.push_back(c); idx.push_back(d);
            }
        }

        // Edge skirts to prevent cracks between neighboring terrain patches
        auto addSkirtEdge = [&](int edge) {
            const uint32_t base = static_cast<uint32_t>(verts.size());
            for (int i = 0; i <= N; ++i) {
                const float t = static_cast<float>(i) / N;
                float u = 0.0f, v = 0.0f;
                if (edge == 0) { u = t; v = 0.0f; }
                else if (edge == 1) { u = 1.0f; v = t; }
                else if (edge == 2) { u = 1.0f - t; v = 1.0f; }
                else { u = 0.0f; v = 1.0f - t; }
                verts.push_back({u, v, 1.0f});
            }
            for (int i = 0; i < N; ++i) {
                uint32_t g0 = 0, g1 = 0;
                if (edge == 0) { g0 = gridIdx(i, 0); g1 = gridIdx(i + 1, 0); }
                else if (edge == 1) { g0 = gridIdx(N, i); g1 = gridIdx(N, i + 1); }
                else if (edge == 2) { g0 = gridIdx(N - i, N); g1 = gridIdx(N - i - 1, N); }
                else { g0 = gridIdx(0, N - i); g1 = gridIdx(0, N - i - 1); }
                uint32_t s0 = base + i;
                uint32_t s1 = base + i + 1;
                idx.push_back(g0); idx.push_back(g1); idx.push_back(s0);
                idx.push_back(s0); idx.push_back(g1); idx.push_back(s1);
            }
        };
        for (int e = 0; e < 4; ++e) addSkirtEdge(e);

        gl.genVertexArrays(1, &vaoTerrain);
        gl.bindVertexArray(vaoTerrain);
        gl.genBuffers(1, &vboTerrain);
        gl.bindBuffer(GL_ARRAY_BUFFER, vboTerrain);
        gl.bufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(verts.size() * sizeof(TVert)), verts.data(), GL_STATIC_DRAW);
        gl.genBuffers(1, &eboTerrain);
        gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER, eboTerrain);
        gl.bufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(idx.size() * sizeof(uint32_t)), idx.data(), GL_STATIC_DRAW);

        gl.enableVertexAttribArray(0);
        gl.vertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(TVert), reinterpret_cast<void*>(0));
        gl.enableVertexAttribArray(1);
        gl.vertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, sizeof(TVert), reinterpret_cast<void*>(offsetof(TVert, skirt)));
        gl.bindVertexArray(0);
        terrainIndexCount = static_cast<GLsizei>(idx.size());
    }

    void destroyCsmTarget() {
        if (fboCsm) { gl.deleteFramebuffers(1, &fboCsm); fboCsm = 0; }
        if (texCsm) { glDeleteTextures(1, &texCsm); texCsm = 0; }
    }

    void ensureCsmTarget(int requestedSize = 0) {
        const int targetSize = std::clamp(requestedSize > 0 ? requestedSize : csmSize, 512, 4096);
        if (fboCsm != 0 && csmSize == targetSize) return;
        destroyCsmTarget();
        csmSize = targetSize;
        glGenTextures(1, &texCsm);
        glBindTexture(GL_TEXTURE_2D_ARRAY, texCsm);
        gl.texStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_DEPTH_COMPONENT24, csmSize, csmSize, kCsmCascades);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
        gl.genFramebuffers(1, &fboCsm);
        gl.bindFramebuffer(GL_FRAMEBUFFER, fboCsm);
        gl.framebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, texCsm, 0, 0);
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
        const float clearD = 1.0f;
        for (int c = 0; c < kCsmCascades; ++c) {
            gl.framebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, texCsm, 0, c);
            gl.clearBufferfv(GL_DEPTH, 0, &clearD);
        }
        gl.bindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void destroyRenderTargets() {
        auto delTex = [](GLuint& t) { if (t) { glDeleteTextures(1, &t); t = 0; } };
        auto delFbo = [&](GLuint& f) { if (f) { gl.deleteFramebuffers(1, &f); f = 0; } };
        delFbo(fboHdr); delTex(texHdrColor); delTex(texGBufNormal); delTex(texHdrDepth);
        delTex(texHiZ);
        delFbo(fboSsao); delFbo(fboSsaoBlur); delTex(texSsao); delTex(texSsaoBlur);
        rtWidth = rtHeight = 0;
        vramRenderTargets = 0;
    }

    void ensureRenderTargets(int w, int h) {
        if (w == rtWidth && h == rtHeight && fboHdr != 0) return;
        destroyRenderTargets();
        rtWidth = std::max(w, 16);
        rtHeight = std::max(h, 16);

        // HDR G-Buffer FBO
        gl.genFramebuffers(1, &fboHdr);
        gl.bindFramebuffer(GL_FRAMEBUFFER, fboHdr);

        glGenTextures(1, &texHdrColor);
        glBindTexture(GL_TEXTURE_2D, texHdrColor);
        gl.texStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, rtWidth, rtHeight);
        gl.framebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texHdrColor, 0);

        glGenTextures(1, &texGBufNormal);
        glBindTexture(GL_TEXTURE_2D, texGBufNormal);
        gl.texStorage2D(GL_TEXTURE_2D, 1, GL_RGB10_A2, rtWidth, rtHeight);
        gl.framebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, texGBufNormal, 0);

        glGenTextures(1, &texHdrDepth);
        glBindTexture(GL_TEXTURE_2D, texHdrDepth);
        gl.texStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT32F, rtWidth, rtHeight);
        gl.framebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, texHdrDepth, 0);

        const GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        gl.drawBuffers(2, bufs);

        // Half-res Hi-Z pyramid (GL_R32F)
        hizW = std::max(1, rtWidth / 2);
        hizH = std::max(1, rtHeight / 2);
        hizMips = 1 + static_cast<int>(std::floor(std::log2(static_cast<double>(std::max(hizW, hizH)))));
        glGenTextures(1, &texHiZ);
        glBindTexture(GL_TEXTURE_2D, texHiZ);
        gl.texStorage2D(GL_TEXTURE_2D, hizMips, GL_R32F, hizW, hizH);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, hizMips - 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        // Half-res SSAO targets
        ssaoW = std::max(1, rtWidth / 2);
        ssaoH = std::max(1, rtHeight / 2);
        auto makeAoFbo = [&](GLuint& fbo, GLuint& tex) {
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            gl.texStorage2D(GL_TEXTURE_2D, 1, GL_R8, ssaoW, ssaoH);
            gl.genFramebuffers(1, &fbo);
            gl.bindFramebuffer(GL_FRAMEBUFFER, fbo);
            gl.framebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        };
        makeAoFbo(fboSsao, texSsao);
        makeAoFbo(fboSsaoBlur, texSsaoBlur);
        gl.bindFramebuffer(GL_FRAMEBUFFER, 0);

        const uint64_t hdrBytes = static_cast<uint64_t>(rtWidth) * rtHeight * (8 + 4 + 4);
        const uint64_t csmBytes = static_cast<uint64_t>(csmSize) * csmSize * kCsmCascades * 4;
        const uint64_t hizBytes = static_cast<uint64_t>(hizW) * hizH * 4 * 4 / 3;
        const uint64_t aoBytes  = static_cast<uint64_t>(ssaoW) * ssaoH * 2;
        vramRenderTargets = hdrBytes + csmBytes + hizBytes + aoBytes;
    }

    void destroyAssetPack() {
        auto delBuf = [&](GLuint& b) { if (b) { gl.deleteBuffers(1, &b); b = 0; } };
        auto delTex = [](TexArrayBucket& b) { if (b.tex) { glDeleteTextures(1, &b.tex); b = TexArrayBucket{}; } };
        if (vaoTrees) { gl.deleteVertexArrays(1, &vaoTrees); vaoTrees = 0; }
        delBuf(vboTrees); delBuf(eboTrees);
        delTex(texMat1024); delTex(texMat512);
        delTex(texImp1024Alb); delTex(texImp1024Nrm);
        delTex(texImp512Alb); delTex(texImp512Nrm);
        delBuf(ssboProtos); delBuf(ssboSubmeshes); delBuf(ssboMats);
        delBuf(ssboSpecies); delBuf(ssboPfts);
        delBuf(ssboLodCount); delBuf(ssboLodOffset); delBuf(ssboLodCursor);
        delBuf(ssboIndirectCmds); delBuf(ssboImpostorCmd); delBuf(ssboScatterCounter);
        baseGpuPfts.clear();
        maxUnderstoryRenderDist = kUnderstoryDist;
        protoCount = submeshCount = opaqueSubmeshCount = alphaSubmeshCount = pftCount = 0;
    }

    void rebuildRuntimePftSsbo() {
        if (baseGpuPfts.empty() || ssboPfts == 0) {
            maxUnderstoryRenderDist = kUnderstoryDist;
            return;
        }
        std::vector<GpuPft> out;
        if (runtimePftTable.empty()) {
            out = baseGpuPfts;
        } else {
            const size_t count = std::min<size_t>(runtimePftTable.size(), 63u);
            out.reserve(count);
            for (size_t i = 0; i < count; ++i) {
                const UnderstoryPftEntry& entry = runtimePftTable[i];
                const size_t baseIdx =
                    (entry.basePakPftId >= 1u && entry.basePakPftId <= baseGpuPfts.size())
                        ? static_cast<size_t>(entry.basePakPftId - 1u)
                        : 0u;
                GpuPft g = baseGpuPfts[baseIdx];
                const uint8_t baseN = static_cast<uint8_t>(std::clamp<uint32_t>(g.numSizeStates, 1u, 8u));
                const float* ladder = understorySizeStateHeights(entry.basePakPftId);
                for (uint8_t s = 0u; s < 8u; ++s) {
                    const uint8_t pakSlot = understorySizeStateToPakSlot(s, baseN);
                    g.protoIds[s] = baseGpuPfts[baseIdx].protoIds[pakSlot];
                    g.heights[s] = ladder[s];
                }
                g.numSizeStates = 8u;
                g.pftId = static_cast<uint32_t>(i + 1u);
                if (entry.maxRenderDistOverride > 0.0f) {
                    g.maxRenderDist = entry.maxRenderDistOverride;
                }
                if (entry.hasColorOverride) {
                    g.groundTint[0] = srgbToLinear(entry.colorRgba[0] / 255.0f);
                    g.groundTint[1] = srgbToLinear(entry.colorRgba[1] / 255.0f);
                    g.groundTint[2] = srgbToLinear(entry.colorRgba[2] / 255.0f);
                    g.groundTint[3] = std::max(entry.colorRgba[3] / 255.0f, 0.85f);
                } else {
                    g.groundTint[3] = 0.0f;
                }
                out.push_back(g);
            }
        }
        float maxD = kUnderstoryDist;
        for (const auto& g : out) {
            maxD = std::max(maxD, g.maxRenderDist);
        }
        maxUnderstoryRenderDist = std::min(maxD, kScatterBoxRadius);
        gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, ssboPfts);
        gl.bufferData(GL_SHADER_STORAGE_BUFFER,
                      static_cast<GLsizeiptr>(std::max<size_t>(out.size() * sizeof(GpuPft), 16)),
                      out.data(), GL_DYNAMIC_DRAW);
        pftCount = static_cast<uint32_t>(out.size());
    }

    void tryLoadTerrainTextures() {
        if (texGrass) { glDeleteTextures(1, &texGrass); texGrass = 0; }
        if (texGrassDry) { glDeleteTextures(1, &texGrassDry); texGrassDry = 0; }
        if (texRock) { glDeleteTextures(1, &texRock); texRock = 0; }
        if (texRockNormal) { glDeleteTextures(1, &texRockNormal); texRockNormal = 0; }
        useProceduralTerrainTex = true;

        if (terrainTexDir.empty()) return;
        const QString base = QString::fromStdString(terrainTexDir);
        const QString pGrass = base + "/Grass_BaseColor.png";
        const QString pDry   = base + "/Grass_Dry_BaseColor.jpg";
        const QString pRock  = base + "/rock_boulder_dry_diff_4k.jpg";
        const QString pRockN = base + "/T_rock01_N.tga";
        if (!QFileInfo::exists(pGrass) || !QFileInfo::exists(pRock)) return;

        texGrass      = uploadImage2D(gl, QImage(pGrass), true, true);
        texGrassDry   = uploadImage2D(gl, QFileInfo::exists(pDry) ? QImage(pDry) : QImage(pGrass), true, true);
        texRock       = uploadImage2D(gl, QImage(pRock), true, true);
        texRockNormal = uploadImage2D(gl, QFileInfo::exists(pRockN) ? QImage(pRockN) : QImage(), false, true);
        if (texGrass && texRock) {
            useProceduralTerrainTex = false;
            if (!texRockNormal) {
                QImage flat(4, 4, QImage::Format_RGBA8888);
                flat.fill(QColor(128, 128, 255, 255));
                texRockNormal = uploadImage2D(gl, flat, false, true);
            }
        }
    }

    void updateCsmMatrices(const CameraState& cam,
                           const glm::vec3& sunDir,
                           float rangeScale,
                           glm::mat4 outMat[3],
                           glm::vec4& outSplits) {
        const float aspect = static_cast<float>(rtWidth) / static_cast<float>(std::max(rtHeight, 1));
        const glm::vec3 pos(cam.pos[0], cam.pos[1], cam.pos[2]);
        const glm::vec3 tgt(cam.target[0], cam.target[1], cam.target[2]);
        const glm::vec3 up(cam.up[0], cam.up[1], cam.up[2]);
        const glm::mat4 view = glm::lookAt(pos, tgt, up);

        // Practical split distances tuned for forest landscapes (scaled in HQ still mode)
        const float rs = std::max(rangeScale, 0.5f);
        const float splits[4] = { cam.nearPlane, 65.0f * std::min(rs, 1.35f), 260.0f * std::min(rs, 1.6f), 1100.0f * rs };
        outSplits = glm::vec4(splits[1], splits[2], splits[3], 0.0f);

        const glm::vec3 lightUp = (std::fabs(sunDir.y) > 0.95f) ? glm::vec3(0, 0, -1) : glm::vec3(0, 1, 0);

        for (int c = 0; c < kCsmCascades; ++c) {
            const glm::mat4 proj = glm::perspective(glm::radians(cam.fovDeg), aspect, splits[c], splits[c + 1]);
            const glm::mat4 inv = glm::inverse(proj * view);

            glm::vec3 corners[8];
            glm::vec3 center(0.0f);
            int k = 0;
            for (int x = 0; x < 2; ++x) {
                for (int y = 0; y < 2; ++y) {
                    for (int z = 0; z < 2; ++z) {
                        glm::vec4 pt = inv * glm::vec4(x ? 1.0f : -1.0f, y ? 1.0f : -1.0f, z ? 1.0f : -1.0f, 1.0f);
                        corners[k] = glm::vec3(pt) / pt.w;
                        center += corners[k];
                        ++k;
                    }
                }
            }
            center /= 8.0f;

            float radius = 0.0f;
            for (int i = 0; i < 8; ++i) radius = std::max(radius, glm::length(corners[i] - center));
            radius = std::ceil(radius * 4.0f) * 0.25f;

            // Texel snap center in light space to prevent shadow swimming
            glm::mat4 lightView = glm::lookAt(center + sunDir * (radius + 250.0f), center, lightUp);
            glm::vec4 sc = lightView * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            const float worldPerTexel = (2.0f * radius) / static_cast<float>(csmSize);
            sc.x = std::floor(sc.x / worldPerTexel) * worldPerTexel;
            sc.y = std::floor(sc.y / worldPerTexel) * worldPerTexel;
            const glm::vec3 shift = glm::vec3(glm::inverse(lightView) * sc);
            (void)shift;

            const glm::mat4 lightOrtho = glm::ortho(-radius, radius, -radius, radius, 1.0f, radius * 2.0f + 500.0f);
            glm::mat4 shadowMat = lightOrtho * lightView;
            // Stabilize in NDC texel grid
            glm::vec4 origin = shadowMat * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            origin *= static_cast<float>(csmSize) * 0.5f;
            glm::vec4 rounded = glm::round(origin);
            glm::vec4 roundOffset = (rounded - origin) * (2.0f / static_cast<float>(csmSize));
            shadowMat[3][0] += roundOffset.x;
            shadowMat[3][1] += roundOffset.y;
            outMat[c] = shadowMat;
        }
    }

    uint32_t drawTerrainPatches(GLuint prog,
                                const glm::vec4 frustum[6],
                                bool doCull,
                                const glm::vec3& camPos,
                                bool adaptiveSplit,
                                float minPatchSize) {
        if (!terrainData.isValid() || terrainIndexCount == 0) return 0;
        const float ww = terrainData.worldWidth();
        const float wd = terrainData.worldDepth();

        const GLint locRect  = gl.getUniformLocation(prog, "uPatchRect");
        const GLint locSkirt = gl.getUniformLocation(prog, "uSkirtDepth");
        const GLint locWS    = gl.getUniformLocation(prog, "uWorldSize");
        gl.uniform2f(locWS, ww, wd);

        gl.bindVertexArray(vaoTerrain);
        uint32_t drawn = 0;

        if (!adaptiveSplit) {
            // Fast uniform grid for shadow map passes
            const float targetPatch = std::clamp(std::max(ww, wd) / 16.0f, 64.0f, 384.0f);
            const int pxCount = std::max(1, static_cast<int>(std::ceil(ww / targetPatch)));
            const int pzCount = std::max(1, static_cast<int>(std::ceil(wd / targetPatch)));
            const float pw = ww / static_cast<float>(pxCount);
            const float pd = wd / static_cast<float>(pzCount);
            // Uniform shadow grid has no T-junctions; skip skirts so steep slopes never cast seam shadows.
            gl.uniform1f(locSkirt, 0.0f);
            for (int pz = 0; pz < pzCount; ++pz) {
                for (int px = 0; px < pxCount; ++px) {
                    const float x0 = px * pw;
                    const float z0 = pz * pd;
                    if (doCull && !aabbInFrustum(frustum,
                            glm::vec3(x0, terrainData.minElev - 10.0f, z0),
                            glm::vec3(x0 + pw, terrainData.maxElev + 10.0f, z0 + pd))) {
                        continue;
                    }
                    gl.uniform4f(locRect, x0, z0, pw, pd);
                    glDrawElements(GL_TRIANGLES, terrainIndexCount, GL_UNSIGNED_INT, nullptr);
                    ++drawn;
                }
            }
            gl.bindVertexArray(0);
            return drawn;
        }

        // Distance-adaptive recursive quadtree for crisp near cliffs and ridges.
        // Collect visible root tiles sorted front-to-back and reserve budget for every
        // committed node/sibling so large landscapes never drop terrain patches.
        const float maxDim = std::max(ww, wd);
        const float rootSize = std::clamp(maxDim / 8.0f, 256.0f, 1024.0f);
        const int rxCount = std::max(1, static_cast<int>(std::ceil(ww / rootSize)));
        const int rzCount = std::max(1, static_cast<int>(std::ceil(wd / rootSize)));
        const float clampedMin = std::max(16.0f, minPatchSize);
        const float splitFactor = 2.6f;
        const uint32_t maxPatches = 4096u;

        struct PatchNode {
            float x0, z0, pw, pd, aw, ad, dist;
        };

        auto nodeDist = [&](float x0, float z0, float x1, float z1) {
            const float cx = std::clamp(camPos.x, x0, x1);
            const float cz = std::clamp(camPos.z, z0, z1);
            const float cy = std::clamp(camPos.y, terrainData.minElev, terrainData.maxElev);
            return glm::length(camPos - glm::vec3(cx, cy, cz));
        };

        std::vector<PatchNode> visibleRoots;
        visibleRoots.reserve(static_cast<size_t>(rxCount) * static_cast<size_t>(rzCount));
        for (int rz = 0; rz < rzCount; ++rz) {
            for (int rx = 0; rx < rxCount; ++rx) {
                const float x0 = rx * rootSize;
                const float z0 = rz * rootSize;
                if (x0 >= ww || z0 >= wd) continue;
                const float x1 = std::min(x0 + rootSize, ww);
                const float z1 = std::min(z0 + rootSize, wd);
                const float aw = x1 - x0;
                const float ad = z1 - z0;
                if (aw <= 0.1f || ad <= 0.1f) continue;
                if (doCull && !aabbInFrustum(frustum,
                        glm::vec3(x0, terrainData.minElev - 12.0f, z0),
                        glm::vec3(x1, terrainData.maxElev + 12.0f, z1))) {
                    continue;
                }
                visibleRoots.push_back({x0, z0, rootSize, rootSize, aw, ad, nodeDist(x0, z0, x1, z1)});
            }
        }
        std::sort(visibleRoots.begin(), visibleRoots.end(),
                  [](const PatchNode& a, const PatchNode& b) { return a.dist < b.dist; });

        std::function<void(const PatchNode&, int, uint32_t)> emitNode =
            [&](const PatchNode& node, int depth, uint32_t reservedSlots) {
                const float nodeMax = std::max(node.aw, node.ad);
                if (depth < 6 && nodeMax > clampedMin * 1.05f && node.dist < splitFactor * nodeMax &&
                    (drawn + 4u + reservedSlots) <= maxPatches) {
                    const float hw = node.pw * 0.5f;
                    const float hd = node.pd * 0.5f;
                    PatchNode children[4];
                    int nVis = 0;
                    const float offs[4][2] = {{0.0f, 0.0f}, {hw, 0.0f}, {0.0f, hd}, {hw, hd}};
                    for (int ci = 0; ci < 4; ++ci) {
                        const float cx0 = node.x0 + offs[ci][0];
                        const float cz0 = node.z0 + offs[ci][1];
                        if (cx0 >= ww || cz0 >= wd) continue;
                        const float cx1 = std::min(cx0 + hw, ww);
                        const float cz1 = std::min(cz0 + hd, wd);
                        const float caw = cx1 - cx0;
                        const float cad = cz1 - cz0;
                        if (caw <= 0.1f || cad <= 0.1f) continue;
                        if (doCull && !aabbInFrustum(frustum,
                                glm::vec3(cx0, terrainData.minElev - 12.0f, cz0),
                                glm::vec3(cx1, terrainData.maxElev + 12.0f, cz1))) {
                            continue;
                        }
                        children[nVis++] = {cx0, cz0, hw, hd, caw, cad, nodeDist(cx0, cz0, cx1, cz1)};
                    }
                    if (nVis > 0) {
                        for (int a = 1; a < nVis; ++a) {
                            const PatchNode key = children[a];
                            int b = a - 1;
                            while (b >= 0 && children[b].dist > key.dist) {
                                children[b + 1] = children[b];
                                --b;
                            }
                            children[b + 1] = key;
                        }
                        for (int ci = 0; ci < nVis; ++ci) {
                            emitNode(children[ci], depth + 1, reservedSlots + static_cast<uint32_t>(nVis - 1 - ci));
                        }
                        return;
                    }
                }

                gl.uniform1f(locSkirt, std::max(nodeMax * 0.08f, 6.0f));
                gl.uniform4f(locRect, node.x0, node.z0, node.aw, node.ad);
                glDrawElements(GL_TRIANGLES, terrainIndexCount, GL_UNSIGNED_INT, nullptr);
                ++drawn;
            };

        for (size_t ri = 0; ri < visibleRoots.size(); ++ri) {
            const uint32_t remainingRoots = static_cast<uint32_t>(visibleRoots.size() - 1 - ri);
            emitNode(visibleRoots[ri], 0, remainingRoots);
        }
        gl.bindVertexArray(0);
        return drawn;
    }

    void bindSharedTextures() {
        auto bindArr = [&](int unit, GLuint tex, GLuint samp) {
            gl.activeTexture(GL_TEXTURE0 + unit);
            glBindTexture(GL_TEXTURE_2D_ARRAY, tex);
            gl.bindSampler(unit, samp);
        };
        bindArr(0, texMat1024.tex,    samplerRepeatAniso);
        bindArr(1, texMat1024.tex,    samplerClampAniso);
        bindArr(2, texMat512.tex,     samplerClampAniso);
        bindArr(3, texImp1024Alb.tex, samplerClampAniso);
        bindArr(4, texImp1024Nrm.tex, samplerClampAniso);
        bindArr(5, texImp512Alb.tex,  samplerClampAniso);
        bindArr(6, texImp512Nrm.tex,  samplerClampAniso);

        gl.activeTexture(GL_TEXTURE0 + 7);
        glBindTexture(GL_TEXTURE_2D, texHeight);
        gl.bindSampler(7, samplerClampLinear);

        gl.activeTexture(GL_TEXTURE0 + 8);
        glBindTexture(GL_TEXTURE_2D_ARRAY, texCsm);
        gl.bindSampler(8, samplerCsm);

        gl.activeTexture(GL_TEXTURE0 + 9);
        glBindTexture(GL_TEXTURE_2D, texHiZ);
        gl.bindSampler(9, samplerNearest);

        gl.activeTexture(GL_TEXTURE0 + 10);
        glBindTexture(GL_TEXTURE_2D, texUnderstoryGrid);
        gl.bindSampler(10, 0);

        gl.activeTexture(GL_TEXTURE0 + 11);
        glBindTexture(GL_TEXTURE_2D, texSaplingGrid);
        gl.bindSampler(11, 0);
    }

    void bindScatterUniforms(GLuint prog, const glm::vec3& camPos) {
        const GLint lBase = gl.getUniformLocation(prog, "uSaplingScatterBase");
        if (lBase >= 0) gl.uniform1ui(lBase, staticInstanceCount);
        const GLint lBox = gl.getUniformLocation(prog, "uScatterBoxParams");
        if (lBox >= 0) gl.uniform2f(lBox, kScatterBoxRadius, kScatterBoxRadius);
        const GLint lCu = gl.getUniformLocation(prog, "uScatterCamUnderstory");
        if (lCu >= 0) gl.uniform3f(lCu, camPos.x, camPos.y, camPos.z);
        const GLint lCs = gl.getUniformLocation(prog, "uScatterCamSapling");
        if (lCs >= 0) gl.uniform3f(lCs, camPos.x, camPos.y, camPos.z);
    }

    void bindLightingUniforms(GLuint prog, bool includeFoliageWarmth) {
        gl.uniform1f(gl.getUniformLocation(prog, "uSunIntensity"), settings.sun_intensity);
        gl.uniform1f(gl.getUniformLocation(prog, "uAmbientIntensity"), settings.ambient_intensity);
        gl.uniform1f(gl.getUniformLocation(prog, "uShadowStrength"), settings.shadow_strength);
        gl.uniform1f(gl.getUniformLocation(prog, "uSkyTurbidity"), settings.sky_turbidity);
        if (includeFoliageWarmth) {
            gl.uniform1f(gl.getUniformLocation(prog, "uFoliageWarmth"), settings.foliage_warmth);
        }
    }

    void bindTintUniforms(GLuint prog) {
        const GLint lPal = gl.getUniformLocation(prog, "uTintPalette");
        if (lPal >= 0) {
            gl.uniform4fv(lPal, 32, glm::value_ptr(tintPaletteLinear[0]));
        }
        gl.uniform1f(gl.getUniformLocation(prog, "uTintStrength"), std::clamp(settings.tint_strength, 0.0f, 1.0f));
        gl.uniform1f(gl.getUniformLocation(prog, "uTintFoliageWeight"), std::clamp(settings.tint_foliage_weight, 0.0f, 2.0f));
        gl.uniform1f(gl.getUniformLocation(prog, "uTintWoodWeight"), std::clamp(settings.tint_wood_weight, 0.0f, 2.0f));
        gl.uniform1i(gl.getUniformLocation(prog, "uDimUnselected"), settings.highlight_dim_unselected ? 1 : 0);
    }

    void bindCsmUniforms(GLuint prog, const glm::mat4 csmMat[3], const glm::vec4& csmSplits) {
        gl.uniformMatrix4fv(gl.getUniformLocation(prog, "uCsmMat"), 3, GL_FALSE, glm::value_ptr(csmMat[0]));
        gl.uniform4fv(gl.getUniformLocation(prog, "uCsmSplits"), 1, glm::value_ptr(csmSplits));
        gl.uniform1i(gl.getUniformLocation(prog, "uShadowsEnabled"), settings.enable_shadows ? 1 : 0);
    }

    void renderFrameInternal(const CameraState& cam,
                             int viewportWidth,
                             int viewportHeight,
                             float timeSec,
                             uint32_t targetFbo,
                             bool syncStats,
                             const FrameParams& fp);
};

// =============================================================================
// Public API
// =============================================================================

ForestRenderer::ForestRenderer() : m_impl(std::make_unique<Impl>()) {}
ForestRenderer::~ForestRenderer() { shutdown(); }

bool ForestRenderer::initialize(GlGetProcAddressFn getProc, std::string* outError) {
    shutdown();
    const char* glErr = nullptr;
    if (!m_impl->gl.load(getProc, &glErr)) {
        if (outError) *outError = glErr ? glErr : "Failed to load OpenGL 4.5";
        return false;
    }
    if (!m_impl->gl.hasShaderDrawParams) {
        if (outError) *outError = "GL_ARB_shader_draw_parameters is required for indirect draw";
        return false;
    }

    auto& gl = m_impl->gl;
    m_impl->progTerrain       = buildGfxProg(gl, shaders::kTerrainVS,       shaders::kTerrainFS,       "terrain",       outError);
    m_impl->progHiZCopy       = buildCompProg(gl, shaders::kHiZCopyCS,                                   "hiz_copy",      outError);
    m_impl->progHiZBuild      = buildCompProg(gl, shaders::kHiZBuildCS,                                  "hiz_build",     outError);
    m_impl->progScatterGrid   = buildCompProg(gl, shaders::kScatterGridCS,                               "scatter_grid",  outError);
    m_impl->progCullCount     = buildCompProg(gl, shaders::kCullCountCS,                                 "cull_count",    outError);
    m_impl->progPrefixSum     = buildCompProg(gl, shaders::kPrefixSumCS,                                 "prefix_sum",    outError);
    m_impl->progCullScatter   = buildCompProg(gl, shaders::kCullScatterCS,                               "cull_scatter",  outError);
    m_impl->progTreeGeom      = buildGfxProg(gl, shaders::kTreeGeomVS,      shaders::kTreeGeomFS,      "tree_geom",     outError);
    m_impl->progShadowTree    = buildGfxProg(gl, shaders::kShadowTreeVS,    shaders::kShadowTreeFS,    "shadow_tree",   outError);
    m_impl->progShadowTerrain = buildGfxProg(gl, shaders::kShadowTerrainVS, shaders::kShadowTerrainFS, "shadow_terrain", outError);
    m_impl->progImpostor      = buildGfxProg(gl, shaders::kImpostorVS,      shaders::kImpostorFS,      "impostor",      outError);
    m_impl->progSsao          = buildGfxProg(gl, shaders::kFullscreenVS,    shaders::kSsaoFS,          "ssao",          outError);
    m_impl->progSsaoBlur      = buildGfxProg(gl, shaders::kFullscreenVS,    shaders::kSsaoBlurFS,      "ssao_blur",     outError);
    m_impl->progComposite     = buildGfxProg(gl, shaders::kFullscreenVS,    shaders::kCompositeFS,     "composite",     outError);
    m_impl->progToneMapAccum  = buildGfxProg(gl, shaders::kFullscreenVS,    shaders::kToneMapAccumFS,  "tonemap_accum", outError);

    if (!m_impl->progTerrain || !m_impl->progHiZCopy || !m_impl->progHiZBuild ||
        !m_impl->progScatterGrid || !m_impl->progCullCount || !m_impl->progPrefixSum ||
        !m_impl->progCullScatter || !m_impl->progTreeGeom || !m_impl->progShadowTree ||
        !m_impl->progShadowTerrain || !m_impl->progImpostor || !m_impl->progSsao ||
        !m_impl->progSsaoBlur || !m_impl->progComposite || !m_impl->progToneMapAccum) {
        shutdown();
        return false;
    }

    m_impl->createSamplers();
    gl.genVertexArrays(1, &m_impl->vaoEmpty);
    m_impl->buildTerrainPatchMesh();
    m_impl->ensureCsmTarget();

    gl.genQueries(kTimerCount, m_impl->timerQueries[0]);
    gl.genQueries(kTimerCount, m_impl->timerQueries[1]);

    // Default 1x1 white overlay
    glGenTextures(1, &m_impl->texOverlay);
    glBindTexture(GL_TEXTURE_2D, m_impl->texOverlay);
    const uint32_t white = 0xFFFFFFFFu;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);

    // Default terrain texture probe if user already set directory
    m_impl->tryLoadTerrainTextures();

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDisable(GL_FRAMEBUFFER_SRGB);  // Manual linear->sRGB in composite.frag
    return true;
}

void ForestRenderer::shutdown() {
    if (!m_impl->gl.loaded) return;
    auto& gl = m_impl->gl;
    m_impl->destroyAssetPack();
    m_impl->destroyRenderTargets();

    auto delProg = [&](GLuint& p) { if (p) { gl.deleteProgram(p); p = 0; } };
    delProg(m_impl->progTerrain); delProg(m_impl->progHiZCopy); delProg(m_impl->progHiZBuild);
    delProg(m_impl->progScatterGrid); delProg(m_impl->progCullCount); delProg(m_impl->progPrefixSum);
    delProg(m_impl->progCullScatter); delProg(m_impl->progTreeGeom); delProg(m_impl->progShadowTree);
    delProg(m_impl->progShadowTerrain); delProg(m_impl->progImpostor); delProg(m_impl->progSsao);
    delProg(m_impl->progSsaoBlur); delProg(m_impl->progComposite); delProg(m_impl->progToneMapAccum);

    auto delSamp = [&](GLuint& s) { if (s) { gl.deleteSamplers(1, &s); s = 0; } };
    delSamp(m_impl->samplerRepeatAniso); delSamp(m_impl->samplerClampAniso);
    delSamp(m_impl->samplerClampLinear); delSamp(m_impl->samplerNearest); delSamp(m_impl->samplerCsm);

    auto delBuf = [&](GLuint& b) { if (b) { gl.deleteBuffers(1, &b); b = 0; } };
    auto delTex = [](GLuint& t) { if (t) { glDeleteTextures(1, &t); t = 0; } };
    delBuf(m_impl->ssboTiles); delBuf(m_impl->ssboInstances); delBuf(m_impl->ssboCullScratch);
    delBuf(m_impl->ssboVisInst); delBuf(m_impl->ssboVisImp);
    delBuf(m_impl->vboTerrain); delBuf(m_impl->eboTerrain);
    if (m_impl->vaoTerrain) { gl.deleteVertexArrays(1, &m_impl->vaoTerrain); m_impl->vaoTerrain = 0; }
    if (m_impl->vaoEmpty) { gl.deleteVertexArrays(1, &m_impl->vaoEmpty); m_impl->vaoEmpty = 0; }
    if (m_impl->fboCsm) { gl.deleteFramebuffers(1, &m_impl->fboCsm); m_impl->fboCsm = 0; }
    if (m_impl->fboCapture) { gl.deleteFramebuffers(1, &m_impl->fboCapture); m_impl->fboCapture = 0; }
    delTex(m_impl->texCapture);
    m_impl->captureW = m_impl->captureH = 0;
    delTex(m_impl->texCsm); delTex(m_impl->texHeight);
    delTex(m_impl->texGrass); delTex(m_impl->texGrassDry);
    delTex(m_impl->texRock); delTex(m_impl->texRockNormal);
    delTex(m_impl->texOverlay); delTex(m_impl->texUnderstoryGrid); delTex(m_impl->texSaplingGrid);

    gl.deleteQueries(kTimerCount, m_impl->timerQueries[0]);
    gl.deleteQueries(kTimerCount, m_impl->timerQueries[1]);
    m_impl->tileCount = 0;
    m_impl->staticInstanceCount = 0;
    m_impl->instanceCapacity = 0;
    m_impl->visInstCapacity = 0;
    m_impl->visImpCapacity = 0;
    m_impl->vramInstances = 0;
    m_impl->terrainTexW = m_impl->terrainTexH = 0;
    m_impl->vramTerrain = 0;
    m_impl->understoryW = m_impl->understoryH = 0;
    m_impl->saplingW = m_impl->saplingH = 0;
    m_impl->vramGrids = 0;
    m_impl->queryFrame = 0;
    m_impl->queryPrimed = false;
    m_impl->gl.loaded = false;
}

bool ForestRenderer::isInitialized() const noexcept { return m_impl->gl.loaded; }
bool ForestRenderer::isAssetPackLoaded() const noexcept { return m_impl->protoCount > 0; }
SpeciesMapper& ForestRenderer::speciesMapper() noexcept { return m_impl->mapper; }
const SpeciesMapper& ForestRenderer::speciesMapper() const noexcept { return m_impl->mapper; }
RenderSettings& ForestRenderer::settings() noexcept { return m_impl->settings; }
const RenderSettings& ForestRenderer::settings() const noexcept { return m_impl->settings; }
void ForestRenderer::setForceLod(int lod) { m_impl->forceLod = lod; }
int ForestRenderer::forceLod() const noexcept { return m_impl->forceLod; }
const FrameStats& ForestRenderer::lastStats() const noexcept { return m_impl->stats; }
const TerrainData& ForestRenderer::terrain() const noexcept { return m_impl->terrainData; }

void ForestRenderer::setTintPalette(const std::array<uint32_t, 32>& rgba) {
    m_impl->tintPaletteLinear[0] = glm::vec4(0.0f);
    for (size_t i = 1; i < 32; ++i) {
        const uint32_t c = rgba[i];
        const float r = static_cast<float>((c >> 24u) & 0xFFu) / 255.0f;
        const float g = static_cast<float>((c >> 16u) & 0xFFu) / 255.0f;
        const float b = static_cast<float>((c >> 8u)  & 0xFFu) / 255.0f;
        const float a = static_cast<float>( c         & 0xFFu) / 255.0f;
        m_impl->tintPaletteLinear[i] = glm::vec4(srgbToLinear(r), srgbToLinear(g), srgbToLinear(b), a);
    }
}

void ForestRenderer::setSaplingSpeciesTintIds(const std::array<uint8_t, 64>& tintIds) {
    for (size_t i = 0; i < 64; ++i) {
        m_impl->saplingSpeciesTintIds[i] = static_cast<uint32_t>(tintIds[i] & 0x1Fu);
    }
}

void ForestRenderer::setTerrainTextureDir(const std::string& dirPath) {
    m_impl->terrainTexDir = dirPath;
    if (m_impl->gl.loaded) m_impl->tryLoadTerrainTextures();
}

bool ForestRenderer::loadAssetPack(const std::string& pakPath, std::string* outError) {
    PakAssetData pak;
    if (!pak.loadFromFile(pakPath, outError, false)) return false;
    return loadAssetPack(pak, true, outError);
}

bool ForestRenderer::loadAssetPack(PakAssetData& pak, bool releaseCpuPayloads, std::string* outError) {
    if (!m_impl->gl.loaded) {
        if (outError) *outError = "ForestRenderer not initialized";
        return false;
    }
    if (!pak.isLoaded()) {
        if (outError) *outError = "Empty PakAssetData";
        return false;
    }

    auto& gl = m_impl->gl;
    m_impl->destroyAssetPack();
    m_impl->mapper.init(pak);

    // 1. Bucket all 304 textures into GL_TEXTURE_2D_ARRAYs (no bindless texture dependency)
    std::vector<const LoadedTexture*> mat1024List, mat512List;
    std::vector<const LoadedTexture*> imp1024AlbList, imp1024NrmList;
    std::vector<const LoadedTexture*> imp512AlbList, imp512NrmList;
    struct TexMapping { uint32_t bucket; uint32_t layer; };
    std::vector<TexMapping> texMap(pak.textures.size(), {0xFFFFFFFFu, 0u});

    for (size_t i = 0; i < pak.textures.size(); ++i) {
        const auto& t = pak.textures[i];
        const auto usage = static_cast<TexUsage>(t.desc.usage);
        if (usage == TexUsage::ImpostorAlbedoAlpha) {
            if (t.desc.width == 1024) {
                texMap[i] = {0u, static_cast<uint32_t>(imp1024AlbList.size())};
                imp1024AlbList.push_back(&t);
            } else {
                texMap[i] = {1u, static_cast<uint32_t>(imp512AlbList.size())};
                imp512AlbList.push_back(&t);
            }
        } else if (usage == TexUsage::ImpostorNormalDepth) {
            if (t.desc.width == 1024) {
                texMap[i] = {0u, static_cast<uint32_t>(imp1024NrmList.size())};
                imp1024NrmList.push_back(&t);
            } else {
                texMap[i] = {1u, static_cast<uint32_t>(imp512NrmList.size())};
                imp512NrmList.push_back(&t);
            }
        } else if (t.desc.width == 1024) {
            const bool repeat = (t.desc.flags & TEX_FLAG_WRAP_REPEAT) != 0;
            texMap[i] = {repeat ? 0u : 1u, static_cast<uint32_t>(mat1024List.size())};
            mat1024List.push_back(&t);
        } else {
            texMap[i] = {2u, static_cast<uint32_t>(mat512List.size())};
            mat512List.push_back(&t);
        }
    }

    uploadTexArrayBucket(gl, m_impl->texMat1024,    mat1024List,    true);
    uploadTexArrayBucket(gl, m_impl->texMat512,     mat512List,     true);
    uploadTexArrayBucket(gl, m_impl->texImp1024Alb, imp1024AlbList, true);
    uploadTexArrayBucket(gl, m_impl->texImp1024Nrm, imp1024NrmList, false);
    uploadTexArrayBucket(gl, m_impl->texImp512Alb,  imp512AlbList,  true);
    uploadTexArrayBucket(gl, m_impl->texImp512Nrm,  imp512NrmList,  false);

    // 1b. De-clump baked herbaceous understory cards (grass, sedge, forb, dwarf_shrub) so
    //     each tuft spreads loosely across the 2x2 m cell instead of forming a dense pot-plug.
    {
        auto hashU = [](uint32_t x) noexcept -> uint32_t {
            x ^= x >> 16u;
            x *= 0x7FEB352Du;
            x ^= x >> 15u;
            x *= 0x846CA68Bu;
            x ^= x >> 16u;
            return x;
        };
        auto hash01 = [&](uint32_t x) noexcept -> float {
            return static_cast<float>(hashU(x) & 0xFFFFFFu) / 16777216.0f;
        };

        for (size_t p = 0; p < pak.prototypes.size(); ++p) {
            auto& proto = pak.prototypes[p];
            if (static_cast<AssetCategory>(proto.category) != AssetCategory::Understory) continue;
            if (proto.pft_id != 1u && proto.pft_id != 2u && proto.pft_id != 3u && proto.pft_id != 5u) continue;

            const glm::vec3 oldMin(proto.aabb_min[0], proto.aabb_min[1], proto.aabb_min[2]);
            const glm::vec3 oldMax(proto.aabb_max[0], proto.aabb_max[1], proto.aabb_max[2]);
            const glm::vec3 oldExt = oldMax - oldMin;
            const float jitCenterAmp = 0.14f * std::max(proto.crown_radius, 0.20f);
            const float jitOuterAmp  = 0.18f * std::max(proto.crown_radius, 0.20f);

            std::vector<uint32_t> protoSubmeshes;
            std::vector<std::vector<glm::vec3>> decodedVerts;
            glm::vec3 newMin(std::numeric_limits<float>::max());
            glm::vec3 newMax(-std::numeric_limits<float>::max());
            bool anyVert = false;

            for (size_t smIdx = 0; smIdx < pak.submeshes.size(); ++smIdx) {
                const auto& sm = pak.submeshes[smIdx];
                if (sm.prototypeId != p) continue;
                const uint32_t vc = sm.desc.vertex_count;
                if (vc == 0u || sm.baseVertex + vc > pak.vertices.size()) continue;

                std::vector<glm::vec3> pos(vc);
                for (uint32_t i = 0; i < vc; ++i) {
                    const auto& v = pak.vertices[sm.baseVertex + i];
                    pos[i] = oldMin + oldExt * glm::vec3(v.px / 65535.0f, v.py / 65535.0f, v.pz / 65535.0f);
                }

                // Union-find over triangle indices (local to sm.baseVertex) to isolate each card
                std::vector<uint32_t> parent(vc);
                for (uint32_t i = 0; i < vc; ++i) parent[i] = i;
                auto ufFind = [&](uint32_t a) -> uint32_t {
                    while (parent[a] != a) {
                        parent[a] = parent[parent[a]];
                        a = parent[a];
                    }
                    return a;
                };
                auto ufUnion = [&](uint32_t a, uint32_t b) {
                    a = ufFind(a);
                    b = ufFind(b);
                    if (a != b) parent[b] = a;
                };

                const uint32_t ic = sm.desc.index_count;
                if (sm.firstIndex + ic <= pak.indices.size()) {
                    for (uint32_t t = 0; t + 2u < ic; t += 3u) {
                        const uint32_t i0 = pak.indices[sm.firstIndex + t + 0u];
                        const uint32_t i1 = pak.indices[sm.firstIndex + t + 1u];
                        const uint32_t i2 = pak.indices[sm.firstIndex + t + 2u];
                        if (i0 < vc && i1 < vc && i2 < vc) {
                            ufUnion(i0, i1);
                            ufUnion(i1, i2);
                        }
                    }
                }

                std::vector<float> sumX(vc, 0.0f), sumZ(vc, 0.0f);
                std::vector<uint32_t> cnt(vc, 0u);
                for (uint32_t i = 0; i < vc; ++i) {
                    const uint32_t r = ufFind(i);
                    sumX[r] += pos[i].x;
                    sumZ[r] += pos[i].z;
                    ++cnt[r];
                }
                std::vector<uint32_t> cardOrd(vc, 0u);
                uint32_t nextOrd = 0u;
                for (uint32_t i = 0; i < vc; ++i) {
                    const uint32_t r = ufFind(i);
                    if (r == i) cardOrd[r] = nextOrd++;
                }

                for (uint32_t i = 0; i < vc; ++i) {
                    const uint32_t r = ufFind(i);
                    const float invC = 1.0f / static_cast<float>(std::max(cnt[r], 1u));
                    const float cx = sumX[r] * invC;
                    const float cz = sumZ[r] * invC;
                    const uint32_t seed = hashU(static_cast<uint32_t>(p) * 73856093u ^
                                                static_cast<uint32_t>(smIdx) * 19349663u ^
                                                r * 83492791u);
                    const float h0 = hash01(seed);
                    const float h1 = hash01(seed + 1u);
                    const float h2 = hash01(seed + 2u);
                    const float h3 = hash01(seed + 3u);
                    const bool isInner = ((cardOrd[r] & 1u) == 0u);
                    const float pull = isInner ? (0.88f + 0.18f * h0) : (0.42f + 0.28f * h0);
                    const float jAmp = isInner ? jitCenterAmp : jitOuterAmp;
                    const float jx = (h2 * 2.0f - 1.0f) * jAmp;
                    const float jz = (h3 * 2.0f - 1.0f) * jAmp;
                    const float hScale = 0.72f + 0.44f * h1;

                    const float nx = pos[i].x - cx * pull + jx;
                    const float nz = pos[i].z - cz * pull + jz;
                    const float ny = std::max(0.0f, pos[i].y * hScale);
                    pos[i] = glm::vec3(nx, ny, nz);
                    newMin = glm::min(newMin, pos[i]);
                    newMax = glm::max(newMax, pos[i]);
                    anyVert = true;
                }

                protoSubmeshes.push_back(static_cast<uint32_t>(smIdx));
                decodedVerts.push_back(std::move(pos));
            }

            if (!anyVert) continue;
            newMin.y = std::min(newMin.y, 0.0f);
            glm::vec3 newExt = newMax - newMin;
            for (int ax = 0; ax < 3; ++ax) {
                if (newExt[ax] < 1e-4f) {
                    newMax[ax] = newMin[ax] + 1e-4f;
                    newExt[ax] = 1e-4f;
                }
            }

            for (size_t k = 0; k < protoSubmeshes.size(); ++k) {
                const auto& sm = pak.submeshes[protoSubmeshes[k]];
                const auto& pos = decodedVerts[k];
                for (uint32_t i = 0; i < pos.size(); ++i) {
                    auto& v = pak.vertices[sm.baseVertex + i];
                    const glm::vec3 q = glm::clamp((pos[i] - newMin) / newExt, glm::vec3(0.0f), glm::vec3(1.0f));
                    v.px = static_cast<uint16_t>(std::lround(q.x * 65535.0f));
                    v.py = static_cast<uint16_t>(std::lround(q.y * 65535.0f));
                    v.pz = static_cast<uint16_t>(std::lround(q.z * 65535.0f));
                }
            }

            proto.aabb_min[0] = newMin.x; proto.aabb_min[1] = newMin.y; proto.aabb_min[2] = newMin.z;
            proto.aabb_max[0] = newMax.x; proto.aabb_max[1] = newMax.y; proto.aabb_max[2] = newMax.z;
            const glm::vec3 sphC(proto.impostor.sphere_center[0], proto.impostor.sphere_center[1], proto.impostor.sphere_center[2]);
            float maxR = proto.impostor.sphere_radius;
            for (int c = 0; c < 8; ++c) {
                const glm::vec3 corner((c & 1) ? newMax.x : newMin.x,
                                       (c & 2) ? newMax.y : newMin.y,
                                       (c & 4) ? newMax.z : newMin.z);
                maxR = std::max(maxR, glm::length(corner - sphC));
            }
            proto.impostor.sphere_radius = maxR;
        }
    }

    // 2. Upload single merged VBO + EBO (PakVertex 16B + uint32 indices)
    gl.genVertexArrays(1, &m_impl->vaoTrees);
    gl.bindVertexArray(m_impl->vaoTrees);

    gl.genBuffers(1, &m_impl->vboTrees);
    gl.bindBuffer(GL_ARRAY_BUFFER, m_impl->vboTrees);
    gl.bufferData(GL_ARRAY_BUFFER,
                  static_cast<GLsizeiptr>(pak.vertices.size() * sizeof(PakVertex)),
                  pak.vertices.data(), GL_STATIC_DRAW);

    gl.genBuffers(1, &m_impl->eboTrees);
    gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_impl->eboTrees);
    gl.bufferData(GL_ELEMENT_ARRAY_BUFFER,
                  static_cast<GLsizeiptr>(pak.indices.size() * sizeof(uint32_t)),
                  pak.indices.data(), GL_STATIC_DRAW);

    gl.enableVertexAttribArray(0);
    gl.vertexAttribIPointer(0, 3, GL_UNSIGNED_SHORT, sizeof(PakVertex), reinterpret_cast<void*>(offsetof(PakVertex, px)));
    gl.enableVertexAttribArray(1);
    gl.vertexAttribIPointer(1, 2, GL_UNSIGNED_SHORT, sizeof(PakVertex), reinterpret_cast<void*>(offsetof(PakVertex, u)));
    gl.enableVertexAttribArray(2);
    gl.vertexAttribPointer(2, 3, GL_BYTE, GL_TRUE, sizeof(PakVertex), reinterpret_cast<void*>(offsetof(PakVertex, nx)));
    gl.enableVertexAttribArray(3);
    gl.vertexAttribPointer(3, 1, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(PakVertex), reinterpret_cast<void*>(offsetof(PakVertex, ao)));
    gl.enableVertexAttribArray(4);
    gl.vertexAttribPointer(4, 1, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(PakVertex), reinterpret_cast<void*>(offsetof(PakVertex, wind_weight)));
    gl.enableVertexAttribArray(5);
    gl.vertexAttribIPointer(5, 1, GL_UNSIGNED_BYTE, sizeof(PakVertex), reinterpret_cast<void*>(offsetof(PakVertex, role_flags)));
    gl.bindVertexArray(0);

    // 3. Sort submeshes into [opaque | alpha-cutout/double-sided] contiguous indirect ranges
    std::vector<uint32_t> opaqueOrder, alphaOrder;
    opaqueOrder.reserve(pak.submeshes.size());
    alphaOrder.reserve(pak.submeshes.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(pak.submeshes.size()); ++i) {
        const auto& sm = pak.submeshes[i];
        const auto& mat = pak.materials[sm.desc.material_id];
        const bool isAlpha = (mat.flags & (MAT_ALPHA_TEST | MAT_DOUBLE_SIDED)) != 0 || mat.alpha_cutoff > 0.01f;
        if (isAlpha) alphaOrder.push_back(i);
        else opaqueOrder.push_back(i);
    }

    // Collect FagusSylvatica saplings (ascending by height) to synthesize real-foliage
    // CAT_UNDERSTORY shrub alias prototypes sharing existing VBO/EBO geometry.
    std::vector<uint32_t> fasySaplings;
    for (uint32_t p = 0; p < static_cast<uint32_t>(pak.prototypes.size()); ++p) {
        const auto& pd = pak.prototypes[p];
        if (static_cast<AssetCategory>(pd.category) == AssetCategory::Sapling &&
            std::strncmp(pd.species_code, "fasy", 4) == 0) {
            fasySaplings.push_back(p);
        }
    }
    std::sort(fasySaplings.begin(), fasySaplings.end(), [&](uint32_t a, uint32_t b) {
        return pak.prototypes[a].nominal_height < pak.prototypes[b].nominal_height;
    });

    const bool hasShrubAliases = !fasySaplings.empty();
    const uint32_t shrubAliasBase = static_cast<uint32_t>(pak.prototypes.size());
    uint32_t shrubSrcIds[3] = {0u, 0u, 0u};
    std::vector<std::pair<uint32_t, uint32_t>> opaqueAlias, alphaAlias;
    if (hasShrubAliases) {
        const size_t n = fasySaplings.size();
        shrubSrcIds[0] = fasySaplings[0];
        shrubSrcIds[1] = fasySaplings[n / 2u];
        shrubSrcIds[2] = fasySaplings[n - 1u];
        for (uint32_t k = 0; k < 3u; ++k) {
            for (uint32_t i : opaqueOrder) {
                if (pak.submeshes[i].prototypeId == shrubSrcIds[k]) {
                    opaqueAlias.emplace_back(i, shrubAliasBase + k);
                }
            }
            for (uint32_t i : alphaOrder) {
                if (pak.submeshes[i].prototypeId == shrubSrcIds[k]) {
                    alphaAlias.emplace_back(i, shrubAliasBase + k);
                }
            }
        }
    }

    m_impl->opaqueSubmeshCount = static_cast<uint32_t>(opaqueOrder.size() + opaqueAlias.size());
    m_impl->alphaSubmeshCount  = static_cast<uint32_t>(alphaOrder.size() + alphaAlias.size());
    m_impl->submeshCount       = m_impl->opaqueSubmeshCount + m_impl->alphaSubmeshCount;

    std::vector<GpuSubmesh> gpuSubmeshes;
    std::vector<DrawElementsIndirectCommand> initCmds;
    gpuSubmeshes.reserve(m_impl->submeshCount);
    initCmds.reserve(m_impl->submeshCount);

    auto appendSm = [&](uint32_t origIdx, uint32_t protoOverride) {
        const auto& sm = pak.submeshes[origIdx];
        GpuSubmesh gs{};
        gs.uvBounds[0] = sm.desc.uv_min[0];
        gs.uvBounds[1] = sm.desc.uv_min[1];
        gs.uvBounds[2] = sm.desc.uv_max[0];
        gs.uvBounds[3] = sm.desc.uv_max[1];
        gs.info[0] = sm.desc.material_id;
        gs.info[1] = protoOverride;
        gs.info[2] = sm.lod;
        gs.info[3] = sm.desc.role;
        gpuSubmeshes.push_back(gs);

        DrawElementsIndirectCommand cmd{};
        cmd.count = sm.desc.index_count;
        cmd.instanceCount = 0;
        cmd.firstIndex = sm.firstIndex;
        cmd.baseVertex = sm.baseVertex;
        cmd.baseInstance = 0;
        initCmds.push_back(cmd);
    };
    for (uint32_t i : opaqueOrder) appendSm(i, pak.submeshes[i].prototypeId);
    for (const auto& [origIdx, aliasProto] : opaqueAlias) appendSm(origIdx, aliasProto);
    for (uint32_t i : alphaOrder) appendSm(i, pak.submeshes[i].prototypeId);
    for (const auto& [origIdx, aliasProto] : alphaAlias) appendSm(origIdx, aliasProto);

    std::vector<GpuPrototype> gpuProtos(pak.prototypes.size());
    for (size_t i = 0; i < pak.prototypes.size(); ++i) {
        const auto& p = pak.prototypes[i];
        auto& g = gpuProtos[i];
        std::memcpy(g.aabbMin, p.aabb_min, sizeof(g.aabbMin));
        g.nominalHeight = p.nominal_height;
        std::memcpy(g.aabbMax, p.aabb_max, sizeof(g.aabbMax));
        g.crownRadius = p.crown_radius;
        std::memcpy(g.lodDistances, p.lod_distances, sizeof(g.lodDistances));
        if (static_cast<AssetCategory>(p.category) == AssetCategory::Understory &&
            (p.pft_id == 4u || p.pft_id == 5u)) {
            g.lodDistances[0] = 48.0f;
            g.lodDistances[1] = 110.0f;
            g.lodDistances[2] = 200.0f;
            g.lodDistances[3] = 260.0f;
        } else if (static_cast<AssetCategory>(p.category) == AssetCategory::Understory &&
                   p.pft_id >= 1u && p.pft_id <= 3u) {
            g.lodDistances[0] = 42.0f;
            g.lodDistances[1] = 92.0f;
            g.lodDistances[2] = 150.0f;
            g.lodDistances[3] = 185.0f;
        }
        std::memcpy(g.impSphereCenter, p.impostor.sphere_center, sizeof(g.impSphereCenter));
        g.impSphereRadius = p.impostor.sphere_radius;
        const uint32_t albId = p.impostor.albedo_alpha_tex_id;
        const uint32_t nrmId = p.impostor.normal_depth_tex_id;
        float tilePx = 128.0f;
        uint32_t albMeta = 0u, nrmMeta = 0u;
        if (albId < texMap.size()) {
            albMeta = (texMap[albId].layer & 0xFFFFu) | ((texMap[albId].bucket & 0xFFFFu) << 16u);
            tilePx = static_cast<float>(pak.textures[albId].desc.width) /
                     static_cast<float>(std::max<uint16_t>(p.impostor.grid_size, 1));
        }
        if (nrmId < texMap.size()) {
            nrmMeta = (texMap[nrmId].layer & 0xFFFFu) | ((texMap[nrmId].bucket & 0xFFFFu) << 16u);
        }
        g.impParams[0] = p.impostor.alpha_cutoff;
        g.impParams[1] = static_cast<float>(p.impostor.grid_size);
        g.impParams[2] = p.impostor.depth_range;
        g.impParams[3] = tilePx;
        g.meta[0] = p.species_id;
        g.meta[1] = static_cast<uint32_t>(p.category) |
                    (static_cast<uint32_t>(p.decay_class) << 8u) |
                    (static_cast<uint32_t>(p.variant_flags) << 16u);
        g.meta[2] = albMeta;
        g.meta[3] = nrmMeta;
    }

    if (hasShrubAliases) {
        for (uint32_t k = 0; k < 3u; ++k) {
            GpuPrototype g = gpuProtos[shrubSrcIds[k]];
            const uint32_t srcAlbId = pak.prototypes[shrubSrcIds[k]].impostor.albedo_alpha_tex_id;
            const bool srcHasImp = (srcAlbId < texMap.size());
            uint32_t vFlags = PROTO_SHALLOW_CULL | PROTO_BROADLEAF | PROTO_DECIDUOUS;
            if (srcHasImp) vFlags |= PROTO_HAS_IMPOSTOR;
            g.meta[1] = static_cast<uint32_t>(AssetCategory::Understory) | (vFlags << 16u);
            g.lodDistances[0] = 28.0f;
            g.lodDistances[1] = 95.0f;
            g.lodDistances[2] = 200.0f;
            g.lodDistances[3] = 340.0f;
            gpuProtos.push_back(g);
        }
    }
    m_impl->protoCount = static_cast<uint32_t>(gpuProtos.size());
    m_impl->pftCount   = static_cast<uint32_t>(pak.pfts.size());

    std::vector<GpuMaterial> gpuMats(pak.materials.size());
    for (size_t i = 0; i < pak.materials.size(); ++i) {
        const auto& m = pak.materials[i];
        auto& g = gpuMats[i];
        std::memcpy(g.baseColor, m.base_color, sizeof(g.baseColor));
        g.alphaCutoff = m.alpha_cutoff;
        g.roughness = m.roughness;
        g.translucency = m.translucency;
        g.flags = m.flags;
        if (m.albedo_tex_id < texMap.size()) {
            g.texInfo[0] = texMap[m.albedo_tex_id].bucket;
            g.texInfo[1] = texMap[m.albedo_tex_id].layer;
        } else {
            g.texInfo[0] = 0xFFFFFFFFu;
            g.texInfo[1] = 0u;
        }
    }

    std::vector<GpuSpecies> gpuSpecies(pak.species.size());
    for (size_t i = 0; i < pak.species.size(); ++i) {
        gpuSpecies[i].autumnTint[0] = srgbToLinear(pak.species[i].autumn_tint_rgb[0] / 255.0f);
        gpuSpecies[i].autumnTint[1] = srgbToLinear(pak.species[i].autumn_tint_rgb[1] / 255.0f);
        gpuSpecies[i].autumnTint[2] = srgbToLinear(pak.species[i].autumn_tint_rgb[2] / 255.0f);
        gpuSpecies[i].autumnTint[3] = static_cast<float>(pak.species[i].flags);
    }

    std::vector<GpuPft> gpuPfts(pak.pfts.size());
    for (size_t i = 0; i < pak.pfts.size(); ++i) {
        const auto& pf = pak.pfts[i];
        auto& g = gpuPfts[i];
        for (int s = 0; s < 8; ++s) {
            g.protoIds[s] = pf.prototype_ids[s];
            g.heights[s] = pf.size_state_heights[s];
        }
        g.densityPerM2 = pf.density_per_m2;
        g.maxRenderDist = pf.max_render_dist;
        g.numSizeStates = pf.num_size_states;
        g.pftId = pf.pft_id;
        if (hasShrubAliases && pf.pft_id == 6u) {
            g.protoIds[0] = shrubAliasBase + 0u;
            g.protoIds[1] = shrubAliasBase + 1u;
            g.protoIds[2] = shrubAliasBase + 2u;
            g.numSizeStates = 3u;
            g.maxRenderDist = 320.0f;
        } else if (pf.pft_id == 4u || pf.pft_id == 5u) {
            g.maxRenderDist = 260.0f;
        } else if (pf.pft_id >= 1u && pf.pft_id <= 3u) {
            g.maxRenderDist = 185.0f;
        }
        switch (pf.pft_id) {
        case 1u: g.groundTint[0] = 0.072f; g.groundTint[1] = 0.132f; g.groundTint[2] = 0.026f; break;
        case 2u: g.groundTint[0] = 0.056f; g.groundTint[1] = 0.112f; g.groundTint[2] = 0.024f; break;
        case 3u: g.groundTint[0] = 0.068f; g.groundTint[1] = 0.136f; g.groundTint[2] = 0.028f; break;
        case 4u: g.groundTint[0] = 0.044f; g.groundTint[1] = 0.106f; g.groundTint[2] = 0.020f; break;
        case 5u: g.groundTint[0] = 0.048f; g.groundTint[1] = 0.108f; g.groundTint[2] = 0.022f; break;
        case 6u: g.groundTint[0] = 0.052f; g.groundTint[1] = 0.118f; g.groundTint[2] = 0.022f; break;
        default:
            g.groundTint[0] = srgbToLinear(pf.ground_tint_rgba[0] / 255.0f) * 0.65f;
            g.groundTint[1] = srgbToLinear(pf.ground_tint_rgba[1] / 255.0f) * 0.72f;
            g.groundTint[2] = srgbToLinear(pf.ground_tint_rgba[2] / 255.0f) * 0.65f;
            break;
        }
        g.groundTint[3] = 0.0f;
    }
    m_impl->baseGpuPfts = gpuPfts;

    auto makeSsbo = [&](GLuint& id, size_t bytes, const void* data, GLenum usage) {
        gl.genBuffers(1, &id);
        gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, id);
        gl.bufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(std::max<size_t>(bytes, 16)), data, usage);
    };
    makeSsbo(m_impl->ssboProtos,       gpuProtos.size() * sizeof(GpuPrototype),     gpuProtos.data(),    GL_STATIC_DRAW);
    makeSsbo(m_impl->ssboSubmeshes,    gpuSubmeshes.size() * sizeof(GpuSubmesh),    gpuSubmeshes.data(), GL_STATIC_DRAW);
    makeSsbo(m_impl->ssboMats,         gpuMats.size() * sizeof(GpuMaterial),        gpuMats.data(),      GL_STATIC_DRAW);
    makeSsbo(m_impl->ssboSpecies,      gpuSpecies.size() * sizeof(GpuSpecies),      gpuSpecies.data(),   GL_STATIC_DRAW);
    makeSsbo(m_impl->ssboPfts,         gpuPfts.size() * sizeof(GpuPft),             gpuPfts.data(),      GL_DYNAMIC_DRAW);
    m_impl->rebuildRuntimePftSsbo();

    const size_t bucketBytes = static_cast<size_t>(m_impl->protoCount) * 4u * sizeof(uint32_t);
    makeSsbo(m_impl->ssboLodCount,     bucketBytes, nullptr, GL_DYNAMIC_COPY);
    makeSsbo(m_impl->ssboLodOffset,    bucketBytes, nullptr, GL_DYNAMIC_COPY);
    makeSsbo(m_impl->ssboLodCursor,    bucketBytes, nullptr, GL_DYNAMIC_COPY);
    makeSsbo(m_impl->ssboIndirectCmds, initCmds.size() * sizeof(DrawElementsIndirectCommand), initCmds.data(), GL_DYNAMIC_COPY);
    DrawArraysIndirectCommand initImp{6u, 0u, 0u, 0u};
    makeSsbo(m_impl->ssboImpostorCmd,  sizeof(DrawArraysIndirectCommand), &initImp, GL_DYNAMIC_COPY);
    makeSsbo(m_impl->ssboScatterCounter, 16, nullptr, GL_DYNAMIC_COPY);

    m_impl->stats.vramGeometryBytes = pak.totalGeometryBytes();
    m_impl->stats.vramTextureBytes =
        m_impl->texMat1024.vramBytes + m_impl->texMat512.vramBytes +
        m_impl->texImp1024Alb.vramBytes + m_impl->texImp1024Nrm.vramBytes +
        m_impl->texImp512Alb.vramBytes + m_impl->texImp512Nrm.vramBytes;

    if (releaseCpuPayloads) pak.releasePayloads();
    return true;
}

bool ForestRenderer::setTerrain(const TerrainData& terrain, std::string* outError) {
    if (!m_impl->gl.loaded) {
        if (outError) *outError = "ForestRenderer not initialized";
        return false;
    }
    if (!terrain.isValid()) {
        if (outError) *outError = "Invalid TerrainData";
        return false;
    }

    m_impl->terrainData = terrain.downsampleToMaxDim(4096);
    if (m_impl->texHeight) {
        glDeleteTextures(1, &m_impl->texHeight);
        m_impl->texHeight = 0;
    }
    glGenTextures(1, &m_impl->texHeight);
    glBindTexture(GL_TEXTURE_2D, m_impl->texHeight);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F,
                 m_impl->terrainData.width, m_impl->terrainData.height,
                 0, GL_RED, GL_FLOAT, m_impl->terrainData.elevations.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    m_impl->terrainTexW = m_impl->terrainData.width;
    m_impl->terrainTexH = m_impl->terrainData.height;
    m_impl->vramTerrain = static_cast<uint64_t>(m_impl->terrainTexW) * m_impl->terrainTexH * 4u +
                          (m_impl->useProceduralTerrainTex ? 0u : 16ull * 1024 * 1024);
    m_impl->stats.vramTerrainBytes = m_impl->vramTerrain;
    return true;
}

void ForestRenderer::setOverlay(const OverlayImage& overlay) {
    if (!m_impl->gl.loaded || overlay.width <= 0 || overlay.height <= 0 || overlay.rgba.empty()) {
        clearOverlay();
        return;
    }
    glBindTexture(GL_TEXTURE_2D, m_impl->texOverlay);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, overlay.width, overlay.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, overlay.rgba.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    m_impl->overlayOpacity = std::clamp(overlay.opacity, 0.0f, 1.0f);
}

void ForestRenderer::clearOverlay() {
    m_impl->overlayOpacity = 0.0f;
}

bool ForestRenderer::setInstances(const std::vector<TreeTileHeader>& tiles,
                                  const std::vector<TreeInstance>& instances,
                                  std::string* outError) {
    if (!m_impl->gl.loaded) {
        if (outError) *outError = "ForestRenderer not initialized";
        return false;
    }
    auto& gl = m_impl->gl;

    std::vector<GpuTileHeader> gpuTiles(tiles.size());
    for (size_t i = 0; i < tiles.size(); ++i) {
        std::memcpy(gpuTiles[i].origin, tiles[i].origin, sizeof(float) * 3);
        gpuTiles[i].instanceOffset = tiles[i].instance_offset;
        std::memcpy(gpuTiles[i].extent, tiles[i].extent, sizeof(float) * 3);
        gpuTiles[i].instanceCount = tiles[i].instance_count;
    }
    m_impl->tileCount = static_cast<uint32_t>(tiles.size());
    m_impl->staticInstanceCount = static_cast<uint32_t>(instances.size());
    m_impl->stats.totalInstances = m_impl->staticInstanceCount;

    if (!m_impl->ssboTiles) gl.genBuffers(1, &m_impl->ssboTiles);
    gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, m_impl->ssboTiles);
    gl.bufferData(GL_SHADER_STORAGE_BUFFER,
                  static_cast<GLsizeiptr>(std::max<size_t>(gpuTiles.size() * sizeof(GpuTileHeader), 32)),
                  gpuTiles.empty() ? nullptr : gpuTiles.data(), GL_STATIC_DRAW);

    const uint32_t neededInstCap = m_impl->staticInstanceCount + kMaxScatterInstances;
    if (!m_impl->ssboInstances || neededInstCap > m_impl->instanceCapacity) {
        if (!m_impl->ssboInstances) gl.genBuffers(1, &m_impl->ssboInstances);
        if (!m_impl->ssboCullScratch) gl.genBuffers(1, &m_impl->ssboCullScratch);
        m_impl->instanceCapacity = neededInstCap;
        gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, m_impl->ssboInstances);
        gl.bufferData(GL_SHADER_STORAGE_BUFFER,
                      static_cast<GLsizeiptr>(static_cast<uint64_t>(neededInstCap) * sizeof(TreeInstance)),
                      nullptr, GL_DYNAMIC_DRAW);
        gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, m_impl->ssboCullScratch);
        gl.bufferData(GL_SHADER_STORAGE_BUFFER,
                      static_cast<GLsizeiptr>(static_cast<uint64_t>(neededInstCap) * sizeof(uint32_t)),
                      nullptr, GL_DYNAMIC_COPY);
    }
    if (!instances.empty()) {
        gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, m_impl->ssboInstances);
        gl.bufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                         static_cast<GLsizeiptr>(static_cast<uint64_t>(instances.size()) * sizeof(TreeInstance)),
                         instances.data());
    }

    const uint32_t neededVisGeom = std::max(kMinVisibleGeomCap, std::min(neededInstCap, 1572864u));
    const uint32_t neededVisImp  = std::max(kMinVisibleImpCap, std::min(neededInstCap, 1572864u));
    if (!m_impl->ssboVisInst || neededVisGeom > m_impl->visInstCapacity) {
        if (!m_impl->ssboVisInst) gl.genBuffers(1, &m_impl->ssboVisInst);
        m_impl->visInstCapacity = neededVisGeom;
        gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, m_impl->ssboVisInst);
        gl.bufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(static_cast<uint64_t>(neededVisGeom) * 8u), nullptr, GL_DYNAMIC_COPY);
    }
    if (!m_impl->ssboVisImp || neededVisImp > m_impl->visImpCapacity) {
        if (!m_impl->ssboVisImp) gl.genBuffers(1, &m_impl->ssboVisImp);
        m_impl->visImpCapacity = neededVisImp;
        gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, m_impl->ssboVisImp);
        gl.bufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(static_cast<uint64_t>(neededVisImp) * 8u), nullptr, GL_DYNAMIC_COPY);
    }

    m_impl->vramInstances =
        static_cast<uint64_t>(m_impl->staticInstanceCount) * sizeof(TreeInstance) +
        static_cast<uint64_t>(m_impl->instanceCapacity - m_impl->staticInstanceCount) * sizeof(TreeInstance) +
        static_cast<uint64_t>(m_impl->instanceCapacity) * sizeof(uint32_t) +
        static_cast<uint64_t>(m_impl->visInstCapacity + m_impl->visImpCapacity) * 8u;
    m_impl->stats.vramInstanceBytes = m_impl->vramInstances;
    return true;
}

void ForestRenderer::setUnderstoryGrid(const UnderstoryGridData& grid) {
    if (!m_impl->gl.loaded) return;
    if (m_impl->texUnderstoryGrid) {
        glDeleteTextures(1, &m_impl->texUnderstoryGrid);
        m_impl->texUnderstoryGrid = 0;
    }
    m_impl->understoryW = m_impl->understoryH = 0;
    if (grid.isValid()) {
        glGenTextures(1, &m_impl->texUnderstoryGrid);
        glBindTexture(GL_TEXTURE_2D, m_impl->texUnderstoryGrid);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32UI, grid.width, grid.height, 0, GL_RG_INTEGER, GL_UNSIGNED_INT, grid.cells.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        m_impl->understoryW = grid.width;
        m_impl->understoryH = grid.height;
        m_impl->understoryCellSize = grid.cellSize;
    }
    m_impl->runtimePftTable = grid.pftTable;
    m_impl->rebuildRuntimePftSsbo();
    m_impl->vramGrids = (static_cast<uint64_t>(m_impl->understoryW) * m_impl->understoryH +
                         static_cast<uint64_t>(m_impl->saplingW) * m_impl->saplingH) * 8u;
    m_impl->stats.vramGridBytes = m_impl->vramGrids;
}

void ForestRenderer::setSaplingGrid(const SaplingGridData& grid) {
    if (!m_impl->gl.loaded) return;
    if (m_impl->texSaplingGrid) {
        glDeleteTextures(1, &m_impl->texSaplingGrid);
        m_impl->texSaplingGrid = 0;
    }
    m_impl->saplingW = m_impl->saplingH = 0;
    if (grid.isValid()) {
        glGenTextures(1, &m_impl->texSaplingGrid);
        glBindTexture(GL_TEXTURE_2D, m_impl->texSaplingGrid);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RG32UI, grid.width, grid.height, 0, GL_RG_INTEGER, GL_UNSIGNED_INT, grid.cells.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        m_impl->saplingW = grid.width;
        m_impl->saplingH = grid.height;
        m_impl->saplingCellSize = grid.cellSize;
    }
    m_impl->vramGrids = (static_cast<uint64_t>(m_impl->understoryW) * m_impl->understoryH +
                         static_cast<uint64_t>(m_impl->saplingW) * m_impl->saplingH) * 8u;
    m_impl->stats.vramGridBytes = m_impl->vramGrids;
}

bool ForestRenderer::loadScene(const SceneData& scene, std::string* outError, bool applyDefaultSettings) {
    if (applyDefaultSettings) {
        m_impl->settings = scene.defaultSettings;
        m_impl->forceLod = scene.hasFixedForceLod ? scene.forceLod : -1;
    }
    if (!setTerrain(scene.terrain, outError)) return false;
    setOverlay(scene.overlay);
    setUnderstoryGrid(scene.understory);
    setSaplingGrid(scene.saplings);
    return setInstances(scene.tiles, scene.instances, outError);
}

void ForestRenderer::Impl::renderFrameInternal(const CameraState& cam,
                                               int viewportWidth,
                                               int viewportHeight,
                                               float timeSec,
                                               uint32_t targetFbo,
                                               bool syncStats,
                                               const FrameParams& fp) {
    if (!gl.loaded || viewportWidth <= 0 || viewportHeight <= 0) return;
    ensureRenderTargets(viewportWidth, viewportHeight);

    const int qCur = queryFrame;
    const int qPrev = 1 - qCur;
    auto beginT = [&](TimerPass p) { gl.beginQuery(GL_TIME_ELAPSED, timerQueries[qCur][p]); };
    auto endT   = [&]() { gl.endQuery(GL_TIME_ELAPSED); };

    const float aspect = static_cast<float>(viewportWidth) / static_cast<float>(viewportHeight);
    const glm::vec3 camPos(cam.pos[0], cam.pos[1], cam.pos[2]);
    const glm::vec3 camTgt(cam.target[0], cam.target[1], cam.target[2]);
    const glm::vec3 camUp(cam.up[0], cam.up[1], cam.up[2]);
    const glm::vec3 camFwd = glm::normalize(camTgt - camPos);
    const glm::vec3 camRight = glm::normalize(glm::cross(camFwd, camUp));
    const glm::vec3 camOrthoUp = glm::normalize(glm::cross(camRight, camFwd));

    const float ww = terrainData.worldWidth();
    const float wd = terrainData.worldDepth();
    const float terrainDiag = std::hypot(ww, wd);
    const float effectiveFar = std::max(cam.farPlane, std::max(terrainDiag * 3.0f, 80000.0f));
    float effectiveNear = cam.nearPlane;
    if (terrainData.isValid()) {
        const float sx = std::clamp(camPos.x, 0.0f, ww);
        const float sz = std::clamp(camPos.z, 0.0f, wd);
        const float agl = std::max(0.0f, camPos.y - terrainData.sampleHeight(sx, sz));
        effectiveNear = std::max(cam.nearPlane, std::min(agl * 0.015f, 4.0f));
    }

    const glm::mat4 view = glm::lookAt(camPos, camTgt, camUp);
    glm::mat4 proj = glm::perspective(glm::radians(cam.fovDeg), aspect, effectiveNear, effectiveFar);
    if (fp.jitterX != 0.0f || fp.jitterY != 0.0f) {
        proj[2][0] += (2.0f * fp.jitterX) / static_cast<float>(viewportWidth);
        proj[2][1] += (2.0f * fp.jitterY) / static_cast<float>(viewportHeight);
    }
    const glm::mat4 viewProj = proj * view;
    const glm::mat4 invProj = glm::inverse(proj);
    const glm::mat4 invViewProj = glm::inverse(viewProj);
    glm::vec4 frustum[6];
    extractFrustumPlanes(viewProj, frustum);

    const glm::vec3 sunDir = sunDirectionFromAngles(
        settings.sun_azimuth_deg + fp.sunAzOffsetDeg,
        std::clamp(settings.sun_elevation_deg + fp.sunElOffsetDeg, -5.0f, 89.5f));
    glm::mat4 csmMat[3];
    glm::vec4 csmSplits;
    updateCsmMatrices(cam, sunDir, fp.csmRangeScale, csmMat, csmSplits);

    // Bind persistent SSBOs
    if (protoCount > 0) {
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, ssboProtos);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, ssboSubmeshes);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, ssboMats);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, ssboSpecies);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, ssboPfts);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, ssboLodCount);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, ssboLodOffset);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, ssboLodCursor);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, ssboIndirectCmds);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 13, ssboImpostorCmd);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, ssboScatterCounter);
    }
    if (ssboTiles) {
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, ssboTiles);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, ssboInstances);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, ssboVisInst);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, ssboVisImp);
        gl.bindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, ssboCullScratch);
    }

    bindSharedTextures();

    // -------------------------------------------------------------------------
    // PASS 1: Clear HDR G-Buffer & Terrain Depth Pre-Pass (populates depth for Hi-Z)
    // Shaded terrain is rendered in PASS 4.5 after CSM so terrain shadows match
    // the current frame's trees and camera with zero 1-frame lag.
    // -------------------------------------------------------------------------
    gl.bindFramebuffer(GL_FRAMEBUFFER, fboHdr);
    glViewport(0, 0, viewportWidth, viewportHeight);
    const float clearCol[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const float clearNrm[4] = {0.5f, 1.0f, 0.5f, 1.0f};
    const float clearDep    = 1.0f;
    gl.clearBufferfv(GL_COLOR, 0, clearCol);
    gl.clearBufferfv(GL_COLOR, 1, clearNrm);
    gl.clearBufferfv(GL_DEPTH, 0, &clearDep);

    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);

    gl.useProgram(progShadowTerrain);
    gl.uniformMatrix4fv(gl.getUniformLocation(progShadowTerrain, "uLightViewProj"), 1, GL_FALSE, glm::value_ptr(viewProj));
    drawTerrainPatches(progShadowTerrain, frustum, true, camPos, true, fp.minTerrainPatchSize);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    // -------------------------------------------------------------------------
    // PASS 2: Build Terrain Hi-Z Depth Pyramid (conservative max-depth)
    // -------------------------------------------------------------------------
    beginT(kTimerHiZ);
    gl.activeTexture(GL_TEXTURE0 + 19);
    glBindTexture(GL_TEXTURE_2D, texHdrDepth);
    gl.bindSampler(19, samplerNearest);

    gl.useProgram(progHiZCopy);
    gl.bindImageTexture(0, texHiZ, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
    gl.uniform2i(gl.getUniformLocation(progHiZCopy, "uDstSize"), hizW, hizH);
    gl.uniform2i(gl.getUniformLocation(progHiZCopy, "uDepthSize"), viewportWidth, viewportHeight);
    gl.dispatchCompute((hizW + 15) / 16, (hizH + 15) / 16, 1);
    gl.memoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);

    gl.useProgram(progHiZBuild);
    int srcW = hizW, srcH = hizH;
    for (int m = 1; m < hizMips; ++m) {
        const int dstW = std::max(1, srcW >> 1);
        const int dstH = std::max(1, srcH >> 1);
        gl.bindImageTexture(0, texHiZ, m, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
        gl.uniform2i(gl.getUniformLocation(progHiZBuild, "uDstSize"), dstW, dstH);
        gl.uniform2i(gl.getUniformLocation(progHiZBuild, "uSrcSize"), srcW, srcH);
        gl.uniform1i(gl.getUniformLocation(progHiZBuild, "uSrcLevel"), m - 1);
        gl.dispatchCompute((dstW + 15) / 16, (dstH + 15) / 16, 1);
        gl.memoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
        srcW = dstW;
        srcH = dstH;
    }
    endT();

    // -------------------------------------------------------------------------
    // PASS 3: GPU Scatter + Frustum/Hi-Z Culling + Prefix-Sum + Compaction
    // -------------------------------------------------------------------------
    beginT(kTimerCull);
    const bool canCull = (protoCount > 0 && ssboInstances != 0);
    if (canCull) {
        const std::vector<uint32_t> zeros(static_cast<size_t>(protoCount) * 4u, 0u);
        gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, ssboLodCount);
        gl.bufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(zeros.size() * 4u), zeros.data());
        const uint32_t sZero[4] = {0u, 0u, 0u, 0u};
        gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, ssboScatterCounter);
        gl.bufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(sZero), sZero);
        gl.memoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);

        const bool runUnderstory = settings.enable_understory && texUnderstoryGrid != 0;
        const bool runSaplings   = settings.enable_saplings   && texSaplingGrid != 0;
        if (runUnderstory || runSaplings) {
            gl.useProgram(progScatterGrid);
            gl.uniform1ui(gl.getUniformLocation(progScatterGrid, "uBaseScatterIdx"), staticInstanceCount);
            gl.uniform1ui(gl.getUniformLocation(progScatterGrid, "uMaxScatterCount"), kMaxScatterInstances);
            gl.uniform2f(gl.getUniformLocation(progScatterGrid, "uWorldSize"), ww, wd);
            gl.uniform3fv(gl.getUniformLocation(progScatterGrid, "uCamPos"), 1, glm::value_ptr(camPos));
            gl.uniform1f(gl.getUniformLocation(progScatterGrid, "uScatterBoxR"), kScatterBoxRadius);
            gl.uniform1ui(gl.getUniformLocation(progScatterGrid, "uProtoCount"), protoCount);
            gl.uniform4fv(gl.getUniformLocation(progScatterGrid, "uFrustumPlanes"), 6, glm::value_ptr(frustum[0]));
            const GLint lSapTint = gl.getUniformLocation(progScatterGrid, "uSpeciesTintId");
            if (lSapTint >= 0) {
                gl.uniform1uiv(lSapTint, 64, saplingSpeciesTintIds.data());
            }

            auto dispatchGrid = [&](int mode, int gw, int gh, float cs, float maxD) {
                if (gw <= 0 || gh <= 0) return;
                const int cx0 = std::max(0, static_cast<int>(std::floor((camPos.x - maxD) / cs)));
                const int cz0 = std::max(0, static_cast<int>(std::floor((camPos.z - maxD) / cs)));
                const int cx1 = std::min(gw - 1, static_cast<int>(std::ceil((camPos.x + maxD) / cs)));
                const int cz1 = std::min(gh - 1, static_cast<int>(std::ceil((camPos.z + maxD) / cs)));
                const int ex = cx1 - cx0 + 1;
                const int ez = cz1 - cz0 + 1;
                if (ex <= 0 || ez <= 0) return;
                gl.uniform1i(gl.getUniformLocation(progScatterGrid, "uGridMode"), mode);
                gl.uniform2i(gl.getUniformLocation(progScatterGrid, "uGridOrigin"), cx0, cz0);
                gl.uniform2i(gl.getUniformLocation(progScatterGrid, "uGridExtent"), ex, ez);
                gl.uniform2i(gl.getUniformLocation(progScatterGrid, "uGridSize"), gw, gh);
                gl.uniform1f(gl.getUniformLocation(progScatterGrid, "uCellSize"), cs);
                gl.uniform1f(gl.getUniformLocation(progScatterGrid, "uMaxDist"), std::min(maxD, kScatterBoxRadius));
                gl.dispatchCompute((ex + 7) / 8, (ez + 7) / 8, 1);
            };
            if (runSaplings) {
                dispatchGrid(1, saplingW, saplingH, saplingCellSize, kSaplingDist);
            }
            if (runUnderstory) {
                dispatchGrid(0, understoryW, understoryH, understoryCellSize, maxUnderstoryRenderDist);
            }
            gl.memoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        }

        const uint32_t maxCullWork = staticInstanceCount +
            ((runUnderstory || runSaplings) ? kMaxScatterInstances : 0u);
        const uint32_t cullGroups = (maxCullWork + 255u) / 256u;

        if (cullGroups > 0) {
            gl.useProgram(progCullCount);
            gl.uniform1ui(gl.getUniformLocation(progCullCount, "uStaticCount"), staticInstanceCount);
            gl.uniform1ui(gl.getUniformLocation(progCullCount, "uTileCount"), tileCount);
            gl.uniform1ui(gl.getUniformLocation(progCullCount, "uBaseScatterIdx"), staticInstanceCount);
            gl.uniform1ui(gl.getUniformLocation(progCullCount, "uMaxScatterCount"), kMaxScatterInstances);
            gl.uniform1ui(gl.getUniformLocation(progCullCount, "uProtoCount"), protoCount);
            gl.uniformMatrix4fv(gl.getUniformLocation(progCullCount, "uViewProj"), 1, GL_FALSE, glm::value_ptr(viewProj));
            gl.uniform4fv(gl.getUniformLocation(progCullCount, "uFrustumPlanes"), 6, glm::value_ptr(frustum[0]));
            gl.uniform3fv(gl.getUniformLocation(progCullCount, "uCamPos"), 1, glm::value_ptr(camPos));
            gl.uniform1f(gl.getUniformLocation(progCullCount, "uLodBias"), settings.lod_bias);
            gl.uniform1i(gl.getUniformLocation(progCullCount, "uForceLod"), forceLod);
            gl.uniform1i(gl.getUniformLocation(progCullCount, "uEnableHiZ"), (forceLod < 0) ? 1 : 0);
            gl.uniform1i(gl.getUniformLocation(progCullCount, "uEnableTrees"), settings.enable_trees ? 1 : 0);
            gl.uniform1i(gl.getUniformLocation(progCullCount, "uEnableSaplings"), settings.enable_saplings ? 1 : 0);
            gl.uniform1i(gl.getUniformLocation(progCullCount, "uEnableDeadStanding"),
                         (settings.enable_deadwood && settings.enable_dead_standing) ? 1 : 0);
            gl.uniform1i(gl.getUniformLocation(progCullCount, "uEnableDeadLying"),
                         (settings.enable_deadwood && settings.enable_dead_lying) ? 1 : 0);
            gl.uniform1i(gl.getUniformLocation(progCullCount, "uEnableUnderstory"), settings.enable_understory ? 1 : 0);
            gl.uniform1f(gl.getUniformLocation(progCullCount, "uSeasonDay"), settings.season_day_of_yr);
            gl.uniform2i(gl.getUniformLocation(progCullCount, "uHiZSize"), hizW, hizH);
            gl.uniform1i(gl.getUniformLocation(progCullCount, "uHiZMipCount"), hizMips);
            const float projScaleY = static_cast<float>(viewportHeight) /
                                     (2.0f * std::tan(glm::radians(cam.fovDeg) * 0.5f));
            gl.uniform1f(gl.getUniformLocation(progCullCount, "uProjScaleY"), projScaleY);
            gl.uniform1f(gl.getUniformLocation(progCullCount, "uMaxTreeDist"), effectiveFar);
            bindScatterUniforms(progCullCount, camPos);
            gl.dispatchCompute(cullGroups, 1, 1);
            gl.memoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        }

        // Always run prefix-sum even when cullGroups == 0 so indirect draw commands
        // are zeroed and stale previous-frame commands can never render.
        gl.useProgram(progPrefixSum);
        gl.uniform1ui(gl.getUniformLocation(progPrefixSum, "uProtoCount"), protoCount);
        gl.uniform1ui(gl.getUniformLocation(progPrefixSum, "uSubmeshCount"), submeshCount);
        gl.uniform1ui(gl.getUniformLocation(progPrefixSum, "uMaxVisibleInstances"), visInstCapacity);
        gl.uniform1ui(gl.getUniformLocation(progPrefixSum, "uMaxVisibleImpostors"), visImpCapacity);
        gl.dispatchCompute(1, 1, 1);
        gl.memoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);

        if (cullGroups > 0) {
            gl.useProgram(progCullScatter);
            gl.uniform1ui(gl.getUniformLocation(progCullScatter, "uStaticCount"), staticInstanceCount);
            gl.uniform1ui(gl.getUniformLocation(progCullScatter, "uBaseScatterIdx"), staticInstanceCount);
            gl.uniform1ui(gl.getUniformLocation(progCullScatter, "uMaxScatterCount"), kMaxScatterInstances);
            gl.uniform1ui(gl.getUniformLocation(progCullScatter, "uMaxVisibleInstances"), visInstCapacity);
            gl.uniform1ui(gl.getUniformLocation(progCullScatter, "uMaxVisibleImpostors"), visImpCapacity);
            gl.dispatchCompute(cullGroups, 1, 1);
            gl.memoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
        }
    }
    endT();

    // -------------------------------------------------------------------------
    // PASS 4: Cascaded Shadow Maps (3 cascades)
    // -------------------------------------------------------------------------
    beginT(kTimerShadow);
    if (settings.enable_shadows && canCull) {
        gl.bindFramebuffer(GL_FRAMEBUFFER, fboCsm);
        glViewport(0, 0, csmSize, csmSize);
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        gl.bindBuffer(GL_DRAW_INDIRECT_BUFFER, ssboIndirectCmds);

        for (int c = 0; c < kCsmCascades; ++c) {
            gl.framebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, texCsm, 0, c);
            gl.clearBufferfv(GL_DEPTH, 0, &clearDep);

            gl.useProgram(progShadowTerrain);
            gl.uniformMatrix4fv(gl.getUniformLocation(progShadowTerrain, "uLightViewProj"), 1, GL_FALSE, glm::value_ptr(csmMat[c]));
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            drawTerrainPatches(progShadowTerrain, frustum, false, camPos, false, fp.minTerrainPatchSize);

            gl.useProgram(progShadowTree);
            gl.uniformMatrix4fv(gl.getUniformLocation(progShadowTree, "uLightViewProj"), 1, GL_FALSE, glm::value_ptr(csmMat[c]));
            gl.uniform1ui(gl.getUniformLocation(progShadowTree, "uStaticCount"), staticInstanceCount);
            gl.uniform1ui(gl.getUniformLocation(progShadowTree, "uTileCount"), tileCount);
            bindScatterUniforms(progShadowTree, camPos);
            gl.bindVertexArray(vaoTrees);

            if (opaqueSubmeshCount > 0) {
                gl.uniform1i(gl.getUniformLocation(progShadowTree, "uDrawIdOffset"), 0);
                gl.uniform1i(gl.getUniformLocation(progShadowTree, "uIsAlphaPass"), 0);
                gl.multiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, nullptr,
                                             static_cast<GLsizei>(opaqueSubmeshCount),
                                             sizeof(DrawElementsIndirectCommand));
            }
            if (alphaSubmeshCount > 0) {
                glDisable(GL_CULL_FACE);
                gl.uniform1i(gl.getUniformLocation(progShadowTree, "uDrawIdOffset"), static_cast<int>(opaqueSubmeshCount));
                gl.uniform1i(gl.getUniformLocation(progShadowTree, "uIsAlphaPass"), 1);
                gl.multiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT,
                                             reinterpret_cast<const void*>(static_cast<uintptr_t>(opaqueSubmeshCount) * sizeof(DrawElementsIndirectCommand)),
                                             static_cast<GLsizei>(alphaSubmeshCount),
                                             sizeof(DrawElementsIndirectCommand));
                glEnable(GL_CULL_FACE);
            }
            gl.bindVertexArray(0);
        }
    }
    endT();

    // Re-bind HDR G-Buffer for shaded terrain, geometry & impostor passes
    gl.bindFramebuffer(GL_FRAMEBUFFER, fboHdr);
    glViewport(0, 0, viewportWidth, viewportHeight);

    // -------------------------------------------------------------------------
    // PASS 4.5: Shaded Terrain (uses fresh current-frame CSM shadows & early-Z)
    // -------------------------------------------------------------------------
    beginT(kTimerTerrain);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);

    gl.useProgram(progTerrain);
    gl.uniformMatrix4fv(gl.getUniformLocation(progTerrain, "uViewProj"), 1, GL_FALSE, glm::value_ptr(viewProj));
    gl.uniform3fv(gl.getUniformLocation(progTerrain, "uCamPos"), 1, glm::value_ptr(camPos));
    gl.uniform3fv(gl.getUniformLocation(progTerrain, "uSunDir"), 1, glm::value_ptr(sunDir));
    gl.uniform2f(gl.getUniformLocation(progTerrain, "uElevRange"), terrainData.minElev, terrainData.maxElev);
    gl.uniform1f(gl.getUniformLocation(progTerrain, "uFogDensity"), settings.fog_density);
    gl.uniform1f(gl.getUniformLocation(progTerrain, "uOverlayOpacity"), overlayOpacity);
    gl.uniform1i(gl.getUniformLocation(progTerrain, "uHasUnderstory"), (texUnderstoryGrid && settings.enable_understory) ? 1 : 0);
    gl.uniform1i(gl.getUniformLocation(progTerrain, "uHasSaplings"), (texSaplingGrid && settings.enable_saplings) ? 1 : 0);
    gl.uniform1f(gl.getUniformLocation(progTerrain, "uSaplingDist"), kSaplingDist);
    const GLint lTerrainSapTint = gl.getUniformLocation(progTerrain, "uSpeciesTintId");
    if (lTerrainSapTint >= 0) {
        gl.uniform1uiv(lTerrainSapTint, 64, saplingSpeciesTintIds.data());
    }
    gl.uniform1i(gl.getUniformLocation(progTerrain, "uUseProceduralTex"), useProceduralTerrainTex ? 1 : 0);
    gl.uniform1f(gl.getUniformLocation(progTerrain, "uSeasonDay"), settings.season_day_of_yr);
    bindCsmUniforms(progTerrain, csmMat, csmSplits);
    bindLightingUniforms(progTerrain, true);
    bindTintUniforms(progTerrain);

    gl.activeTexture(GL_TEXTURE0 + 12); glBindTexture(GL_TEXTURE_2D, texGrass);      gl.bindSampler(12, samplerRepeatAniso);
    gl.activeTexture(GL_TEXTURE0 + 13); glBindTexture(GL_TEXTURE_2D, texGrassDry);   gl.bindSampler(13, samplerRepeatAniso);
    gl.activeTexture(GL_TEXTURE0 + 14); glBindTexture(GL_TEXTURE_2D, texRock);       gl.bindSampler(14, samplerRepeatAniso);
    gl.activeTexture(GL_TEXTURE0 + 15); glBindTexture(GL_TEXTURE_2D, texRockNormal); gl.bindSampler(15, samplerRepeatAniso);
    gl.activeTexture(GL_TEXTURE0 + 16); glBindTexture(GL_TEXTURE_2D, texOverlay);    gl.bindSampler(16, samplerClampLinear);

    stats.terrainPatches = drawTerrainPatches(progTerrain, frustum, true, camPos, true, fp.minTerrainPatchSize);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    endT();

    // -------------------------------------------------------------------------
    // PASS 5: LOD 0-2 Tree / Deadwood / Sapling / Understory (2 MDI calls)
    // -------------------------------------------------------------------------
    beginT(kTimerTreeGeom);
    if (canCull) {
        gl.useProgram(progTreeGeom);
        gl.uniformMatrix4fv(gl.getUniformLocation(progTreeGeom, "uViewProj"), 1, GL_FALSE, glm::value_ptr(viewProj));
        gl.uniform2f(gl.getUniformLocation(progTreeGeom, "uWorldSize"), ww, wd);
        gl.uniform1ui(gl.getUniformLocation(progTreeGeom, "uStaticCount"), staticInstanceCount);
        gl.uniform1ui(gl.getUniformLocation(progTreeGeom, "uTileCount"), tileCount);
        gl.uniform3fv(gl.getUniformLocation(progTreeGeom, "uCamPos"), 1, glm::value_ptr(camPos));
        gl.uniform3fv(gl.getUniformLocation(progTreeGeom, "uSunDir"), 1, glm::value_ptr(sunDir));
        gl.uniform1f(gl.getUniformLocation(progTreeGeom, "uTimeSec"), timeSec);
        gl.uniform1f(gl.getUniformLocation(progTreeGeom, "uWindStrength"), settings.wind_strength);
        gl.uniform1f(gl.getUniformLocation(progTreeGeom, "uSeasonDay"), settings.season_day_of_yr);
        bindScatterUniforms(progTreeGeom, camPos);
        bindCsmUniforms(progTreeGeom, csmMat, csmSplits);
        bindLightingUniforms(progTreeGeom, true);
        bindTintUniforms(progTreeGeom);

        gl.bindVertexArray(vaoTrees);
        gl.bindBuffer(GL_DRAW_INDIRECT_BUFFER, ssboIndirectCmds);

        if (opaqueSubmeshCount > 0) {
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            gl.uniform1i(gl.getUniformLocation(progTreeGeom, "uDrawIdOffset"), 0);
            gl.uniform1i(gl.getUniformLocation(progTreeGeom, "uIsAlphaPass"), 0);
            gl.multiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, nullptr,
                                         static_cast<GLsizei>(opaqueSubmeshCount),
                                         sizeof(DrawElementsIndirectCommand));
        }
        if (alphaSubmeshCount > 0) {
            glDisable(GL_CULL_FACE);
            gl.uniform1i(gl.getUniformLocation(progTreeGeom, "uDrawIdOffset"), static_cast<int>(opaqueSubmeshCount));
            gl.uniform1i(gl.getUniformLocation(progTreeGeom, "uIsAlphaPass"), 1);
            gl.multiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT,
                                         reinterpret_cast<const void*>(static_cast<uintptr_t>(opaqueSubmeshCount) * sizeof(DrawElementsIndirectCommand)),
                                         static_cast<GLsizei>(alphaSubmeshCount),
                                         sizeof(DrawElementsIndirectCommand));
            glEnable(GL_CULL_FACE);
        }
        gl.bindVertexArray(0);
    }
    endT();

    // -------------------------------------------------------------------------
    // PASS 6: LOD 3 Octahedral Impostor Pass (1 indirect instanced draw)
    // -------------------------------------------------------------------------
    beginT(kTimerImpostor);
    if (canCull) {
        glDisable(GL_CULL_FACE);
        gl.useProgram(progImpostor);
        gl.uniformMatrix4fv(gl.getUniformLocation(progImpostor, "uViewProj"), 1, GL_FALSE, glm::value_ptr(viewProj));
        gl.uniform3fv(gl.getUniformLocation(progImpostor, "uCamPos"), 1, glm::value_ptr(camPos));
        gl.uniform3fv(gl.getUniformLocation(progImpostor, "uCamRight"), 1, glm::value_ptr(camRight));
        gl.uniform3fv(gl.getUniformLocation(progImpostor, "uCamUp"), 1, glm::value_ptr(camOrthoUp));
        gl.uniform3fv(gl.getUniformLocation(progImpostor, "uSunDir"), 1, glm::value_ptr(sunDir));
        gl.uniform1f(gl.getUniformLocation(progImpostor, "uSeasonDay"), settings.season_day_of_yr);
        gl.uniform1ui(gl.getUniformLocation(progImpostor, "uStaticCount"), staticInstanceCount);
        gl.uniform1ui(gl.getUniformLocation(progImpostor, "uTileCount"), tileCount);
        bindScatterUniforms(progImpostor, camPos);
        bindCsmUniforms(progImpostor, csmMat, csmSplits);
        bindLightingUniforms(progImpostor, true);
        bindTintUniforms(progImpostor);

        gl.bindVertexArray(vaoEmpty);
        gl.bindBuffer(GL_DRAW_INDIRECT_BUFFER, ssboImpostorCmd);
        gl.drawArraysIndirect(GL_TRIANGLES, nullptr);
        gl.bindVertexArray(0);
    }
    endT();

    // -------------------------------------------------------------------------
    // PASS 7: Half-Res SSAO + Bilateral Blur
    // -------------------------------------------------------------------------
    beginT(kTimerSsao);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);

    if (settings.enable_ssao) {
        gl.activeTexture(GL_TEXTURE0 + 18); glBindTexture(GL_TEXTURE_2D, texGBufNormal); gl.bindSampler(18, samplerNearest);
        gl.activeTexture(GL_TEXTURE0 + 19); glBindTexture(GL_TEXTURE_2D, texHdrDepth);   gl.bindSampler(19, samplerNearest);

        gl.bindFramebuffer(GL_FRAMEBUFFER, fboSsao);
        glViewport(0, 0, ssaoW, ssaoH);
        gl.useProgram(progSsao);
        gl.uniformMatrix4fv(gl.getUniformLocation(progSsao, "uInvProj"), 1, GL_FALSE, glm::value_ptr(invProj));
        gl.uniformMatrix4fv(gl.getUniformLocation(progSsao, "uProj"), 1, GL_FALSE, glm::value_ptr(proj));
        gl.uniformMatrix4fv(gl.getUniformLocation(progSsao, "uView"), 1, GL_FALSE, glm::value_ptr(view));
        gl.uniform1f(gl.getUniformLocation(progSsao, "uRadius"), 2.2f);
        gl.uniform1f(gl.getUniformLocation(progSsao, "uFrameSeed"), fp.frameSeed);
        gl.bindVertexArray(vaoEmpty);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        gl.useProgram(progSsaoBlur);
        gl.bindFramebuffer(GL_FRAMEBUFFER, fboSsaoBlur);
        gl.activeTexture(GL_TEXTURE0 + 20); glBindTexture(GL_TEXTURE_2D, texSsao); gl.bindSampler(20, samplerClampLinear);
        gl.uniform2f(gl.getUniformLocation(progSsaoBlur, "uTexelDir"), 1.0f / ssaoW, 0.0f);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        gl.bindFramebuffer(GL_FRAMEBUFFER, fboSsao);
        gl.activeTexture(GL_TEXTURE0 + 20); glBindTexture(GL_TEXTURE_2D, texSsaoBlur); gl.bindSampler(20, samplerClampLinear);
        gl.uniform2f(gl.getUniformLocation(progSsaoBlur, "uTexelDir"), 0.0f, 1.0f / ssaoH);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        gl.bindVertexArray(0);
    }
    endT();

    // -------------------------------------------------------------------------
    // PASS 8: Procedural Sky + Aerial Fog + SSAO + ACES Tonemapping -> targetFbo
    // -------------------------------------------------------------------------
    beginT(kTimerSkyPost);
    gl.bindFramebuffer(GL_FRAMEBUFFER, targetFbo);
    glViewport(0, 0, viewportWidth, viewportHeight);
    gl.activeTexture(GL_TEXTURE0 + 17); glBindTexture(GL_TEXTURE_2D, texHdrColor); gl.bindSampler(17, samplerClampLinear);
    gl.activeTexture(GL_TEXTURE0 + 19); glBindTexture(GL_TEXTURE_2D, texHdrDepth); gl.bindSampler(19, samplerNearest);
    gl.activeTexture(GL_TEXTURE0 + 20); glBindTexture(GL_TEXTURE_2D, texSsao);     gl.bindSampler(20, samplerClampLinear);

    gl.useProgram(progComposite);
    gl.uniformMatrix4fv(gl.getUniformLocation(progComposite, "uInvViewProj"), 1, GL_FALSE, glm::value_ptr(invViewProj));
    gl.uniform3fv(gl.getUniformLocation(progComposite, "uCamPos"), 1, glm::value_ptr(camPos));
    gl.uniform3fv(gl.getUniformLocation(progComposite, "uSunDir"), 1, glm::value_ptr(sunDir));
    gl.uniform1f(gl.getUniformLocation(progComposite, "uFogDensity"), settings.fog_density);
    gl.uniform1f(gl.getUniformLocation(progComposite, "uExposure"), settings.exposure);
    gl.uniform1f(gl.getUniformLocation(progComposite, "uContrast"), settings.contrast);
    gl.uniform1f(gl.getUniformLocation(progComposite, "uSaturation"), settings.saturation);
    gl.uniform1f(gl.getUniformLocation(progComposite, "uSsaoStrength"), settings.ssao_strength);
    gl.uniform1f(gl.getUniformLocation(progComposite, "uSkyTurbidity"), settings.sky_turbidity);
    gl.uniform1f(gl.getUniformLocation(progComposite, "uFogHeightFalloff"), settings.fog_height_falloff);
    gl.uniform1i(gl.getUniformLocation(progComposite, "uSsaoEnabled"), settings.enable_ssao ? 1 : 0);
    gl.uniform1i(gl.getUniformLocation(progComposite, "uOutputLinearHdr"), fp.outputLinearHdr ? 1 : 0);
    if (fp.outputLinearHdr) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
    }
    gl.bindVertexArray(vaoEmpty);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    gl.bindVertexArray(0);
    if (fp.outputLinearHdr) {
        glDisable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
    endT();

    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);

    // -------------------------------------------------------------------------
    // GPU Timer & Visibility Readback
    // -------------------------------------------------------------------------
    auto readTimers = [&](int slot) {
        float ms[kTimerCount]{};
        float sum = 0.0f;
        for (int p = 0; p < kTimerCount; ++p) {
            GLuint64 ns = 0;
            gl.getQueryObjectui64v(timerQueries[slot][p], GL_QUERY_RESULT, &ns);
            ms[p] = static_cast<float>(static_cast<double>(ns) * 1e-6);
            sum += ms[p];
        }
        stats.terrainMs  = ms[kTimerTerrain];
        stats.hizMs      = ms[kTimerHiZ];
        stats.cullMs     = ms[kTimerCull];
        stats.shadowMs   = ms[kTimerShadow];
        stats.treeGeomMs = ms[kTimerTreeGeom];
        stats.impostorMs = ms[kTimerImpostor];
        stats.ssaoMs     = ms[kTimerSsao];
        stats.skyPostMs  = ms[kTimerSkyPost];
        stats.totalGpuMs = sum;
    };

    if (syncStats) {
        glFinish();
        readTimers(qCur);
        if (canCull) {
            std::vector<uint32_t> counts(static_cast<size_t>(protoCount) * 4u, 0u);
            gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, ssboLodCount);
            gl.getBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(counts.size() * 4u), counts.data());
            uint32_t visLod[4] = {0, 0, 0, 0};
            for (uint32_t p = 0; p < protoCount; ++p) {
                for (int l = 0; l < 4; ++l) visLod[l] += counts[p * 4u + l];
            }
            for (int l = 0; l < 4; ++l) stats.visibleLod[l] = visLod[l];
            stats.visibleTotal = visLod[0] + visLod[1] + visLod[2] + visLod[3];

            uint32_t sCount = 0;
            gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, ssboScatterCounter);
            gl.getBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(uint32_t), &sCount);
            stats.scatteredInstances = std::min(sCount, kMaxScatterInstances);
        }
    } else if (queryPrimed) {
        GLint avail = 0;
        gl.getQueryObjectiv(timerQueries[qPrev][kTimerSkyPost], GL_QUERY_RESULT_AVAILABLE, &avail);
        if (avail) readTimers(qPrev);
    }

    stats.vramTotalBytes =
        stats.vramGeometryBytes + stats.vramTextureBytes +
        stats.vramInstanceBytes + stats.vramTerrainBytes +
        stats.vramGridBytes + vramRenderTargets;
    stats.vramRenderTargetBytes = vramRenderTargets;

    queryFrame = qPrev;
    queryPrimed = true;
}

void ForestRenderer::renderFrame(const CameraState& cam,
                                 int viewportWidth,
                                 int viewportHeight,
                                 float timeSec,
                                 uint32_t targetFbo,
                                 bool syncStats) {
    FrameParams fp{};
    m_impl->renderFrameInternal(cam, viewportWidth, viewportHeight, timeSec, targetFbo, syncStats, fp);
    if (m_impl->gl.loaded) {
        auto& gl = m_impl->gl;
        gl.useProgram(0);
        gl.bindVertexArray(0);
        gl.bindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
        gl.bindBuffer(GL_ARRAY_BUFFER, 0);
        gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        gl.activeTexture(GL_TEXTURE0);
        gl.bindSampler(0, 0);
    }
}

bool ForestRenderer::renderSingleFrameRgba(const CameraState& cam,
                                           int width,
                                           int height,
                                           std::vector<uint8_t>& outRgbaBottomUp,
                                           float timeSec,
                                           std::string* outError) {
    if (!m_impl->gl.loaded) {
        if (outError) *outError = "ForestRenderer not initialized";
        return false;
    }
    if (width <= 0 || height <= 0) {
        if (outError) *outError = "Invalid capture dimensions";
        return false;
    }

    auto& gl = m_impl->gl;
    GLint prevFbo = 0;
    GLint prevViewport[4] = {0, 0, width, height};
    GLint prevActiveTex = GL_TEXTURE0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);

    if (m_impl->fboCapture == 0 || m_impl->captureW != width || m_impl->captureH != height) {
        if (m_impl->fboCapture) { gl.deleteFramebuffers(1, &m_impl->fboCapture); m_impl->fboCapture = 0; }
        if (m_impl->texCapture) { glDeleteTextures(1, &m_impl->texCapture); m_impl->texCapture = 0; }
        m_impl->captureW = width;
        m_impl->captureH = height;

        glGenTextures(1, &m_impl->texCapture);
        glBindTexture(GL_TEXTURE_2D, m_impl->texCapture);
        gl.texStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
        gl.genFramebuffers(1, &m_impl->fboCapture);
        gl.bindFramebuffer(GL_FRAMEBUFFER, m_impl->fboCapture);
        gl.framebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_impl->texCapture, 0);
        if (gl.checkFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            gl.deleteFramebuffers(1, &m_impl->fboCapture); m_impl->fboCapture = 0;
            glDeleteTextures(1, &m_impl->texCapture); m_impl->texCapture = 0;
            m_impl->captureW = m_impl->captureH = 0;
            gl.bindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
            glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
            if (outError) *outError = "Failed to create offscreen capture FBO";
            return false;
        }
    }

    FrameParams fp{};
    m_impl->renderFrameInternal(cam, width, height, timeSec, m_impl->fboCapture, false, fp);

    gl.bindFramebuffer(GL_FRAMEBUFFER, m_impl->fboCapture);
    outRgbaBottomUp.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, outRgbaBottomUp.data());

    gl.useProgram(0);
    gl.bindVertexArray(0);
    gl.bindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
    gl.activeTexture(GL_TEXTURE0);
    gl.bindSampler(0, 0);
    gl.activeTexture(static_cast<GLenum>(prevActiveTex));
    gl.bindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    return true;
}

bool ForestRenderer::renderHighQualityStill(const CameraState& cam,
                                            int width,
                                            int height,
                                            const HighQualityStillOptions& opts,
                                            std::vector<uint8_t>& outRgbaTopDown,
                                            float timeSec,
                                            std::string* outError,
                                            std::function<bool(int, int)> progressCb) {
    if (!m_impl->gl.loaded) {
        if (outError) *outError = "ForestRenderer not initialized";
        return false;
    }
    if (width <= 0 || height <= 0) {
        if (outError) *outError = "Invalid still render dimensions";
        return false;
    }

    auto& gl = m_impl->gl;
    GLint prevFbo = 0;
    GLint prevViewport[4] = {0, 0, width, height};
    GLint prevActiveTex = GL_TEXTURE0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);
    const GLboolean prevBlend = glIsEnabled(GL_BLEND);

    const int samples = std::clamp(opts.samples, 1, 64);
    const int savedCsmSize = m_impl->csmSize;
    const float savedLodBias = m_impl->settings.lod_bias;
    const int savedForceLod = m_impl->forceLod;

    auto restoreGlState = [&]() {
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (prevBlend) glEnable(GL_BLEND);
        else glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
        glEnable(GL_DEPTH_TEST);
        gl.useProgram(0);
        gl.bindVertexArray(0);
        gl.bindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
        gl.activeTexture(GL_TEXTURE0);
        gl.bindSampler(0, 0);
        gl.activeTexture(static_cast<GLenum>(prevActiveTex));
        gl.bindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
        glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    };

    // Upgrade CSM resolution temporarily for crisp contact & ridge shadows.
    // On very large landscapes (>400k static trees), cap LOD multiplier to avoid GPU TDR hangs.
    const int targetCsm = std::clamp(opts.shadowMapSize, 1024, 4096);
    m_impl->ensureCsmTarget(targetCsm);
    const float effectiveLodMult = (m_impl->staticInstanceCount > 400000u)
        ? std::min(opts.lodBiasMultiplier, 1.8f)
        : opts.lodBiasMultiplier;
    m_impl->settings.lod_bias = std::max(0.25f, savedLodBias * std::max(1.0f, effectiveLodMult));

    // Allocate float32 linear HDR accumulation FBO + RGBA8 output FBO
    GLuint fboAccum = 0, texAccum = 0;
    glGenTextures(1, &texAccum);
    glBindTexture(GL_TEXTURE_2D, texAccum);
    gl.texStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, width, height);
    gl.genFramebuffers(1, &fboAccum);
    gl.bindFramebuffer(GL_FRAMEBUFFER, fboAccum);
    gl.framebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texAccum, 0);

    GLuint fboOut = 0, texOut = 0;
    glGenTextures(1, &texOut);
    glBindTexture(GL_TEXTURE_2D, texOut);
    gl.texStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
    gl.genFramebuffers(1, &fboOut);
    gl.bindFramebuffer(GL_FRAMEBUFFER, fboOut);
    gl.framebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texOut, 0);

    if (gl.checkFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        gl.deleteFramebuffers(1, &fboAccum);
        gl.deleteFramebuffers(1, &fboOut);
        glDeleteTextures(1, &texAccum);
        glDeleteTextures(1, &texOut);
        m_impl->settings.lod_bias = savedLodBias;
        m_impl->forceLod = savedForceLod;
        m_impl->ensureCsmTarget(savedCsmSize);
        restoreGlState();
        if (outError) *outError = "Failed to create HQ still accumulation FBOs";
        return false;
    }

    gl.bindFramebuffer(GL_FRAMEBUFFER, fboAccum);
    glViewport(0, 0, width, height);
    const float zeroCol[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    gl.clearBufferfv(GL_COLOR, 0, zeroCol);

    const float elRad = glm::radians(std::clamp(m_impl->settings.sun_elevation_deg, -80.0f, 80.0f));
    const float azScale = 1.0f / std::max(std::cos(elRad), 0.25f);
    constexpr float kGoldenAngle = 2.39996323f;

    bool cancelled = false;
    for (int s = 0; s < samples; ++s) {
        FrameParams fp{};
        if (samples > 1) {
            fp.jitterX = haltonSeq(s + 1, 2) - 0.5f;
            fp.jitterY = haltonSeq(s + 1, 3) - 0.5f;
            const float r = std::sqrt((static_cast<float>(s) + 0.5f) / static_cast<float>(samples)) * opts.sunDiscRadiusDeg;
            const float theta = static_cast<float>(s) * kGoldenAngle;
            fp.sunAzOffsetDeg = r * std::cos(theta) * azScale;
            fp.sunElOffsetDeg = r * std::sin(theta);
            fp.frameSeed = static_cast<float>(s) / static_cast<float>(samples);
        }
        fp.csmRangeScale = 2.0f;
        fp.minTerrainPatchSize = 32.0f;
        fp.outputLinearHdr = true;
        m_impl->renderFrameInternal(cam, width, height, timeSec, fboAccum, false, fp);
        // Flush per sample so slow alpine frames never trigger GPU TDR hangcheck resets.
        glFinish();
        if (progressCb && !progressCb(s + 1, samples)) {
            cancelled = true;
            break;
        }
    }

    if (cancelled) {
        gl.deleteFramebuffers(1, &fboAccum);
        gl.deleteFramebuffers(1, &fboOut);
        glDeleteTextures(1, &texAccum);
        glDeleteTextures(1, &texOut);
        m_impl->settings.lod_bias = savedLodBias;
        m_impl->forceLod = savedForceLod;
        m_impl->ensureCsmTarget(savedCsmSize);
        restoreGlState();
        if (outError) *outError = "Cancelled";
        return false;
    }

    // Tone-map accumulated linear HDR buffer into RGBA8
    gl.bindFramebuffer(GL_FRAMEBUFFER, fboOut);
    glViewport(0, 0, width, height);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    gl.activeTexture(GL_TEXTURE0 + 17);
    glBindTexture(GL_TEXTURE_2D, texAccum);
    gl.bindSampler(17, m_impl->samplerClampLinear);
    gl.useProgram(m_impl->progToneMapAccum);
    gl.uniform1f(gl.getUniformLocation(m_impl->progToneMapAccum, "uSampleCount"), static_cast<float>(samples));
    gl.uniform1f(gl.getUniformLocation(m_impl->progToneMapAccum, "uExposure"), m_impl->settings.exposure);
    gl.uniform1f(gl.getUniformLocation(m_impl->progToneMapAccum, "uContrast"), m_impl->settings.contrast);
    gl.uniform1f(gl.getUniformLocation(m_impl->progToneMapAccum, "uSaturation"), m_impl->settings.saturation);
    gl.bindVertexArray(m_impl->vaoEmpty);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    gl.bindVertexArray(0);

    // Readback & vertical flip to top-down RGBA8
    std::vector<uint8_t> bottomUp(static_cast<size_t>(width) * height * 4u);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, bottomUp.data());

    outRgbaTopDown.resize(bottomUp.size());
    const size_t rowBytes = static_cast<size_t>(width) * 4u;
    for (int y = 0; y < height; ++y) {
        std::memcpy(outRgbaTopDown.data() + static_cast<size_t>(y) * rowBytes,
                    bottomUp.data() + static_cast<size_t>(height - 1 - y) * rowBytes,
                    rowBytes);
    }

    // Cleanup temporary buffers & restore real-time state + caller's Qt FBO/blend state
    gl.deleteFramebuffers(1, &fboAccum);
    gl.deleteFramebuffers(1, &fboOut);
    glDeleteTextures(1, &texAccum);
    glDeleteTextures(1, &texOut);

    m_impl->settings.lod_bias = savedLodBias;
    m_impl->forceLod = savedForceLod;
    m_impl->ensureCsmTarget(savedCsmSize);
    restoreGlState();
    return true;
}

bool ForestRenderer::saveHighQualityStillPng(const CameraState& cam,
                                             int width,
                                             int height,
                                             const HighQualityStillOptions& opts,
                                             const std::string& pngPath,
                                             float timeSec,
                                             std::string* outError,
                                             std::function<bool(int, int)> progressCb) {
    std::vector<uint8_t> rgba;
    if (!renderHighQualityStill(cam, width, height, opts, rgba, timeSec, outError, std::move(progressCb))) {
        return false;
    }
    QImage img(rgba.data(), width, height, width * 4, QImage::Format_RGBA8888);
    if (!img.save(QString::fromStdString(pngPath), "PNG")) {
        if (outError) *outError = "Failed to save PNG to " + pngPath;
        return false;
    }
    return true;
}

// =============================================================================
// Catmull-Rom Spline Camera Path Evaluation
// =============================================================================

CameraState evaluateCameraSpline(const std::vector<CameraKeyframe>& kf, float tSec) {
    CameraState out{};
    if (kf.empty()) return out;
    if (kf.size() == 1 || tSec <= kf.front().time_sec) {
        std::memcpy(out.pos, kf.front().pos, sizeof(out.pos));
        std::memcpy(out.target, kf.front().target, sizeof(out.target));
        out.fovDeg = kf.front().fov_deg;
        return out;
    }
    if (tSec >= kf.back().time_sec) {
        std::memcpy(out.pos, kf.back().pos, sizeof(out.pos));
        std::memcpy(out.target, kf.back().target, sizeof(out.target));
        out.fovDeg = kf.back().fov_deg;
        return out;
    }

    size_t i1 = 0;
    for (size_t i = 0; i + 1 < kf.size(); ++i) {
        if (tSec >= kf[i].time_sec && tSec <= kf[i + 1].time_sec) {
            i1 = i;
            break;
        }
    }
    const size_t i0 = (i1 > 0) ? (i1 - 1) : 0;
    const size_t i2 = i1 + 1;
    const size_t i3 = std::min(i1 + 2, kf.size() - 1);
    const float dt = std::max(kf[i2].time_sec - kf[i1].time_sec, 1e-5f);
    const float u = std::clamp((tSec - kf[i1].time_sec) / dt, 0.0f, 1.0f);
    const float u2 = u * u;
    const float u3 = u2 * u;

    auto catmull = [&](float p0, float p1, float p2, float p3) {
        return 0.5f * ((2.0f * p1) +
                       (-p0 + p2) * u +
                       (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * u2 +
                       (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * u3);
    };

    for (int k = 0; k < 3; ++k) {
        out.pos[k] = catmull(kf[i0].pos[k], kf[i1].pos[k], kf[i2].pos[k], kf[i3].pos[k]);
        out.target[k] = catmull(kf[i0].target[k], kf[i1].target[k], kf[i2].target[k], kf[i3].target[k]);
    }
    out.fovDeg = catmull(kf[i0].fov_deg, kf[i1].fov_deg, kf[i2].fov_deg, kf[i3].fov_deg);
    return out;
}

}  // namespace forest3d
