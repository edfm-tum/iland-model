/********************************************************************************************
**    iLand - an individual based forest landscape and disturbance model
**    https://iland-model.org
**    Copyright (C) 2009-  Werner Rammer, Rupert Seidl
**
**    This program is free software: you can redistribute it and/or modify
**    it under the terms of the GNU General Public License as published by
**    the Free Software Foundation, either version 3 of the License, or
**    (at your option) any later version.
**
**    This program is distributed in the hope that it will be useful,
**    but WITHOUT ANY WARRANTY; without even the implied warranty of
**    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**    GNU General Public License for more details.
**
**    You should have received a copy of the GNU General Public License
**    along with this program.  If not, see <http://www.gnu.org/licenses/>.
********************************************************************************************/

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#endif

#include "geotiff.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <locale>
#include <mutex>
#include <sstream>
#include <stdexcept>

#include "tiffio.h"

#ifdef _WIN32
#  include <windows.h>
#endif

namespace {

constexpr uint32_t TAG_MODELPIXELSCALE    = 33550;
constexpr uint32_t TAG_MODELTIEPOINT      = 33922;
constexpr uint32_t TAG_MODELTRANSFORMATION = 34264;
constexpr uint32_t TAG_GEOKEYDIRECTORY    = 34735;
constexpr uint32_t TAG_GEODOUBLEPARAMS    = 34736;
constexpr uint32_t TAG_GEOASCIIPARAMS     = 34737;
constexpr uint32_t TAG_GDAL_NODATA        = 42113;

constexpr uint16_t GEOKEY_GTMODELTYPE         = 1024;
constexpr uint16_t GEOKEY_GTRASTERTYPE        = 1025;
constexpr uint16_t GEOKEY_GTCITATION          = 1026;
constexpr uint16_t GEOKEY_GEOGRAPHICTYPE      = 2048;
constexpr uint16_t GEOKEY_GEOG_CITATION       = 2049;
constexpr uint16_t GEOKEY_GEOG_ANGULAR_UNITS  = 2054;
constexpr uint16_t GEOKEY_PROJECTEDCSTYPE     = 3072;
constexpr uint16_t GEOKEY_PCS_CITATION        = 3073;
constexpr uint16_t GEOKEY_PROJ_LINEAR_UNITS   = 3076;

constexpr uint16_t MODEL_TYPE_PROJECTED    = 1;
constexpr uint16_t MODEL_TYPE_GEOGRAPHIC   = 2;
constexpr uint16_t MODEL_TYPE_GEOCENTRIC   = 3;
constexpr uint16_t RASTER_PIXEL_IS_AREA    = 1;
constexpr uint16_t RASTER_PIXEL_IS_POINT   = 2;
constexpr uint16_t GEO_USER_DEFINED        = 32767;

TIFFExtendProc gParentExtender = nullptr;
std::once_flag gTagExtenderOnce;

void geoTiffTagExtender(TIFF *tif)
{
    static const TIFFFieldInfo geotiffFields[] = {
        { TAG_MODELPIXELSCALE,     TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, "ModelPixelScaleTag" },
        { TAG_MODELTIEPOINT,       TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, "ModelTiepointTag" },
        { TAG_MODELTRANSFORMATION, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, "ModelTransformationTag" },
        { TAG_GEOKEYDIRECTORY,     TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_SHORT,  FIELD_CUSTOM, 1, 1, "GeoKeyDirectoryTag" },
        { TAG_GEODOUBLEPARAMS,     TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, "GeoDoubleParamsTag" },
        { TAG_GEOASCIIPARAMS,      TIFF_VARIABLE,  TIFF_VARIABLE,  TIFF_ASCII,  FIELD_CUSTOM, 1, 0, "GeoAsciiParamsTag" },
        { TAG_GDAL_NODATA,         TIFF_VARIABLE,  TIFF_VARIABLE,  TIFF_ASCII,  FIELD_CUSTOM, 1, 0, "GDAL_NODATA" }
    };

    if (gParentExtender)
        (*gParentExtender)(tif);

    TIFFMergeFieldInfo(tif, geotiffFields,
                       static_cast<uint32_t>(sizeof(geotiffFields) / sizeof(geotiffFields[0])));
}

void ensureGeoTiffTagsRegistered()
{
    std::call_once(gTagExtenderOnce, []() {
        gParentExtender = TIFFSetTagExtender(geoTiffTagExtender);
    });
}

struct TiffErrorState
{
    std::string lastError;
};

int tiffErrorHandler(TIFF *, void *userData, const char *module, const char *fmt, va_list ap)
{
    auto *state = static_cast<TiffErrorState *>(userData);
    if (state) {
        char buf[1024];
        vsnprintf(buf, sizeof(buf), fmt, ap);
        if (module && module[0] != '\0')
            state->lastError = std::string(module) + ": " + buf;
        else
            state->lastError = buf;
    }
    return 1; // suppress stderr output
}

int tiffWarningHandler(TIFF *, void *, const char *, const char *, va_list)
{
    return 1; // suppress warning spam on third-party tags
}

struct TiffOptionsGuard
{
    TIFFOpenOptions *opts = nullptr;
    explicit TiffOptionsGuard(TiffErrorState *errState)
    {
        opts = TIFFOpenOptionsAlloc();
        if (opts) {
            TIFFOpenOptionsSetWarnAboutUnknownTags(opts, 0);
            TIFFOpenOptionsSetErrorHandlerExtR(opts, tiffErrorHandler, errState);
            TIFFOpenOptionsSetWarningHandlerExtR(opts, tiffWarningHandler, nullptr);
        }
    }
    ~TiffOptionsGuard()
    {
        if (opts)
            TIFFOpenOptionsFree(opts);
    }
    TiffOptionsGuard(const TiffOptionsGuard &) = delete;
    TiffOptionsGuard &operator=(const TiffOptionsGuard &) = delete;
};

struct TiffFileGuard
{
    TIFF *tif = nullptr;
    explicit TiffFileGuard(TIFF *t = nullptr) : tif(t) {}
    ~TiffFileGuard()
    {
        if (tif)
            TIFFClose(tif);
    }
    void close()
    {
        if (tif) {
            TIFFClose(tif);
            tif = nullptr;
        }
    }
    TiffFileGuard(const TiffFileGuard &) = delete;
    TiffFileGuard &operator=(const TiffFileGuard &) = delete;
};

TIFF *openTiffUtf8(const std::string &fileName, const char *mode, TIFFOpenOptions *opts)
{
#ifdef _WIN32
    int wideLen = MultiByteToWideChar(CP_UTF8, 0, fileName.c_str(), -1, nullptr, 0);
    if (wideLen > 0) {
        std::wstring widePath(static_cast<size_t>(wideLen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, fileName.c_str(), -1, &widePath[0], wideLen);
        return TIFFOpenWExt(widePath.c_str(), mode, opts);
    }
#endif
    return TIFFOpenExt(fileName.c_str(), mode, opts);
}

std::string trimAscii(const std::string &s)
{
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start])))
        ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1])))
        --end;
    return s.substr(start, end - start);
}

std::string toLowerAscii(std::string s)
{
    for (char &ch : s)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

size_t elementSize(GeoTIFF::DataType dt)
{
    switch (dt) {
    case GeoTIFF::DTUINT8:
    case GeoTIFF::DTSINT8:  return 1;
    case GeoTIFF::DTUINT16:
    case GeoTIFF::DTSINT16: return 2;
    case GeoTIFF::DTUINT32:
    case GeoTIFF::DTSINT32:
    case GeoTIFF::DTFLOAT:  return 4;
    case GeoTIFF::DTDOUBLE: return 8;
    default:                return 0;
    }
}

uint16_t bitsPerSample(GeoTIFF::DataType dt)
{
    return static_cast<uint16_t>(elementSize(dt) * 8);
}

uint16_t sampleFormat(GeoTIFF::DataType dt)
{
    switch (dt) {
    case GeoTIFF::DTUINT8:
    case GeoTIFF::DTUINT16:
    case GeoTIFF::DTUINT32: return SAMPLEFORMAT_UINT;
    case GeoTIFF::DTSINT8:
    case GeoTIFF::DTSINT16:
    case GeoTIFF::DTSINT32: return SAMPLEFORMAT_INT;
    case GeoTIFF::DTFLOAT:
    case GeoTIFF::DTDOUBLE: return SAMPLEFORMAT_IEEEFP;
    default:                return SAMPLEFORMAT_VOID;
    }
}

GeoTIFF::DataType dataTypeFromTiff(uint16_t bps, uint16_t fmt)
{
    if (bps == 8) {
        if (fmt == SAMPLEFORMAT_UINT) return GeoTIFF::DTUINT8;
        if (fmt == SAMPLEFORMAT_INT)  return GeoTIFF::DTSINT8;
    } else if (bps == 16) {
        if (fmt == SAMPLEFORMAT_UINT) return GeoTIFF::DTUINT16;
        if (fmt == SAMPLEFORMAT_INT)  return GeoTIFF::DTSINT16;
    } else if (bps == 32) {
        if (fmt == SAMPLEFORMAT_UINT)   return GeoTIFF::DTUINT32;
        if (fmt == SAMPLEFORMAT_INT)    return GeoTIFF::DTSINT32;
        if (fmt == SAMPLEFORMAT_IEEEFP) return GeoTIFF::DTFLOAT;
    } else if (bps == 64) {
        if (fmt == SAMPLEFORMAT_IEEEFP) return GeoTIFF::DTDOUBLE;
    }
    return GeoTIFF::DTUNKNOWN;
}

std::string formatNoDataString(double val, bool isNaN, GeoTIFF::DataType dtype)
{
    if (isNaN || std::isnan(val))
        return "nan";

    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    switch (dtype) {
    case GeoTIFF::DTUINT8:
    case GeoTIFF::DTUINT16:
    case GeoTIFF::DTUINT32:
        oss << static_cast<uint64_t>(val);
        break;
    case GeoTIFF::DTSINT8:
    case GeoTIFF::DTSINT16:
    case GeoTIFF::DTSINT32:
        oss << static_cast<int64_t>(val);
        break;
    case GeoTIFF::DTFLOAT: {
        const float fv = static_cast<float>(val);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", static_cast<double>(fv));
        return buf;
    }
    case GeoTIFF::DTDOUBLE:
    default: {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", val);
        return buf;
    }
    }
    return oss.str();
}

template <typename IntT>
IntT clampDoubleToInt(double v)
{
    if (!std::isfinite(v))
        return std::numeric_limits<IntT>::lowest();
    const double lo = static_cast<double>(std::numeric_limits<IntT>::lowest());
    const double hi = static_cast<double>(std::numeric_limits<IntT>::max());
    if (v <= lo)
        return std::numeric_limits<IntT>::lowest();
    if (v >= hi)
        return std::numeric_limits<IntT>::max();
    return static_cast<IntT>(v);
}

template <typename OutT, typename InT>
OutT clampIntToInt(InT v)
{
    if constexpr (std::is_signed_v<InT> && !std::is_signed_v<OutT>) {
        if (v < 0)
            return 0;
        if (static_cast<uint64_t>(v) > static_cast<uint64_t>(std::numeric_limits<OutT>::max()))
            return std::numeric_limits<OutT>::max();
        return static_cast<OutT>(v);
    } else if constexpr (!std::is_signed_v<InT> && std::is_signed_v<OutT>) {
        if (static_cast<uint64_t>(v) > static_cast<uint64_t>(std::numeric_limits<OutT>::max()))
            return std::numeric_limits<OutT>::max();
        return static_cast<OutT>(v);
    } else {
        if (v < std::numeric_limits<OutT>::lowest())
            return std::numeric_limits<OutT>::lowest();
        if (v > std::numeric_limits<OutT>::max())
            return std::numeric_limits<OutT>::max();
        return static_cast<OutT>(v);
    }
}

} // namespace

// ---------------------------------------------------------------------------
// GeoCrs
// ---------------------------------------------------------------------------

GeoCrs GeoCrs::fromEpsg(int epsgCode, bool geographic)
{
    if (epsgCode <= 0 || epsgCode == GEO_USER_DEFINED || epsgCode > 65535) {
        throw std::runtime_error("GeoCrs::fromEpsg: invalid EPSG code (" +
                                 std::to_string(epsgCode) + ").");
    }

    GeoCrs crs;
    const uint16_t modelType = geographic ? MODEL_TYPE_GEOGRAPHIC : MODEL_TYPE_PROJECTED;
    const uint16_t crsKeyId  = geographic ? GEOKEY_GEOGRAPHICTYPE : GEOKEY_PROJECTEDCSTYPE;
    // KeyIDs must be sorted ascending: 1024, 1025, (2048 or 3072)
    crs.geoKeyDirectory = {
        1, 1, 0, 3,
        GEOKEY_GTMODELTYPE,  0, 1, modelType,
        GEOKEY_GTRASTERTYPE, 0, 1, RASTER_PIXEL_IS_AREA,
        crsKeyId,            0, 1, static_cast<uint16_t>(epsgCode)
    };
    return crs;
}

int GeoCrs::epsgCode() const
{
    if (geoKeyDirectory.size() < 4)
        return 0;
    const uint16_t numKeys = geoKeyDirectory[3];
    if (geoKeyDirectory.size() < 4 + static_cast<size_t>(numKeys) * 4)
        return 0;

    int geographicCode = 0;
    for (uint16_t i = 0; i < numKeys; ++i) {
        const size_t base = 4 + static_cast<size_t>(i) * 4;
        const uint16_t keyId    = geoKeyDirectory[base + 0];
        const uint16_t location = geoKeyDirectory[base + 1];
        const uint16_t count    = geoKeyDirectory[base + 2];
        const uint16_t value    = geoKeyDirectory[base + 3];

        if (location == 0 && count == 1 && value != 0 && value != GEO_USER_DEFINED) {
            if (keyId == GEOKEY_PROJECTEDCSTYPE)
                return static_cast<int>(value);
            if (keyId == GEOKEY_GEOGRAPHICTYPE && geographicCode == 0)
                geographicCode = static_cast<int>(value);
        }
    }
    return geographicCode;
}

std::string GeoCrs::description() const
{
    if (!isValid() || geoKeyDirectory.size() < 4)
        return "none";
    const uint16_t numKeys = geoKeyDirectory[3];
    if (geoKeyDirectory.size() < 4 + static_cast<size_t>(numKeys) * 4)
        return "none";

    uint16_t modelType = 0;
    uint16_t rasterType = 0;
    uint16_t geogEpsg = 0;
    uint16_t projEpsg = 0;
    uint16_t projLinearUnits = 0;
    uint16_t geogAngularUnits = 0;
    std::string gtCitation;
    std::string pcsCitation;
    std::string geogCitation;

    auto extractAscii = [&](uint16_t offset, uint16_t count) -> std::string {
        const size_t avail = geoAsciiParams.size() - offset;
        const size_t len = std::min(static_cast<size_t>(count), avail);
        std::string s = geoAsciiParams.substr(offset, len);
        while (!s.empty() && (s.back() == '\0' || s.back() == '|' ||
                              std::isspace(static_cast<unsigned char>(s.back())))) {
            s.pop_back();
        }
        return trimAscii(s);
    };

    for (uint16_t i = 0; i < numKeys; ++i) {
        const size_t base = 4 + static_cast<size_t>(i) * 4;
        const uint16_t keyId    = geoKeyDirectory[base + 0];
        const uint16_t location = geoKeyDirectory[base + 1];
        const uint16_t count    = geoKeyDirectory[base + 2];
        const uint16_t value    = geoKeyDirectory[base + 3];

        if (location == 0 && count == 1) {
            switch (keyId) {
            case GEOKEY_GTMODELTYPE:        modelType = value; break;
            case GEOKEY_GTRASTERTYPE:       rasterType = value; break;
            case GEOKEY_GEOGRAPHICTYPE:     geogEpsg = value; break;
            case GEOKEY_PROJECTEDCSTYPE:    projEpsg = value; break;
            case GEOKEY_PROJ_LINEAR_UNITS:  projLinearUnits = value; break;
            case GEOKEY_GEOG_ANGULAR_UNITS: geogAngularUnits = value; break;
            default: break;
            }
        } else if (location == TAG_GEOASCIIPARAMS && count > 0 && value < geoAsciiParams.size()) {
            switch (keyId) {
            case GEOKEY_GTCITATION:    gtCitation = extractAscii(value, count); break;
            case GEOKEY_PCS_CITATION:  pcsCitation = extractAscii(value, count); break;
            case GEOKEY_GEOG_CITATION: geogCitation = extractAscii(value, count); break;
            default: break;
            }
        }
    }

    std::string out;
    bool hasEpsg = false;
    if (projEpsg != 0 && projEpsg != GEO_USER_DEFINED) {
        out = "EPSG:" + std::to_string(projEpsg);
        hasEpsg = true;
    } else if (geogEpsg != 0 && geogEpsg != GEO_USER_DEFINED) {
        hasEpsg = true;
        if (projEpsg == GEO_USER_DEFINED)
            out = "custom/user-defined (Geog EPSG:" + std::to_string(geogEpsg) + ")";
        else
            out = "EPSG:" + std::to_string(geogEpsg);
    } else {
        out = "custom/user-defined";
    }

    const std::string &citation = !pcsCitation.empty() ? pcsCitation
                                                       : (!gtCitation.empty() ? gtCitation : geogCitation);
    if (!citation.empty())
        out += ", \"" + citation + "\"";

    std::vector<std::string> meta;
    switch (modelType) {
    case MODEL_TYPE_PROJECTED:  meta.push_back("Projected"); break;
    case MODEL_TYPE_GEOGRAPHIC: meta.push_back("Geographic"); break;
    case MODEL_TYPE_GEOCENTRIC: meta.push_back("Geocentric"); break;
    case GEO_USER_DEFINED:      meta.push_back("UserDefined"); break;
    default: break;
    }

    if (rasterType == RASTER_PIXEL_IS_AREA)
        meta.push_back("PixelIsArea");
    else if (rasterType == RASTER_PIXEL_IS_POINT)
        meta.push_back("PixelIsPoint");

    if (projLinearUnits != 0) {
        if (projLinearUnits == 9001)
            meta.push_back("units: m");
        else if (projLinearUnits == 9002)
            meta.push_back("units: ft");
        else if (projLinearUnits == 9003)
            meta.push_back("units: US survey ft");
        else
            meta.push_back("units: EPSG:" + std::to_string(projLinearUnits));
    } else if (geogAngularUnits != 0) {
        if (geogAngularUnits == 9102)
            meta.push_back("units: deg");
        else if (geogAngularUnits == 9101)
            meta.push_back("units: rad");
        else
            meta.push_back("units: EPSG:" + std::to_string(geogAngularUnits));
    }

    if (!hasEpsg && citation.empty())
        meta.push_back(std::to_string(numKeys) + " GeoKeys");

    if (!meta.empty()) {
        out += " (";
        for (size_t i = 0; i < meta.size(); ++i) {
            if (i > 0)
                out += ", ";
            out += meta[i];
        }
        out += ")";
    }

    return out;
}

bool GeoCrs::isPixelIsPoint() const
{
    if (geoKeyDirectory.size() < 4)
        return false;
    const uint16_t numKeys = geoKeyDirectory[3];
    if (geoKeyDirectory.size() < 4 + static_cast<size_t>(numKeys) * 4)
        return false;

    for (uint16_t i = 0; i < numKeys; ++i) {
        const size_t base = 4 + static_cast<size_t>(i) * 4;
        if (geoKeyDirectory[base + 0] == GEOKEY_GTRASTERTYPE &&
            geoKeyDirectory[base + 1] == 0 &&
            geoKeyDirectory[base + 2] == 1 &&
            geoKeyDirectory[base + 3] == RASTER_PIXEL_IS_POINT) {
            return true;
        }
    }
    return false;
}

int GeoCrs::parseEpsgString(const std::string &str)
{
    std::string s = trimAscii(str);
    if (s.empty())
        return 0;

    bool hadPrefix = false;
    const std::string lower = toLowerAscii(s);
    if (lower.rfind("epsg:", 0) == 0) {
        s = trimAscii(s.substr(5));
        hadPrefix = true;
    }

    if (s.empty())
        throw std::runtime_error("Invalid EPSG specification '" + str + "': missing numeric code.");

    for (char ch : s) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) {
            throw std::runtime_error("Invalid EPSG specification '" + str + "': expected integer or 'EPSG:<code>'.");
        }
    }

    long long code = 0;
    try {
        size_t pos = 0;
        code = std::stoll(s, &pos, 10);
        if (pos != s.size())
            throw std::invalid_argument("trailing characters");
    } catch (const std::exception &) {
        throw std::runtime_error("Invalid EPSG code '" + str + "'.");
    }

    if (code == 0 && !hadPrefix)
        return 0;

    if (code <= 0 || code == GEO_USER_DEFINED || code > 65535) {
        throw std::runtime_error("Invalid EPSG code '" + str + "': must be in 1..65535 (excluding 32767).");
    }
    return static_cast<int>(code);
}

// ---------------------------------------------------------------------------
// GeoTIFF
// ---------------------------------------------------------------------------

GeoCrs GeoTIFF::sDefaultCrs;
std::string GeoTIFF::sDefaultCrsSource;
bool GeoTIFF::sExplicitCrs = false;

GeoTIFF::GeoTIFF()
    : mDType(DTUNKNOWN),
      mCompression(CompressDeflate),
      mOx(0.0),
      mOy(0.0),
      mCellsize(0.0),
      mNcol(0),
      mNrow(0),
      mHasNoData(false),
      mNoDataIsNaN(false),
      mNoDataValue(0.0)
{
}

GeoTIFF::~GeoTIFF() = default;

void GeoTIFF::clearProjection()
{
    sDefaultCrs.clear();
    sDefaultCrsSource.clear();
    sExplicitCrs = false;
}

void GeoTIFF::setDefaultCrs(const GeoCrs &crs, bool isExplicit)
{
    sDefaultCrs = crs;
    sDefaultCrsSource.clear();
    sExplicitCrs = isExplicit && crs.isValid();
}

void GeoTIFF::setDefaultEpsg(int epsgCode, bool geographic)
{
    setDefaultCrs(GeoCrs::fromEpsg(epsgCode, geographic), true);
}

const GeoCrs &GeoTIFF::defaultCrs()
{
    return sDefaultCrs;
}

const std::string &GeoTIFF::defaultCrsSource()
{
    return sDefaultCrsSource;
}

bool GeoTIFF::hasExplicitDefaultCrs()
{
    return sExplicitCrs;
}

double GeoTIFF::defaultNoDataFor(DataType dtype)
{
    switch (dtype) {
    case DTUINT8:  return 255.0;
    case DTSINT8:  return static_cast<double>(std::numeric_limits<int8_t>::lowest());
    case DTUINT16: return 65535.0;
    case DTSINT16: return static_cast<double>(std::numeric_limits<int16_t>::lowest());
    case DTUINT32: return static_cast<double>(std::numeric_limits<uint32_t>::max());
    case DTSINT32: return static_cast<double>(std::numeric_limits<int32_t>::lowest());
    case DTFLOAT:  return static_cast<double>(std::numeric_limits<float>::lowest());
    case DTDOUBLE: return std::numeric_limits<double>::lowest();
    default:       return 0.0;
    }
}

void GeoTIFF::loadImage(const std::string &fileName)
{
    ensureGeoTiffTagsRegistered();

    mBuffer.clear();
    mCrs.clear();
    mDType = DTUNKNOWN;
    mOx = mOy = mCellsize = 0.0;
    mNcol = mNrow = 0;
    mHasNoData = false;
    mNoDataIsNaN = false;
    mNoDataValue = 0.0;

    TiffErrorState errState;
    TiffOptionsGuard opts(&errState);
    TiffFileGuard guard(openTiffUtf8(fileName, "r", opts.opts));
    if (!guard.tif) {
        std::string msg = "GeoTIFF: could not load '" + fileName + "'";
        if (!errState.lastError.empty())
            msg += " (" + errState.lastError + ")";
        throw std::runtime_error(msg);
    }
    TIFF *tif = guard.tif;

    uint32_t width = 0, height = 0;
    if (!TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width) ||
        !TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &height) ||
        width == 0 || height == 0) {
        throw std::runtime_error("GeoTIFF '" + fileName + "': invalid or missing image dimensions.");
    }

    uint16_t samplesPerPixel = 1;
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &samplesPerPixel);
    if (samplesPerPixel != 1) {
        throw std::runtime_error("GeoTIFF '" + fileName + "': expected single-band raster, got " +
                                 std::to_string(samplesPerPixel) + " samples per pixel.");
    }

    uint16_t planarConfig = PLANARCONFIG_CONTIG;
    TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &planarConfig);

    uint16_t bps = 8;
    uint16_t fmt = SAMPLEFORMAT_UINT;
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLEFORMAT, &fmt);
    DataType dt = dataTypeFromTiff(bps, fmt);
    if (dt == DTUNKNOWN) {
        throw std::runtime_error("GeoTIFF '" + fileName + "': unsupported sample type (bits=" +
                                 std::to_string(bps) + ", format=" + std::to_string(fmt) + ").");
    }

    uint16_t orientation = ORIENTATION_TOPLEFT;
    TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &orientation);
    bool isSouthUp = false;
    if (orientation == ORIENTATION_TOPLEFT) {
        isSouthUp = false;
    } else if (orientation == ORIENTATION_BOTLEFT) {
        isSouthUp = true;
    } else {
        throw std::runtime_error("GeoTIFF '" + fileName + "': unsupported TIFF orientation " +
                                 std::to_string(orientation) + ".");
    }

    // --- CRS tags ---
    {
        uint32_t count = 0;
        uint16_t *keys = nullptr;
        if (TIFFGetField(tif, TAG_GEOKEYDIRECTORY, &count, &keys) == 1 && keys && count >= 4) {
            mCrs.geoKeyDirectory.assign(keys, keys + count);
        }
    }
    {
        uint32_t count = 0;
        double *dparams = nullptr;
        if (TIFFGetField(tif, TAG_GEODOUBLEPARAMS, &count, &dparams) == 1 && dparams && count > 0) {
            mCrs.geoDoubleParams.assign(dparams, dparams + count);
        }
    }
    {
        char *ascii = nullptr;
        if (TIFFGetField(tif, TAG_GEOASCIIPARAMS, &ascii) == 1 && ascii) {
            mCrs.geoAsciiParams = ascii;
        }
    }

    // --- Georeferencing (ModelPixelScale + ModelTiepoint, or ModelTransformationTag) ---
    uint32_t scaleCount = 0;
    double *scaleVals = nullptr;
    uint32_t tieCount = 0;
    double *tieVals = nullptr;
    bool hasScale = (TIFFGetField(tif, TAG_MODELPIXELSCALE, &scaleCount, &scaleVals) == 1) &&
                    scaleVals && scaleCount >= 2;
    bool hasTie = (TIFFGetField(tif, TAG_MODELTIEPOINT, &tieCount, &tieVals) == 1) &&
                  tieVals && tieCount >= 6;

    if (hasScale && hasTie) {
        const double sx = scaleVals[0];
        const double sy = scaleVals[1];
        if (!std::isfinite(sx) || !std::isfinite(sy) || sx <= 0.0 || sy <= 0.0) {
            throw std::runtime_error("GeoTIFF '" + fileName + "': invalid ModelPixelScaleTag values.");
        }
        if (std::fabs(sx - sy) > 1e-4 * std::max(1.0, sx)) {
            throw std::runtime_error("GeoTIFF '" + fileName + "': pixel scale in x and y do not match (x: " +
                                     std::to_string(sx) + ", y: " + std::to_string(sy) + ").");
        }
        mCellsize = sx;
        const double tieI = tieVals[0];
        const double tieJ = tieVals[1];
        const double tieX = tieVals[3];
        const double tieY = tieVals[4];
        mOx = tieX - tieI * sx;
        mOy = tieY + tieJ * sy;
    } else {
        uint32_t transCount = 0;
        double *transVals = nullptr;
        if (TIFFGetField(tif, TAG_MODELTRANSFORMATION, &transCount, &transVals) == 1 &&
            transVals && transCount >= 16) {
            if (std::fabs(transVals[1]) > 1e-9 || std::fabs(transVals[4]) > 1e-9) {
                throw std::runtime_error("GeoTIFF '" + fileName +
                                         "': rotated ModelTransformationTag rasters are not supported.");
            }
            const double sx = transVals[0];
            const double sy = -transVals[5];
            if (!std::isfinite(sx) || !std::isfinite(sy) || sx <= 0.0 || sy <= 0.0) {
                throw std::runtime_error("GeoTIFF '" + fileName + "': invalid ModelTransformationTag scale.");
            }
            if (std::fabs(sx - sy) > 1e-4 * std::max(1.0, sx)) {
                throw std::runtime_error("GeoTIFF '" + fileName + "': pixel scale in x and y do not match (x: " +
                                         std::to_string(sx) + ", y: " + std::to_string(sy) + ").");
            }
            mCellsize = sx;
            mOx = transVals[3];
            mOy = transVals[7];
        } else {
            throw std::runtime_error("GeoTIFF '" + fileName +
                                     "' does not contain required georeferencing tags (ModelPixelScaleTag + ModelTiepointTag).");
        }
    }

    if (mCrs.isPixelIsPoint()) {
        mOx -= 0.5 * mCellsize;
        mOy += 0.5 * mCellsize;
    }

    // --- GDAL_NODATA tag ---
    mNoDataValue = defaultNoDataFor(dt);
    char *ndStr = nullptr;
    if (TIFFGetField(tif, TAG_GDAL_NODATA, &ndStr) == 1 && ndStr) {
        const std::string trimmedNd = trimAscii(ndStr);
        if (!trimmedNd.empty()) {
            if (toLowerAscii(trimmedNd) == "nan") {
                mHasNoData = true;
                mNoDataIsNaN = true;
                mNoDataValue = std::numeric_limits<double>::quiet_NaN();
            } else {
                std::istringstream iss(trimmedNd);
                iss.imbue(std::locale::classic());
                double parsed = 0.0;
                if ((iss >> parsed) && (iss >> std::ws).eof() && std::isfinite(parsed)) {
                    mHasNoData = true;
                    mNoDataIsNaN = false;
                    mNoDataValue = parsed;
                }
            }
        }
    }

    // --- Read pixel data (tiled or stripped), converting top-down TIFF rows to south-to-north ---
    const size_t elemSz = elementSize(dt);
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (height != 0 && pixelCount / height != width)
        throw std::runtime_error("GeoTIFF '" + fileName + "': grid dimensions overflow.");
    const size_t totalBytes = pixelCount * elemSz;
    if (elemSz != 0 && totalBytes / elemSz != pixelCount)
        throw std::runtime_error("GeoTIFF '" + fileName + "': buffer size overflow.");

    std::vector<uint8_t> buffer(totalBytes);
    const size_t rowBytes = static_cast<size_t>(width) * elemSz;

    if (TIFFIsTiled(tif)) {
        uint32_t tileW = 0, tileH = 0;
        if (!TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tileW) ||
            !TIFFGetField(tif, TIFFTAG_TILELENGTH, &tileH) ||
            tileW == 0 || tileH == 0) {
            throw std::runtime_error("GeoTIFF '" + fileName + "': invalid tile dimensions.");
        }
        const tmsize_t tileBytes = TIFFTileSize(tif);
        if (tileBytes <= 0 || static_cast<size_t>(tileBytes) < static_cast<size_t>(tileW) * tileH * elemSz) {
            throw std::runtime_error("GeoTIFF '" + fileName + "': invalid TIFFTileSize.");
        }
        std::vector<uint8_t> tileBuf(static_cast<size_t>(tileBytes));
        for (uint32_t ty = 0; ty < height; ty += tileH) {
            const uint32_t copyH = std::min(tileH, height - ty);
            for (uint32_t tx = 0; tx < width; tx += tileW) {
                if (TIFFReadTile(tif, tileBuf.data(), tx, ty, 0, 0) < 0) {
                    std::string msg = "GeoTIFF '" + fileName + "': failed to read tile at (" +
                                      std::to_string(tx) + "," + std::to_string(ty) + ")";
                    if (!errState.lastError.empty())
                        msg += " (" + errState.lastError + ")";
                    throw std::runtime_error(msg);
                }
                const uint32_t copyW = std::min(tileW, width - tx);
                const size_t copyRowBytes = static_cast<size_t>(copyW) * elemSz;
                for (uint32_t dy = 0; dy < copyH; ++dy) {
                    const uint32_t tiffRow = ty + dy;
                    const uint32_t gridY = isSouthUp ? tiffRow : (height - 1 - tiffRow);
                    std::memcpy(buffer.data() + (static_cast<size_t>(gridY) * width + tx) * elemSz,
                                tileBuf.data() + static_cast<size_t>(dy) * tileW * elemSz,
                                copyRowBytes);
                }
            }
        }
    } else {
        (void)planarConfig;
        const tmsize_t scanlineBytes = TIFFScanlineSize(tif);
        if (scanlineBytes <= 0 || static_cast<size_t>(scanlineBytes) < rowBytes) {
            throw std::runtime_error("GeoTIFF '" + fileName + "': invalid TIFFScanlineSize.");
        }
        std::vector<uint8_t> rowBuf(static_cast<size_t>(scanlineBytes));
        for (uint32_t tiffRow = 0; tiffRow < height; ++tiffRow) {
            if (TIFFReadScanline(tif, rowBuf.data(), tiffRow, 0) < 0) {
                std::string msg = "GeoTIFF '" + fileName + "': failed to read scanline " + std::to_string(tiffRow);
                if (!errState.lastError.empty())
                    msg += " (" + errState.lastError + ")";
                throw std::runtime_error(msg);
            }
            const uint32_t gridY = isSouthUp ? tiffRow : (height - 1 - tiffRow);
            std::memcpy(buffer.data() + static_cast<size_t>(gridY) * rowBytes,
                        rowBuf.data(),
                        rowBytes);
        }
    }

    mNcol = width;
    mNrow = height;
    mDType = dt;
    mBuffer = std::move(buffer);

    // Cache CRS from the first loaded GeoTIFF unless an explicit or prior CRS is already active
    if (!sExplicitCrs && !sDefaultCrs.isValid() && mCrs.isValid()) {
        sDefaultCrs = mCrs;
        sDefaultCrsSource = fileName;
    }
}

namespace {

template <typename SrcT, typename DstT, typename IsNullFn>
void convertSamples(const uint8_t *raw, size_t count, DstT *dest, DstT nullVal, IsNullFn isNull)
{
    const SrcT *src = reinterpret_cast<const SrcT *>(raw);
    for (size_t i = 0; i < count; ++i) {
        const SrcT v = src[i];
        dest[i] = isNull(v) ? nullVal : static_cast<DstT>(v);
    }
}

} // namespace

void GeoTIFF::copyToInt32(int32_t *dest, int32_t targetNullValue) const
{
    if (mBuffer.empty() || mDType == DTUNKNOWN)
        throw std::runtime_error("GeoTIFF::copyToInt32: no TIFF image loaded.");
    if (!dest)
        throw std::runtime_error("GeoTIFF::copyToInt32: null destination buffer.");

    const size_t count = static_cast<size_t>(mNcol) * static_cast<size_t>(mNrow);
    const bool checkTag = mHasNoData && !mNoDataIsNaN;
    const double nd = mNoDataValue;

    switch (mDType) {
    case DTUINT8:
        convertSamples<uint8_t>(mBuffer.data(), count, dest, targetNullValue,
                                [=](uint8_t v) { return checkTag && static_cast<double>(v) == nd; });
        break;
    case DTSINT8:
        convertSamples<int8_t>(mBuffer.data(), count, dest, targetNullValue, [=](int8_t v) {
            return checkTag ? (static_cast<double>(v) == nd)
                            : (v == std::numeric_limits<int8_t>::min());
        });
        break;
    case DTUINT16:
        convertSamples<uint16_t>(mBuffer.data(), count, dest, targetNullValue,
                                 [=](uint16_t v) { return checkTag && static_cast<double>(v) == nd; });
        break;
    case DTSINT16:
        convertSamples<int16_t>(mBuffer.data(), count, dest, targetNullValue, [=](int16_t v) {
            return checkTag ? (static_cast<double>(v) == nd)
                            : (v == std::numeric_limits<int16_t>::min());
        });
        break;
    case DTUINT32: {
        const uint32_t *src = reinterpret_cast<const uint32_t *>(mBuffer.data());
        for (size_t i = 0; i < count; ++i) {
            const uint32_t v = src[i];
            if (checkTag && static_cast<double>(v) == nd)
                dest[i] = targetNullValue;
            else
                dest[i] = clampIntToInt<int32_t>(v);
        }
        break;
    }
    case DTSINT32:
        convertSamples<int32_t>(mBuffer.data(), count, dest, targetNullValue, [=](int32_t v) {
            return checkTag ? (static_cast<double>(v) == nd)
                            : (v <= std::numeric_limits<int32_t>::min() + 1);
        });
        break;
    default:
        throw std::runtime_error("GeoTIFF::copyToInt32: expected integer TIFF datatype, got floating-point.");
    }
}

void GeoTIFF::copyToFloat(float *dest, float targetNullValue) const
{
    if (mBuffer.empty() || mDType == DTUNKNOWN)
        throw std::runtime_error("GeoTIFF::copyToFloat: no TIFF image loaded.");
    if (!dest)
        throw std::runtime_error("GeoTIFF::copyToFloat: null destination buffer.");

    const size_t count = static_cast<size_t>(mNcol) * static_cast<size_t>(mNrow);
    const bool checkTag = mHasNoData && !mNoDataIsNaN;
    const double nd = mNoDataValue;
    const float ndFloat = static_cast<float>(nd);

    switch (mDType) {
    case DTUINT8:
        convertSamples<uint8_t>(mBuffer.data(), count, dest, targetNullValue,
                                [=](uint8_t v) { return checkTag && static_cast<double>(v) == nd; });
        break;
    case DTSINT8:
        convertSamples<int8_t>(mBuffer.data(), count, dest, targetNullValue, [=](int8_t v) {
            return checkTag ? (static_cast<double>(v) == nd)
                            : (v == std::numeric_limits<int8_t>::min());
        });
        break;
    case DTUINT16:
        convertSamples<uint16_t>(mBuffer.data(), count, dest, targetNullValue,
                                 [=](uint16_t v) { return checkTag && static_cast<double>(v) == nd; });
        break;
    case DTSINT16:
        convertSamples<int16_t>(mBuffer.data(), count, dest, targetNullValue, [=](int16_t v) {
            return checkTag ? (static_cast<double>(v) == nd)
                            : (v == std::numeric_limits<int16_t>::min());
        });
        break;
    case DTUINT32:
        convertSamples<uint32_t>(mBuffer.data(), count, dest, targetNullValue,
                                 [=](uint32_t v) { return checkTag && static_cast<double>(v) == nd; });
        break;
    case DTSINT32:
        convertSamples<int32_t>(mBuffer.data(), count, dest, targetNullValue, [=](int32_t v) {
            return checkTag ? (static_cast<double>(v) == nd)
                            : (v <= std::numeric_limits<int32_t>::min() + 1);
        });
        break;
    case DTFLOAT:
        convertSamples<float>(mBuffer.data(), count, dest, targetNullValue, [=](float v) {
            if (std::isnan(v))
                return true;
            return checkTag ? (v == ndFloat)
                            : (v <= std::numeric_limits<float>::lowest() * 0.99f);
        });
        break;
    case DTDOUBLE:
        convertSamples<double>(mBuffer.data(), count, dest, targetNullValue, [=](double v) {
            if (std::isnan(v))
                return true;
            return checkTag ? (v == nd)
                            : (v <= std::numeric_limits<double>::lowest() * 0.5);
        });
        break;
    default:
        throw std::runtime_error("GeoTIFF::copyToFloat: unsupported TIFF datatype.");
    }
}

void GeoTIFF::copyToDouble(double *dest, double targetNullValue) const
{
    if (mBuffer.empty() || mDType == DTUNKNOWN)
        throw std::runtime_error("GeoTIFF::copyToDouble: no TIFF image loaded.");
    if (!dest)
        throw std::runtime_error("GeoTIFF::copyToDouble: null destination buffer.");

    const size_t count = static_cast<size_t>(mNcol) * static_cast<size_t>(mNrow);
    const bool checkTag = mHasNoData && !mNoDataIsNaN;
    const double nd = mNoDataValue;
    const float ndFloat = static_cast<float>(nd);

    switch (mDType) {
    case DTUINT8:
        convertSamples<uint8_t>(mBuffer.data(), count, dest, targetNullValue,
                                [=](uint8_t v) { return checkTag && static_cast<double>(v) == nd; });
        break;
    case DTSINT8:
        convertSamples<int8_t>(mBuffer.data(), count, dest, targetNullValue, [=](int8_t v) {
            return checkTag ? (static_cast<double>(v) == nd)
                            : (v == std::numeric_limits<int8_t>::min());
        });
        break;
    case DTUINT16:
        convertSamples<uint16_t>(mBuffer.data(), count, dest, targetNullValue,
                                 [=](uint16_t v) { return checkTag && static_cast<double>(v) == nd; });
        break;
    case DTSINT16:
        convertSamples<int16_t>(mBuffer.data(), count, dest, targetNullValue, [=](int16_t v) {
            return checkTag ? (static_cast<double>(v) == nd)
                            : (v == std::numeric_limits<int16_t>::min());
        });
        break;
    case DTUINT32:
        convertSamples<uint32_t>(mBuffer.data(), count, dest, targetNullValue,
                                 [=](uint32_t v) { return checkTag && static_cast<double>(v) == nd; });
        break;
    case DTSINT32:
        convertSamples<int32_t>(mBuffer.data(), count, dest, targetNullValue, [=](int32_t v) {
            return checkTag ? (static_cast<double>(v) == nd)
                            : (v <= std::numeric_limits<int32_t>::min() + 1);
        });
        break;
    case DTFLOAT:
        convertSamples<float>(mBuffer.data(), count, dest, targetNullValue, [=](float v) {
            if (std::isnan(v))
                return true;
            return checkTag ? (v == ndFloat)
                            : (v <= std::numeric_limits<float>::lowest() * 0.99f);
        });
        break;
    case DTDOUBLE:
        convertSamples<double>(mBuffer.data(), count, dest, targetNullValue, [=](double v) {
            if (std::isnan(v))
                return true;
            return checkTag ? (v == nd)
                            : (v <= std::numeric_limits<double>::lowest() * 0.5);
        });
        break;
    default:
        throw std::runtime_error("GeoTIFF::copyToDouble: unsupported TIFF datatype.");
    }
}

void GeoTIFF::initialize(uint32_t width, uint32_t height,
                         double oxLeft, double oyTop, double cellSize,
                         DataType dtype,
                         std::optional<double> noData,
                         Compression compression)
{
    if (width == 0 || height == 0)
        throw std::runtime_error("GeoTIFF::initialize: width and height must be > 0.");
    if (!std::isfinite(cellSize) || cellSize <= 0.0)
        throw std::runtime_error("GeoTIFF::initialize: cellSize must be finite and > 0.");
    if (!std::isfinite(oxLeft) || !std::isfinite(oyTop))
        throw std::runtime_error("GeoTIFF::initialize: origin coordinates must be finite.");
    if (dtype == DTUNKNOWN || elementSize(dtype) == 0)
        throw std::runtime_error("GeoTIFF::initialize: invalid datatype.");

    const size_t elemSz = elementSize(dtype);
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (pixelCount / height != width || (pixelCount * elemSz) / elemSz != pixelCount)
        throw std::runtime_error("GeoTIFF::initialize: buffer size overflow.");

    mNcol = width;
    mNrow = height;
    mOx = oxLeft;
    mOy = oyTop;
    mCellsize = cellSize;
    mDType = dtype;
    mCompression = compression;
    mCrs = sDefaultCrs;
    setNoData(noData);

    mBuffer.assign(pixelCount * elemSz, 0);
}

void GeoTIFF::setCrs(const GeoCrs &crs)
{
    mCrs = crs;
}

void GeoTIFF::setNoData(std::optional<double> noData)
{
    if (!noData.has_value()) {
        mHasNoData = false;
        mNoDataIsNaN = false;
        mNoDataValue = 0.0;
        return;
    }
    mHasNoData = true;
    if (std::isnan(*noData)) {
        mNoDataIsNaN = true;
        mNoDataValue = std::numeric_limits<double>::quiet_NaN();
    } else {
        mNoDataIsNaN = false;
        mNoDataValue = *noData;
    }
}

void GeoTIFF::setValue(uint32_t ix, uint32_t iy, double value)
{
    if (mBuffer.empty() || ix >= mNcol || iy >= mNrow)
        return;

    const size_t idx = static_cast<size_t>(iy) * mNcol + ix;
    switch (mDType) {
    case DTDOUBLE:
        reinterpret_cast<double *>(mBuffer.data())[idx] = value;
        break;
    case DTFLOAT:
        reinterpret_cast<float *>(mBuffer.data())[idx] = static_cast<float>(value);
        break;
    case DTSINT32: {
        const double v = (std::isnan(value) && mHasNoData && !mNoDataIsNaN) ? mNoDataValue : value;
        reinterpret_cast<int32_t *>(mBuffer.data())[idx] = clampDoubleToInt<int32_t>(v);
        break;
    }
    case DTUINT32: {
        const double v = (std::isnan(value) && mHasNoData && !mNoDataIsNaN) ? mNoDataValue : value;
        reinterpret_cast<uint32_t *>(mBuffer.data())[idx] = clampDoubleToInt<uint32_t>(v);
        break;
    }
    case DTSINT16: {
        const double v = (std::isnan(value) && mHasNoData && !mNoDataIsNaN) ? mNoDataValue : value;
        reinterpret_cast<int16_t *>(mBuffer.data())[idx] = clampDoubleToInt<int16_t>(v);
        break;
    }
    case DTUINT16: {
        const double v = (std::isnan(value) && mHasNoData && !mNoDataIsNaN) ? mNoDataValue : value;
        reinterpret_cast<uint16_t *>(mBuffer.data())[idx] = clampDoubleToInt<uint16_t>(v);
        break;
    }
    case DTSINT8: {
        const double v = (std::isnan(value) && mHasNoData && !mNoDataIsNaN) ? mNoDataValue : value;
        reinterpret_cast<int8_t *>(mBuffer.data())[idx] = clampDoubleToInt<int8_t>(v);
        break;
    }
    case DTUINT8: {
        const double v = (std::isnan(value) && mHasNoData && !mNoDataIsNaN) ? mNoDataValue : value;
        reinterpret_cast<uint8_t *>(mBuffer.data())[idx] = clampDoubleToInt<uint8_t>(v);
        break;
    }
    default:
        throw std::runtime_error("GeoTIFF::setValue(double): invalid TIFF datatype.");
    }
}

void GeoTIFF::setValue(uint32_t ix, uint32_t iy, float value)
{
    if (mBuffer.empty() || ix >= mNcol || iy >= mNrow)
        return;

    const size_t idx = static_cast<size_t>(iy) * mNcol + ix;
    if (mDType == DTFLOAT) {
        reinterpret_cast<float *>(mBuffer.data())[idx] = value;
        return;
    }
    setValue(ix, iy, static_cast<double>(value));
}

void GeoTIFF::setValue(uint32_t ix, uint32_t iy, int32_t value)
{
    if (mBuffer.empty() || ix >= mNcol || iy >= mNrow)
        return;

    const size_t idx = static_cast<size_t>(iy) * mNcol + ix;
    switch (mDType) {
    case DTSINT32:
        reinterpret_cast<int32_t *>(mBuffer.data())[idx] = value;
        break;
    case DTUINT32:
        reinterpret_cast<uint32_t *>(mBuffer.data())[idx] = clampIntToInt<uint32_t>(value);
        break;
    case DTSINT16:
        reinterpret_cast<int16_t *>(mBuffer.data())[idx] = clampIntToInt<int16_t>(value);
        break;
    case DTUINT16:
        reinterpret_cast<uint16_t *>(mBuffer.data())[idx] = clampIntToInt<uint16_t>(value);
        break;
    case DTSINT8:
        reinterpret_cast<int8_t *>(mBuffer.data())[idx] = clampIntToInt<int8_t>(value);
        break;
    case DTUINT8:
        reinterpret_cast<uint8_t *>(mBuffer.data())[idx] = clampIntToInt<uint8_t>(value);
        break;
    case DTFLOAT:
        reinterpret_cast<float *>(mBuffer.data())[idx] = static_cast<float>(value);
        break;
    case DTDOUBLE:
        reinterpret_cast<double *>(mBuffer.data())[idx] = static_cast<double>(value);
        break;
    default:
        throw std::runtime_error("GeoTIFF::setValue(int32_t): invalid TIFF datatype.");
    }
}

void GeoTIFF::setValue(uint32_t ix, uint32_t iy, int16_t value)
{
    setValue(ix, iy, static_cast<int32_t>(value));
}

void GeoTIFF::setValue(uint32_t ix, uint32_t iy, int8_t value)
{
    setValue(ix, iy, static_cast<int32_t>(value));
}

void GeoTIFF::setValue(uint32_t ix, uint32_t iy, uint8_t value)
{
    setValue(ix, iy, static_cast<int32_t>(value));
}

bool GeoTIFF::saveToFile(const std::string &fileName)
{
    struct BufferReleaser {
        std::vector<uint8_t> &buf;
        ~BufferReleaser() { std::vector<uint8_t>().swap(buf); }
    } releaser{mBuffer};

    if (mBuffer.empty() || mNcol == 0 || mNrow == 0 || mDType == DTUNKNOWN)
        return false;

    ensureGeoTiffTagsRegistered();

    const size_t elemSz = elementSize(mDType);
    const size_t rowBytes = static_cast<size_t>(mNcol) * elemSz;
    const uint64_t rawBytes = static_cast<uint64_t>(rowBytes) * static_cast<uint64_t>(mNrow);
    const char *mode = (rawBytes > 3500000000ULL) ? "w8" : "w";

    TiffErrorState errState;
    TiffOptionsGuard opts(&errState);
    TiffFileGuard guard(openTiffUtf8(fileName, mode, opts.opts));
    if (!guard.tif)
        return false;

    TIFF *tif = guard.tif;
    const uint16_t bps = bitsPerSample(mDType);
    const uint16_t fmt = sampleFormat(mDType);

    if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, mNcol) ||
        !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, mNrow) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(1)) ||
        !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, fmt) ||
        !TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT) ||
        !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
        !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK)) {
        return false;
    }

    const uint32_t targetRows = static_cast<uint32_t>(std::max<size_t>(1, 65536U / std::max<size_t>(1, rowBytes)));
    const uint32_t rowsPerStrip = std::min(mNrow, targetRows);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip);

    uint16_t tiffCompression = COMPRESSION_NONE;
    if (mCompression == CompressDeflate)
        tiffCompression = COMPRESSION_ADOBE_DEFLATE;
    else if (mCompression == CompressLZW)
        tiffCompression = COMPRESSION_LZW;

    if (!TIFFSetField(tif, TIFFTAG_COMPRESSION, tiffCompression))
        return false;

    if (tiffCompression == COMPRESSION_ADOBE_DEFLATE || tiffCompression == COMPRESSION_LZW) {
        if (mDType == DTFLOAT || mDType == DTDOUBLE) {
            TIFFSetField(tif, TIFFTAG_PREDICTOR, PREDICTOR_FLOATINGPOINT);
        } else if (mDType == DTUINT16 || mDType == DTSINT16 ||
                   mDType == DTUINT32 || mDType == DTSINT32) {
            TIFFSetField(tif, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL);
        }
    }

    // Affine transform tags
    const double pixelScale[3] = { mCellsize, mCellsize, 0.0 };
    const double tiepoint[6]   = { 0.0, 0.0, 0.0, mOx, mOy, 0.0 };
    if (!TIFFSetField(tif, TAG_MODELPIXELSCALE, uint32_t(3), pixelScale) ||
        !TIFFSetField(tif, TAG_MODELTIEPOINT, uint32_t(6), tiepoint)) {
        return false;
    }

    // Optional CRS GeoKeys
    if (mCrs.isValid()) {
        if (!TIFFSetField(tif, TAG_GEOKEYDIRECTORY,
                          static_cast<uint32_t>(mCrs.geoKeyDirectory.size()),
                          mCrs.geoKeyDirectory.data())) {
            return false;
        }
        if (!mCrs.geoDoubleParams.empty()) {
            if (!TIFFSetField(tif, TAG_GEODOUBLEPARAMS,
                              static_cast<uint32_t>(mCrs.geoDoubleParams.size()),
                              mCrs.geoDoubleParams.data())) {
                return false;
            }
        }
        if (!mCrs.geoAsciiParams.empty()) {
            if (!TIFFSetField(tif, TAG_GEOASCIIPARAMS, mCrs.geoAsciiParams.c_str()))
                return false;
        }
    }

    // Optional GDAL_NODATA tag
    if (mHasNoData) {
        const std::string ndStr = formatNoDataString(mNoDataValue, mNoDataIsNaN, mDType);
        if (!TIFFSetField(tif, TAG_GDAL_NODATA, ndStr.c_str()))
            return false;
    }

    // Write scanlines top-down (tiffRow 0 = north), reading from south-up buffer.
    // Copy into rowBuf because floating-point/horizontal predictors mutate the passed buffer in place.
    std::vector<uint8_t> rowBuf(rowBytes);
    for (uint32_t tiffRow = 0; tiffRow < mNrow; ++tiffRow) {
        const uint32_t gridY = mNrow - 1 - tiffRow;
        std::memcpy(rowBuf.data(),
                    mBuffer.data() + static_cast<size_t>(gridY) * rowBytes,
                    rowBytes);
        if (TIFFWriteScanline(tif, rowBuf.data(), tiffRow, 0) < 0)
            return false;
    }

    if (!TIFFWriteDirectory(tif))
        return false;

    guard.close();
    return true;
}
