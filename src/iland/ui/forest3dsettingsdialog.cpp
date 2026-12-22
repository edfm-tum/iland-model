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

#include "forest3dsettingsdialog.h"

#include "globalsettings.h"
#include "model.h"
#include "species.h"
#include "speciesset.h"
#include "xmlhelper.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cstring>
#include <fstream>

namespace {

void readAppearanceFromSettings(QSettings &s, forest3d::RenderSettings &rs, bool &hasAny) {
    s.beginGroup(QStringLiteral("appearance"));
    const QStringList keys = s.childKeys();
    hasAny = !keys.isEmpty();
    auto rdF = [&](const char *k, float &dst) {
        const QString qk = QString::fromLatin1(k);
        if (s.contains(qk)) dst = s.value(qk, dst).toFloat();
    };
    auto rdB = [&](const char *k, bool &dst) {
        const QString qk = QString::fromLatin1(k);
        if (s.contains(qk)) dst = s.value(qk, dst).toBool();
    };
    rdF("sun_azimuth_deg", rs.sun_azimuth_deg);
    rdF("sun_elevation_deg", rs.sun_elevation_deg);
    rdF("fog_density", rs.fog_density);
    rdF("fog_height_falloff", rs.fog_height_falloff);
    rdF("sky_turbidity", rs.sky_turbidity);
    rdF("wind_strength", rs.wind_strength);
    rdF("season_day_of_yr", rs.season_day_of_yr);
    rdF("lod_bias", rs.lod_bias);
    rdF("exposure", rs.exposure);
    rdF("contrast", rs.contrast);
    rdF("saturation", rs.saturation);
    rdF("sun_intensity", rs.sun_intensity);
    rdF("ambient_intensity", rs.ambient_intensity);
    rdF("shadow_strength", rs.shadow_strength);
    rdF("ssao_strength", rs.ssao_strength);
    rdF("foliage_warmth", rs.foliage_warmth);
    rdB("enable_shadows", rs.enable_shadows);
    rdB("enable_ssao", rs.enable_ssao);
    s.endGroup();
}

void writeAppearanceToSettings(QSettings &s, const forest3d::RenderSettings &rs) {
    s.beginGroup(QStringLiteral("appearance"));
    s.setValue(QStringLiteral("sun_azimuth_deg"), rs.sun_azimuth_deg);
    s.setValue(QStringLiteral("sun_elevation_deg"), rs.sun_elevation_deg);
    s.setValue(QStringLiteral("fog_density"), rs.fog_density);
    s.setValue(QStringLiteral("fog_height_falloff"), rs.fog_height_falloff);
    s.setValue(QStringLiteral("sky_turbidity"), rs.sky_turbidity);
    s.setValue(QStringLiteral("wind_strength"), rs.wind_strength);
    s.setValue(QStringLiteral("season_day_of_yr"), rs.season_day_of_yr);
    s.setValue(QStringLiteral("lod_bias"), rs.lod_bias);
    s.setValue(QStringLiteral("exposure"), rs.exposure);
    s.setValue(QStringLiteral("contrast"), rs.contrast);
    s.setValue(QStringLiteral("saturation"), rs.saturation);
    s.setValue(QStringLiteral("sun_intensity"), rs.sun_intensity);
    s.setValue(QStringLiteral("ambient_intensity"), rs.ambient_intensity);
    s.setValue(QStringLiteral("shadow_strength"), rs.shadow_strength);
    s.setValue(QStringLiteral("ssao_strength"), rs.ssao_strength);
    s.setValue(QStringLiteral("foliage_warmth"), rs.foliage_warmth);
    s.setValue(QStringLiteral("enable_shadows"), rs.enable_shadows);
    s.setValue(QStringLiteral("enable_ssao"), rs.enable_ssao);
    s.endGroup();
}

QJsonObject appearanceToJson(const forest3d::RenderSettings &rs) {
    QJsonObject o;
    o[QStringLiteral("sunAzimuth")]       = rs.sun_azimuth_deg;
    o[QStringLiteral("sunElevation")]     = rs.sun_elevation_deg;
    o[QStringLiteral("fogDensity")]       = rs.fog_density;
    o[QStringLiteral("fogHeightFalloff")] = rs.fog_height_falloff;
    o[QStringLiteral("skyTurbidity")]     = rs.sky_turbidity;
    o[QStringLiteral("windStrength")]     = rs.wind_strength;
    o[QStringLiteral("dayOfYear")]        = rs.season_day_of_yr;
    o[QStringLiteral("lodBias")]          = rs.lod_bias;
    o[QStringLiteral("exposure")]         = rs.exposure;
    o[QStringLiteral("contrast")]         = rs.contrast;
    o[QStringLiteral("saturation")]       = rs.saturation;
    o[QStringLiteral("sunIntensity")]     = rs.sun_intensity;
    o[QStringLiteral("ambientIntensity")] = rs.ambient_intensity;
    o[QStringLiteral("shadowStrength")]   = rs.shadow_strength;
    o[QStringLiteral("ssaoStrength")]     = rs.ssao_strength;
    o[QStringLiteral("foliageWarmth")]    = rs.foliage_warmth;
    o[QStringLiteral("shadows")]          = rs.enable_shadows;
    o[QStringLiteral("ssao")]             = rs.enable_ssao;
    return o;
}

void appearanceFromJson(const QJsonObject &o, forest3d::RenderSettings &rs) {
    auto rdF = [&](const char *k, float &dst) {
        const QString qk = QString::fromLatin1(k);
        if (o.contains(qk)) dst = static_cast<float>(o.value(qk).toDouble(dst));
    };
    auto rdB = [&](const char *k, bool &dst) {
        const QString qk = QString::fromLatin1(k);
        if (o.contains(qk)) dst = o.value(qk).toBool(dst);
    };
    rdF("sunAzimuth", rs.sun_azimuth_deg);
    rdF("sunElevation", rs.sun_elevation_deg);
    rdF("fogDensity", rs.fog_density);
    rdF("fogHeightFalloff", rs.fog_height_falloff);
    rdF("skyTurbidity", rs.sky_turbidity);
    rdF("windStrength", rs.wind_strength);
    rdF("dayOfYear", rs.season_day_of_yr);
    rdF("lodBias", rs.lod_bias);
    rdF("exposure", rs.exposure);
    rdF("contrast", rs.contrast);
    rdF("saturation", rs.saturation);
    rdF("sunIntensity", rs.sun_intensity);
    rdF("ambientIntensity", rs.ambient_intensity);
    rdF("shadowStrength", rs.shadow_strength);
    rdF("ssaoStrength", rs.ssao_strength);
    rdF("foliageWarmth", rs.foliage_warmth);
    rdB("shadows", rs.enable_shadows);
    rdB("ssao", rs.enable_ssao);
}

QString resolveRelativeToProjectOrApp(const QString &raw, const QString &projectXmlPath) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) return QString();
    QFileInfo fi(trimmed);
    if (fi.isAbsolute()) return fi.absoluteFilePath();
    if (!projectXmlPath.isEmpty()) {
        const QString projRel = QFileInfo(projectXmlPath).absoluteDir().filePath(trimmed);
        if (QFileInfo::exists(projRel)) return QFileInfo(projRel).absoluteFilePath();
    }
    const QString appRel = QDir(QCoreApplication::applicationDirPath()).filePath(trimmed);
    if (QFileInfo::exists(appRel)) return QFileInfo(appRel).absoluteFilePath();
    return trimmed;
}

QSettings makeGlobalForest3DSettings() {
    return QSettings(QSettings::IniFormat,
                     QSettings::UserScope,
                     QStringLiteral("iLand"),
                     QStringLiteral("iLand"));
}

} // namespace

// =============================================================================
// Forest3DConfig
// =============================================================================

QString Forest3DConfig::sidecarPathForProject(const QString &xmlPath) {
    if (xmlPath.trimmed().isEmpty()) return QString();
    const QFileInfo fi(xmlPath);
    return fi.absoluteDir().filePath(QStringLiteral("forest3d.json"));
}

void Forest3DConfig::loadGlobal() {
    QSettings s = makeGlobalForest3DSettings();
    s.beginGroup(QStringLiteral("Forest3D"));
    globalAssetPackPath = s.value(QStringLiteral("assetPackPath")).toString().trimmed();
    globalTerrainTextureDir = s.value(QStringLiteral("terrainTextureDir")).toString().trimmed();

    globalSpeciesOverrides.clear();
    s.beginGroup(QStringLiteral("speciesMap"));
    for (const QString &k : s.childKeys()) {
        const QString val = s.value(k).toString().trimmed().toLower();
        if (!val.isEmpty()) {
            globalSpeciesOverrides.insert(k.trimmed().toLower(), val);
        }
    }
    s.endGroup();

    globalAppearance = forest3d::RenderSettings{};
    readAppearanceFromSettings(s, globalAppearance, hasGlobalAppearance);
    s.endGroup();
}

void Forest3DConfig::saveGlobal() const {
    QSettings s = makeGlobalForest3DSettings();
    s.beginGroup(QStringLiteral("Forest3D"));
    s.setValue(QStringLiteral("assetPackPath"), globalAssetPackPath);
    s.setValue(QStringLiteral("terrainTextureDir"), globalTerrainTextureDir);

    s.remove(QStringLiteral("speciesMap"));
    s.beginGroup(QStringLiteral("speciesMap"));
    for (auto it = globalSpeciesOverrides.constBegin(); it != globalSpeciesOverrides.constEnd(); ++it) {
        if (!it.value().trimmed().isEmpty()) {
            s.setValue(it.key().trimmed().toLower(), it.value().trimmed().toLower());
        }
    }
    s.endGroup();

    if (hasGlobalAppearance) {
        writeAppearanceToSettings(s, globalAppearance);
    }
    s.endGroup();
    s.sync();
}

void Forest3DConfig::clearProjectSidecar() {
    projectAssetPackPath.clear();
    projectTerrainTextureDir.clear();
    projectSpeciesOverrides.clear();
    projectAppearance = forest3d::RenderSettings{};
    hasProjectAppearance = false;
    bookmarks.clear();
}

bool Forest3DConfig::loadProjectSidecar(const QString &xmlPath) {
    projectXmlPath = xmlPath;
    clearProjectSidecar();
    const QString sidecar = sidecarPathForProject(xmlPath);
    if (sidecar.isEmpty() || !QFileInfo::exists(sidecar)) {
        return false;
    }

    QFile f(sidecar);
    if (!f.open(QIODevice::ReadOnly)) return false;
    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) return false;

    const QJsonObject root = doc.object();
    projectAssetPackPath = root.value(QStringLiteral("assetPackPath")).toString().trimmed();
    projectTerrainTextureDir = root.value(QStringLiteral("terrainTextureDir")).toString().trimmed();

    const QJsonObject spObj = root.value(QStringLiteral("speciesOverrides")).toObject();
    for (auto it = spObj.constBegin(); it != spObj.constEnd(); ++it) {
        const QString val = it.value().toString().trimmed().toLower();
        if (!val.isEmpty()) {
            projectSpeciesOverrides.insert(it.key().trimmed().toLower(), val);
        }
    }

    if (root.contains(QStringLiteral("appearance")) && root.value(QStringLiteral("appearance")).isObject()) {
        projectAppearance = hasGlobalAppearance ? globalAppearance : forest3d::RenderSettings{};
        appearanceFromJson(root.value(QStringLiteral("appearance")).toObject(), projectAppearance);
        hasProjectAppearance = true;
    }

    const QJsonArray bmArr = root.value(QStringLiteral("cameraBookmarks")).toArray();
    for (const QJsonValue &v : bmArr) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        Forest3DCameraBookmark bm{};
        bm.name    = o.value(QStringLiteral("name")).toString();
        bm.x       = o.value(QStringLiteral("x")).toDouble();
        bm.y       = o.value(QStringLiteral("y")).toDouble();
        bm.z       = o.value(QStringLiteral("z")).toDouble();
        bm.targetX = o.value(QStringLiteral("targetX")).toDouble();
        bm.targetY = o.value(QStringLiteral("targetY")).toDouble();
        bm.targetZ = o.value(QStringLiteral("targetZ")).toDouble();
        bm.fov     = o.value(QStringLiteral("fov")).toDouble(48.0);
        if (!bm.name.isEmpty()) bookmarks.push_back(bm);
    }
    return true;
}

bool Forest3DConfig::saveProjectSidecar(const QString &xmlPath) const {
    const QString sidecar = sidecarPathForProject(xmlPath);
    if (sidecar.isEmpty()) return false;

    QJsonObject root;
    if (!projectAssetPackPath.isEmpty()) root[QStringLiteral("assetPackPath")] = projectAssetPackPath;
    if (!projectTerrainTextureDir.isEmpty()) root[QStringLiteral("terrainTextureDir")] = projectTerrainTextureDir;

    QJsonObject spObj;
    for (auto it = projectSpeciesOverrides.constBegin(); it != projectSpeciesOverrides.constEnd(); ++it) {
        if (!it.value().trimmed().isEmpty()) {
            spObj[it.key().trimmed().toLower()] = it.value().trimmed().toLower();
        }
    }
    if (!spObj.isEmpty()) root[QStringLiteral("speciesOverrides")] = spObj;

    if (hasProjectAppearance) {
        root[QStringLiteral("appearance")] = appearanceToJson(projectAppearance);
    }

    if (!bookmarks.isEmpty()) {
        QJsonArray bmArr;
        for (const auto &bm : bookmarks) {
            QJsonObject o;
            o[QStringLiteral("name")]    = bm.name;
            o[QStringLiteral("x")]       = bm.x;
            o[QStringLiteral("y")]       = bm.y;
            o[QStringLiteral("z")]       = bm.z;
            o[QStringLiteral("targetX")] = bm.targetX;
            o[QStringLiteral("targetY")] = bm.targetY;
            o[QStringLiteral("targetZ")] = bm.targetZ;
            o[QStringLiteral("fov")]     = bm.fov;
            bmArr.append(o);
        }
        root[QStringLiteral("cameraBookmarks")] = bmArr;
    }

    QFile f(sidecar);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    return true;
}

void Forest3DConfig::loadOptionalXmlOverrides() {
    xmlAssetPackPath.clear();
    xmlTerrainTextureDir.clear();
    const XmlHelper &xml = GlobalSettings::instance()->settings();
    if (xml.hasNode(QStringLiteral("system.forest3d.assetPackPath"))) {
        xmlAssetPackPath = xml.value(QStringLiteral("system.forest3d.assetPackPath")).trimmed();
    }
    if (xml.hasNode(QStringLiteral("system.forest3d.terrainTextureDir"))) {
        xmlTerrainTextureDir = xml.value(QStringLiteral("system.forest3d.terrainTextureDir")).trimmed();
    }
}

QString Forest3DConfig::effectiveAssetPackPath() const {
    const QStringList candidates = {
        resolveRelativeToProjectOrApp(xmlAssetPackPath, projectXmlPath),
        resolveRelativeToProjectOrApp(projectAssetPackPath, projectXmlPath),
        resolveRelativeToProjectOrApp(globalAssetPackPath, projectXmlPath),
        qEnvironmentVariable("ILAND_FOREST3D_PAK").trimmed(),
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("trees.pak")),
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../share/forest3d/trees.pak")),
    };
    for (const QString &cand : candidates) {
        if (!cand.isEmpty() && QFileInfo::exists(cand)) {
            return QFileInfo(cand).absoluteFilePath();
        }
    }
    // Return configured (even if missing) so UI can show clear error banner
    if (!xmlAssetPackPath.isEmpty()) return xmlAssetPackPath;
    if (!projectAssetPackPath.isEmpty()) return projectAssetPackPath;
    if (!globalAssetPackPath.isEmpty()) return globalAssetPackPath;
    return QString();
}

QString Forest3DConfig::effectiveTerrainTextureDir() const {
    const QStringList candidates = {
        resolveRelativeToProjectOrApp(xmlTerrainTextureDir, projectXmlPath),
        resolveRelativeToProjectOrApp(projectTerrainTextureDir, projectXmlPath),
        resolveRelativeToProjectOrApp(globalTerrainTextureDir, projectXmlPath),
        qEnvironmentVariable("ILAND_FOREST3D_TERRAIN_DIR").trimmed(),
    };
    for (const QString &cand : candidates) {
        if (!cand.isEmpty() && QFileInfo(cand).isDir()) {
            return QFileInfo(cand).absoluteFilePath();
        }
    }
    return QString();
}

QMap<QString, QString> Forest3DConfig::effectiveSpeciesOverrides() const {
    QMap<QString, QString> merged = globalSpeciesOverrides;
    for (auto it = projectSpeciesOverrides.constBegin(); it != projectSpeciesOverrides.constEnd(); ++it) {
        merged.insert(it.key(), it.value());
    }
    for (auto it = runtimeSpeciesOverrides.constBegin(); it != runtimeSpeciesOverrides.constEnd(); ++it) {
        merged.insert(it.key(), it.value());
    }
    return merged;
}

forest3d::RenderSettings Forest3DConfig::effectiveAppearance() const {
    if (hasProjectAppearance) return projectAppearance;
    if (hasGlobalAppearance) return globalAppearance;
    return forest3d::RenderSettings{};
}

void Forest3DConfig::applyOverridesToMapper(forest3d::SpeciesMapper &mapper) const {
    mapper.clearSpeciesOverrides();
    const QMap<QString, QString> merged = effectiveSpeciesOverrides();
    for (auto it = merged.constBegin(); it != merged.constEnd(); ++it) {
        mapper.setSpeciesOverride(it.key().toStdString(), it.value().toStdString());
    }
}

QVector<forest3d::PakSpeciesInfo> Forest3DConfig::readPakSpeciesList(const QString &pakPath, QString *outError) {
    QVector<forest3d::PakSpeciesInfo> out;
    forest3d::PakHeader hdr{};
    std::string err;
    if (!forest3d::PakAssetData::readHeader(pakPath.toStdString(), hdr, &err)) {
        if (outError) *outError = QString::fromStdString(err);
        return out;
    }

    std::ifstream ifs(pakPath.toStdString(), std::ios::binary);
    if (!ifs.is_open()) {
        if (outError) *outError = QStringLiteral("Cannot open asset pack");
        return out;
    }
    const uint64_t bytes = static_cast<uint64_t>(hdr.species_count) * sizeof(forest3d::PakSpeciesDesc);
    if (hdr.species_offset + bytes > hdr.data_offset) {
        if (outError) *outError = QStringLiteral("Invalid species table bounds");
        return out;
    }
    std::vector<forest3d::PakSpeciesDesc> raw(hdr.species_count);
    ifs.seekg(static_cast<std::streamoff>(hdr.species_offset), std::ios::beg);
    if (bytes > 0) {
        ifs.read(reinterpret_cast<char *>(raw.data()), static_cast<std::streamsize>(bytes));
        if (!ifs) {
            if (outError) *outError = QStringLiteral("Failed to read species table");
            return out;
        }
    }

    out.reserve(static_cast<int>(raw.size()));
    for (size_t i = 0; i < raw.size(); ++i) {
        forest3d::PakSpeciesInfo info{};
        info.speciesId = static_cast<uint16_t>(i);
        const char *cEnd = std::find(raw[i].code, raw[i].code + sizeof(raw[i].code), '\0');
        info.code = QString::fromLatin1(raw[i].code, static_cast<int>(cEnd - raw[i].code)).trimmed().toLower().toStdString();
        const char *nEnd = std::find(raw[i].name, raw[i].name + sizeof(raw[i].name), '\0');
        info.name = QString::fromUtf8(raw[i].name, static_cast<int>(nEnd - raw[i].name)).trimmed().toStdString();
        info.isConifer = (raw[i].flags & forest3d::PROTO_CONIFER) != 0;
        info.isDeciduous = (raw[i].flags & forest3d::PROTO_DECIDUOUS) != 0;
        out.push_back(std::move(info));
    }
    return out;
}

// =============================================================================
// Forest3DSettingsDialog
// =============================================================================

Forest3DSettingsDialog::Forest3DSettingsDialog(Forest3DConfig &config,
                                               Model *model,
                                               const forest3d::SpeciesMapper &activeMapper,
                                               QWidget *parent)
    : QDialog(parent),
      mConfig(config),
      mModel(model),
      mActiveMapper(activeMapper) {
    setWindowTitle(QStringLiteral("3D View Setup & Species Mapping"));
    resize(740, 520);
    buildUi();
    validatePakPath();
    validateTerrainDir();
    populateSpeciesTable();
}

void Forest3DSettingsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);

    mTabs = new QTabWidget(this);
    root->addWidget(mTabs, 1);

    // --- Tab 1: Paths & Assets ---
    auto *pathsTab = new QWidget(mTabs);
    auto *pathsLayout = new QVBoxLayout(pathsTab);

    auto *grpPak = new QGroupBox(QStringLiteral("3D Tree Asset Pack (trees.pak)"), pathsTab);
    auto *pakVBox = new QVBoxLayout(grpPak);
    auto *pakRow = new QHBoxLayout();
    mPakEdit = new QLineEdit(grpPak);
    mPakEdit->setPlaceholderText(QStringLiteral("Path to trees.pak (or set ILAND_FOREST3D_PAK)"));
    mPakEdit->setText(!mConfig.projectAssetPackPath.isEmpty()
                          ? mConfig.projectAssetPackPath
                          : (!mConfig.globalAssetPackPath.isEmpty()
                                 ? mConfig.globalAssetPackPath
                                 : mConfig.effectiveAssetPackPath()));
    auto *btnBrowsePak = new QPushButton(QStringLiteral("Browse..."), grpPak);
    pakRow->addWidget(mPakEdit, 1);
    pakRow->addWidget(btnBrowsePak);
    pakVBox->addLayout(pakRow);

    mPakStatusLabel = new QLabel(grpPak);
    mPakStatusLabel->setWordWrap(true);
    pakVBox->addWidget(mPakStatusLabel);
    pathsLayout->addWidget(grpPak);

    auto *grpTex = new QGroupBox(QStringLiteral("Terrain Textures (Optional)"), pathsTab);
    auto *texVBox = new QVBoxLayout(grpTex);
    auto *texRow = new QHBoxLayout();
    mTerrainDirEdit = new QLineEdit(grpTex);
    mTerrainDirEdit->setPlaceholderText(QStringLiteral("Leave empty to use built-in procedural terrain textures"));
    mTerrainDirEdit->setText(!mConfig.projectTerrainTextureDir.isEmpty()
                                 ? mConfig.projectTerrainTextureDir
                                 : mConfig.globalTerrainTextureDir);
    auto *btnBrowseTex = new QPushButton(QStringLiteral("Browse..."), grpTex);
    auto *btnClearTex = new QPushButton(QStringLiteral("Clear"), grpTex);
    texRow->addWidget(mTerrainDirEdit, 1);
    texRow->addWidget(btnBrowseTex);
    texRow->addWidget(btnClearTex);
    texVBox->addLayout(texRow);

    mTerrainStatusLabel = new QLabel(grpTex);
    mTerrainStatusLabel->setWordWrap(true);
    texVBox->addWidget(mTerrainStatusLabel);
    pathsLayout->addWidget(grpTex);

    mSidecarInfoLabel = new QLabel(pathsTab);
    mSidecarInfoLabel->setWordWrap(true);
    const QString sidecar = Forest3DConfig::sidecarPathForProject(mConfig.projectXmlPath);
    if (!sidecar.isEmpty()) {
        mSidecarInfoLabel->setText(
            QStringLiteral("<b>Project sidecar:</b> %1<br>"
                           "<i>Saving for this project stores species mappings, appearance defaults, and bookmarks "
                           "alongside project.xml without modifying the XML schema.</i>")
                .arg(sidecar.toHtmlEscaped()));
    } else {
        mSidecarInfoLabel->setText(
            QStringLiteral("<i>No project XML is currently selected. Global settings are saved per iLand installation.</i>"));
    }
    pathsLayout->addWidget(mSidecarInfoLabel);
    pathsLayout->addStretch(1);

    mTabs->addTab(pathsTab, QStringLiteral("Paths && Assets"));

    // --- Tab 2: Species Mapping ---
    auto *speciesTab = new QWidget(mTabs);
    auto *spLayout = new QVBoxLayout(speciesTab);

    mSpeciesHintLabel = new QLabel(
        QStringLiteral("Map each iLand tree species to a baked 3D prototype species in trees.pak. "
                       "Leave on (Auto) to use direct matching or built-in European ecological fallbacks."),
        speciesTab);
    mSpeciesHintLabel->setWordWrap(true);
    spLayout->addWidget(mSpeciesHintLabel);

    mSpeciesTable = new QTableWidget(speciesTab);
    mSpeciesTable->setColumnCount(5);
    mSpeciesTable->setHorizontalHeaderLabels({
        QStringLiteral("Species ID"),
        QStringLiteral("Name"),
        QStringLiteral("Color"),
        QStringLiteral("3D Prototype Species"),
        QStringLiteral("Status"),
    });
    mSpeciesTable->horizontalHeader()->setStretchLastSection(true);
    mSpeciesTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    mSpeciesTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    mSpeciesTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    mSpeciesTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    mSpeciesTable->verticalHeader()->setVisible(false);
    mSpeciesTable->setSelectionMode(QAbstractItemView::NoSelection);
    mSpeciesTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    spLayout->addWidget(mSpeciesTable, 1);

    mTabs->addTab(speciesTab, QStringLiteral("Species Mapping"));

    // --- Bottom Buttons ---
    auto *btnRow = new QHBoxLayout();
    mBtnResetProject = new QPushButton(QStringLiteral("Reset Project Overrides"), this);
    mBtnResetProject->setEnabled(!sidecar.isEmpty() && QFileInfo::exists(sidecar));
    auto *btnSaveGlobal = new QPushButton(QStringLiteral("Save Globally"), this);
    mBtnSaveProject = new QPushButton(QStringLiteral("Save for This Project"), this);
    mBtnSaveProject->setEnabled(!sidecar.isEmpty());
    auto *btnClose = new QPushButton(QStringLiteral("Close"), this);

    btnRow->addWidget(mBtnResetProject);
    btnRow->addStretch(1);
    btnRow->addWidget(btnSaveGlobal);
    btnRow->addWidget(mBtnSaveProject);
    btnRow->addWidget(btnClose);
    root->addLayout(btnRow);

    connect(btnBrowsePak, &QPushButton::clicked, this, &Forest3DSettingsDialog::onBrowsePak);
    connect(btnBrowseTex, &QPushButton::clicked, this, &Forest3DSettingsDialog::onBrowseTerrainDir);
    connect(btnClearTex, &QPushButton::clicked, this, &Forest3DSettingsDialog::onClearTerrainDir);
    connect(mPakEdit, &QLineEdit::editingFinished, this, &Forest3DSettingsDialog::onPakPathEdited);
    connect(mTerrainDirEdit, &QLineEdit::editingFinished, this, &Forest3DSettingsDialog::onTerrainDirEdited);
    connect(mBtnResetProject, &QPushButton::clicked, this, &Forest3DSettingsDialog::onResetProjectOverrides);
    connect(btnSaveGlobal, &QPushButton::clicked, this, &Forest3DSettingsDialog::onSaveGlobal);
    connect(mBtnSaveProject, &QPushButton::clicked, this, &Forest3DSettingsDialog::onSaveProject);
    connect(btnClose, &QPushButton::clicked, this, &QDialog::accept);
}

void Forest3DSettingsDialog::onBrowsePak() {
    QString startDir = mPakEdit->text().trimmed().isEmpty()
                           ? QDir::homePath()
                           : QFileInfo(mPakEdit->text().trimmed()).absolutePath();
    if (!QDir(startDir).exists()) startDir = QDir::homePath();
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Select forest3d Asset Pack (trees.pak)"), startDir,
        QStringLiteral("Forest3D Asset Pack (*.pak);;All Files (*)"),
        nullptr,
        QFileDialog::DontUseNativeDialog);
    if (!path.isEmpty()) {
        mPakEdit->setText(path);
        onPakPathEdited();
    }
}

void Forest3DSettingsDialog::onBrowseTerrainDir() {
    QString startDir = mTerrainDirEdit->text().trimmed().isEmpty()
                           ? QDir::homePath()
                           : mTerrainDirEdit->text().trimmed();
    if (!QDir(startDir).exists()) startDir = QDir::homePath();
    const QString dir = QFileDialog::getExistingDirectory(
        this, QStringLiteral("Select Terrain Textures Directory"), startDir,
        QFileDialog::ShowDirsOnly | QFileDialog::DontUseNativeDialog);
    if (!dir.isEmpty()) {
        mTerrainDirEdit->setText(dir);
        onTerrainDirEdited();
    }
}

void Forest3DSettingsDialog::onClearTerrainDir() {
    mTerrainDirEdit->clear();
    onTerrainDirEdited();
}

void Forest3DSettingsDialog::onPakPathEdited() {
    const QString current = mPakEdit->text().trimmed();
    if (current == mLastValidatedPak) return;
    validatePakPath();
    populateSpeciesTable();
}

void Forest3DSettingsDialog::onTerrainDirEdited() {
    const QString current = mTerrainDirEdit->text().trimmed();
    if (current == mLastValidatedTerrainDir) return;
    validateTerrainDir();
}

void Forest3DSettingsDialog::validatePakPath() {
    const QString path = mPakEdit->text().trimmed();
    mLastValidatedPak = path;
    mPakSpecies.clear();
    if (path.isEmpty()) {
        mPakStatusLabel->setText(QStringLiteral("<span style='color:#b35900;'>No asset pack selected.</span>"));
        return;
    }
    forest3d::PakHeader hdr{};
    std::string err;
    if (!forest3d::PakAssetData::readHeader(path.toStdString(), hdr, &err)) {
        mPakStatusLabel->setText(
            QStringLiteral("<span style='color:#b00020;'>Invalid asset pack: %1</span>")
                .arg(QString::fromStdString(err).toHtmlEscaped()));
        return;
    }

    const double sizeMb = static_cast<double>(hdr.total_file_size) / (1024.0 * 1024.0);
    mPakStatusLabel->setText(
        QStringLiteral("<span style='color:#1b6e2d;'>Valid PAK v%1.%2 — %3 MB, %4 species, %5 prototypes, %6 textures.</span>")
            .arg(hdr.version_major)
            .arg(hdr.version_minor)
            .arg(sizeMb, 0, 'f', 1)
            .arg(hdr.species_count)
            .arg(hdr.prototype_count)
            .arg(hdr.texture_count));

    QString spErr;
    mPakSpecies = Forest3DConfig::readPakSpeciesList(path, &spErr);
    if (mPakSpecies.isEmpty()) {
        const auto vec = mActiveMapper.availablePakSpecies();
        for (const auto &sp : vec) mPakSpecies.push_back(sp);
    }
}

void Forest3DSettingsDialog::validateTerrainDir() {
    const QString dir = mTerrainDirEdit->text().trimmed();
    mLastValidatedTerrainDir = dir;
    if (dir.isEmpty()) {
        mTerrainStatusLabel->setText(
            QStringLiteral("<span style='color:#555;'>Using built-in procedural terrain textures.</span>"));
        return;
    }
    const QDir d(dir);
    if (!d.exists()) {
        mTerrainStatusLabel->setText(QStringLiteral("<span style='color:#b00020;'>Directory does not exist.</span>"));
        return;
    }
    const bool hasGrass = QFileInfo::exists(d.filePath(QStringLiteral("Grass_BaseColor.png")));
    const bool hasRock  = QFileInfo::exists(d.filePath(QStringLiteral("rock_boulder_dry_diff_4k.jpg")));
    if (hasGrass && hasRock) {
        mTerrainStatusLabel->setText(
            QStringLiteral("<span style='color:#1b6e2d;'>Terrain textures detected (Grass + Rock PBR set).</span>"));
    } else {
        mTerrainStatusLabel->setText(
            QStringLiteral("<span style='color:#b35900;'>Expected Grass_BaseColor.png and rock_boulder_dry_diff_4k.jpg not found; procedural fallback will be used.</span>"));
    }
}

void Forest3DSettingsDialog::populateSpeciesTable() {
    mSpeciesTable->setRowCount(0);
    if (!mModel || !mModel->isSetup() || !mModel->speciesSet()) {
        mSpeciesHintLabel->setText(
            QStringLiteral("Create/load an iLand project first to view and customize its active species mapping."));
        return;
    }

    const QList<Species *> speciesList = mModel->speciesSet()->activeSpecies();
    mSpeciesTable->setRowCount(speciesList.size());

    const QMap<QString, QString> mergedOverrides = mConfig.effectiveSpeciesOverrides();

    for (int row = 0; row < speciesList.size(); ++row) {
        const Species *sp = speciesList[row];
        if (!sp) continue;

        const QString code = sp->id();
        const QString key = code.trimmed().toLower();

        auto *idItem = new QTableWidgetItem(code);
        idItem->setData(Qt::UserRole, key);
        mSpeciesTable->setItem(row, 0, idItem);
        mSpeciesTable->setItem(row, 1, new QTableWidgetItem(sp->name()));

        const QColor col = sp->displayColor();
        QPixmap sw(16, 16);
        sw.fill(col);
        auto *colItem = new QTableWidgetItem(QIcon(sw), col.name());
        mSpeciesTable->setItem(row, 2, colItem);

        auto *combo = new QComboBox(mSpeciesTable);
        combo->addItem(QStringLiteral("(Auto)"), QString());
        for (const auto &ps : mPakSpecies) {
            const QString pCode = QString::fromStdString(ps.code);
            const QString pName = QString::fromStdString(ps.name);
            const QString label = pName.isEmpty() ? pCode : QStringLiteral("%1 — %2").arg(pCode, pName);
            combo->addItem(label, pCode);
        }

        const QString activeOverride = mergedOverrides.value(key);
        if (!activeOverride.isEmpty()) {
            const int idx = combo->findData(activeOverride);
            if (idx >= 0) combo->setCurrentIndex(idx);
        }
        mSpeciesTable->setCellWidget(row, 3, combo);

        // Compute status label
        QString status;
        if (mConfig.runtimeSpeciesOverrides.contains(key)) {
            status = QStringLiteral("Runtime override (-> %1)").arg(mConfig.runtimeSpeciesOverrides.value(key));
        } else if (mConfig.projectSpeciesOverrides.contains(key)) {
            status = QStringLiteral("Project override (-> %1)").arg(mConfig.projectSpeciesOverrides.value(key));
        } else if (mConfig.globalSpeciesOverrides.contains(key)) {
            status = QStringLiteral("Global override (-> %1)").arg(mConfig.globalSpeciesOverrides.value(key));
        } else {
            const forest3d::SpeciesResolution res = mActiveMapper.resolveSpeciesDetailed(code.toStdString());
            const QString target = QString::fromStdString(res.pakCode);
            switch (res.matchKind) {
            case forest3d::SpeciesMatchKind::Direct:
                status = QStringLiteral("Direct (%1)").arg(target);
                break;
            case forest3d::SpeciesMatchKind::UserOverride:
                status = QStringLiteral("Override (-> %1)").arg(target);
                break;
            case forest3d::SpeciesMatchKind::BuiltInFallback:
                status = QStringLiteral("Fallback (-> %1)").arg(target);
                break;
            case forest3d::SpeciesMatchKind::DefaultFallback:
                status = QStringLiteral("Default (-> %1)").arg(target);
                break;
            }
        }
        mSpeciesTable->setItem(row, 4, new QTableWidgetItem(status));
    }
}

QMap<QString, QString> Forest3DSettingsDialog::collectTableOverrides() const {
    QMap<QString, QString> out;
    for (int row = 0; row < mSpeciesTable->rowCount(); ++row) {
        const QTableWidgetItem *idItem = mSpeciesTable->item(row, 0);
        const auto *combo = qobject_cast<QComboBox *>(mSpeciesTable->cellWidget(row, 3));
        if (!idItem || !combo) continue;
        const QString key = idItem->data(Qt::UserRole).toString();
        const QString target = combo->currentData().toString().trimmed().toLower();
        if (!key.isEmpty() && !target.isEmpty()) {
            out.insert(key, target);
        }
    }
    return out;
}

void Forest3DSettingsDialog::onResetProjectOverrides() {
    const QString sidecar = Forest3DConfig::sidecarPathForProject(mConfig.projectXmlPath);
    if (!sidecar.isEmpty() && QFileInfo::exists(sidecar)) {
        QFile::remove(sidecar);
    }
    mConfig.clearProjectSidecar();
    mConfig.clearRuntimeOverrides();
    mChanged = true;
    mBtnResetProject->setEnabled(false);
    mPakEdit->setText(mConfig.effectiveAssetPackPath());
    mTerrainDirEdit->setText(mConfig.globalTerrainTextureDir);
    validatePakPath();
    validateTerrainDir();
    populateSpeciesTable();
}

void Forest3DSettingsDialog::onSaveGlobal() {
    mConfig.globalAssetPackPath = mPakEdit->text().trimmed();
    mConfig.globalTerrainTextureDir = mTerrainDirEdit->text().trimmed();
    if (mSpeciesTable->rowCount() > 0) {
        // Merge edits into global overrides (clearing entries explicitly reset to Auto
        // and clearing conflicting runtime overrides so changes take immediate effect).
        const QMap<QString, QString> tableOv = collectTableOverrides();
        for (int row = 0; row < mSpeciesTable->rowCount(); ++row) {
            const QTableWidgetItem *idItem = mSpeciesTable->item(row, 0);
            if (!idItem) continue;
            const QString key = idItem->data(Qt::UserRole).toString();
            mConfig.runtimeSpeciesOverrides.remove(key);
            if (tableOv.contains(key)) {
                mConfig.globalSpeciesOverrides.insert(key, tableOv.value(key));
            } else {
                mConfig.globalSpeciesOverrides.remove(key);
            }
        }
    }
    mConfig.saveGlobal();
    mChanged = true;
    accept();
}

void Forest3DSettingsDialog::onSaveProject() {
    if (mConfig.projectXmlPath.isEmpty()) return;
    const QString pakVal = mPakEdit->text().trimmed();
    if (pakVal != mConfig.globalAssetPackPath) {
        mConfig.projectAssetPackPath = pakVal;
    } else {
        mConfig.projectAssetPackPath.clear();
    }
    const QString texVal = mTerrainDirEdit->text().trimmed();
    if (texVal != mConfig.globalTerrainTextureDir) {
        mConfig.projectTerrainTextureDir = texVal;
    } else {
        mConfig.projectTerrainTextureDir.clear();
    }
    if (mSpeciesTable->rowCount() > 0) {
        mConfig.projectSpeciesOverrides = collectTableOverrides();
        for (int row = 0; row < mSpeciesTable->rowCount(); ++row) {
            const QTableWidgetItem *idItem = mSpeciesTable->item(row, 0);
            if (idItem) mConfig.runtimeSpeciesOverrides.remove(idItem->data(Qt::UserRole).toString());
        }
    }
    if (!mConfig.saveProjectSidecar(mConfig.projectXmlPath)) {
        QMessageBox::warning(this, QStringLiteral("Save Error"),
                             QStringLiteral("Could not write %1").arg(Forest3DConfig::sidecarPathForProject(mConfig.projectXmlPath)));
        return;
    }
    mBtnResetProject->setEnabled(true);
    mChanged = true;
    accept();
}
