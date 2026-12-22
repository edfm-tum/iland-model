#include "forest3d/PakLoader.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <zstd.h>

namespace forest3d {

namespace {

std::string toLowerTrimmed(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        if (ch == '\0') break;
        if (!std::isspace(static_cast<unsigned char>(ch))) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
    }
    return out;
}

uint32_t crc32Ieee(const uint8_t* data, size_t len) noexcept {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        init = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

bool setErr(std::string* outError, const std::string& msg) {
    if (outError) *outError = msg;
    return false;
}

bool decompressBlob(std::ifstream& ifs,
                    const PakBlobDesc& bd,
                    uint64_t fileSize,
                    std::vector<uint8_t>& outBuf,
                    bool verifyCrc,
                    std::string* outError) {
    if (bd.file_offset + bd.compressed_size > fileSize) {
        return setErr(outError, "Blob exceeds file size");
    }
    outBuf.resize(bd.uncompressed_size);
    ifs.seekg(static_cast<std::streamoff>(bd.file_offset), std::ios::beg);
    if (!ifs) return setErr(outError, "Failed to seek to blob payload");

    const auto codec = static_cast<CompressionCodec>(bd.codec);
    if (codec == CompressionCodec::None) {
        if (bd.compressed_size != bd.uncompressed_size) {
            return setErr(outError, "Uncompressed blob size mismatch");
        }
        if (bd.uncompressed_size > 0) {
            ifs.read(reinterpret_cast<char*>(outBuf.data()), static_cast<std::streamsize>(bd.uncompressed_size));
            if (!ifs) return setErr(outError, "Failed to read uncompressed blob");
        }
    } else if (codec == CompressionCodec::Zstd) {
        std::vector<uint8_t> comp(bd.compressed_size);
        ifs.read(reinterpret_cast<char*>(comp.data()), static_cast<std::streamsize>(bd.compressed_size));
        if (!ifs) return setErr(outError, "Failed to read zstd blob");
        const size_t res = ZSTD_decompress(outBuf.data(), outBuf.size(), comp.data(), comp.size());
        if (ZSTD_isError(res) || res != bd.uncompressed_size) {
            return setErr(outError, std::string("ZSTD_decompress failed: ") + ZSTD_getErrorName(res));
        }
    } else {
        return setErr(outError, "Unknown blob compression codec");
    }

    if (verifyCrc && crc32Ieee(outBuf.data(), outBuf.size()) != bd.crc32) {
        return setErr(outError, "Blob CRC32 verification failed");
    }
    return true;
}

}  // namespace

bool PakAssetData::loadFromFile(const std::string& path, std::string* outError, bool verifyCrc) {
    *this = PakAssetData{};

    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return setErr(outError, "Cannot open asset pack: " + path);
    }
    const auto endPos = ifs.tellg();
    if (endPos < static_cast<std::streamoff>(sizeof(PakHeader))) {
        return setErr(outError, "Asset pack too small: " + path);
    }
    const uint64_t fileSize = static_cast<uint64_t>(endPos);
    ifs.seekg(0, std::ios::beg);

    ifs.read(reinterpret_cast<char*>(&header), sizeof(PakHeader));
    if (!ifs) return setErr(outError, "Failed to read PakHeader");
    if (header.magic != PAK_MAGIC) return setErr(outError, "Invalid PAK magic");
    if (header.version_major != PAK_VERSION_MAJOR) {
        return setErr(outError, "Unsupported PAK major version");
    }
    if (header.header_size != sizeof(PakHeader)) {
        return setErr(outError, "Unexpected PakHeader size");
    }
    if (header.total_file_size != fileSize) {
        return setErr(outError, "PAK file size mismatch");
    }
    if (header.data_offset > fileSize) {
        return setErr(outError, "PAK data_offset out of range");
    }

    // Read all metadata tables and verify FNV-1a checksum over [species_offset .. data_offset)
    const size_t tablesBytes = static_cast<size_t>(header.data_offset - header.species_offset);
    if (header.species_offset < sizeof(PakHeader) || header.species_offset > header.data_offset) {
        return setErr(outError, "Invalid PAK table offsets");
    }
    std::vector<uint8_t> tableRaw(tablesBytes);
    ifs.seekg(static_cast<std::streamoff>(header.species_offset), std::ios::beg);
    ifs.read(reinterpret_cast<char*>(tableRaw.data()), static_cast<std::streamsize>(tablesBytes));
    if (!ifs) return setErr(outError, "Failed to read PAK metadata tables");

    auto copyTable = [&](uint64_t offset, uint32_t count, auto& vec) -> bool {
        using T = typename std::decay_t<decltype(vec)>::value_type;
        const uint64_t bytes = static_cast<uint64_t>(count) * sizeof(T);
        if (offset < header.species_offset || offset + bytes > header.data_offset) {
            return setErr(outError, "PAK table bounds invalid");
        }
        vec.resize(count);
        if (bytes > 0) {
            std::memcpy(vec.data(), tableRaw.data() + (offset - header.species_offset), static_cast<size_t>(bytes));
        }
        return true;
    };

    std::vector<PakSubmeshDesc> rawSubmeshes;
    std::vector<PakTextureDesc> rawTextures;
    std::vector<PakBlobDesc>    blobs;

    if (!copyTable(header.species_offset,   header.species_count,   species)) return false;
    if (!copyTable(header.pft_offset,       header.pft_count,       pfts)) return false;
    if (!copyTable(header.prototype_offset, header.prototype_count, prototypes)) return false;
    if (!copyTable(header.submesh_offset,   header.submesh_count,   rawSubmeshes)) return false;
    if (!copyTable(header.material_offset,  header.material_count,  materials)) return false;
    if (!copyTable(header.texture_offset,   header.texture_count,   rawTextures)) return false;
    if (!copyTable(header.blob_offset,      header.blob_count,      blobs)) return false;

    uint64_t chk = fnv1a64(species.data(), species.size() * sizeof(PakSpeciesDesc));
    chk = fnv1a64(pfts.data(), pfts.size() * sizeof(PakUnderstoryPftDesc), chk);
    chk = fnv1a64(prototypes.data(), prototypes.size() * sizeof(PakPrototypeDesc), chk);
    chk = fnv1a64(rawSubmeshes.data(), rawSubmeshes.size() * sizeof(PakSubmeshDesc), chk);
    chk = fnv1a64(materials.data(), materials.size() * sizeof(PakMaterialDesc), chk);
    chk = fnv1a64(rawTextures.data(), rawTextures.size() * sizeof(PakTextureDesc), chk);
    chk = fnv1a64(blobs.data(), blobs.size() * sizeof(PakBlobDesc), chk);
    if (chk != header.table_checksum) {
        return setErr(outError, "PAK metadata table checksum mismatch");
    }

    // Build reverse lookup: submeshIdx -> (prototypeId, lod)
    submeshes.resize(rawSubmeshes.size());
    uint64_t totalVerts = 0;
    uint64_t totalIndices = 0;
    for (size_t i = 0; i < rawSubmeshes.size(); ++i) {
        submeshes[i].desc = rawSubmeshes[i];
        totalVerts += rawSubmeshes[i].vertex_count;
        totalIndices += rawSubmeshes[i].index_count;
    }
    for (const auto& p : prototypes) {
        for (uint8_t l = 0; l < PAK_MAX_LODS; ++l) {
            const auto& r = p.lods[l];
            for (uint32_t s = 0; s < r.submesh_count; ++s) {
                const uint32_t idx = r.submesh_start + s;
                if (idx < submeshes.size()) {
                    submeshes[idx].prototypeId = p.prototype_id;
                    submeshes[idx].lod = l;
                }
            }
        }
    }

    // Group geometry submeshes by blob_id so each zstd blob is decompressed once
    std::unordered_map<uint32_t, std::vector<uint32_t>> geomBlobUsers;
    for (uint32_t i = 0; i < static_cast<uint32_t>(rawSubmeshes.size()); ++i) {
        geomBlobUsers[rawSubmeshes[i].blob_id].push_back(i);
    }

    vertices.clear();
    vertices.reserve(static_cast<size_t>(totalVerts));
    indices.clear();
    indices.reserve(static_cast<size_t>(totalIndices));

    std::vector<uint8_t> scratch;
    for (const auto& kv : geomBlobUsers) {
        const uint32_t blobId = kv.first;
        if (blobId >= blobs.size()) return setErr(outError, "Submesh references invalid blob_id");
        if (!decompressBlob(ifs, blobs[blobId], fileSize, scratch, verifyCrc, outError)) {
            return false;
        }
        for (uint32_t smIdx : kv.second) {
            const auto& sm = rawSubmeshes[smIdx];
            const size_t vBytes = static_cast<size_t>(sm.vertex_count) * sizeof(PakVertex);
            const size_t idxStride = (static_cast<IndexFormat>(sm.index_format) == IndexFormat::UInt16) ? 2u : 4u;
            const size_t iBytes = static_cast<size_t>(sm.index_count) * idxStride;
            if (static_cast<size_t>(sm.vertex_byte_offset) + vBytes > scratch.size() ||
                static_cast<size_t>(sm.index_byte_offset) + iBytes > scratch.size()) {
                return setErr(outError, "Submesh byte range exceeds blob payload");
            }

            const uint32_t baseV = static_cast<uint32_t>(vertices.size());
            const uint32_t firstI = static_cast<uint32_t>(indices.size());
            submeshes[smIdx].baseVertex = baseV;
            submeshes[smIdx].firstIndex = firstI;

            vertices.resize(baseV + sm.vertex_count);
            if (vBytes > 0) {
                std::memcpy(vertices.data() + baseV, scratch.data() + sm.vertex_byte_offset, vBytes);
            }

            indices.resize(firstI + sm.index_count);
            if (idxStride == 2u) {
                const auto* src = reinterpret_cast<const uint16_t*>(scratch.data() + sm.index_byte_offset);
                for (uint32_t k = 0; k < sm.index_count; ++k) {
                    indices[firstI + k] = static_cast<uint32_t>(src[k]);
                }
            } else {
                std::memcpy(indices.data() + firstI, scratch.data() + sm.index_byte_offset, iBytes);
            }
        }
    }

    // Decompress all texture mipchains
    textures.resize(rawTextures.size());
    for (size_t i = 0; i < rawTextures.size(); ++i) {
        const auto& td = rawTextures[i];
        textures[i].desc = td;
        if (td.blob_id >= blobs.size()) return setErr(outError, "Texture references invalid blob_id");
        if (!decompressBlob(ifs, blobs[td.blob_id], fileSize, textures[i].data, verifyCrc, outError)) {
            return false;
        }
        if (textures[i].data.size() != td.uncompressed_size) {
            return setErr(outError, "Texture uncompressed size mismatch");
        }
    }

    return true;
}

bool PakAssetData::readHeader(const std::string& path, PakHeader& outHeader, std::string* outError) {
    outHeader = PakHeader{};
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return setErr(outError, "Cannot open asset pack: " + path);
    }
    const auto endPos = ifs.tellg();
    if (endPos < static_cast<std::streamoff>(sizeof(PakHeader))) {
        return setErr(outError, "Asset pack too small: " + path);
    }
    const uint64_t fileSize = static_cast<uint64_t>(endPos);
    ifs.seekg(0, std::ios::beg);

    ifs.read(reinterpret_cast<char*>(&outHeader), sizeof(PakHeader));
    if (!ifs) return setErr(outError, "Failed to read PakHeader");
    if (outHeader.magic != PAK_MAGIC) return setErr(outError, "Invalid PAK magic");
    if (outHeader.version_major != PAK_VERSION_MAJOR) {
        return setErr(outError, "Unsupported PAK major version");
    }
    if (outHeader.header_size != sizeof(PakHeader)) {
        return setErr(outError, "Unexpected PakHeader size");
    }
    if (outHeader.total_file_size != fileSize) {
        return setErr(outError, "PAK file size mismatch");
    }
    if (outHeader.data_offset > fileSize) {
        return setErr(outError, "PAK data_offset out of range");
    }
    return true;
}

bool PakAssetData::loadMetadataOnly(const std::string& path, std::string* outError) {
    *this = PakAssetData{};
    if (!readHeader(path, header, outError)) return false;

    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return setErr(outError, "Cannot open asset pack: " + path);
    }

    const size_t tablesBytes = static_cast<size_t>(header.data_offset - header.species_offset);
    if (header.species_offset < sizeof(PakHeader) || header.species_offset > header.data_offset) {
        return setErr(outError, "Invalid PAK table offsets");
    }
    std::vector<uint8_t> tableRaw(tablesBytes);
    ifs.seekg(static_cast<std::streamoff>(header.species_offset), std::ios::beg);
    ifs.read(reinterpret_cast<char*>(tableRaw.data()), static_cast<std::streamsize>(tablesBytes));
    if (!ifs) return setErr(outError, "Failed to read PAK metadata tables");

    auto copyTable = [&](uint64_t offset, uint32_t count, auto& vec) -> bool {
        using T = typename std::decay_t<decltype(vec)>::value_type;
        const uint64_t bytes = static_cast<uint64_t>(count) * sizeof(T);
        if (offset < header.species_offset || offset + bytes > header.data_offset) {
            return setErr(outError, "PAK table bounds invalid");
        }
        vec.resize(count);
        if (bytes > 0) {
            std::memcpy(vec.data(), tableRaw.data() + (offset - header.species_offset), static_cast<size_t>(bytes));
        }
        return true;
    };

    std::vector<PakSubmeshDesc> rawSubmeshes;
    std::vector<PakTextureDesc> rawTextures;
    std::vector<PakBlobDesc>    blobs;

    if (!copyTable(header.species_offset,   header.species_count,   species)) return false;
    if (!copyTable(header.pft_offset,       header.pft_count,       pfts)) return false;
    if (!copyTable(header.prototype_offset, header.prototype_count, prototypes)) return false;
    if (!copyTable(header.submesh_offset,   header.submesh_count,   rawSubmeshes)) return false;
    if (!copyTable(header.material_offset,  header.material_count,  materials)) return false;
    if (!copyTable(header.texture_offset,   header.texture_count,   rawTextures)) return false;
    if (!copyTable(header.blob_offset,      header.blob_count,      blobs)) return false;

    uint64_t chk = fnv1a64(species.data(), species.size() * sizeof(PakSpeciesDesc));
    chk = fnv1a64(pfts.data(), pfts.size() * sizeof(PakUnderstoryPftDesc), chk);
    chk = fnv1a64(prototypes.data(), prototypes.size() * sizeof(PakPrototypeDesc), chk);
    chk = fnv1a64(rawSubmeshes.data(), rawSubmeshes.size() * sizeof(PakSubmeshDesc), chk);
    chk = fnv1a64(materials.data(), materials.size() * sizeof(PakMaterialDesc), chk);
    chk = fnv1a64(rawTextures.data(), rawTextures.size() * sizeof(PakTextureDesc), chk);
    chk = fnv1a64(blobs.data(), blobs.size() * sizeof(PakBlobDesc), chk);
    if (chk != header.table_checksum) {
        return setErr(outError, "PAK metadata table checksum mismatch");
    }
    return true;
}

void PakAssetData::releasePayloads() {
    std::vector<PakVertex>().swap(vertices);
    std::vector<uint32_t>().swap(indices);
    for (auto& t : textures) {
        std::vector<uint8_t>().swap(t.data);
    }
}

// =============================================================================
// SpeciesMapper
// =============================================================================

SpeciesMapper::SpeciesMapper(const PakAssetData& pak) {
    init(pak);
}

void SpeciesMapper::init(const PakAssetData& pak) {
    m_species = pak.species;
    m_pfts = pak.pfts;
    m_prototypes = pak.prototypes;
    m_directMap.clear();
    m_fallbackMap.clear();

    for (size_t i = 0; i < m_species.size(); ++i) {
        const std::string code = toLowerTrimmed(std::string(m_species[i].code, sizeof(m_species[i].code)));
        m_directMap[code] = static_cast<uint16_t>(i);
    }

    auto itPiab = m_directMap.find("piab");
    m_defaultSpeciesId = (itPiab != m_directMap.end()) ? itPiab->second : 0u;

    auto mapFallback = [&](const char* src, const char* dst) {
        auto it = m_directMap.find(dst);
        if (it != m_directMap.end()) {
            m_fallbackMap[src] = it->second;
        }
    };

    // European ecological fallback map for codes outside the 11 baked prototypes
    for (const char* c : {"acpl", "acca", "acop", "frex", "tico", "tipl", "ulgl", "ulmi", "rops", "fren", "fror"}) {
        mapFallback(c, "acps");
    }
    for (const char* c : {"algl", "alin", "alvi", "potr", "poni", "poal", "saal", "saca", "bepu"}) {
        mapFallback(c, "bepe");
    }
    for (const char* c : {"cabe", "casa", "fasy"}) {
        mapFallback(c, "fasy");
    }
    for (const char* c : {"quro", "qupu", "quil", "qufr", "quce"}) {
        mapFallback(c, "qupe");
    }
    for (const char* c : {"soar", "soto", "prpa", "prav", "coav", "soin", "amal"}) {
        mapFallback(c, "soau");
    }
    for (const char* c : {"psme", "tshe", "taba", "abgr", "abno"}) {
        mapFallback(c, "abal");
    }
    for (const char* c : {"pini", "pipi", "piha", "pibr", "pico"}) {
        mapFallback(c, "pisy");
    }
    for (const char* c : {"piun", "pipu"}) {
        mapFallback(c, "pimu");
    }
    for (const char* c : {"laka", "lasi"}) {
        mapFallback(c, "lade");
    }

    rebuildOverrideIndices();
}

void SpeciesMapper::rebuildOverrideIndices() {
    m_overrideMap.clear();
    for (const auto& kv : m_overrideCodes) {
        auto it = m_directMap.find(kv.second);
        if (it != m_directMap.end()) {
            m_overrideMap[kv.first] = it->second;
        }
    }
}

bool SpeciesMapper::setSpeciesOverride(const std::string& srcCode, const std::string& pakSpeciesCode) {
    const std::string src = toLowerTrimmed(srcCode);
    const std::string dst = toLowerTrimmed(pakSpeciesCode);
    if (src.empty()) return false;
    if (dst.empty()) {
        removeSpeciesOverride(src);
        return true;
    }
    if (m_directMap.empty()) {
        m_overrideCodes[src] = dst;
        return true;  // Deferred until init(pak)
    }
    auto it = m_directMap.find(dst);
    if (it != m_directMap.end()) {
        m_overrideCodes[src] = dst;
        m_overrideMap[src] = it->second;
        return true;
    }
    return false;
}

void SpeciesMapper::removeSpeciesOverride(const std::string& srcCode) {
    const std::string src = toLowerTrimmed(srcCode);
    m_overrideCodes.erase(src);
    m_overrideMap.erase(src);
}

void SpeciesMapper::clearSpeciesOverrides() {
    m_overrideCodes.clear();
    m_overrideMap.clear();
}

std::string SpeciesMapper::pakSpeciesCode(uint16_t speciesId) const {
    if (speciesId >= m_species.size()) return {};
    const auto& sp = m_species[speciesId];
    return toLowerTrimmed(std::string(sp.code, sizeof(sp.code)));
}

std::string SpeciesMapper::pakSpeciesName(uint16_t speciesId) const {
    if (speciesId >= m_species.size()) return {};
    const auto& sp = m_species[speciesId];
    const char* end = std::find(sp.name, sp.name + sizeof(sp.name), '\0');
    return std::string(sp.name, static_cast<size_t>(end - sp.name));
}

std::vector<PakSpeciesInfo> SpeciesMapper::availablePakSpecies() const {
    std::vector<PakSpeciesInfo> out;
    out.reserve(m_species.size());
    for (size_t i = 0; i < m_species.size(); ++i) {
        PakSpeciesInfo info{};
        info.speciesId = static_cast<uint16_t>(i);
        info.code = pakSpeciesCode(info.speciesId);
        info.name = pakSpeciesName(info.speciesId);
        info.isConifer = (m_species[i].flags & PROTO_CONIFER) != 0;
        info.isDeciduous = (m_species[i].flags & PROTO_DECIDUOUS) != 0;
        out.push_back(std::move(info));
    }
    return out;
}

int SpeciesMapper::findDirectSpeciesIndex(const std::string& code) const {
    const auto key = toLowerTrimmed(code);
    auto it = m_directMap.find(key);
    return (it != m_directMap.end()) ? static_cast<int>(it->second) : -1;
}

SpeciesResolution SpeciesMapper::resolveSpeciesDetailed(const std::string& code) const {
    SpeciesResolution res{};
    const auto key = toLowerTrimmed(code);

    auto ov = m_overrideMap.find(key);
    if (ov != m_overrideMap.end()) {
        res.speciesId = ov->second;
        res.matchKind = SpeciesMatchKind::UserOverride;
    } else {
        auto it = m_directMap.find(key);
        if (it != m_directMap.end()) {
            res.speciesId = it->second;
            res.matchKind = SpeciesMatchKind::Direct;
        } else {
            auto fb = m_fallbackMap.find(key);
            if (fb != m_fallbackMap.end()) {
                res.speciesId = fb->second;
                res.matchKind = SpeciesMatchKind::BuiltInFallback;
            } else {
                res.speciesId = m_defaultSpeciesId;
                res.matchKind = SpeciesMatchKind::DefaultFallback;
            }
        }
    }
    res.pakCode = pakSpeciesCode(res.speciesId);
    res.pakName = pakSpeciesName(res.speciesId);
    return res;
}

uint16_t SpeciesMapper::resolveSpeciesId(const std::string& code, bool* outExactOrKnown) const {
    const SpeciesResolution res = resolveSpeciesDetailed(code);
    if (outExactOrKnown) {
        *outExactOrKnown = (res.matchKind != SpeciesMatchKind::DefaultFallback);
    }
    return res.speciesId;
}

bool SpeciesMapper::isConifer(uint16_t speciesId) const {
    if (speciesId >= m_species.size()) return true;
    return (m_species[speciesId].flags & PROTO_CONIFER) != 0;
}

bool SpeciesMapper::isDeciduous(uint16_t speciesId) const {
    if (speciesId >= m_species.size()) return false;
    return (m_species[speciesId].flags & PROTO_DECIDUOUS) != 0;
}

uint16_t SpeciesMapper::selectLivingPrototype(const std::string& speciesCode,
                                              float heightM,
                                              float crownRadiusM,
                                              bool preferOpenCanopy) const {
    return selectLivingPrototype(resolveSpeciesId(speciesCode), heightM, crownRadiusM, preferOpenCanopy);
}

uint16_t SpeciesMapper::selectLivingPrototype(uint16_t speciesId,
                                              float heightM,
                                              float crownRadiusM,
                                              bool preferOpenCanopy) const {
    if (m_prototypes.empty()) return 0;
    if (speciesId >= m_species.size()) speciesId = m_defaultSpeciesId;
    const auto& sp = m_species[speciesId];
    const bool wantSapling = (heightM < 4.0f);

    uint16_t bestId = sp.living_proto_start;
    float bestScore = std::numeric_limits<float>::max();

    auto scoreRange = [&](bool strictCategory, bool skipSparseSaplings) {
        for (uint16_t i = 0; i < sp.living_proto_count; ++i) {
            const uint16_t pid = static_cast<uint16_t>(sp.living_proto_start + i);
            if (pid >= m_prototypes.size()) continue;
            const auto& p = m_prototypes[pid];
            const auto cat = static_cast<AssetCategory>(p.category);
            if (strictCategory) {
                if (wantSapling && cat != AssetCategory::Sapling) continue;
                if (!wantSapling && cat != AssetCategory::Tree) continue;
            }
            if (skipSparseSaplings && wantSapling && cat == AssetCategory::Sapling) {
                const float ratio = p.crown_radius / std::max(p.nominal_height, 0.1f);
                if (ratio < 0.24f) continue;
            }
            const float hNom = std::max(p.nominal_height, 0.2f);
            const float hTarget = std::max(heightM, 0.2f);
            float score = std::fabs(std::log(hTarget / hNom));
            if (crownRadiusM > 0.1f && p.crown_radius > 0.1f) {
                score += 0.20f * std::fabs(std::log(crownRadiusM / p.crown_radius));
            }
            const bool isOpen = (p.variant_flags & PROTO_OPEN_CANOPY) != 0;
            if (!wantSapling && isOpen != preferOpenCanopy) {
                score += 0.35f;
            }
            if (score < bestScore) {
                bestScore = score;
                bestId = pid;
            }
        }
    };

    if (wantSapling) {
        scoreRange(true, true);
    }
    if (bestScore == std::numeric_limits<float>::max()) {
        scoreRange(true, false);
    }
    if (bestScore == std::numeric_limits<float>::max()) {
        scoreRange(false, false);
    }
    return bestId;
}

uint16_t SpeciesMapper::selectDeadStandingPrototype(const std::string& speciesCode,
                                                    uint8_t decayClass,
                                                    bool brokenTop) const {
    return selectDeadStandingPrototype(resolveSpeciesId(speciesCode), decayClass, brokenTop);
}

uint16_t SpeciesMapper::selectDeadStandingPrototype(uint16_t speciesId,
                                                    uint8_t decayClass,
                                                    bool brokenTop) const {
    if (m_prototypes.empty()) return 0;
    if (speciesId >= m_species.size()) speciesId = m_defaultSpeciesId;
    const auto& sp = m_species[speciesId];
    if (sp.dead_standing_proto_count == 0) return selectLivingPrototype(speciesId, 18.0f);

    const uint8_t targetDecay = static_cast<uint8_t>(std::clamp<int>(decayClass, 1, 5));
    uint16_t bestId = sp.dead_standing_proto_start;
    int bestScore = std::numeric_limits<int>::max();
    for (uint16_t i = 0; i < sp.dead_standing_proto_count; ++i) {
        const uint16_t pid = static_cast<uint16_t>(sp.dead_standing_proto_start + i);
        if (pid >= m_prototypes.size()) continue;
        const auto& p = m_prototypes[pid];
        int score = std::abs(static_cast<int>(p.decay_class) - static_cast<int>(targetDecay)) * 10;
        const bool isBroken = (p.variant_flags & PROTO_BROKEN_TOP) != 0;
        if (isBroken != brokenTop) score += 4;
        if (score < bestScore) {
            bestScore = score;
            bestId = pid;
        }
    }
    return bestId;
}

uint16_t SpeciesMapper::selectDeadLyingPrototype(const std::string& speciesCode,
                                                 uint8_t decayClass,
                                                 bool rootPlate) const {
    return selectDeadLyingPrototype(resolveSpeciesId(speciesCode), decayClass, rootPlate);
}

uint16_t SpeciesMapper::selectDeadLyingPrototype(uint16_t speciesId,
                                                 uint8_t decayClass,
                                                 bool rootPlate) const {
    if (m_prototypes.empty()) return 0;
    if (speciesId >= m_species.size()) speciesId = m_defaultSpeciesId;
    const auto& sp = m_species[speciesId];
    if (sp.dead_lying_proto_count == 0) return selectDeadStandingPrototype(speciesId, decayClass, true);

    const uint8_t targetDecay = static_cast<uint8_t>(std::clamp<int>(decayClass, 1, 5));
    uint16_t bestId = sp.dead_lying_proto_start;
    int bestScore = std::numeric_limits<int>::max();
    for (uint16_t i = 0; i < sp.dead_lying_proto_count; ++i) {
        const uint16_t pid = static_cast<uint16_t>(sp.dead_lying_proto_start + i);
        if (pid >= m_prototypes.size()) continue;
        const auto& p = m_prototypes[pid];
        int score = std::abs(static_cast<int>(p.decay_class) - static_cast<int>(targetDecay)) * 10;
        const bool hasPlate = (p.variant_flags & PROTO_ROOT_PLATE) != 0;
        if (hasPlate != rootPlate) score += 5;
        if (score < bestScore) {
            bestScore = score;
            bestId = pid;
        }
    }
    return bestId;
}

uint16_t SpeciesMapper::selectUnderstoryPrototype(uint8_t pftId1Based, uint8_t sizeState) const {
    if (pftId1Based == 0 || m_pfts.empty()) return PAK_INVALID_INDEX_U16;
    for (const auto& pft : m_pfts) {
        if (pft.pft_id == pftId1Based) {
            if (pft.num_size_states == 0) return PAK_INVALID_INDEX_U16;
            const uint8_t clamped = std::min<uint8_t>(sizeState, static_cast<uint8_t>(pft.num_size_states - 1));
            return pft.prototype_ids[clamped];
        }
    }
    return PAK_INVALID_INDEX_U16;
}

}  // namespace forest3d
