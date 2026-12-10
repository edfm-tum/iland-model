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

#ifndef GEOTIFF_H
#define GEOTIFF_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

/**
 * @brief Raw GeoTIFF CRS metadata container (GeoKeyDirectory, GeoDoubleParams, GeoAsciiParams).
 * Kept Qt-free and libtiff-header-free so it can be shared between iLand and SVD.
 */
struct GeoCrs
{
    std::vector<uint16_t> geoKeyDirectory; // Tag 34735 (GeoKeyDirectoryTag)
    std::vector<double>   geoDoubleParams; // Tag 34736 (GeoDoubleParamsTag)
    std::string           geoAsciiParams;  // Tag 34737 (GeoAsciiParamsTag)

    bool isValid() const { return !geoKeyDirectory.empty(); }
    void clear()
    {
        geoKeyDirectory.clear();
        geoDoubleParams.clear();
        geoAsciiParams.clear();
    }

    bool operator==(const GeoCrs &other) const
    {
        return geoKeyDirectory == other.geoKeyDirectory &&
               geoDoubleParams == other.geoDoubleParams &&
               geoAsciiParams == other.geoAsciiParams;
    }
    bool operator!=(const GeoCrs &other) const { return !(*this == other); }

    /// Build minimal GeoKeys from an EPSG code (e.g. 32633, 31255, or 4326 with geographic=true).
    /// Writes GTModelTypeGeoKey, GTRasterTypeGeoKey=PixelIsArea (1), and Projected/Geographic EPSG key.
    static GeoCrs fromEpsg(int epsgCode, bool geographic = false);

    /// Extract EPSG code from geoKeyDirectory if present (0 if absent or user-defined/custom).
    int epsgCode() const;

    /// Human-readable CRS summary (e.g., "EPSG:32633 (Projected, PixelIsArea)" or "none").
    std::string description() const;

    /// Returns true when GTRasterTypeGeoKey (1025) is explicitly RasterPixelIsPoint (2).
    bool isPixelIsPoint() const;

    /// Parse "32633" or "EPSG:32633" (case-insensitive). Returns 0 for empty or "0"; throws std::runtime_error if invalid.
    static int parseEpsgString(const std::string &str);
};

/**
 * @brief Lightweight, cross-platform GeoTIFF reader/writer backed by static libtiff + zlib.
 *
 * Internal pixel buffers are stored south-to-north (row 0 = south), matching Grid<T> indexing,
 * and flipped automatically to/from TIFF's top-down row order during I/O.
 */
class GeoTIFF
{
public:
    enum DataType {
        DTUNKNOWN = 0,
        DTUINT8   = 1,
        DTSINT8   = 2,
        DTUINT16  = 3,
        DTSINT16  = 4,
        DTUINT32  = 5,
        DTSINT32  = 6,
        DTFLOAT   = 7,
        DTDOUBLE  = 8
    };
    using TIFDatatype = DataType; // backward-compatible alias

    enum Compression {
        CompressNone = 0,
        CompressLZW,
        CompressDeflate // zlib DEFLATE + horizontal (int) / floating-point (float) predictor
    };

    GeoTIFF();
    ~GeoTIFF();
    GeoTIFF(const GeoTIFF &) = delete;
    GeoTIFF &operator=(const GeoTIFF &) = delete;

    // --- Default CRS (replaces static FreeImage projection template) ---
    static void clearProjection();
    static void setDefaultCrs(const GeoCrs &crs, bool isExplicit = true);
    static void setDefaultEpsg(int epsgCode, bool geographic = false);
    static const GeoCrs &defaultCrs();
    static const std::string &defaultCrsSource();
    static bool hasExplicitDefaultCrs();

    // --- Reading (UTF-8 path; internally uses TIFFOpenWExt on Windows) ---
    /// Loads metadata + raster pixels (stripped & tiled, uncompressed/LZW/DEFLATE/PackBits,
    /// predictors 1/2/3, BigTIFF, ModelPixelScale+Tiepoint or ModelTransformationTag, GDAL_NODATA).
    /// Caches CRS into defaultCrs() only if no CRS (explicit or inferred) is set yet.
    void loadImage(const std::string &fileName);

    /// Copy pixels into caller-provided south-to-north buffer (width * height elements).
    /// Maps GDAL_NODATA (and NaN for floating-point sources) to targetNullValue.
    void copyToInt32(int32_t *dest, int32_t targetNullValue) const;
    void copyToFloat(float *dest, float targetNullValue) const;
    void copyToDouble(double *dest, double targetNullValue) const;

    // --- Writing (works with or without a previously loaded template .tif) ---
    /// Allocate write buffer with explicit georeferencing and NoData.
    /// Does not require any previously loaded template TIFF.
    void initialize(uint32_t width, uint32_t height,
                    double oxLeft, double oyTop, double cellSize,
                    DataType dtype,
                    std::optional<double> noData = std::nullopt,
                    Compression compression = CompressDeflate);

    /// Override CRS for this file (defaults to GeoTIFF::defaultCrs(), or omitted if empty).
    void setCrs(const GeoCrs &crs);
    /// Override GDAL_NODATA value for this file (pass std::nullopt to omit GDAL_NODATA tag).
    void setNoData(std::optional<double> noData);

    // South-to-north pixel setters (iy = 0 is south row, matching Grid<T>)
    void setValue(uint32_t ix, uint32_t iy, double value);
    void setValue(uint32_t ix, uint32_t iy, float value);
    void setValue(uint32_t ix, uint32_t iy, int32_t value);
    void setValue(uint32_t ix, uint32_t iy, int16_t value);
    void setValue(uint32_t ix, uint32_t iy, int8_t value);
    void setValue(uint32_t ix, uint32_t iy, uint8_t value);

    /// Write TIFF + GeoTIFF tags (33550, 33922, optional 34735/34736/34737, optional 42113) and release buffer.
    bool saveToFile(const std::string &fileName);

    // --- Metadata Getters ---
    double ox() const { return mOx; }               ///< West (left) edge in world CRS
    double oy() const { return mOy; }               ///< North (top) edge in world CRS
    double cellsize() const { return mCellsize; }
    uint32_t ncol() const { return mNcol; }
    uint32_t nrow() const { return mNrow; }
    DataType dataType() const { return mDType; }
    bool hasNoData() const { return mHasNoData; }
    double noDataValue() const { return mNoDataValue; }
    bool noDataIsNaN() const { return mNoDataIsNaN; }
    const GeoCrs &crs() const { return mCrs; }

    static double defaultNoDataFor(DataType dtype);

private:
    static GeoCrs sDefaultCrs;
    static std::string sDefaultCrsSource;
    static bool sExplicitCrs;

    std::vector<uint8_t> mBuffer; // South-to-north raw samples matching mDType
    DataType mDType;
    Compression mCompression;

    double mOx;
    double mOy;
    double mCellsize;
    uint32_t mNcol;
    uint32_t mNrow;

    bool mHasNoData;
    bool mNoDataIsNaN;
    double mNoDataValue;

    GeoCrs mCrs;
};

#endif // GEOTIFF_H
