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

#include "standinitgrids.h"

#include <QRegularExpression>
#include <QSet>
#include <QtCore>
#include <algorithm>
#include <cmath>
#include <functional>

#include "csvfile.h"
#include "exception.h"
#include "expression.h"
#include "gisgrid.h"
#include "global.h"
#include "globalsettings.h"
#include "mapgrid.h"
#include "model.h"
#include "species.h"
#include "speciesset.h"

// ============================================================================
// SumTree
// ============================================================================

void SumTree::resize(int n)
{
    mN = std::max(0, n);
    mP = 1;
    int target = std::max(1, mN);
    while (mP < target)
        mP <<= 1;
    mTree.assign(static_cast<size_t>(2 * mP), 0.0);
}

void SumTree::setLeaf(int idx, double w)
{
    if (idx < 0 || idx >= mN)
        return;
    mTree[static_cast<size_t>(mP + idx)] = (w > 0.0 && std::isfinite(w)) ? w : 0.0;
}

void SumTree::build()
{
    for (int i = mP - 1; i >= 1; --i) {
        mTree[static_cast<size_t>(i)] =
            mTree[static_cast<size_t>(2 * i)] + mTree[static_cast<size_t>(2 * i + 1)];
    }
}

void SumTree::update(int idx, double newW)
{
    if (idx < 0 || idx >= mN)
        return;
    int i = mP + idx;
    mTree[static_cast<size_t>(i)] = (newW > 0.0 && std::isfinite(newW)) ? newW : 0.0;
    for (i >>= 1; i >= 1; i >>= 1) {
        mTree[static_cast<size_t>(i)] =
            mTree[static_cast<size_t>(2 * i)] + mTree[static_cast<size_t>(2 * i + 1)];
    }
}

int SumTree::sample(double u01) const
{
    if (mN <= 0 || mTree.size() <= 1 || mTree[1] <= 0.0)
        return 0;

    double r = std::clamp(u01, 0.0, 0.999999999999) * mTree[1];
    int idx = 1;
    while (idx < mP) {
        int left = idx << 1;
        double wLeft = mTree[static_cast<size_t>(left)];
        double wRight = mTree[static_cast<size_t>(left + 1)];
        // Stay on left branch if right child has zero weight (avoids float rounding onto 0-leaves).
        if (r < wLeft || wRight <= 0.0) {
            idx = left;
        } else {
            r -= wLeft;
            idx = left + 1;
        }
    }
    return std::clamp(idx - mP, 0, mN - 1);
}

// ============================================================================
// InitHeightGrid
// ============================================================================

bool InitHeightGrid::loadFromFile(const QString &fileName)
{
    GisGrid gis;
    if (!gis.loadFromFile(fileName))
        return false;

    Model *model = GlobalSettings::instance()->model();
    if (!model || !model->heightGrid() || model->heightGrid()->isEmpty())
        throw IException("InitHeightGrid::loadFromFile: no valid model heightGrid available.");

    HeightGrid *hGrid = model->heightGrid();
    mGrid.clear();
    mGrid.setup(hGrid->metricRect(), hGrid->cellsize());

    const QRectF &world = model->extent();
    for (int i = 0; i < mGrid.count(); ++i) {
        QPointF p = mGrid.cellCenterPoint(mGrid.indexOf(i));
        double val = gis.value(p);
        if (std::isfinite(val) && val >= 0.0 && val != gis.noDataValue() && world.contains(p))
            mGrid.valueAtIndex(i) = static_cast<float>(val);
        else
            mGrid.valueAtIndex(i) = -1.f;
    }
    return true;
}

bool InitHeightGrid::loadFromMapGrid(const MapGrid &mg)
{
    if (!mg.isValid())
        return false;

    const Grid<int> &src = mg.grid();
    mGrid.clear();
    mGrid.setup(src.metricRect(), src.cellsize());
    for (int i = 0; i < mGrid.count(); ++i) {
        int val = src.constValueAtIndex(i);
        mGrid.valueAtIndex(i) = (val >= 0) ? static_cast<float>(val) : -1.f;
    }
    return true;
}

void InitHeightGrid::setupFromGrid(const Grid<float> &src)
{
    mGrid.clear();
    mGrid.setup(src);
    mGrid.copy(src);
}

float InitHeightGrid::valueAtIndex(const QPoint &idx) const
{
    if (mGrid.isEmpty() || !mGrid.isIndexValid(idx))
        return -1.f;
    return mGrid.constValueAtIndex(idx);
}

// ============================================================================
// InitSpeciesGrid
// ============================================================================

namespace {

bool tryParseHeaderClassCode(const QString &header, int &outCode)
{
    QString trimmed = header.trimmed();
    bool ok = false;
    int direct = trimmed.toInt(&ok);
    if (ok) {
        outCode = direct;
        return true;
    }
    static const QRegularExpression prefixRe(QStringLiteral("^(-?\\d+)[_:\\s-]"));
    QRegularExpressionMatch m = prefixRe.match(trimmed);
    if (m.hasMatch()) {
        int val = m.captured(1).toInt(&ok);
        if (ok) {
            outCode = val;
            return true;
        }
    }
    return false;
}

} // namespace

void InitSpeciesGrid::loadMapping(const QString &csvFileName, const SpeciesSet *speciesSet)
{
    if (!QFile::exists(csvFileName))
        throw IException(QString("Species mapping file '%1' does not exist.").arg(csvFileName));
    QString content = Helper::loadTextFile(csvFileName);
    loadMappingFromContent(content, speciesSet, csvFileName);
}

void InitSpeciesGrid::loadMappingFromContent(const QString &csvContent, const SpeciesSet *speciesSet,
                                             const QString &sourceName)
{
    if (!speciesSet || speciesSet->count() <= 0)
        throw IException("InitSpeciesGrid::loadMapping: no active species set available.");

    QVector<QPair<QString, bool>> speciesInfo(speciesSet->count());
    QVector<bool> hasActive(speciesSet->count(), false);
    for (const Species *sp : speciesSet->activeSpecies()) {
        if (sp && sp->index() >= 0 && sp->index() < speciesSet->count()) {
            speciesInfo[sp->index()] = qMakePair(sp->id(), sp->isConiferous());
            hasActive[sp->index()] = true;
        }
    }
    // Fill any inactive slots with empty id so indices stay aligned.
    for (int i = 0; i < speciesInfo.size(); ++i) {
        if (!hasActive[i])
            speciesInfo[i] = qMakePair(QString(), false);
    }
    loadMappingFromContent(csvContent, speciesInfo, sourceName);
}

void InitSpeciesGrid::loadMappingFromContent(const QString &csvContent,
                                             const QVector<QPair<QString, bool>> &speciesInfo,
                                             const QString &sourceName)
{
    const QString srcLabel = sourceName.isEmpty() ? QStringLiteral("<inline>") : sourceName;
    CSVFile csv;
    if (!csv.loadFromString(csvContent) || csv.rowCount() <= 0 || csv.colCount() < 2) {
        throw IException(QString("Species mapping file '%1' is empty or invalid (needs 'species' and >=1 RS class column).")
                             .arg(srcLabel));
    }

    const QStringList captions = csv.captions();
    int spCol = -1;
    for (int c = 0; c < captions.size(); ++c) {
        if (captions[c].trimmed().compare(QStringLiteral("species"), Qt::CaseInsensitive) == 0) {
            spCol = c;
            break;
        }
    }
    if (spCol < 0)
        spCol = 0;

    QVector<int> classCsvCols;
    mClassNames.clear();
    for (int c = 0; c < csv.colCount(); ++c) {
        if (c == spCol)
            continue;
        classCsvCols.push_back(c);
        mClassNames.push_back(captions[c].trimmed());
    }
    if (classCsvCols.isEmpty())
        throw IException(QString("Species mapping file '%1' contains no RS class columns.").arg(srcLabel));

    mClassCount = classCsvCols.size();
    mCodeToCol.clear();

    // Locate optional 'code' row mapping columns to raster integer codes.
    int codeRow = -1;
    for (int r = 0; r < csv.rowCount(); ++r) {
        QString key = csv.value(r, spCol).toString().trimmed().toLower();
        if (key == QLatin1String("code") || key == QLatin1String("_code")) {
            codeRow = r;
            break;
        }
    }

    for (int k = 0; k < mClassCount; ++k) {
        int code = 0;
        if (codeRow >= 0) {
            QString rawCode = csv.value(codeRow, classCsvCols[k]).toString().trimmed();
            bool ok = false;
            code = rawCode.toInt(&ok);
            if (!ok) {
                throw IException(QString("Species mapping file '%1': invalid integer code '%2' for RS class '%3'.")
                                     .arg(srcLabel, rawCode, mClassNames[k]));
            }
        } else {
            if (!tryParseHeaderClassCode(mClassNames[k], code)) {
                throw IException(QString("Species mapping file '%1' has no 'code' row and header '%2' does not start with an integer code.")
                                     .arg(srcLabel, mClassNames[k]));
            }
        }
        if (mCodeToCol.contains(code)) {
            throw IException(QString("Species mapping file '%1': duplicate raster code %2.")
                                 .arg(srcLabel)
                                 .arg(code));
        }
        mCodeToCol.insert(code, k);
    }

    // Build species id lookup map from speciesInfo.
    mSpeciesCount = speciesInfo.size();
    QHash<QString, int> idToIndex;
    for (int i = 0; i < mSpeciesCount; ++i) {
        if (!speciesInfo[i].first.isEmpty())
            idToIndex.insert(speciesInfo[i].first, i);
    }

    mAffinity.assign(static_cast<size_t>(mSpeciesCount * mClassCount), 0.0f);
    QVector<bool> hasRow(mSpeciesCount, false);

    bool hasConiferFallback = false;
    bool hasBroadleafFallback = false;
    bool hasDefaultFallback = false;
    std::vector<float> coniferFallback(static_cast<size_t>(mClassCount), 0.0f);
    std::vector<float> broadleafFallback(static_cast<size_t>(mClassCount), 0.0f);
    std::vector<float> defaultFallback(static_cast<size_t>(mClassCount), 0.0f);

    auto parseAffinityRow = [&](int row, std::vector<float> &dest, size_t offset) {
        for (int k = 0; k < mClassCount; ++k) {
            QString valStr = csv.value(row, classCsvCols[k]).toString().trimmed();
            bool ok = false;
            double v = valStr.toDouble(&ok);
            if (!ok || !std::isfinite(v) || v < 0.0 || v > 1.0) {
                throw IException(QString("Species mapping file '%1': invalid affinity value '%2' at row %3, class '%4' (expected 0..1).")
                                     .arg(srcLabel, valStr)
                                     .arg(row + 1)
                                     .arg(mClassNames[k]));
            }
            dest[offset + static_cast<size_t>(k)] = static_cast<float>(v);
        }
    };

    for (int r = 0; r < csv.rowCount(); ++r) {
        if (r == codeRow)
            continue;
        QString spKey = csv.value(r, spCol).toString().trimmed();
        if (spKey.isEmpty() || spKey.startsWith('#'))
            continue;

        QString lowerKey = spKey.toLower();
        if (lowerKey == QLatin1String("*conifer")) {
            parseAffinityRow(r, coniferFallback, 0);
            hasConiferFallback = true;
        } else if (lowerKey == QLatin1String("*broadleaved") || lowerKey == QLatin1String("*broadleaf")) {
            parseAffinityRow(r, broadleafFallback, 0);
            hasBroadleafFallback = true;
        } else if (lowerKey == QLatin1String("*default")) {
            parseAffinityRow(r, defaultFallback, 0);
            hasDefaultFallback = true;
        } else if (idToIndex.contains(spKey)) {
            int idx = idToIndex.value(spKey);
            parseAffinityRow(r, mAffinity, static_cast<size_t>(idx * mClassCount));
            hasRow[idx] = true;
        } else {
            // Reusable RS-product mapping files may include species not active in this project.
            qDebug() << "InitSpeciesGrid: ignoring non-active species" << spKey << "in mapping" << srcLabel;
        }
    }

    for (int i = 0; i < mSpeciesCount; ++i) {
        if (speciesInfo[i].first.isEmpty() || hasRow[i])
            continue;

        const bool isConifer = speciesInfo[i].second;
        const std::vector<float> *fb = nullptr;
        if (isConifer && hasConiferFallback)
            fb = &coniferFallback;
        else if (!isConifer && hasBroadleafFallback)
            fb = &broadleafFallback;
        else if (hasDefaultFallback)
            fb = &defaultFallback;

        if (!fb) {
            throw IException(QString("Species mapping file '%1' is missing species '%2' (and provides no matching fallback row *conifer/*broadleaved/*default).")
                                 .arg(srcLabel, speciesInfo[i].first));
        }
        std::copy(fb->begin(), fb->end(), mAffinity.begin() + static_cast<ptrdiff_t>(i * mClassCount));
    }
}

bool InitSpeciesGrid::loadRaster(const QString &fileName)
{
    GisGrid gis;
    if (!gis.loadFromFile(fileName))
        return false;

    Model *model = GlobalSettings::instance()->model();
    if (!model || !model->heightGrid() || model->heightGrid()->isEmpty())
        throw IException("InitSpeciesGrid::loadRaster: no valid model heightGrid available.");

    HeightGrid *hGrid = model->heightGrid();
    mCatGrid.clear();
    mCatGrid.setup(hGrid->metricRect(), hGrid->cellsize());

    const QRectF &world = model->extent();
    int mapped = 0;
    int unmapped = 0;
    QSet<int> unmappedCodes;

    for (int i = 0; i < mCatGrid.count(); ++i) {
        QPointF p = mCatGrid.cellCenterPoint(mCatGrid.indexOf(i));
        double v = gis.value(p);
        if (world.contains(p) && std::isfinite(v) && v != gis.noDataValue() && v != -1.0) {
            int code = qRound(v);
            auto it = mCodeToCol.constFind(code);
            if (it != mCodeToCol.constEnd()) {
                mCatGrid.valueAtIndex(i) = static_cast<int16_t>(it.value());
                ++mapped;
            } else {
                mCatGrid.valueAtIndex(i) = -1;
                ++unmapped;
                if (unmappedCodes.size() < 10)
                    unmappedCodes.insert(code);
            }
        } else {
            mCatGrid.valueAtIndex(i) = -1;
        }
    }

    if (unmapped > 0) {
        QStringList codesStr;
        for (int c : std::as_const(unmappedCodes))
            codesStr << QString::number(c);
        qWarning() << "InitSpeciesGrid: raster" << fileName << "had" << unmapped
                   << "pixels with unmapped codes (e.g." << codesStr.join(", ") << "); treated as NoData.";
    }
    if (logLevelInfo())
        qDebug() << "InitSpeciesGrid: loaded" << fileName << "- mapped pixels:" << mapped << "unmapped/NoData:" << (mCatGrid.count() - mapped);

    return true;
}

void InitSpeciesGrid::setupFromCodeGrid(const Grid<int> &codeGrid)
{
    mCatGrid.clear();
    mCatGrid.setup(codeGrid.metricRect(), codeGrid.cellsize());
    for (int i = 0; i < mCatGrid.count(); ++i) {
        int code = codeGrid.constValueAtIndex(i);
        auto it = mCodeToCol.constFind(code);
        mCatGrid.valueAtIndex(i) = (it != mCodeToCol.constEnd()) ? static_cast<int16_t>(it.value()) : static_cast<int16_t>(-1);
    }
}

void InitSpeciesGrid::computeStandScores(const QVector<QPoint> &pixelOffsets,
                                           const QVector<int> &standSpeciesIndices,
                                           bool normalizeOrphans,
                                           std::vector<float> &outScores) const
{
    const int S = standSpeciesIndices.size();
    const int M = pixelOffsets.size();
    outScores.assign(static_cast<size_t>(S * M), 1.0f);
    if (S == 0 || M == 0 || !isValid())
        return;

    std::vector<int16_t> cols(static_cast<size_t>(M), -1);
    for (int j = 0; j < M; ++j) {
        const QPoint &px = pixelOffsets[j];
        if (mCatGrid.isIndexValid(px))
            cols[static_cast<size_t>(j)] = mCatGrid.constValueAtIndex(px);
    }

    // calc max affinity for each RS code based on initialized species
    std::vector<float> colMax(static_cast<size_t>(mClassCount), 1.0f);
    std::vector<uint8_t> colAllZero(static_cast<size_t>(mClassCount), 0);
    if (normalizeOrphans) {
        for (int k = 0; k < mClassCount; ++k) {
            float mx = 0.0f;
            for (int s = 0; s < S; ++s) {
                int sp = standSpeciesIndices[s];
                if (sp >= 0 && sp < mSpeciesCount)
                    mx = std::max(mx, mAffinity[static_cast<size_t>(sp * mClassCount + k)]);
            }
            if (mx > 0.0f)
                colMax[static_cast<size_t>(k)] = mx;
            else
                colAllZero[static_cast<size_t>(k)] = 1;
        }
    }

    for (int s = 0; s < S; ++s) {
        const int sp = standSpeciesIndices[s];
        if (sp < 0 || sp >= mSpeciesCount)
            continue;

        double sumClassified = 0.0;
        int nClassified = 0;
        const size_t rowBase = static_cast<size_t>(s * M);
        const size_t affBase = static_cast<size_t>(sp * mClassCount);

        for (int j = 0; j < M; ++j) {
            int16_t col = cols[static_cast<size_t>(j)];
            if (col >= 0 && col < mClassCount) {
                float val = colAllZero[static_cast<size_t>(col)]
                                ? 1.0f
                                : (mAffinity[affBase + static_cast<size_t>(col)] / colMax[static_cast<size_t>(col)]);
                outScores[rowBase + static_cast<size_t>(j)] = val;
                sumClassified += val;
                ++nClassified;
            }
        }

        const float meanScore = (nClassified > 0) ? static_cast<float>(sumClassified / nClassified) : 1.0f;
        for (int j = 0; j < M; ++j) {
            int16_t col = cols[static_cast<size_t>(j)];
            if (col < 0 || col >= mClassCount)
                outScores[rowBase + static_cast<size_t>(j)] = meanScore;
        }
    }
}

// ============================================================================
// AdultSpeciesGrid
// ============================================================================

void AdultSpeciesGrid::setup(const QRectF &metricRect, double cellsize, int speciesCount)
{
    if (metricRect.isNull() || cellsize <= 0.0 || speciesCount <= 0) {
        mSizeX = mSizeY = mSpeciesCount = 0;
        mBits.clear();
        return;
    }
    int dx = static_cast<int>(metricRect.width() / cellsize);
    if (metricRect.left() + cellsize * dx < metricRect.right())
        ++dx;
    int dy = static_cast<int>(metricRect.height() / cellsize);
    if (metricRect.top() + cellsize * dy < metricRect.bottom())
        ++dy;

    mSizeX = dx;
    mSizeY = dy;
    mSpeciesCount = speciesCount;
    mWordsPerCell = std::max(1, (speciesCount + 63) / 64);
    mBits.assign(static_cast<size_t>(mSizeX) * static_cast<size_t>(mSizeY) * static_cast<size_t>(mWordsPerCell), 0ULL);
}

void AdultSpeciesGrid::mark(const QPoint &px10m, int spIdx)
{
    if (!isValid() || spIdx < 0 || spIdx >= mSpeciesCount)
        return;
    if (px10m.x() < 0 || px10m.x() >= mSizeX || px10m.y() < 0 || px10m.y() >= mSizeY)
        return;

    size_t base = (static_cast<size_t>(px10m.y()) * static_cast<size_t>(mSizeX) + static_cast<size_t>(px10m.x()))
                  * static_cast<size_t>(mWordsPerCell);
    mBits[base + static_cast<size_t>(spIdx / 64)] |= (1ULL << (spIdx % 64));
}

bool AdultSpeciesGrid::hasSpecies(int x, int y, int spIdx) const
{
    if (x < 0 || x >= mSizeX || y < 0 || y >= mSizeY)
        return false;
    size_t base = (static_cast<size_t>(y) * static_cast<size_t>(mSizeX) + static_cast<size_t>(x))
                  * static_cast<size_t>(mWordsPerCell);
    return (mBits[base + static_cast<size_t>(spIdx / 64)] & (1ULL << (spIdx % 64))) != 0ULL;
}

double AdultSpeciesGrid::seedWeight(const QPoint &px10m, int spIdx, double baseWeight) const
{
    if (!isValid() || baseWeight >= 1.0 || spIdx < 0 || spIdx >= mSpeciesCount)
        return 1.0;

    const double base = std::clamp(baseWeight, 0.0, 1.0);
    if (hasSpecies(px10m.x(), px10m.y(), spIdx))
        return 1.0;

    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0)
                continue;
            if (hasSpecies(px10m.x() + dx, px10m.y() + dy, spIdx))
                return base + 0.55 * (1.0 - base);
        }
    }
    return base;
}

// ============================================================================
// StandInitMath
// ============================================================================

namespace StandInitMath {

double heightFitWeight(double h, double hMax, const Expression *fitExpr, bool &usedFallback)
{
    usedFallback = false;
    if (!fitExpr || hMax < 0.0)
        return 1.0;
    if (hMax == 0.0) {
        usedFallback = true;
        // low non-zero value (very low tree prob)
        return 1e-6;
    }
    double rel = h / hMax;
    double p = fitExpr->calculate(rel);
    if (p > 0.0)
        return std::min(p, 1.0);

    usedFallback = true;
    // small non-zero value for heights way above the RS height (allow trees with small prob)
    return 1e-3 * std::exp(-3.0 * std::abs(rel - 1.0));
}

double saplingHeightWeight(double h, double hMax, const Expression *fitExpr)
{
    if (!fitExpr || hMax < 0.0 || hMax >= h || h <= 2.0)
        return 1.0;
    if (hMax == 0.0)
        return 0.05;
    return std::clamp(fitExpr->calculate(h / hMax), 0.05, 1.0);
}

double canopyAttenuatedSpeciesScore(double rawScore, double relH, const Expression *canopyExpr, double speciesWeight)
{
    double effAlpha = std::clamp(speciesWeight, 0.0, 1.0);
    if (canopyExpr)
        effAlpha *= std::clamp(canopyExpr->calculate(std::clamp(relH, 0.0, 1.5)), 0.0, 1.0);
    return (1.0 - effAlpha) + effAlpha * rawScore;
}

double stockingWeight(double load, double density, double lMax)
{
    double wCap = (lMax > 0.0 && load > lMax) ? std::exp(-3.0 * (load - lMax)) : 1.0;
    if (density > 0.0)
        return std::exp(-2.5 * density * load) * wCap;
    if (density < 0.0) {
        double cap = (lMax > 0.0) ? lMax : 1.2;
        return (1.0 + 4.0 * (-density) * std::min(load, cap)) * wCap;
    }
    return wCap;
}

double adultReinekeR(double lightResponseClass)
{
    const double lrc = std::clamp(lightResponseClass, 1.0, 5.0);
    return 800.0 + 100.0 * (lrc - 1.0);
}

double reinekeLoad(double dbhCm, double adultR)
{
    return std::pow(std::max(dbhCm, 0.25) / 25.0, 1.605) / (std::max(adultR, 1.0) / 100.0);
}

double standTopHeight(std::vector<float> heights, double areaHa)
{
    if (heights.empty())
        return 0.0;
    int n = static_cast<int>(heights.size());
    int k = std::clamp(static_cast<int>(std::lround(std::min(100.0 * std::max(0.0, areaHa), 0.2 * n))), 1, n);
    std::nth_element(heights.begin(), heights.begin() + k, heights.end(), std::greater<float>());
    double sum = 0.0;
    for (int i = 0; i < k; ++i)
        sum += static_cast<double>(heights[static_cast<size_t>(i)]);
    return sum / static_cast<double>(k);
}

double cappedRepresentedStemsPerCell(double reinekePerCell, double maxStemsPerHa)
{
    if (maxStemsPerHa > 0.0)
        return std::max(1.0, std::min(reinekePerCell, maxStemsPerHa / static_cast<double>(cPxPerHectare)));
    return std::max(1.0, reinekePerCell);
}

uint32_t mixStandSeed(uint32_t masterSeed, int standId)
{
    uint32_t z = masterSeed ^ (static_cast<uint32_t>(standId) * 0x9E3779B9u + 0x85EBCA6Bu);
    z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
    z = (z ^ (z >> 13)) * 0xC2B2AE35u;
    return z ^ (z >> 16);
}

} // namespace StandInitMath
