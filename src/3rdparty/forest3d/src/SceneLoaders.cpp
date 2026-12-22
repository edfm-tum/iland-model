#include "forest3d/SceneData.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <unordered_map>

namespace forest3d {

namespace {

bool setErr(std::string* outError, const std::string& msg) {
    if (outError) *outError = msg;
    return false;
}

std::string lowerExt(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) return {};
    std::string ext = path.substr(dot);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

void copyCode4(char dst[8], const char* src, size_t maxLen) {
    std::memset(dst, 0, 8);
    size_t n = 0;
    while (n < maxLen && n < 7 && src[n] != '\0' && !std::isspace(static_cast<unsigned char>(src[n]))) {
        dst[n] = static_cast<char>(std::tolower(static_cast<unsigned char>(src[n])));
        ++n;
    }
}

uint32_t hashU32(uint32_t x) noexcept {
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

#pragma pack(push, 1)
struct EcoVizCohortA {
    int32_t treeid;
    char    code[4];
    int32_t x;
    int32_t y;
    float   height;
    float   radius;
    float   dbh;
    int32_t dummy;
};
static_assert(sizeof(EcoVizCohortA) == 32, "EcoVizCohortA must be 32 bytes");

struct EcoVizCohortB {
    int32_t xs;
    int32_t ys;
    char    code[4];
    float   dbh;
    float   height;
    float   nplants;
};
static_assert(sizeof(EcoVizCohortB) == 24, "EcoVizCohortB must be 24 bytes");
#pragma pack(pop)

}  // namespace

// =============================================================================
// TerrainData helpers
// =============================================================================

void TerrainData::recomputeBounds() {
    if (elevations.empty()) {
        minElev = maxElev = 0.0f;
        return;
    }
    float mn = std::numeric_limits<float>::max();
    float mx = -std::numeric_limits<float>::max();
    for (float h : elevations) {
        if (std::isfinite(h)) {
            if (h < mn) mn = h;
            if (h > mx) mx = h;
        }
    }
    minElev = (mn <= mx) ? mn : 0.0f;
    maxElev = (mn <= mx) ? mx : 0.0f;
}

float TerrainData::sampleHeight(float wx, float wz) const noexcept {
    if (!isValid() || cellSize <= 0.0f) return 0.0f;
    const float fx = std::clamp(wx / cellSize, 0.0f, static_cast<float>(width - 1));
    const float fz = std::clamp(wz / cellSize, 0.0f, static_cast<float>(height - 1));
    const int x0 = std::min(static_cast<int>(fx), width - 2);
    const int z0 = std::min(static_cast<int>(fz), height - 2);
    const float tx = fx - static_cast<float>(x0);
    const float tz = fz - static_cast<float>(z0);

    const float h00 = elevations[static_cast<size_t>(z0) * width + x0];
    const float h10 = elevations[static_cast<size_t>(z0) * width + (x0 + 1)];
    const float h01 = elevations[static_cast<size_t>(z0 + 1) * width + x0];
    const float h11 = elevations[static_cast<size_t>(z0 + 1) * width + (x0 + 1)];

    const float hx0 = h00 + (h10 - h00) * tx;
    const float hx1 = h01 + (h11 - h01) * tx;
    return hx0 + (hx1 - hx0) * tz;
}

void TerrainData::sampleNormal(float wx, float wz, float& nx, float& ny, float& nz) const noexcept {
    const float e = std::max(cellSize, 0.5f);
    const float hL = sampleHeight(wx - e, wz);
    const float hR = sampleHeight(wx + e, wz);
    const float hD = sampleHeight(wx, wz - e);
    const float hU = sampleHeight(wx, wz + e);

    const float dx = hL - hR;
    const float dy = 2.0f * e;
    const float dz = hD - hU;
    const float invLen = 1.0f / std::sqrt(dx * dx + dy * dy + dz * dz + 1e-12f);
    nx = dx * invLen;
    ny = dy * invLen;
    nz = dz * invLen;
}

TerrainData TerrainData::downsampleToMaxDim(int maxDim) const {
    if (!isValid() || (width <= maxDim && height <= maxDim)) {
        return *this;
    }
    const float scale = static_cast<float>(maxDim) / static_cast<float>(std::max(width, height));
    TerrainData out;
    out.width = std::max(2, static_cast<int>(std::lround(width * scale)));
    out.height = std::max(2, static_cast<int>(std::lround(height * scale)));
    out.cellSize = worldWidth() / static_cast<float>(out.width - 1);
    out.originX = originX;
    out.originY = originY;
    out.elevations.resize(static_cast<size_t>(out.width) * out.height);

    const float ww = worldWidth();
    const float wd = worldDepth();
    for (int rz = 0; rz < out.height; ++rz) {
        const float wz = (static_cast<float>(rz) / static_cast<float>(out.height - 1)) * wd;
        for (int rx = 0; rx < out.width; ++rx) {
            const float wx = (static_cast<float>(rx) / static_cast<float>(out.width - 1)) * ww;
            out.elevations[static_cast<size_t>(rz) * out.width + rx] = sampleHeight(wx, wz);
        }
    }
    out.recomputeBounds();
    return out;
}

// =============================================================================
// .elv / .elvb Loaders
// =============================================================================

bool loadElv(const std::string& path, TerrainData& outTerrain, std::string* outError) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return setErr(outError, "Cannot open .elv file: " + path);

    int ncols = 0, nrows = 0;
    float step = 1.0f;
    double offx = 0.0, offy = 0.0;
    if (!(ifs >> ncols >> nrows >> step >> offx >> offy)) {
        return setErr(outError, "Invalid .elv header: " + path);
    }
    if (ncols < 2 || nrows < 2 || step <= 0.0f) {
        return setErr(outError, "Invalid .elv dimensions/cellsize");
    }

    outTerrain = TerrainData{};
    outTerrain.width = ncols;
    outTerrain.height = nrows;
    outTerrain.cellSize = step;
    outTerrain.originX = static_cast<int64_t>(std::llround(offx));
    outTerrain.originY = static_cast<int64_t>(std::llround(offy));
    outTerrain.elevations.resize(static_cast<size_t>(ncols) * nrows);

    for (size_t i = 0; i < outTerrain.elevations.size(); ++i) {
        if (!(ifs >> outTerrain.elevations[i])) {
            return setErr(outError, "Unexpected EOF reading .elv elevations");
        }
    }
    outTerrain.recomputeBounds();
    return true;
}

bool loadElvBinary(const std::string& path, TerrainData& outTerrain, std::string* outError) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return setErr(outError, "Cannot open .elvb file: " + path);
    const auto fileSize = static_cast<uint64_t>(ifs.tellg());
    if (fileSize < 20) return setErr(outError, ".elvb file too small: " + path);
    ifs.seekg(0, std::ios::beg);

    int32_t dx = 0, dy = 0;
    float step = 1.0f;
    ifs.read(reinterpret_cast<char*>(&dx), 4);
    ifs.read(reinterpret_cast<char*>(&dy), 4);
    ifs.read(reinterpret_cast<char*>(&step), 4);
    if (!ifs || dx < 2 || dy < 2 || step <= 0.0f) {
        return setErr(outError, "Invalid .elvb header values");
    }

    const uint64_t dataBytes = static_cast<uint64_t>(dx) * static_cast<uint64_t>(dy) * sizeof(float);
    int64_t locx = 0, locy = 0;
    if (fileSize == 28ull + dataBytes) {
        // Linux 64-bit `long` header (sizeof(long) == 8)
        ifs.read(reinterpret_cast<char*>(&locx), 8);
        ifs.read(reinterpret_cast<char*>(&locy), 8);
    } else if (fileSize == 20ull + dataBytes) {
        // Windows 32-bit `long` header (sizeof(long) == 4)
        int32_t lx32 = 0, ly32 = 0;
        ifs.read(reinterpret_cast<char*>(&lx32), 4);
        ifs.read(reinterpret_cast<char*>(&ly32), 4);
        locx = lx32;
        locy = ly32;
    } else {
        return setErr(outError, ".elvb file size does not match header dimensions");
    }

    // In EcoViz Terrain::loadElvBinary: outer loop x in [0..dx), inner loop y in [0..dy).
    // Row = x (height = dx, Z axis), Col = y (width = dy, X axis).
    outTerrain = TerrainData{};
    outTerrain.width = dy;
    outTerrain.height = dx;
    outTerrain.cellSize = step;
    outTerrain.originX = locx;
    outTerrain.originY = locy;
    outTerrain.elevations.resize(static_cast<size_t>(dx) * static_cast<size_t>(dy));

    ifs.read(reinterpret_cast<char*>(outTerrain.elevations.data()), static_cast<std::streamsize>(dataBytes));
    if (!ifs) return setErr(outError, "Failed to read .elvb elevation payload");

    outTerrain.recomputeBounds();
    return true;
}

bool loadElevationFile(const std::string& path, TerrainData& outTerrain, std::string* outError) {
    const auto ext = lowerExt(path);
    if (ext == ".elvb") return loadElvBinary(path, outTerrain, outError);
    return loadElv(path, outTerrain, outError);
}

// =============================================================================
// .pdb / .pdbb Loaders
// =============================================================================

bool loadPdb(const std::string& path, PdbDataset& outPdb, std::string* outError) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return setErr(outError, "Cannot open .pdb file: " + path);

    outPdb = PdbDataset{};
    std::string line;
    auto nextNonEmpty = [&]() -> bool {
        while (std::getline(ifs, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ' || line.back() == '\t')) {
                line.pop_back();
            }
            if (!line.empty()) return true;
        }
        return false;
    };

    if (!nextNonEmpty()) return setErr(outError, "Empty .pdb file");
    outPdb.version = line;

    if (!nextNonEmpty()) return setErr(outError, "Missing origin line in .pdb");
    {
        std::istringstream ss(line);
        double ox = 0.0, oy = 0.0;
        if (!(ss >> ox >> oy)) return setErr(outError, "Invalid origin line in .pdb");
        outPdb.originX = static_cast<int64_t>(std::llround(ox));
        outPdb.originY = static_cast<int64_t>(std::llround(oy));
    }

    if (!nextNonEmpty()) return setErr(outError, "Missing timestep line in .pdb");
    outPdb.timestep = std::stoi(line);

    if (!nextNonEmpty()) return setErr(outError, "Missing tree count line in .pdb");
    const int nTrees = std::stoi(line);
    if (nTrees < 0) return setErr(outError, "Invalid negative tree count in .pdb");
    outPdb.trees.reserve(static_cast<size_t>(nTrees));

    for (int i = 0; i < nTrees; ++i) {
        if (!std::getline(ifs, line)) break;
        std::istringstream ss(line);
        PdbTreeRecord rec{};
        std::string sp;
        if (!(ss >> rec.treeId >> sp >> rec.x >> rec.y >> rec.height >> rec.radius >> rec.dbh)) {
            continue;
        }
        ss >> rec.status;  // Optional trailing status (0=alive, 1=dead)
        copyCode4(rec.speciesCode, sp.c_str(), sp.size());
        outPdb.trees.push_back(rec);
    }

    if (nextNonEmpty()) {
        int nCohorts = 0;
        try {
            nCohorts = std::stoi(line);
        } catch (...) {
            nCohorts = 0;
        }
        if (nCohorts > 0) {
            outPdb.cohorts.reserve(static_cast<size_t>(nCohorts));
            for (int i = 0; i < nCohorts; ++i) {
                if (!std::getline(ifs, line)) break;
                std::istringstream ss(line);
                PdbCohortRecord c{};
                std::string sp;
                if (!(ss >> c.xs >> c.ys >> sp >> c.dbh >> c.height >> c.nplants)) {
                    continue;
                }
                copyCode4(c.speciesCode, sp.c_str(), sp.size());
                outPdb.cohorts.push_back(c);
            }
        }
    }

    return true;
}

bool loadPdbBinary(const std::string& path, PdbDataset& outPdb, std::string* outError) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return setErr(outError, "Cannot open .pdbb file: " + path);

    outPdb = PdbDataset{};
    int32_t slen = 0;
    ifs.read(reinterpret_cast<char*>(&slen), 4);
    if (!ifs || slen < 0 || slen > 256) return setErr(outError, "Invalid .pdbb version length");

    outPdb.version.resize(static_cast<size_t>(slen));
    if (slen > 0) ifs.read(&outPdb.version[0], slen);

    ifs.read(reinterpret_cast<char*>(&outPdb.originX), 8);
    ifs.read(reinterpret_cast<char*>(&outPdb.originY), 8);
    ifs.read(reinterpret_cast<char*>(&outPdb.timestep), 4);

    int32_t nTrees = 0;
    ifs.read(reinterpret_cast<char*>(&nTrees), 4);
    if (!ifs || nTrees < 0) return setErr(outError, "Invalid .pdbb tree count");

    if (nTrees > 0) {
        std::vector<EcoVizCohortA> rawA(static_cast<size_t>(nTrees));
        ifs.read(reinterpret_cast<char*>(rawA.data()), static_cast<std::streamsize>(rawA.size() * sizeof(EcoVizCohortA)));
        if (!ifs) return setErr(outError, "Failed to read .pdbb tree block");

        outPdb.trees.reserve(static_cast<size_t>(nTrees));
        for (const auto& a : rawA) {
            PdbTreeRecord rec{};
            rec.treeId = a.treeid;
            copyCode4(rec.speciesCode, a.code, 4);
            rec.x = static_cast<float>(a.x);
            rec.y = static_cast<float>(a.y);
            rec.height = a.height;
            rec.radius = a.radius;
            rec.dbh = a.dbh;
            rec.status = a.dummy;
            outPdb.trees.push_back(rec);
        }
    }

    int32_t nCohorts = 0;
    if (ifs.read(reinterpret_cast<char*>(&nCohorts), 4) && nCohorts > 0) {
        std::vector<EcoVizCohortB> rawB(static_cast<size_t>(nCohorts));
        ifs.read(reinterpret_cast<char*>(rawB.data()), static_cast<std::streamsize>(rawB.size() * sizeof(EcoVizCohortB)));
        if (!ifs) return setErr(outError, "Failed to read .pdbb cohort block");

        outPdb.cohorts.reserve(static_cast<size_t>(nCohorts));
        for (const auto& b : rawB) {
            PdbCohortRecord c{};
            c.xs = static_cast<float>(b.xs);
            c.ys = static_cast<float>(b.ys);
            copyCode4(c.speciesCode, b.code, 4);
            c.dbh = b.dbh;
            c.height = b.height;
            c.nplants = b.nplants;
            outPdb.cohorts.push_back(c);
        }
    }

    return true;
}

bool loadPdbFile(const std::string& path, PdbDataset& outPdb, std::string* outError) {
    const auto ext = lowerExt(path);
    if (ext == ".pdbb") return loadPdbBinary(path, outPdb, outError);
    return loadPdb(path, outPdb, outError);
}

// =============================================================================
// Spatial Tiling & PDB Conversion
// =============================================================================

void tileWorldInstances(const std::vector<WorldTreeEntry>& entries,
                        float tileSizeM,
                        std::vector<TreeTileHeader>& outTiles,
                        std::vector<TreeInstance>& outInstances) {
    outTiles.clear();
    outInstances.clear();
    if (entries.empty()) return;

    const float ts = std::max(tileSizeM, 50.0f);

    struct TileKey {
        int32_t tx = 0;
        int32_t tz = 0;
        bool operator==(const TileKey& o) const noexcept { return tx == o.tx && tz == o.tz; }
    };
    struct TileKeyHash {
        size_t operator()(const TileKey& k) const noexcept {
            return (static_cast<size_t>(static_cast<uint32_t>(k.tx)) << 32) ^
                   static_cast<size_t>(static_cast<uint32_t>(k.tz));
        }
    };

    std::unordered_map<TileKey, std::vector<uint32_t>, TileKeyHash> buckets;
    for (uint32_t i = 0; i < static_cast<uint32_t>(entries.size()); ++i) {
        const auto& e = entries[i];
        TileKey k{
            static_cast<int32_t>(std::floor(e.x / ts)),
            static_cast<int32_t>(std::floor(e.z / ts))
        };
        buckets[k].push_back(i);
    }

    outTiles.reserve(buckets.size());
    outInstances.reserve(entries.size());

    // Deterministic tile order for repeatable benchmarks
    std::vector<std::pair<TileKey, std::vector<uint32_t>>> sorted;
    sorted.reserve(buckets.size());
    for (auto& kv : buckets) sorted.emplace_back(kv.first, std::move(kv.second));
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
        if (a.first.tz != b.first.tz) return a.first.tz < b.first.tz;
        return a.first.tx < b.first.tx;
    });

    for (const auto& kv : sorted) {
        const auto& list = kv.second;
        float minX = std::numeric_limits<float>::max();
        float minY = std::numeric_limits<float>::max();
        float minZ = std::numeric_limits<float>::max();
        float maxX = -std::numeric_limits<float>::max();
        float maxY = -std::numeric_limits<float>::max();
        float maxZ = -std::numeric_limits<float>::max();
        for (uint32_t idx : list) {
            const auto& e = entries[idx];
            minX = std::min(minX, e.x); maxX = std::max(maxX, e.x);
            minY = std::min(minY, e.y); maxY = std::max(maxY, e.y);
            minZ = std::min(minZ, e.z); maxZ = std::max(maxZ, e.z);
        }

        TreeTileHeader hdr{};
        hdr.origin[0] = minX;
        hdr.origin[1] = minY;
        hdr.origin[2] = minZ;
        hdr.extent[0] = std::max(maxX - minX, 1.0f);
        hdr.extent[1] = std::max(maxY - minY, 1.0f);
        hdr.extent[2] = std::max(maxZ - minZ, 1.0f);
        hdr.instance_offset = static_cast<uint32_t>(outInstances.size());
        hdr.instance_count = static_cast<uint32_t>(list.size());
        outTiles.push_back(hdr);

        for (uint32_t idx : list) {
            const auto& e = entries[idx];
            TreeInstance inst{};
            inst.qx = quantizeCoord16(e.x, hdr.origin[0], hdr.extent[0]);
            inst.qy = quantizeCoord16(e.y, hdr.origin[1], hdr.extent[1]);
            inst.qz = quantizeCoord16(e.z, hdr.origin[2], hdr.extent[2]);
            inst.height_f16 = floatToHalf(std::max(e.height, 0.1f));
            inst.radius_f16 = floatToHalf(std::max(e.radius, 0.1f));
            inst.model_id = e.model_id;
            inst.yaw_u8 = e.yaw_u8;
            inst.aux_u8 = e.aux_u8;
            inst.flags = e.flags;
            outInstances.push_back(inst);
        }
    }
}

void buildInstancesFromPdb(const PdbDataset& pdb,
                           const TerrainData& terrain,
                           const SpeciesMapper& mapper,
                           std::vector<TreeTileHeader>& outTiles,
                           std::vector<TreeInstance>& outInstances,
                           SaplingGridData& outSaplings,
                           std::string* outWarning,
                           float* outAnchorX,
                           float* outAnchorZ) {
    outTiles.clear();
    outInstances.clear();
    outSaplings = SaplingGridData{};

    if (pdb.trees.empty() || !terrain.isValid()) return;

    const float ww = terrain.worldWidth();
    const float wd = terrain.worldDepth();

    // Georeferenced offset matching EcoViz eco.cpp line 995
    float shiftX = static_cast<float>(pdb.originX - terrain.originX);
    float shiftZ = wd - static_cast<float>(pdb.originY - terrain.originY);
    float flipY = -1.0f;  // North-up world: wz = wd - (tree.y + (pdb.originY - dem.originY))

    size_t insideCount = 0;
    const size_t sampleStep = std::max<size_t>(1, pdb.trees.size() / 2000);
    size_t sampled = 0;
    for (size_t i = 0; i < pdb.trees.size(); i += sampleStep) {
        const float wx = pdb.trees[i].x + shiftX;
        const float wz = shiftZ + flipY * pdb.trees[i].y;
        ++sampled;
        if (wx >= 0.0f && wx <= ww && wz >= 0.0f && wz <= wd) {
            // Also avoid flat 600 m border pad in Berchtesgaden DEM
            if (terrain.sampleHeight(wx, wz) > terrain.minElev + 5.0f) {
                ++insideCount;
            }
        }
    }

    const float fracInside = sampled > 0 ? static_cast<float>(insideCount) / static_cast<float>(sampled) : 0.0f;
    if (fracInside < 0.10f) {
        // Compute PDB bounding box and valid (above-border) DEM centroid
        float minPx = std::numeric_limits<float>::max(), maxPx = -minPx;
        float minPy = std::numeric_limits<float>::max(), maxPy = -minPy;
        for (const auto& t : pdb.trees) {
            minPx = std::min(minPx, t.x); maxPx = std::max(maxPx, t.x);
            minPy = std::min(minPy, t.y); maxPy = std::max(maxPy, t.y);
        }
        const float pdbCx = 0.5f * (minPx + maxPx);
        const float pdbCy = 0.5f * (minPy + maxPy);

        // Find centroid of valid interior valley area (above border pad and below high rock)
        double sumX = 0.0, sumZ = 0.0;
        uint64_t cnt = 0;
        const float borderThresh = terrain.minElev + 5.0f;
        const float lowThresh = terrain.minElev + 0.08f * (terrain.maxElev - terrain.minElev);
        const float highThresh = terrain.minElev + 0.55f * (terrain.maxElev - terrain.minElev);
        const int stride = std::max(1, std::max(terrain.width, terrain.height) / 128);
        for (int rz = 0; rz < terrain.height; rz += stride) {
            for (int rx = 0; rx < terrain.width; rx += stride) {
                const float h = terrain.elevations[static_cast<size_t>(rz) * terrain.width + rx];
                if (h > borderThresh && h >= lowThresh && h <= highThresh) {
                    sumX += static_cast<double>(rx) * terrain.cellSize;
                    sumZ += static_cast<double>(rz) * terrain.cellSize;
                    ++cnt;
                }
            }
        }
        const float demCx = cnt > 0 ? static_cast<float>(sumX / cnt) : ww * 0.5f;
        const float demCz = cnt > 0 ? static_cast<float>(sumZ / cnt) : wd * 0.5f;

        shiftX = demCx - pdbCx;
        shiftZ = demCz + pdbCy;
        flipY = -1.0f;

        if (outWarning) {
            std::ostringstream oss;
            oss << "PDB origin (" << pdb.originX << ", " << pdb.originY
                << ") has <10% overlap with DEM origin (" << terrain.originX << ", " << terrain.originY
                << "); auto-centered PDB stand onto valid valley interior at ("
                << static_cast<int>(demCx) << " m, " << static_cast<int>(demCz) << " m).";
            *outWarning = oss.str();
        }
    }

    std::vector<WorldTreeEntry> entries;
    entries.reserve(pdb.trees.size());
    double ax = 0.0, az = 0.0;
    size_t placed = 0;

    // Cache species -> id mapping to keep 424k-tree conversion fast
    std::unordered_map<std::string, uint16_t> spCache;

    for (const auto& t : pdb.trees) {
        const float wx = t.x + shiftX;
        const float wz = shiftZ + flipY * t.y;
        if (wx < 0.0f || wx > ww || wz < 0.0f || wz > wd) continue;

        const float wy = terrain.sampleHeight(wx, wz);
        // Skip flat NODATA border plateau when real valley exists
        if (terrain.maxElev - terrain.minElev > 100.0f && wy <= terrain.minElev + 0.5f) {
            continue;
        }

        const std::string spKey(t.speciesCode);
        uint16_t spId = 0;
        auto it = spCache.find(spKey);
        if (it != spCache.end()) {
            spId = it->second;
        } else {
            spId = mapper.resolveSpeciesId(spKey);
            spCache[spKey] = spId;
        }

        WorldTreeEntry e{};
        e.x = wx;
        e.y = wy;
        e.z = wz;
        e.height = std::clamp(t.height, 0.4f, 60.0f);
        e.radius = (t.radius > 0.1f) ? std::clamp(t.radius, 0.2f, 20.0f) : (e.height * 0.18f);

        const uint32_t h = hashU32(static_cast<uint32_t>(t.treeId) ^ hashU32(static_cast<uint32_t>(placed * 2654435761u)));
        e.yaw_u8 = static_cast<uint8_t>(h & 0xFFu);
        e.aux_u8 = static_cast<uint8_t>((h >> 8) & 0xFFu);

        if (t.status == 1) {
            e.model_id = mapper.selectDeadStandingPrototype(spId, 2, (h & 0x10000u) != 0);
            e.flags = packTreeFlags(LifeState::DeadStanding, 2, DeathReason::Normal, true);
        } else {
            e.model_id = mapper.selectLivingPrototype(spId, e.height, e.radius, false);
            e.flags = packTreeFlags(LifeState::Alive);
        }

        entries.push_back(e);
        ax += wx;
        az += wz;
        ++placed;
    }

    if (placed > 0) {
        if (outAnchorX) *outAnchorX = static_cast<float>(ax / placed);
        if (outAnchorZ) *outAnchorZ = static_cast<float>(az / placed);
    }

    tileWorldInstances(entries, 500.0f, outTiles, outInstances);

    // Pack cohorts into a 2x2 m SaplingCellGPU grid (capped to DEM dimensions)
    if (!pdb.cohorts.empty()) {
        const float cellSize = 2.0f;
        const int gw = std::clamp(static_cast<int>(std::ceil(ww / cellSize)), 1, 2048);
        const int gh = std::clamp(static_cast<int>(std::ceil(wd / cellSize)), 1, 2048);
        const float effCellX = ww / static_cast<float>(gw);
        const float effCellZ = wd / static_cast<float>(gh);
        // Replicate each cohort into up to clamp(round(nplants), 1, 4) slots per cell,
        // prioritizing tallest cohorts when a cell fills up and clamping < 0.25 m seedlings
        // to <= 0.20 m so 5 cm quantization stays strictly below the 3D threshold.
        auto packCohortsToGrid = [&](SaplingGridData& dst, float cellSz, int gw, int gh) {
            dst.width = gw;
            dst.height = gh;
            dst.cellSize = cellSz;
            dst.cells.assign(static_cast<size_t>(gw) * gh, SaplingCellGPU{});

            std::vector<size_t> order(pdb.cohorts.size());
            for (size_t i = 0; i < pdb.cohorts.size(); ++i) order[i] = i;
            std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                return pdb.cohorts[a].height > pdb.cohorts[b].height;
            });

            for (size_t idx : order) {
                const auto& c = pdb.cohorts[idx];
                const float wx = c.xs + shiftX;
                const float wz = shiftZ + flipY * c.ys;
                const int cx = static_cast<int>(wx / cellSz);
                const int cz = static_cast<int>(wz / cellSz);
                if (cx < 0 || cx >= gw || cz < 0 || cz >= gh) continue;

                const std::string spKey(c.speciesCode);
                uint16_t spId = 0;
                auto it = spCache.find(spKey);
                if (it != spCache.end()) spId = it->second;
                else { spId = mapper.resolveSpeciesId(spKey); spCache[spKey] = spId; }

                const int reps = std::clamp(static_cast<int>(std::lround(c.nplants)), 1, 4);
                const float hPack = (c.height < 0.25f) ? std::min(c.height, 0.20f) : c.height;
                const uint16_t packed = packSaplingSlot(
                    static_cast<uint8_t>(std::min<uint16_t>(static_cast<uint16_t>(spId + 1u), 63u)),
                    hPack, false, false, c.nplants >= 3.0f);

                auto& cell = dst.cells[static_cast<size_t>(cz) * gw + cx];
                int placed = 0;
                for (int s = 0; s < 4 && placed < reps; ++s) {
                    if (cell.slot(s) == 0) {
                        cell.slot(s) = packed;
                        ++placed;
                    }
                }
            }
        };

        // Only allocate 2 m grid directly if the DEM fits reasonably; otherwise cover the PDB bounds
        if (ww <= 4200.0f && wd <= 4200.0f) {
            packCohortsToGrid(outSaplings, std::max(effCellX, effCellZ), gw, gh);
        } else {
            // Large DEM (e.g., 9.5 x 7.3 km): keep a 4 m+ cell sapling grid over the full world
            const float bigCell = std::max(ww / 2048.0f, wd / 2048.0f);
            const int bw = std::max(1, static_cast<int>(std::ceil(ww / bigCell)));
            const int bh = std::max(1, static_cast<int>(std::ceil(wd / bigCell)));
            packCohortsToGrid(outSaplings, bigCell, bw, bh);
        }
    }
}

}  // namespace forest3d
