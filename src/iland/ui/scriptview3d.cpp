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

#include "scriptview3d.h"

#include "forest3dtab.h"
#include "globalsettings.h"
#include "model.h"
#include "modelcontroller.h"

#include <QCoreApplication>
#include <QDebug>

#include <algorithm>
#include <cmath>
#include <vector>

QPointer<Forest3DTabWidget> ScriptView3D::sTab;

namespace {

bool hasProp(const QJSValue &obj, const QString &name) {
    return obj.isObject() && obj.hasProperty(name) && !obj.property(name).isUndefined();
}

double propDouble(const QJSValue &obj, const QString &name, double defVal) {
    return hasProp(obj, name) ? obj.property(name).toNumber() : defVal;
}

int propInt(const QJSValue &obj, const QString &name, int defVal) {
    return hasProp(obj, name) ? obj.property(name).toInt() : defVal;
}

bool propBool(const QJSValue &obj, const QString &name, bool defVal) {
    return hasProp(obj, name) ? obj.property(name).toBool() : defVal;
}

QString propString(const QJSValue &obj, const QString &name, const QString &defVal = QString()) {
    return hasProp(obj, name) ? obj.property(name).toString() : defVal;
}

QString resolveOutputPath(const QString &fileName) {
    if (fileName.trimmed().isEmpty()) return QString();
    return GlobalSettings::instance()->path(fileName);
}

QString colorModeToString(Forest3DColorMode m) {
    switch (m) {
    case Forest3DColorMode::Natural:        return QStringLiteral("natural");
    case Forest3DColorMode::SpeciesColor:   return QStringLiteral("species");
    case Forest3DColorMode::ExpressionRamp: return QStringLiteral("expression");
    }
    return QStringLiteral("natural");
}

QString rampPaletteToString(Forest3DRampPalette p) {
    switch (p) {
    case Forest3DRampPalette::Viridis: return QStringLiteral("viridis");
    case Forest3DRampPalette::Turbo:   return QStringLiteral("turbo");
    case Forest3DRampPalette::YlGnBu:  return QStringLiteral("ylgnbu");
    case Forest3DRampPalette::RdYlGn:  return QStringLiteral("rdylgn");
    }
    return QStringLiteral("viridis");
}

QString overlayKindToString(Forest3DOverlayKind k) {
    switch (k) {
    case Forest3DOverlayKind::None:           return QStringLiteral("none");
    case Forest3DOverlayKind::StandGrid:      return QStringLiteral("stands");
    case Forest3DOverlayKind::DominantHeight: return QStringLiteral("height");
    case Forest3DOverlayKind::LightField:     return QStringLiteral("lif");
    case Forest3DOverlayKind::ElevationDem:   return QStringLiteral("dem");
    }
    return QStringLiteral("none");
}

} // namespace

ScriptView3D::ScriptView3D(QObject *parent)
    : QObject(parent) {}

void ScriptView3D::setTabWidget(Forest3DTabWidget *tab) {
    sTab = tab;
}

Forest3DTabWidget *ScriptView3D::tabWidget() {
    return sTab.data();
}

void ScriptView3D::markSceneDirty() {
    if (sTab) sTab->markSceneDirty();
}

void ScriptView3D::addToScriptEngine(QJSEngine &engine) {
    auto *obj = new ScriptView3D();
    QJSValue jsObj = engine.newQObject(obj);
    engine.globalObject().setProperty(QStringLiteral("View3D"), jsObj);
}

bool ScriptView3D::available() const {
    return sTab != nullptr && sTab->hasValidAssetPack();
}

void ScriptView3D::sync() {
    if (!sTab) return;
    sTab->syncNow(true);
}

void ScriptView3D::activate() {
    if (!sTab) return;
    sTab->activateTab();
}

QJSValue ScriptView3D::camera() const {
    QJSEngine *eng = GlobalSettings::instance()->scriptEngine();
    if (!eng) return QJSValue();
    QJSValue obj = eng->newObject();
    if (!sTab || !sTab->viewport()) return obj;

    sTab->ensureTerrainReady();
    const auto cam = sTab->viewport()->cameraState();
    float tgt[3] = {0.0f, 0.0f, 0.0f};
    float dist = 0.0f, yaw = 0.0f, pitch = 0.0f;
    sTab->viewport()->getOrbitParams(tgt, dist, yaw, pitch);

    double ix = cam.pos[0], iy = cam.pos[2], iz = cam.pos[1];
    double tx = cam.target[0], ty = cam.target[2], tz = cam.target[1];
    double agl = iz;
    if (sTab->bridge().lastMapping().isValid()) {
        sTab->bridge().lastMapping().forest3dToIland(cam.pos[0], cam.pos[1], cam.pos[2], ix, iy, iz);
        sTab->bridge().lastMapping().forest3dToIland(cam.target[0], cam.target[1], cam.target[2], tx, ty, tz);
        agl = iz - static_cast<double>(sTab->bridge().sampleElevationAtIland(ix, iy));
    }

    obj.setProperty(QStringLiteral("x"), ix);
    obj.setProperty(QStringLiteral("y"), iy);
    obj.setProperty(QStringLiteral("z"), iz);
    obj.setProperty(QStringLiteral("agl"), agl);
    obj.setProperty(QStringLiteral("targetX"), tx);
    obj.setProperty(QStringLiteral("targetY"), ty);
    obj.setProperty(QStringLiteral("targetZ"), tz);
    obj.setProperty(QStringLiteral("distance"), static_cast<double>(dist));
    obj.setProperty(QStringLiteral("yaw"), static_cast<double>(yaw));
    obj.setProperty(QStringLiteral("pitch"), static_cast<double>(pitch));
    obj.setProperty(QStringLiteral("fov"), static_cast<double>(cam.fovDeg));
    return obj;
}

QJSValue ScriptView3D::options() const {
    QJSEngine *eng = GlobalSettings::instance()->scriptEngine();
    if (!eng) return QJSValue();
    QJSValue obj = eng->newObject();
    if (!sTab || !sTab->viewport()) return obj;

    const auto &rs = sTab->viewport()->renderer().settings();
    const auto &bo = sTab->buildOptions();

    obj.setProperty(QStringLiteral("trees"), rs.enable_trees);
    obj.setProperty(QStringLiteral("saplings"), rs.enable_saplings);
    obj.setProperty(QStringLiteral("snags"), rs.enable_dead_standing);
    obj.setProperty(QStringLiteral("lyingDeadwood"), rs.enable_dead_lying);
    obj.setProperty(QStringLiteral("understory"), rs.enable_understory);

    obj.setProperty(QStringLiteral("filter"), bo.treeFilterExpression);
    obj.setProperty(QStringLiteral("filterMode"),
                    bo.filterMode == Forest3DFilterMode::HighlightMatching
                        ? QStringLiteral("highlight")
                        : QStringLiteral("hide"));
    obj.setProperty(QStringLiteral("dimUnselected"), bo.dimUnselected);
    obj.setProperty(QStringLiteral("deadTreeFilter"), bo.deadTreeFilterExpression);
    obj.setProperty(QStringLiteral("saplingFilter"), bo.saplingFilterExpression);

    obj.setProperty(QStringLiteral("colorMode"), colorModeToString(bo.colorMode));
    obj.setProperty(QStringLiteral("colorExpression"), bo.colorExpression);
    obj.setProperty(QStringLiteral("colorPalette"), rampPaletteToString(bo.rampPalette));
    obj.setProperty(QStringLiteral("rampAutoRange"), bo.rampAutoRange);
    obj.setProperty(QStringLiteral("rampMin"), bo.rampMin);
    obj.setProperty(QStringLiteral("rampMax"), bo.rampMax);

    obj.setProperty(QStringLiteral("tintStrength"), static_cast<double>(rs.tint_strength));
    obj.setProperty(QStringLiteral("tintFoliageWeight"), static_cast<double>(rs.tint_foliage_weight));
    obj.setProperty(QStringLiteral("tintWoodWeight"), static_cast<double>(rs.tint_wood_weight));

    obj.setProperty(QStringLiteral("overlay"), overlayKindToString(sTab->overlayKind()));
    obj.setProperty(QStringLiteral("overlayOpacity"), static_cast<double>(sTab->overlayOpacity()));

    obj.setProperty(QStringLiteral("sunAzimuth"), static_cast<double>(rs.sun_azimuth_deg));
    obj.setProperty(QStringLiteral("sunElevation"), static_cast<double>(rs.sun_elevation_deg));
    obj.setProperty(QStringLiteral("dayOfYear"), static_cast<double>(rs.season_day_of_yr));
    obj.setProperty(QStringLiteral("windStrength"), static_cast<double>(rs.wind_strength));
    obj.setProperty(QStringLiteral("fog"), static_cast<double>(rs.fog_density));
    obj.setProperty(QStringLiteral("fogHeightFalloff"), static_cast<double>(rs.fog_height_falloff));
    obj.setProperty(QStringLiteral("skyTurbidity"), static_cast<double>(rs.sky_turbidity));
    obj.setProperty(QStringLiteral("sunIntensity"), static_cast<double>(rs.sun_intensity));
    obj.setProperty(QStringLiteral("ambientIntensity"), static_cast<double>(rs.ambient_intensity));
    obj.setProperty(QStringLiteral("shadows"), rs.enable_shadows);
    obj.setProperty(QStringLiteral("shadowStrength"), static_cast<double>(rs.shadow_strength));
    obj.setProperty(QStringLiteral("ssao"), rs.enable_ssao);
    obj.setProperty(QStringLiteral("ssaoStrength"), static_cast<double>(rs.ssao_strength));
    obj.setProperty(QStringLiteral("exposure"), static_cast<double>(rs.exposure));
    obj.setProperty(QStringLiteral("contrast"), static_cast<double>(rs.contrast));
    obj.setProperty(QStringLiteral("saturation"), static_cast<double>(rs.saturation));
    obj.setProperty(QStringLiteral("foliageWarmth"), static_cast<double>(rs.foliage_warmth));
    obj.setProperty(QStringLiteral("lodBias"), static_cast<double>(rs.lod_bias));
    obj.setProperty(QStringLiteral("forceLod"), sTab->viewport()->renderer().forceLod());
    return obj;
}

void ScriptView3D::setCamera(double x, double y, double z,
                             double targetX, double targetY, double targetZ,
                             double fov) {
    if (!sTab) return;
    sTab->setCameraIland(x, y, z, targetX, targetY, targetZ, fov);
}

void ScriptView3D::setCameraAGL(double x, double y, double agl,
                                double targetX, double targetY, double targetAgl,
                                double fov) {
    if (!sTab) return;
    sTab->setCameraAGL(x, y, agl, targetX, targetY, targetAgl, fov);
}

void ScriptView3D::setOrbit(double targetX, double targetY, double targetAgl,
                            double distance, double yawDeg, double pitchDeg,
                            double fov) {
    if (!sTab) return;
    sTab->setOrbitIland(targetX, targetY, targetAgl, distance, yawDeg, pitchDeg, fov);
}

bool ScriptView3D::lookAtStand(int standId, double distance, double yawDeg, double pitchDeg) {
    if (!sTab) return false;
    return sTab->lookAtStand(standId, distance, yawDeg, pitchDeg);
}

void ScriptView3D::lookAtExtent() {
    if (!sTab) return;
    sTab->lookAtOverview();
}

void ScriptView3D::syncFrom2D() {
    if (!sTab) return;
    sTab->syncFrom2DViewport();
}

void ScriptView3D::setOptions(QJSValue opts) {
    if (!sTab || !sTab->viewport() || !opts.isObject()) return;

    auto &rs = sTab->viewport()->renderer().settings();
    auto &bo = sTab->buildOptions();
    bool needsRebuild = false;

    // Layer toggles
    if (hasProp(opts, QStringLiteral("trees"))) rs.enable_trees = propBool(opts, QStringLiteral("trees"), rs.enable_trees);
    if (hasProp(opts, QStringLiteral("saplings"))) rs.enable_saplings = propBool(opts, QStringLiteral("saplings"), rs.enable_saplings);
    if (hasProp(opts, QStringLiteral("snags"))) rs.enable_dead_standing = propBool(opts, QStringLiteral("snags"), rs.enable_dead_standing);
    if (hasProp(opts, QStringLiteral("deadStanding"))) rs.enable_dead_standing = propBool(opts, QStringLiteral("deadStanding"), rs.enable_dead_standing);
    if (hasProp(opts, QStringLiteral("lyingDeadwood"))) rs.enable_dead_lying = propBool(opts, QStringLiteral("lyingDeadwood"), rs.enable_dead_lying);
    if (hasProp(opts, QStringLiteral("deadLying"))) rs.enable_dead_lying = propBool(opts, QStringLiteral("deadLying"), rs.enable_dead_lying);
    if (hasProp(opts, QStringLiteral("understory"))) rs.enable_understory = propBool(opts, QStringLiteral("understory"), rs.enable_understory);

    // Filtering
    if (hasProp(opts, QStringLiteral("filter"))) {
        const QString f = propString(opts, QStringLiteral("filter")).trimmed();
        if (f != bo.treeFilterExpression) {
            bo.treeFilterExpression = f;
            needsRebuild = true;
        }
    }
    if (hasProp(opts, QStringLiteral("filterMode"))) {
        const QString fm = propString(opts, QStringLiteral("filterMode")).trimmed().toLower();
        const Forest3DFilterMode newMode = (fm == QStringLiteral("highlight"))
                                               ? Forest3DFilterMode::HighlightMatching
                                               : Forest3DFilterMode::HideNonMatching;
        if (newMode != bo.filterMode) {
            bo.filterMode = newMode;
            needsRebuild = true;
        }
    }
    if (hasProp(opts, QStringLiteral("dimUnselected"))) {
        bo.dimUnselected = propBool(opts, QStringLiteral("dimUnselected"), bo.dimUnselected);
    }
    if (hasProp(opts, QStringLiteral("deadTreeFilter"))) {
        const QString df = propString(opts, QStringLiteral("deadTreeFilter")).trimmed();
        if (df != bo.deadTreeFilterExpression) {
            bo.deadTreeFilterExpression = df;
            needsRebuild = true;
        }
    }
    if (hasProp(opts, QStringLiteral("saplingFilter"))) {
        const QString sf = propString(opts, QStringLiteral("saplingFilter")).trimmed();
        if (sf != bo.saplingFilterExpression) {
            bo.saplingFilterExpression = sf;
            needsRebuild = true;
        }
    }

    // Coloring
    if (hasProp(opts, QStringLiteral("colorMode"))) {
        const QString cm = propString(opts, QStringLiteral("colorMode")).trimmed().toLower();
        Forest3DColorMode newMode = Forest3DColorMode::Natural;
        if (cm == QStringLiteral("species")) newMode = Forest3DColorMode::SpeciesColor;
        else if (cm == QStringLiteral("expression") || cm == QStringLiteral("ramp")) newMode = Forest3DColorMode::ExpressionRamp;
        if (newMode != bo.colorMode) {
            bo.colorMode = newMode;
            needsRebuild = true;
            if (newMode == Forest3DColorMode::Natural && !hasProp(opts, QStringLiteral("tintStrength"))) {
                rs.tint_strength = 0.0f;
            } else if (newMode == Forest3DColorMode::SpeciesColor && !hasProp(opts, QStringLiteral("tintStrength")) && rs.tint_strength < 0.05f) {
                rs.tint_strength = 0.35f;
            } else if (newMode == Forest3DColorMode::ExpressionRamp && !hasProp(opts, QStringLiteral("tintStrength")) && rs.tint_strength < 0.05f) {
                rs.tint_strength = 0.75f;
            }
        }
    }
    if (hasProp(opts, QStringLiteral("colorExpression"))) {
        const QString ce = propString(opts, QStringLiteral("colorExpression")).trimmed();
        if (ce != bo.colorExpression) {
            bo.colorExpression = ce;
            needsRebuild = true;
        }
    }
    if (hasProp(opts, QStringLiteral("colorPalette"))) {
        const QString cp = propString(opts, QStringLiteral("colorPalette")).trimmed().toLower();
        Forest3DRampPalette pal = Forest3DRampPalette::Viridis;
        if (cp == QStringLiteral("turbo")) pal = Forest3DRampPalette::Turbo;
        else if (cp == QStringLiteral("ylgnbu")) pal = Forest3DRampPalette::YlGnBu;
        else if (cp == QStringLiteral("rdylgn")) pal = Forest3DRampPalette::RdYlGn;
        if (pal != bo.rampPalette) {
            bo.rampPalette = pal;
            needsRebuild = true;
        }
    }
    const bool explicitAutoRange = hasProp(opts, QStringLiteral("rampAutoRange"));
    if (explicitAutoRange) {
        const bool ar = propBool(opts, QStringLiteral("rampAutoRange"), bo.rampAutoRange);
        if (ar != bo.rampAutoRange) { bo.rampAutoRange = ar; needsRebuild = true; }
    }
    if (hasProp(opts, QStringLiteral("rampMin"))) {
        const double v = propDouble(opts, QStringLiteral("rampMin"), bo.rampMin);
        if (std::fabs(v - bo.rampMin) > 1e-12) { bo.rampMin = v; needsRebuild = true; }
        if (!explicitAutoRange && bo.rampAutoRange) { bo.rampAutoRange = false; needsRebuild = true; }
    }
    if (hasProp(opts, QStringLiteral("rampMax"))) {
        const double v = propDouble(opts, QStringLiteral("rampMax"), bo.rampMax);
        if (std::fabs(v - bo.rampMax) > 1e-12) { bo.rampMax = v; needsRebuild = true; }
        if (!explicitAutoRange && bo.rampAutoRange) { bo.rampAutoRange = false; needsRebuild = true; }
    }

    if (hasProp(opts, QStringLiteral("tintStrength"))) {
        rs.tint_strength = std::clamp(static_cast<float>(propDouble(opts, QStringLiteral("tintStrength"), rs.tint_strength)), 0.0f, 1.0f);
    }
    if (hasProp(opts, QStringLiteral("tintFoliageWeight"))) {
        rs.tint_foliage_weight = std::clamp(static_cast<float>(propDouble(opts, QStringLiteral("tintFoliageWeight"), rs.tint_foliage_weight)), 0.0f, 2.0f);
    }
    if (hasProp(opts, QStringLiteral("tintWoodWeight"))) {
        rs.tint_wood_weight = std::clamp(static_cast<float>(propDouble(opts, QStringLiteral("tintWoodWeight"), rs.tint_wood_weight)), 0.0f, 2.0f);
    }

    // 2D Overlay
    if (hasProp(opts, QStringLiteral("overlay")) || hasProp(opts, QStringLiteral("overlayOpacity"))) {
        Forest3DOverlayKind ovKind = sTab->overlayKind();
        if (hasProp(opts, QStringLiteral("overlay"))) {
            const QString ov = propString(opts, QStringLiteral("overlay")).trimmed().toLower();
            if (ov == QStringLiteral("stands") || ov == QStringLiteral("standgrid")) ovKind = Forest3DOverlayKind::StandGrid;
            else if (ov == QStringLiteral("height")) ovKind = Forest3DOverlayKind::DominantHeight;
            else if (ov == QStringLiteral("lif") || ov == QStringLiteral("light")) ovKind = Forest3DOverlayKind::LightField;
            else if (ov == QStringLiteral("dem") || ov == QStringLiteral("elevation")) ovKind = Forest3DOverlayKind::ElevationDem;
            else ovKind = Forest3DOverlayKind::None;
        }
        const float ovOp = static_cast<float>(propDouble(opts, QStringLiteral("overlayOpacity"), sTab->overlayOpacity()));
        sTab->setOverlayKind(ovKind, ovOp);
    }

    // Atmosphere, Lighting, Tone Grading & Quality
    if (hasProp(opts, QStringLiteral("sunAzimuth")))       rs.sun_azimuth_deg    = static_cast<float>(propDouble(opts, QStringLiteral("sunAzimuth"), rs.sun_azimuth_deg));
    if (hasProp(opts, QStringLiteral("sunElevation")))     rs.sun_elevation_deg  = static_cast<float>(propDouble(opts, QStringLiteral("sunElevation"), rs.sun_elevation_deg));
    if (hasProp(opts, QStringLiteral("dayOfYear")))        rs.season_day_of_yr   = static_cast<float>(propDouble(opts, QStringLiteral("dayOfYear"), rs.season_day_of_yr));
    if (hasProp(opts, QStringLiteral("windStrength")))     rs.wind_strength      = static_cast<float>(propDouble(opts, QStringLiteral("windStrength"), rs.wind_strength));
    if (hasProp(opts, QStringLiteral("wind")))             rs.wind_strength      = static_cast<float>(propDouble(opts, QStringLiteral("wind"), rs.wind_strength));
    if (hasProp(opts, QStringLiteral("fog")))              rs.fog_density        = static_cast<float>(propDouble(opts, QStringLiteral("fog"), rs.fog_density));
    if (hasProp(opts, QStringLiteral("fogDensity")))       rs.fog_density        = static_cast<float>(propDouble(opts, QStringLiteral("fogDensity"), rs.fog_density));
    if (hasProp(opts, QStringLiteral("fogHeightFalloff"))) rs.fog_height_falloff = static_cast<float>(propDouble(opts, QStringLiteral("fogHeightFalloff"), rs.fog_height_falloff));
    if (hasProp(opts, QStringLiteral("skyTurbidity")))     rs.sky_turbidity      = static_cast<float>(propDouble(opts, QStringLiteral("skyTurbidity"), rs.sky_turbidity));
    if (hasProp(opts, QStringLiteral("sunIntensity")))     rs.sun_intensity      = static_cast<float>(propDouble(opts, QStringLiteral("sunIntensity"), rs.sun_intensity));
    if (hasProp(opts, QStringLiteral("ambientIntensity"))) rs.ambient_intensity  = static_cast<float>(propDouble(opts, QStringLiteral("ambientIntensity"), rs.ambient_intensity));
    if (hasProp(opts, QStringLiteral("shadows")))          rs.enable_shadows     = propBool(opts, QStringLiteral("shadows"), rs.enable_shadows);
    if (hasProp(opts, QStringLiteral("shadowStrength")))   rs.shadow_strength    = static_cast<float>(propDouble(opts, QStringLiteral("shadowStrength"), rs.shadow_strength));
    if (hasProp(opts, QStringLiteral("ssao")))             rs.enable_ssao        = propBool(opts, QStringLiteral("ssao"), rs.enable_ssao);
    if (hasProp(opts, QStringLiteral("ssaoStrength")))     rs.ssao_strength      = static_cast<float>(propDouble(opts, QStringLiteral("ssaoStrength"), rs.ssao_strength));
    if (hasProp(opts, QStringLiteral("exposure")))         rs.exposure           = static_cast<float>(propDouble(opts, QStringLiteral("exposure"), rs.exposure));
    if (hasProp(opts, QStringLiteral("contrast")))         rs.contrast           = static_cast<float>(propDouble(opts, QStringLiteral("contrast"), rs.contrast));
    if (hasProp(opts, QStringLiteral("saturation")))       rs.saturation         = static_cast<float>(propDouble(opts, QStringLiteral("saturation"), rs.saturation));
    if (hasProp(opts, QStringLiteral("foliageWarmth")))    rs.foliage_warmth     = static_cast<float>(propDouble(opts, QStringLiteral("foliageWarmth"), rs.foliage_warmth));
    if (hasProp(opts, QStringLiteral("lodBias")))          rs.lod_bias           = static_cast<float>(propDouble(opts, QStringLiteral("lodBias"), rs.lod_bias));
    if (hasProp(opts, QStringLiteral("forceLod")))         sTab->viewport()->renderer().setForceLod(propInt(opts, QStringLiteral("forceLod"), -1));

    const bool activeHighlight = (bo.filterMode == Forest3DFilterMode::HighlightMatching) &&
                                 !bo.treeFilterExpression.trimmed().isEmpty() &&
                                 (needsRebuild || sTab->lastBuildStats().filterError.isEmpty());
    rs.highlight_dim_unselected = activeHighlight && bo.dimUnselected;

    sTab->syncUiFromState();
    if (needsRebuild) {
        if (sTab->isTabActive()) {
            sTab->syncNow(true);
        } else {
            sTab->markSceneDirty();
        }
    } else {
        sTab->viewport()->update();
    }
}

bool ScriptView3D::setSpeciesMapping(QString ilandCode, QString pakCode) {
    if (!sTab) return false;
    return sTab->setRuntimeSpeciesMapping(ilandCode, pakCode);
}

void ScriptView3D::clearSpeciesMappings() {
    if (!sTab) return;
    sTab->clearRuntimeSpeciesMappings();
}

bool ScriptView3D::screenshot(QString fileName, int width, int height) {
    if (!available() || fileName.trimmed().isEmpty()) return false;
    sTab->ensureSyncedForCapture(false);
    const QString outPath = resolveOutputPath(fileName);
    std::string err;
    const bool ok = sTab->viewport()->saveViewportScreenshot(outPath.toStdString(), width, height, &err);
    if (!ok) qWarning() << "View3D.screenshot failed:" << QString::fromStdString(err);
    return ok;
}

bool ScriptView3D::renderStill(QString fileName, QJSValue opts) {
    if (!available() || fileName.trimmed().isEmpty()) return false;
    sTab->ensureSyncedForCapture(false);

    int width = 0;
    int height = 0;
    forest3d::HighQualityStillOptions hq{};
    if (opts.isObject()) {
        width  = propInt(opts, QStringLiteral("width"), 0);
        height = propInt(opts, QStringLiteral("height"), 0);
        hq.samples           = propInt(opts, QStringLiteral("samples"), hq.samples);
        hq.lodBiasMultiplier = static_cast<float>(propDouble(opts, QStringLiteral("lodBiasMultiplier"), hq.lodBiasMultiplier));
        hq.shadowMapSize     = propInt(opts, QStringLiteral("shadowMapSize"), hq.shadowMapSize);
        hq.sunDiscRadiusDeg  = static_cast<float>(propDouble(opts, QStringLiteral("sunDiscRadiusDeg"), hq.sunDiscRadiusDeg));
    }

    const QString outPath = resolveOutputPath(fileName);
    std::string err;
    const bool ok = sTab->viewport()->renderAndSaveHighQualityStill(
        outPath.toStdString(), width, height, hq, &err);
    if (!ok) qWarning() << "View3D.renderStill failed:" << QString::fromStdString(err);
    return ok;
}

bool ScriptView3D::flyAround(QJSValue opts) {
    if (!available() || mInOfflineCapture) return false;
    sTab->ensureSyncedForCapture(false);
    if (!sTab->bridge().lastMapping().isValid()) return false;

    Model *model = GlobalSettings::instance()->model();
    const double defTx = model ? model->extent().center().x() : 0.0;
    const double defTy = model ? model->extent().center().y() : 0.0;
    const double defDiag = model ? std::hypot(model->extent().width(), model->extent().height()) : 400.0;

    const double targetX   = propDouble(opts, QStringLiteral("targetX"), defTx);
    const double targetY   = propDouble(opts, QStringLiteral("targetY"), defTy);
    const double targetAgl = propDouble(opts, QStringLiteral("targetAgl"), 15.0);
    const double radius    = propDouble(opts, QStringLiteral("radius"), std::clamp(defDiag * 0.60, 80.0, 4000.0));

    double pitch = 28.0;
    if (hasProp(opts, QStringLiteral("pitch"))) {
        pitch = propDouble(opts, QStringLiteral("pitch"), 28.0);
    } else if (hasProp(opts, QStringLiteral("heightAgl"))) {
        const double hAgl = propDouble(opts, QStringLiteral("heightAgl"), targetAgl + radius * 0.5);
        pitch = std::atan2(hAgl - targetAgl, std::max(radius, 1.0)) * (180.0 / M_PI);
    } else if (hasProp(opts, QStringLiteral("height")) && !hasProp(opts, QStringLiteral("width"))) {
        // When `width` is not passed, `height` means camera height AGL
        const double hAgl = propDouble(opts, QStringLiteral("height"), targetAgl + radius * 0.5);
        pitch = std::atan2(hAgl - targetAgl, std::max(radius, 1.0)) * (180.0 / M_PI);
    }

    const double startYaw    = propDouble(opts, QStringLiteral("startYaw"), 0.0);
    const double endYaw      = propDouble(opts, QStringLiteral("endYaw"), 360.0);
    const int    fps         = std::max(1, propInt(opts, QStringLiteral("fps"), 30));
    const double durationSec = std::max(0.1, propDouble(opts, QStringLiteral("durationSec"), 12.0));
    const int    frames      = hasProp(opts, QStringLiteral("frames"))
                                   ? std::max(1, propInt(opts, QStringLiteral("frames"), 180))
                                   : std::max(1, static_cast<int>(std::lround(durationSec * static_cast<double>(fps))));
    const double fov         = propDouble(opts, QStringLiteral("fov"), -1.0);
    const QString outputRaw  = propString(opts, QStringLiteral("output")).trimmed();

    const double tz = hasProp(opts, QStringLiteral("targetZ"))
                          ? propDouble(opts, QStringLiteral("targetZ"), 0.0)
                          : static_cast<double>(sTab->bridge().sampleElevationAtIland(targetX, targetY)) + targetAgl;
    float tgt[3] = {0.0f, 0.0f, 0.0f};
    sTab->bridge().lastMapping().ilandToForest3d(targetX, targetY, tz, tgt[0], tgt[1], tgt[2]);

    if (outputRaw.isEmpty()) {
        const bool loop = propBool(opts, QStringLiteral("loop"), true);
        const double degPerSec = hasProp(opts, QStringLiteral("speed"))
                                     ? propDouble(opts, QStringLiteral("speed"), 18.0)
                                     : (endYaw - startYaw) / durationSec;
        sTab->viewport()->startOrbitAnimation(
            tgt,
            static_cast<float>(radius),
            static_cast<float>(pitch),
            static_cast<float>(startYaw),
            static_cast<float>(degPerSec),
            static_cast<float>(fov),
            loop,
            static_cast<float>(endYaw));
        return true;
    }

    const int imgW = propInt(opts, QStringLiteral("width"), 1280);
    int imgH = 720;
    if (hasProp(opts, QStringLiteral("imageHeight"))) imgH = propInt(opts, QStringLiteral("imageHeight"), 720);
    else if (hasProp(opts, QStringLiteral("heightPx"))) imgH = propInt(opts, QStringLiteral("heightPx"), 720);
    else if (hasProp(opts, QStringLiteral("height")) &&
             (hasProp(opts, QStringLiteral("width")) || hasProp(opts, QStringLiteral("pitch")) || hasProp(opts, QStringLiteral("heightAgl")))) {
        imgH = propInt(opts, QStringLiteral("height"), 720);
    }

    const QString outPath = resolveOutputPath(outputRaw);
    mInOfflineCapture = true;
    std::string err;
    const bool ok = sTab->viewport()->exportOrbitAnimation(
        tgt,
        static_cast<float>(radius),
        static_cast<float>(pitch),
        static_cast<float>(startYaw),
        static_cast<float>(endYaw),
        static_cast<float>(fov),
        imgW,
        imgH,
        frames,
        fps,
        outPath.toStdString(),
        &err,
        [](int, int) -> bool {
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
            ModelController *ctrl = GlobalSettings::instance()->controller();
            return !(ctrl && ctrl->isPaused());
        });
    mInOfflineCapture = false;
    if (!ok) qWarning() << "View3D.flyAround export failed:" << QString::fromStdString(err);
    return ok;
}

bool ScriptView3D::flyPath(QJSValue keyframesVal, QJSValue opts) {
    if (!available() || mInOfflineCapture || !keyframesVal.isArray()) return false;
    sTab->ensureSyncedForCapture(false);
    if (!sTab->bridge().lastMapping().isValid()) return false;

    const int len = keyframesVal.property(QStringLiteral("length")).toInt();
    if (len <= 0) return false;

    std::vector<forest3d::CameraKeyframe> kfs;
    kfs.reserve(static_cast<size_t>(len));
    for (int i = 0; i < len; ++i) {
        const QJSValue item = keyframesVal.property(static_cast<quint32>(i));
        if (!item.isObject()) continue;

        const double x = propDouble(item, QStringLiteral("x"), 0.0);
        const double y = propDouble(item, QStringLiteral("y"), 0.0);
        const double z = hasProp(item, QStringLiteral("z"))
                             ? propDouble(item, QStringLiteral("z"), 0.0)
                             : static_cast<double>(sTab->bridge().sampleElevationAtIland(x, y)) +
                                   propDouble(item, QStringLiteral("agl"), 35.0);

        const double tx = propDouble(item, QStringLiteral("targetX"), x);
        const double ty = propDouble(item, QStringLiteral("targetY"), y);
        const double tz = hasProp(item, QStringLiteral("targetZ"))
                              ? propDouble(item, QStringLiteral("targetZ"), 0.0)
                              : static_cast<double>(sTab->bridge().sampleElevationAtIland(tx, ty)) +
                                    propDouble(item, QStringLiteral("targetAgl"), 15.0);

        forest3d::CameraKeyframe kf{};
        kf.time_sec = static_cast<float>(propDouble(item, QStringLiteral("time"), static_cast<double>(i) * 2.0));
        sTab->bridge().lastMapping().ilandToForest3d(x, y, z, kf.pos[0], kf.pos[1], kf.pos[2]);
        sTab->bridge().lastMapping().ilandToForest3d(tx, ty, tz, kf.target[0], kf.target[1], kf.target[2]);
        kf.fov_deg = static_cast<float>(propDouble(item, QStringLiteral("fov"), 48.0));
        kfs.push_back(kf);
    }
    if (kfs.empty()) return false;

    const QString outputRaw = propString(opts, QStringLiteral("output")).trimmed();
    if (outputRaw.isEmpty()) {
        const bool loop = propBool(opts, QStringLiteral("loop"), false);
        sTab->viewport()->startSplineAnimation(kfs, loop);
        return true;
    }

    const int fps = std::max(1, propInt(opts, QStringLiteral("fps"), 30));
    const float spanSec = std::max(kfs.back().time_sec - kfs.front().time_sec, 1.0f);
    const int frames = hasProp(opts, QStringLiteral("frames"))
                           ? std::max(1, propInt(opts, QStringLiteral("frames"), 180))
                           : std::max(1, static_cast<int>(std::lround(spanSec * static_cast<float>(fps))));
    const int imgW = propInt(opts, QStringLiteral("width"), 1280);
    const int imgH = propInt(opts, QStringLiteral("height"), 720);

    const QString outPath = resolveOutputPath(outputRaw);
    mInOfflineCapture = true;
    std::string err;
    const bool ok = sTab->viewport()->exportSplineAnimation(
        kfs,
        imgW,
        imgH,
        frames,
        fps,
        outPath.toStdString(),
        &err,
        [](int, int) -> bool {
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
            ModelController *ctrl = GlobalSettings::instance()->controller();
            return !(ctrl && ctrl->isPaused());
        });
    mInOfflineCapture = false;
    if (!ok) qWarning() << "View3D.flyPath export failed:" << QString::fromStdString(err);
    return ok;
}

void ScriptView3D::stopAnimation() {
    if (sTab && sTab->viewport()) {
        sTab->viewport()->stopAnimation();
    }
}

bool ScriptView3D::startVideo(QString fileName, int fps, int width, int height) {
    if (!available() || fileName.trimmed().isEmpty()) return false;
    const QString outPath = resolveOutputPath(fileName);
    std::string err;
    const bool ok = sTab->viewport()->startOffscreenVideo(outPath.toStdString(), width, height, fps, &err);
    if (!ok) qWarning() << "View3D.startVideo failed:" << QString::fromStdString(err);
    return ok;
}

bool ScriptView3D::captureVideoFrame() {
    if (!available()) return false;
    sTab->ensureSyncedForCapture(false);
    std::string err;
    const bool ok = sTab->viewport()->captureOffscreenVideoFrame(&err);
    if (!ok) qWarning() << "View3D.captureVideoFrame failed:" << QString::fromStdString(err);
    return ok;
}

bool ScriptView3D::stopVideo() {
    if (!sTab || !sTab->viewport()) return false;
    return sTab->viewport()->stopOffscreenVideo();
}
