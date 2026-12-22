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

#include "forest3dtab.h"

#include "deadtree.h"
#include "globalsettings.h"
#include "mapgrid.h"
#include "model.h"
#include "modelcontroller.h"
#include "resourceunit.h"
#include "resourceunitspecies.h"
#include "snag.h"
#include "tree.h"
#include "understory.h"
#include "understoryplant.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPixmap>
#include <QProgressDialog>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace {

inline uint64_t hashMix64(uint64_t h, uint64_t v) noexcept {
    v += 0x9E3779B97F4A7C15ull;
    v = (v ^ (v >> 30u)) * 0xBF58476D1CE4E5B9ull;
    v = (v ^ (v >> 27u)) * 0x94D049BB133111EBull;
    v ^= (v >> 31u);
    return h ^ (v + 0x9E3779B97F4A7C15ull + (h << 6u) + (h >> 2u));
}

inline uint64_t doubleToBits(double d) noexcept {
    if (std::isnan(d)) return 0x7FF8000000000000ull; // canonical quiet NaN
    if (d == 0.0) d = 0.0; // normalize -0.0
    uint64_t bits = 0u;
    std::memcpy(&bits, &d, sizeof(uint64_t));
    return bits;
}

class CompactScrollArea final : public QScrollArea {
public:
    using QScrollArea::QScrollArea;
    QSize sizeHint() const override { return QSize(240, 320); }
    QSize minimumSizeHint() const override { return QSize(180, 120); }
};

struct ViewportPauseGuard {
    forest3d::ForestWidget *viewport = nullptr;
    bool wasActive = false;
    explicit ViewportPauseGuard(forest3d::ForestWidget *vp)
        : viewport(vp), wasActive(vp && vp->isRenderingActive()) {
        if (viewport) viewport->setRenderingActive(false);
    }
    ~ViewportPauseGuard() {
        if (viewport) viewport->setRenderingActive(wasActive);
    }
    ViewportPauseGuard(const ViewportPauseGuard &) = delete;
    ViewportPauseGuard &operator=(const ViewportPauseGuard &) = delete;
};

} // namespace

void Forest3DTabWidget::BoundSlider::syncFromGetter() const {
    if (!slider || !valueLabel || !getter) return;
    const float v = getter();
    const float t = (v - minVal) / std::max(maxVal - minVal, 1e-6f);
    const int iv = std::clamp(static_cast<int>(std::lround(t * static_cast<float>(steps))), 0, steps);
    const QSignalBlocker blk(slider);
    slider->setValue(iv);
    valueLabel->setText(QString::number(v, 'f', decimals) + suffix);
}

Forest3DTabWidget::Forest3DTabWidget(QWidget *parent)
    : QWidget(parent) {
    mConfig.loadGlobal();

    buildCenterUi();
    buildScenePanel();
    buildAppearancePanel();

    // Apply initial global appearance defaults and asset pack paths
    mViewport->renderer().settings() = mConfig.effectiveAppearance();
    mViewport->setRenderingActive(false); // Idle until tab is activated
    applyConfigPathsAndMapper();
    syncUiFromState();
}

Forest3DTabWidget::~Forest3DTabWidget() {
    if (mViewport) {
        mViewport->stopAnimation();
        mViewport->stopVideoRecording();
        mViewport->stopOffscreenVideo();
    }
}

void Forest3DTabWidget::buildCenterUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Setup prompt banner (visible only when trees.pak is unconfigured or invalid)
    mSetupBanner = new QFrame(this);
    mSetupBanner->setFrameShape(QFrame::StyledPanel);
    mSetupBanner->setStyleSheet(QStringLiteral(
        "QFrame { background-color: #fff6db; border-bottom: 1px solid #d4b24c; }"
        "QLabel { color: #4a3700; }"));
    auto *bannerLayout = new QHBoxLayout(mSetupBanner);
    bannerLayout->setContentsMargins(10, 6, 10, 6);
    mSetupBannerLabel = new QLabel(mSetupBanner);
    mSetupBannerLabel->setWordWrap(true);
    mSetupBannerLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mSetupBannerLabel->setMinimumWidth(0);
    auto *btnBannerSetup = new QPushButton(QStringLiteral("Configure 3D Assets..."), mSetupBanner);
    bannerLayout->addWidget(mSetupBannerLabel, 1);
    bannerLayout->addWidget(btnBannerSetup);
    root->addWidget(mSetupBanner);

    // 3D OpenGL 4.5 viewport
    mViewport = new forest3d::ForestWidget(this);
    mViewport->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    root->addWidget(mViewport, 1);

    // Compact two-row bottom status bar
    auto *statusBar = new QFrame(this);
    statusBar->setFrameShape(QFrame::StyledPanel);
    auto *stVBox = new QVBoxLayout(statusBar);
    stVBox->setContentsMargins(8, 3, 8, 3);
    stVBox->setSpacing(2);

    auto *stRow1 = new QHBoxLayout();
    stRow1->setContentsMargins(0, 0, 0, 0);
    stRow1->setSpacing(10);
    mStatusInfoLabel = new QLabel(QStringLiteral("3D View ready — load an iLand model to populate."), statusBar);
    mStatusInfoLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mStatusInfoLabel->setMinimumWidth(0);
    mStatusPerfLabel = new QLabel(QString(), statusBar);
    mStatusPerfLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    mStatusPerfLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    stRow1->addWidget(mStatusInfoLabel, 3);
    stRow1->addWidget(mStatusPerfLabel, 0);
    stVBox->addLayout(stRow1);

    auto *stRow2 = new QHBoxLayout();
    stRow2->setContentsMargins(0, 0, 0, 0);
    stRow2->setSpacing(8);
    mStatusLocLabel = new QLabel(QString(), statusBar);
    mStatusLocLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mStatusLocLabel->setMinimumWidth(0);
    mShowIn2DBtn = new QPushButton(QStringLiteral("Show in 2D"), statusBar);
    mShowIn2DBtn->setEnabled(false);
    mShowIn2DBtn->setToolTip(QStringLiteral(
        "Switch to 2D landscape view centered on the clicked ground point (or current view target) with matching zoom"));
    mSetupBtn = new QPushButton(QStringLiteral("3D Setup..."), statusBar);
    mSetupBtn->setToolTip(QStringLiteral("Configure trees.pak asset pack, terrain textures, and species mapping"));
    stRow2->addWidget(mStatusLocLabel, 1);
    stRow2->addWidget(mShowIn2DBtn);
    stRow2->addWidget(mSetupBtn);
    stVBox->addLayout(stRow2);
    root->addWidget(statusBar);

    connect(btnBannerSetup, &QPushButton::clicked, this, &Forest3DTabWidget::openSettingsDialog);
    connect(mSetupBtn, &QPushButton::clicked, this, &Forest3DTabWidget::openSettingsDialog);
    connect(mShowIn2DBtn, &QPushButton::clicked, this, &Forest3DTabWidget::onShowIn2D);
    connect(mViewport, &forest3d::ForestWidget::terrainClicked, this, &Forest3DTabWidget::onTerrainClicked);
    connect(mViewport, &forest3d::ForestWidget::frameRendered, this, &Forest3DTabWidget::onFrameRendered);
    connect(mViewport, &forest3d::ForestWidget::assetPackLoaded, this, &Forest3DTabWidget::onAssetPackLoaded);
    connect(mViewport, &forest3d::ForestWidget::rendererError, this, &Forest3DTabWidget::onRendererError);
    connect(mViewport, &forest3d::ForestWidget::animationFinished, this, [this]() {
        if (mFlyAroundBtn && mFlyAroundBtn->isChecked()) {
            const QSignalBlocker blk(mFlyAroundBtn);
            mFlyAroundBtn->setChecked(false);
        }
    });
}

Forest3DTabWidget::BoundSlider *Forest3DTabWidget::addBoundSlider(
    QWidget *parent,
    QFormLayout *form,
    const QString &label,
    float minVal,
    float maxVal,
    int steps,
    int decimals,
    const QString &suffix,
    std::function<float()> getter,
    std::function<void(float)> setter) {
    auto bs = std::make_unique<BoundSlider>();
    bs->minVal = minVal;
    bs->maxVal = maxVal;
    bs->steps = steps;
    bs->decimals = decimals;
    bs->suffix = suffix;
    bs->getter = std::move(getter);
    bs->setter = std::move(setter);

    auto *row = new QWidget(parent);
    auto *hbox = new QHBoxLayout(row);
    hbox->setContentsMargins(0, 0, 0, 0);
    hbox->setSpacing(6);

    bs->slider = new QSlider(Qt::Horizontal, row);
    bs->slider->setRange(0, steps);
    bs->valueLabel = new QLabel(row);
    bs->valueLabel->setMinimumWidth(48);
    bs->valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

    BoundSlider *rawPtr = bs.get();
    connect(bs->slider, &QSlider::valueChanged, this, [rawPtr](int iv) {
        const float t = static_cast<float>(iv) / static_cast<float>(rawPtr->steps);
        const float v = rawPtr->minVal + t * (rawPtr->maxVal - rawPtr->minVal);
        rawPtr->valueLabel->setText(QString::number(v, 'f', rawPtr->decimals) + rawPtr->suffix);
        if (rawPtr->setter) rawPtr->setter(v);
    });

    hbox->addWidget(bs->slider, 1);
    hbox->addWidget(bs->valueLabel);
    form->addRow(label, row);

    rawPtr->syncFromGetter();
    mAppearanceSliders.push_back(std::move(bs));
    return rawPtr;
}

void Forest3DTabWidget::buildScenePanel() {
    auto *scroll = new CompactScrollArea();
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setMinimumWidth(180);

    auto *panel = new QWidget(scroll);
    auto *root = new QVBoxLayout(panel);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(8);

    // --- Group 1: Camera & View ---
    auto *grpCam = new QGroupBox(QStringLiteral("Camera && View"), panel);
    auto *formCam = new QFormLayout(grpCam);
    formCam->setContentsMargins(6, 6, 6, 6);
    formCam->setSpacing(5);

    mCamModeCombo = new QComboBox(grpCam);
    mCamModeCombo->addItems({QStringLiteral("Orbit"), QStringLiteral("WASD Flyover")});
    formCam->addRow(QStringLiteral("Mode:"), mCamModeCombo);

    mFovSlider = addBoundSlider(
        grpCam, formCam, QStringLiteral("FOV:"), 25.0f, 85.0f, 120, 0, QString::fromUtf8("\u00B0"),
        [this]() { return mViewport->cameraState().fovDeg; },
        [this](float v) { mViewport->setFovDeg(v); });

    auto *presetRow = new QHBoxLayout();
    presetRow->setSpacing(4);
    auto *btnOverview = new QPushButton(QStringLiteral("Overview"), grpCam);
    auto *btnCloseup = new QPushButton(QStringLiteral("Close-up"), grpCam);
    mStepInBtn = new QPushButton(QStringLiteral("Step In"), grpCam);
    mStepInBtn->setToolTip(QStringLiteral(
        "Step into the forest at eye level (~2 m above ground) in WASD/Arrow walk mode.\n"
        "Tip: double-left-click anywhere on the ground to jump straight there; press Backspace to step back out!"));
    presetRow->addWidget(btnOverview);
    presetRow->addWidget(btnCloseup);
    presetRow->addWidget(mStepInBtn);
    formCam->addRow(presetRow);

    // Fly-Around controls
    auto *flyRow = new QHBoxLayout();
    flyRow->setSpacing(4);
    mFlyAroundBtn = new QPushButton(QStringLiteral("Fly-Around"), grpCam);
    mFlyAroundBtn->setCheckable(true);
    mFlySpeedSpin = new QDoubleSpinBox(grpCam);
    mFlySpeedSpin->setRange(-180.0, 180.0);
    mFlySpeedSpin->setValue(18.0);
    mFlySpeedSpin->setSuffix(QString::fromUtf8("\u00B0/s"));
    mFlySpeedSpin->setDecimals(0);
    mFlySpeedSpin->setToolTip(QStringLiteral("Orbit rotation speed (degrees/second)"));
    flyRow->addWidget(mFlyAroundBtn);
    flyRow->addWidget(mFlySpeedSpin);
    formCam->addRow(flyRow);

    auto *flyParamRow = new QHBoxLayout();
    flyParamRow->setSpacing(4);
    mFlyRadiusSpin = new QDoubleSpinBox(grpCam);
    mFlyRadiusSpin->setRange(15.0, 30000.0);
    mFlyRadiusSpin->setValue(300.0);
    mFlyRadiusSpin->setSuffix(QStringLiteral(" m"));
    mFlyRadiusSpin->setDecimals(0);
    mFlyRadiusSpin->setToolTip(QStringLiteral("Orbit radius around current target (m)"));
    mFlyPitchSpin = new QDoubleSpinBox(grpCam);
    mFlyPitchSpin->setRange(2.0, 82.0);
    mFlyPitchSpin->setValue(26.0);
    mFlyPitchSpin->setSuffix(QString::fromUtf8("\u00B0"));
    mFlyPitchSpin->setDecimals(0);
    mFlyPitchSpin->setToolTip(QStringLiteral("Orbit elevation pitch angle (degrees)"));
    flyParamRow->addWidget(new QLabel(QStringLiteral("R:"), grpCam));
    flyParamRow->addWidget(mFlyRadiusSpin, 1);
    flyParamRow->addWidget(new QLabel(QStringLiteral("Pitch:"), grpCam));
    flyParamRow->addWidget(mFlyPitchSpin, 1);
    formCam->addRow(flyParamRow);

    // Camera Bookmarks
    auto *bmRow = new QHBoxLayout();
    bmRow->setSpacing(4);
    mBookmarkCombo = new QComboBox(grpCam);
    mBookmarkCombo->setMinimumWidth(80);
    mBookmarkCombo->setPlaceholderText(QStringLiteral("Bookmarks"));
    auto *btnBmGo = new QPushButton(QStringLiteral("Go"), grpCam);
    auto *btnBmSave = new QPushButton(QStringLiteral("+"), grpCam);
    btnBmSave->setMaximumWidth(26);
    btnBmSave->setToolTip(QStringLiteral("Save current camera as bookmark"));
    auto *btnBmDel = new QPushButton(QStringLiteral("-"), grpCam);
    btnBmDel->setMaximumWidth(26);
    btnBmDel->setToolTip(QStringLiteral("Delete selected camera bookmark"));
    bmRow->addWidget(mBookmarkCombo, 1);
    bmRow->addWidget(btnBmGo);
    bmRow->addWidget(btnBmSave);
    bmRow->addWidget(btnBmDel);
    formCam->addRow(bmRow);

    root->addWidget(grpCam);

    // --- Group 2: What to Render (Layers) ---
    auto *grpLayers = new QGroupBox(QStringLiteral("Layers"), panel);
    auto *layVBox = new QVBoxLayout(grpLayers);
    layVBox->setContentsMargins(6, 6, 6, 6);
    layVBox->setSpacing(4);

    mCbTrees = new QCheckBox(QStringLiteral("Living trees (> 4 m)"), grpLayers);
    mCbSaplings = new QCheckBox(QStringLiteral("Saplings (< 4 m)"), grpLayers);
    mCbDeadStanding = new QCheckBox(QStringLiteral("Standing snags"), grpLayers);
    mCbDeadLying = new QCheckBox(QStringLiteral("Lying deadwood"), grpLayers);
    mCbUnderstory = new QCheckBox(QStringLiteral("Understory"), grpLayers);
    mCbTrees->setChecked(true);
    mCbSaplings->setChecked(true);
    mCbDeadStanding->setChecked(true);
    mCbDeadLying->setChecked(true);
    mCbUnderstory->setChecked(true);
    layVBox->addWidget(mCbTrees);
    layVBox->addWidget(mCbSaplings);
    layVBox->addWidget(mCbDeadStanding);
    layVBox->addWidget(mCbDeadLying);
    layVBox->addWidget(mCbUnderstory);

    auto *ovForm = new QFormLayout();
    ovForm->setContentsMargins(0, 4, 0, 0);
    ovForm->setSpacing(4);
    mOverlayCombo = new QComboBox(grpLayers);
    mOverlayCombo->addItem(QStringLiteral("None"), static_cast<int>(Forest3DOverlayKind::None));
    mOverlayCombo->addItem(QStringLiteral("Stand Grid"), static_cast<int>(Forest3DOverlayKind::StandGrid));
    mOverlayCombo->addItem(QStringLiteral("Dominant Height"), static_cast<int>(Forest3DOverlayKind::DominantHeight));
    mOverlayCombo->addItem(QStringLiteral("Light Field (LIF)"), static_cast<int>(Forest3DOverlayKind::LightField));
    mOverlayCombo->addItem(QStringLiteral("Elevation (DEM)"), static_cast<int>(Forest3DOverlayKind::ElevationDem));
    ovForm->addRow(QStringLiteral("2D Overlay:"), mOverlayCombo);

    mOverlayOpacitySlider = addBoundSlider(
        grpLayers, ovForm, QStringLiteral("Opacity:"), 0.0f, 100.0f, 100, 0, QStringLiteral("%"),
        [this]() { return mOverlayOpacity * 100.0f; },
        [this](float pct) {
            mOverlayOpacity = std::clamp(pct * 0.01f, 0.0f, 1.0f);
            updateOverlayOnViewport();
        });
    layVBox->addLayout(ovForm);
    root->addWidget(grpLayers);

    // --- Group 3: Filtering & Coloring ---
    auto *grpFilter = new QGroupBox(QStringLiteral("Filtering && Coloring"), panel);
    auto *filtVBox = new QVBoxLayout(grpFilter);
    filtVBox->setContentsMargins(6, 6, 6, 6);
    filtVBox->setSpacing(5);

    auto *filtRow = new QHBoxLayout();
    filtRow->setSpacing(4);
    mFilterEdit = new QLineEdit(grpFilter);
    mFilterEdit->setMinimumWidth(80);
    mFilterEdit->setPlaceholderText(QStringLiteral("Filter (e.g. species = pimu, dbh > 25)"));
    mFilterEdit->setToolTip(QStringLiteral(
        "iLand Expression syntax:\n"
        "Use =, <>, and, or (NOT == / &&). Species IDs are unquoted (e.g. species = fasy).\n"
        "Filters living trees, and in Hide mode compatible expressions (e.g. species = pimu, height > 1.5)\n"
        "also filter saplings and deadwood.\n"
        "Examples: species = pimu, dbh > 30, in(species, piab, fasy) = true, lri < 0.3"));
    auto *btnApplyFilt = new QPushButton(QStringLiteral("Apply"), grpFilter);
    auto *btnClearFilt = new QPushButton(QStringLiteral("X"), grpFilter);
    btnClearFilt->setMaximumWidth(26);
    btnClearFilt->setToolTip(QStringLiteral("Clear tree filter"));
    filtRow->addWidget(mFilterEdit, 1);
    filtRow->addWidget(btnApplyFilt);
    filtRow->addWidget(btnClearFilt);
    filtVBox->addLayout(filtRow);

    mFilterStatusLabel = new QLabel(grpFilter);
    mFilterStatusLabel->setWordWrap(true);
    mFilterStatusLabel->setVisible(false);
    filtVBox->addWidget(mFilterStatusLabel);

    auto *filtForm = new QFormLayout();
    filtForm->setContentsMargins(0, 0, 0, 0);
    filtForm->setSpacing(4);
    mFilterModeCombo = new QComboBox(grpFilter);
    mFilterModeCombo->addItem(QStringLiteral("Hide non-matching"), static_cast<int>(Forest3DFilterMode::HideNonMatching));
    mFilterModeCombo->addItem(QStringLiteral("Highlight matching"), static_cast<int>(Forest3DFilterMode::HighlightMatching));
    filtForm->addRow(QStringLiteral("Filter Mode:"), mFilterModeCombo);

    mCbDimUnselected = new QCheckBox(QStringLiteral("Dim non-matching trees"), grpFilter);
    mCbDimUnselected->setChecked(true);
    mCbDimUnselected->setEnabled(false);
    filtForm->addRow(mCbDimUnselected);

    mColorModeCombo = new QComboBox(grpFilter);
    mColorModeCombo->addItem(QStringLiteral("Natural"), static_cast<int>(Forest3DColorMode::Natural));
    mColorModeCombo->addItem(QStringLiteral("Species Color Tint"), static_cast<int>(Forest3DColorMode::SpeciesColor));
    mColorModeCombo->addItem(QStringLiteral("Expression Ramp"), static_cast<int>(Forest3DColorMode::ExpressionRamp));
    filtForm->addRow(QStringLiteral("Coloring:"), mColorModeCombo);

    mTintStrengthSlider = addBoundSlider(
        grpFilter, filtForm, QStringLiteral("Tint Strength:"), 0.0f, 100.0f, 100, 0, QStringLiteral("%"),
        [this]() { return mViewport->renderer().settings().tint_strength * 100.0f; },
        [this](float pct) {
            mViewport->renderer().settings().tint_strength = std::clamp(pct * 0.01f, 0.0f, 1.0f);
            mViewport->update();
        });
    filtVBox->addLayout(filtForm);

    // Expression ramp sub-panel
    mRampControlsWidget = new QWidget(grpFilter);
    auto *rampForm = new QFormLayout(mRampControlsWidget);
    rampForm->setContentsMargins(0, 2, 0, 2);
    rampForm->setSpacing(4);

    auto *rampExprRow = new QHBoxLayout();
    rampExprRow->setSpacing(4);
    mRampExprEdit = new QLineEdit(QStringLiteral("dbh"), mRampControlsWidget);
    mRampExprEdit->setMinimumWidth(80);
    mRampExprEdit->setPlaceholderText(QStringLiteral("Numeric expression (dbh, height, age, lri, stress)"));
    auto *btnApplyRamp = new QPushButton(QStringLiteral("Apply"), mRampControlsWidget);
    rampExprRow->addWidget(mRampExprEdit, 1);
    rampExprRow->addWidget(btnApplyRamp);
    rampForm->addRow(QStringLiteral("Expr:"), rampExprRow);

    mRampPaletteCombo = new QComboBox(mRampControlsWidget);
    mRampPaletteCombo->addItem(QStringLiteral("Viridis"), static_cast<int>(Forest3DRampPalette::Viridis));
    mRampPaletteCombo->addItem(QStringLiteral("Turbo"), static_cast<int>(Forest3DRampPalette::Turbo));
    mRampPaletteCombo->addItem(QStringLiteral("YlGnBu"), static_cast<int>(Forest3DRampPalette::YlGnBu));
    mRampPaletteCombo->addItem(QStringLiteral("RdYlGn"), static_cast<int>(Forest3DRampPalette::RdYlGn));
    rampForm->addRow(QStringLiteral("Palette:"), mRampPaletteCombo);

    mCbRampAutoRange = new QCheckBox(QStringLiteral("Auto min/max range"), mRampControlsWidget);
    mCbRampAutoRange->setChecked(true);
    rampForm->addRow(mCbRampAutoRange);

    auto *rangeRow = new QHBoxLayout();
    rangeRow->setSpacing(4);
    mRampMinSpin = new QDoubleSpinBox(mRampControlsWidget);
    mRampMinSpin->setRange(-1e6, 1e6);
    mRampMinSpin->setValue(0.0);
    mRampMinSpin->setEnabled(false);
    mRampMaxSpin = new QDoubleSpinBox(mRampControlsWidget);
    mRampMaxSpin->setRange(-1e6, 1e6);
    mRampMaxSpin->setValue(60.0);
    mRampMaxSpin->setEnabled(false);
    rangeRow->addWidget(mRampMinSpin, 1);
    rangeRow->addWidget(new QLabel(QStringLiteral(".."), mRampControlsWidget));
    rangeRow->addWidget(mRampMaxSpin, 1);
    rampForm->addRow(QStringLiteral("Range:"), rangeRow);

    mRampRangeLabel = new QLabel(mRampControlsWidget);
    mRampRangeLabel->setWordWrap(true);
    rampForm->addRow(mRampRangeLabel);

    mRampControlsWidget->setVisible(false);
    filtVBox->addWidget(mRampControlsWidget);

    // Compact Species Legend
    auto *legHeader = new QLabel(QStringLiteral("Species Colors && 3D Mapping:"), grpFilter);
    filtVBox->addWidget(legHeader);
    mSpeciesLegendList = new QListWidget(grpFilter);
    mSpeciesLegendList->setMaximumHeight(140);
    mSpeciesLegendList->setSelectionMode(QAbstractItemView::NoSelection);
    filtVBox->addWidget(mSpeciesLegendList);

    root->addWidget(grpFilter);

    // --- Group 4: Live Sync & Export ---
    auto *grpSync = new QGroupBox(QStringLiteral("Sync && Export"), panel);
    auto *syncVBox = new QVBoxLayout(grpSync);
    syncVBox->setContentsMargins(6, 6, 6, 6);
    syncVBox->setSpacing(5);

    auto *autoRow = new QHBoxLayout();
    mCbAutoUpdate = new QCheckBox(QStringLiteral("Auto-update every"), grpSync);
    mCbAutoUpdate->setChecked(true);
    mUpdateIntervalSpin = new QSpinBox(grpSync);
    mUpdateIntervalSpin->setRange(1, 500);
    mUpdateIntervalSpin->setValue(1);
    mUpdateIntervalSpin->setSuffix(QStringLiteral(" yr"));
    autoRow->addWidget(mCbAutoUpdate);
    autoRow->addWidget(mUpdateIntervalSpin);
    syncVBox->addLayout(autoRow);

    auto *btnRefreshNow = new QPushButton(QStringLiteral("Refresh Now"), grpSync);
    syncVBox->addWidget(btnRefreshNow);

    auto *capRow = new QHBoxLayout();
    capRow->setSpacing(4);
    auto *btnSnap = new QPushButton(QStringLiteral("Snapshot PNG..."), grpSync);
    mHqSamplesCombo = new QComboBox(grpSync);
    mHqSamplesCombo->addItem(QStringLiteral("8x"), 8);
    mHqSamplesCombo->addItem(QStringLiteral("16x"), 16);
    mHqSamplesCombo->addItem(QStringLiteral("32x"), 32);
    mHqSamplesCombo->setCurrentIndex(1);
    capRow->addWidget(btnSnap, 1);
    capRow->addWidget(mHqSamplesCombo);
    syncVBox->addLayout(capRow);

    auto *hqRecRow = new QHBoxLayout();
    hqRecRow->setSpacing(4);
    auto *btnHq = new QPushButton(QStringLiteral("HQ Still PNG..."), grpSync);
    mRecordBtn = new QPushButton(QStringLiteral("Record MP4"), grpSync);
    hqRecRow->addWidget(btnHq, 1);
    hqRecRow->addWidget(mRecordBtn, 1);
    syncVBox->addLayout(hqRecRow);

    root->addWidget(grpSync);
    root->addStretch(1);

    scroll->setWidget(panel);
    mScenePanel = scroll;

    // Wiring for Scene Panel
    connect(mCamModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        mViewport->setCameraMode(idx == 0 ? forest3d::ForestWidget::CameraMode::Orbit
                                          : forest3d::ForestWidget::CameraMode::Flyover);
    });
    connect(mViewport, &forest3d::ForestWidget::cameraModeChanged, this, [this](forest3d::ForestWidget::CameraMode mode) {
        if (!mCamModeCombo) return;
        const QSignalBlocker blk(mCamModeCombo);
        mCamModeCombo->setCurrentIndex(mode == forest3d::ForestWidget::CameraMode::Orbit ? 0 : 1);
    });
    connect(btnOverview, &QPushButton::clicked, this, &Forest3DTabWidget::lookAtOverview);
    connect(btnCloseup, &QPushButton::clicked, this, &Forest3DTabWidget::lookAtCloseup);
    connect(mStepInBtn, &QPushButton::clicked, this, &Forest3DTabWidget::stepIntoForest);
    connect(mViewport, &forest3d::ForestWidget::stepInStateChanged, this, [this](bool steppedIn) {
        if (!mStepInBtn) return;
        if (steppedIn) {
            mStepInBtn->setText(QStringLiteral("Step Out"));
            mStepInBtn->setToolTip(QStringLiteral(
                "Return to the viewpoint before stepping into the forest (shortcut: Backspace)."));
        } else {
            mStepInBtn->setText(QStringLiteral("Step In"));
            mStepInBtn->setToolTip(QStringLiteral(
                "Step into the forest at eye level (~2 m above ground) in WASD/Arrow walk mode.\n"
                "Tip: double-left-click anywhere on the ground to jump straight there; press Backspace to step back out!"));
        }
    });
    connect(mFlyAroundBtn, &QPushButton::toggled, this, &Forest3DTabWidget::onToggleFlyAround);
    connect(btnBmGo, &QPushButton::clicked, this, &Forest3DTabWidget::onGotoBookmark);
    connect(btnBmSave, &QPushButton::clicked, this, &Forest3DTabWidget::onSaveBookmark);
    connect(btnBmDel, &QPushButton::clicked, this, &Forest3DTabWidget::onDeleteBookmark);

    connect(mCbTrees, &QCheckBox::toggled, this, [this](bool on) {
        mViewport->renderer().settings().enable_trees = on;
        mViewport->update();
    });
    connect(mCbSaplings, &QCheckBox::toggled, this, [this](bool on) {
        mViewport->renderer().settings().enable_saplings = on;
        mViewport->update();
    });
    connect(mCbDeadStanding, &QCheckBox::toggled, this, [this](bool on) {
        mViewport->renderer().settings().enable_dead_standing = on;
        mViewport->update();
    });
    connect(mCbDeadLying, &QCheckBox::toggled, this, [this](bool on) {
        mViewport->renderer().settings().enable_dead_lying = on;
        mViewport->update();
    });
    connect(mCbUnderstory, &QCheckBox::toggled, this, [this](bool on) {
        mViewport->renderer().settings().enable_understory = on;
        mViewport->update();
    });
    connect(mOverlayCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &Forest3DTabWidget::onOverlayChanged);

    connect(btnApplyFilt, &QPushButton::clicked, this, &Forest3DTabWidget::onApplyTreeFilter);
    connect(mFilterEdit, &QLineEdit::returnPressed, this, &Forest3DTabWidget::onApplyTreeFilter);
    connect(btnClearFilt, &QPushButton::clicked, this, &Forest3DTabWidget::onClearTreeFilter);
    connect(mFilterModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        mBuildOptions.filterMode = static_cast<Forest3DFilterMode>(mFilterModeCombo->itemData(idx).toInt());
        const bool isHighlight = (mBuildOptions.filterMode == Forest3DFilterMode::HighlightMatching);
        mCbDimUnselected->setEnabled(isHighlight);
        mViewport->renderer().settings().highlight_dim_unselected =
            isHighlight && mBuildOptions.dimUnselected &&
            !mBuildOptions.treeFilterExpression.trimmed().isEmpty() &&
            mLastBuildStats.filterError.isEmpty();
        if (!mBuildOptions.treeFilterExpression.trimmed().isEmpty()) {
            syncNow(true);
        } else {
            mViewport->update();
        }
    });
    connect(mCbDimUnselected, &QCheckBox::toggled, this, [this](bool on) {
        mBuildOptions.dimUnselected = on;
        const bool activeHighlight = (mBuildOptions.filterMode == Forest3DFilterMode::HighlightMatching) &&
                                     !mBuildOptions.treeFilterExpression.trimmed().isEmpty() &&
                                     mLastBuildStats.filterError.isEmpty();
        mViewport->renderer().settings().highlight_dim_unselected = activeHighlight && on;
        mViewport->update();
    });
    connect(mColorModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &Forest3DTabWidget::onColorModeChanged);
    connect(btnApplyRamp, &QPushButton::clicked, this, [this]() {
        mBuildOptions.colorExpression = mRampExprEdit->text().trimmed();
        mBuildOptions.rampPalette = static_cast<Forest3DRampPalette>(mRampPaletteCombo->currentData().toInt());
        mBuildOptions.rampAutoRange = mCbRampAutoRange->isChecked();
        mBuildOptions.rampMin = mRampMinSpin->value();
        mBuildOptions.rampMax = mRampMaxSpin->value();
        syncNow(true);
    });
    connect(mRampExprEdit, &QLineEdit::returnPressed, btnApplyRamp, &QPushButton::click);
    connect(mRampPaletteCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        mBuildOptions.rampPalette = static_cast<Forest3DRampPalette>(mRampPaletteCombo->itemData(idx).toInt());
        if (mBuildOptions.colorMode == Forest3DColorMode::ExpressionRamp) {
            syncNow(true);
        }
    });
    connect(mCbRampAutoRange, &QCheckBox::toggled, this, [this](bool autoR) {
        mBuildOptions.rampAutoRange = autoR;
        mRampMinSpin->setEnabled(!autoR);
        mRampMaxSpin->setEnabled(!autoR);
        if (mBuildOptions.colorMode == Forest3DColorMode::ExpressionRamp) {
            syncNow(true);
        }
    });

    connect(btnRefreshNow, &QPushButton::clicked, this, [this]() { syncNow(true); });
    connect(btnSnap, &QPushButton::clicked, this, &Forest3DTabWidget::onSnapshotPng);
    connect(btnHq, &QPushButton::clicked, this, &Forest3DTabWidget::onHqStillPng);
    connect(mRecordBtn, &QPushButton::clicked, this, &Forest3DTabWidget::onToggleRecordMp4);
}

void Forest3DTabWidget::buildAppearancePanel() {
    auto *scroll = new CompactScrollArea();
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setMinimumWidth(180);

    auto *panel = new QWidget(scroll);
    auto *root = new QVBoxLayout(panel);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(8);

    auto &rs = mViewport->renderer().settings();
    auto redraw = [this]() { mViewport->update(); };

    // --- Group 1: Sun & Season ---
    auto *grpSun = new QGroupBox(QStringLiteral("Sun && Season"), panel);
    auto *formSun = new QFormLayout(grpSun);
    formSun->setContentsMargins(6, 6, 6, 6);
    formSun->setSpacing(4);
    addBoundSlider(grpSun, formSun, QStringLiteral("Sun Azimuth:"), 0.0f, 360.0f, 360, 0, QString::fromUtf8("\u00B0"),
                   [&rs]() { return rs.sun_azimuth_deg; },
                   [&rs, redraw](float v) { rs.sun_azimuth_deg = v; redraw(); });
    addBoundSlider(grpSun, formSun, QStringLiteral("Sun Elevation:"), 3.0f, 85.0f, 164, 1, QString::fromUtf8("\u00B0"),
                   [&rs]() { return rs.sun_elevation_deg; },
                   [&rs, redraw](float v) { rs.sun_elevation_deg = v; redraw(); });
    addBoundSlider(grpSun, formSun, QStringLiteral("Day of Year:"), 1.0f, 365.0f, 364, 0, QString(),
                   [&rs]() { return rs.season_day_of_yr; },
                   [&rs, redraw](float v) { rs.season_day_of_yr = v; redraw(); });
    addBoundSlider(grpSun, formSun, QStringLiteral("Wind Strength:"), 0.0f, 1.50f, 150, 2, QString(),
                   [&rs]() { return rs.wind_strength; },
                   [&rs, redraw](float v) { rs.wind_strength = v; redraw(); });
    root->addWidget(grpSun);

    // --- Group 2: Atmosphere & Sky ---
    auto *grpAtmo = new QGroupBox(QStringLiteral("Atmosphere && Sky"), panel);
    auto *formAtmo = new QFormLayout(grpAtmo);
    formAtmo->setContentsMargins(6, 6, 6, 6);
    formAtmo->setSpacing(4);
    addBoundSlider(grpAtmo, formAtmo, QStringLiteral("Fog Density:"), 0.0f, 0.0010f, 200, 5, QString(),
                   [&rs]() { return rs.fog_density; },
                   [&rs, redraw](float v) { rs.fog_density = v; redraw(); });
    addBoundSlider(grpAtmo, formAtmo, QStringLiteral("Fog Falloff:"), 0.0f, 3.0f, 150, 2, QString(),
                   [&rs]() { return rs.fog_height_falloff; },
                   [&rs, redraw](float v) { rs.fog_height_falloff = v; redraw(); });
    addBoundSlider(grpAtmo, formAtmo, QStringLiteral("Sky Turbidity:"), 0.0f, 1.50f, 150, 2, QString(),
                   [&rs]() { return rs.sky_turbidity; },
                   [&rs, redraw](float v) { rs.sky_turbidity = v; redraw(); });
    root->addWidget(grpAtmo);

    // --- Group 3: Lighting & Shadows ---
    auto *grpLight = new QGroupBox(QStringLiteral("Lighting && Shadows"), panel);
    auto *formLight = new QFormLayout(grpLight);
    formLight->setContentsMargins(6, 6, 6, 6);
    formLight->setSpacing(4);
    addBoundSlider(grpLight, formLight, QStringLiteral("Sun Intensity:"), 0.20f, 2.50f, 230, 2, QString(),
                   [&rs]() { return rs.sun_intensity; },
                   [&rs, redraw](float v) { rs.sun_intensity = v; redraw(); });
    addBoundSlider(grpLight, formLight, QStringLiteral("Ambient Light:"), 0.20f, 2.50f, 230, 2, QString(),
                   [&rs]() { return rs.ambient_intensity; },
                   [&rs, redraw](float v) { rs.ambient_intensity = v; redraw(); });

    mCbShadows = new QCheckBox(QStringLiteral("Cascaded Shadows"), grpLight);
    mCbShadows->setChecked(rs.enable_shadows);
    formLight->addRow(mCbShadows);
    addBoundSlider(grpLight, formLight, QStringLiteral("Shadow Str.:"), 0.0f, 1.0f, 100, 2, QString(),
                   [&rs]() { return rs.shadow_strength; },
                   [&rs, redraw](float v) { rs.shadow_strength = v; redraw(); });

    mCbSsao = new QCheckBox(QStringLiteral("Ambient Occlusion (SSAO)"), grpLight);
    mCbSsao->setChecked(rs.enable_ssao);
    formLight->addRow(mCbSsao);
    addBoundSlider(grpLight, formLight, QStringLiteral("SSAO Str.:"), 0.0f, 1.0f, 100, 2, QString(),
                   [&rs]() { return rs.ssao_strength; },
                   [&rs, redraw](float v) { rs.ssao_strength = v; redraw(); });
    root->addWidget(grpLight);

    // --- Group 4: Tone & Color Grading ---
    auto *grpTone = new QGroupBox(QStringLiteral("Tone && Color Grading"), panel);
    auto *formTone = new QFormLayout(grpTone);
    formTone->setContentsMargins(6, 6, 6, 6);
    formTone->setSpacing(4);
    addBoundSlider(grpTone, formTone, QStringLiteral("Exposure:"), 0.30f, 2.50f, 220, 2, QString(),
                   [&rs]() { return rs.exposure; },
                   [&rs, redraw](float v) { rs.exposure = v; redraw(); });
    addBoundSlider(grpTone, formTone, QStringLiteral("Contrast:"), 0.60f, 1.60f, 200, 2, QString(),
                   [&rs]() { return rs.contrast; },
                   [&rs, redraw](float v) { rs.contrast = v; redraw(); });
    addBoundSlider(grpTone, formTone, QStringLiteral("Saturation:"), 0.0f, 2.00f, 200, 2, QString(),
                   [&rs]() { return rs.saturation; },
                   [&rs, redraw](float v) { rs.saturation = v; redraw(); });
    addBoundSlider(grpTone, formTone, QStringLiteral("Foliage Warmth:"), -0.50f, 0.50f, 200, 2, QString(),
                   [&rs]() { return rs.foliage_warmth; },
                   [&rs, redraw](float v) { rs.foliage_warmth = v; redraw(); });
    root->addWidget(grpTone);

    // --- Group 5: Quality / LOD & Setup ---
    auto *grpQual = new QGroupBox(QStringLiteral("Quality / LOD"), panel);
    auto *formQual = new QFormLayout(grpQual);
    formQual->setContentsMargins(6, 6, 6, 6);
    formQual->setSpacing(4);

    mLodModeCombo = new QComboBox(grpQual);
    mLodModeCombo->addItems({
        QStringLiteral("Auto"),
        QStringLiteral("Force LOD 0 (Full)"),
        QStringLiteral("Force LOD 1 (Mid)"),
        QStringLiteral("Force LOD 2 (Coarse)"),
        QStringLiteral("Force LOD 3 (Impostor)"),
    });
    formQual->addRow(QStringLiteral("LOD Mode:"), mLodModeCombo);
    addBoundSlider(grpQual, formQual, QStringLiteral("LOD Bias:"), 0.50f, 4.00f, 140, 2, QString::fromUtf8("\u00D7"),
                   [&rs]() { return rs.lod_bias; },
                   [&rs, redraw](float v) { rs.lod_bias = v; redraw(); });

    auto *btnRow = new QHBoxLayout();
    auto *btnReset = new QPushButton(QStringLiteral("Reset Defaults"), grpQual);
    auto *btnSaveDef = new QPushButton(QStringLiteral("Save Defaults"), grpQual);
    btnSaveDef->setToolTip(QStringLiteral(
        "Save current lighting, atmosphere, and quality sliders globally for iLand\n"
        "(and update forest3d.json if one already exists for this project)."));
    btnRow->addWidget(btnReset);
    btnRow->addWidget(btnSaveDef);
    formQual->addRow(btnRow);

    auto *btnSetupDlg = new QPushButton(QStringLiteral("3D Setup && Species Mapping..."), grpQual);
    formQual->addRow(btnSetupDlg);
    root->addWidget(grpQual);

    root->addStretch(1);
    scroll->setWidget(panel);
    mAppearancePanel = scroll;

    connect(mCbShadows, &QCheckBox::toggled, this, [this](bool on) {
        mViewport->renderer().settings().enable_shadows = on;
        mViewport->update();
    });
    connect(mCbSsao, &QCheckBox::toggled, this, [this](bool on) {
        mViewport->renderer().settings().enable_ssao = on;
        mViewport->update();
    });
    connect(mLodModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        mViewport->renderer().setForceLod(idx - 1);
        mViewport->update();
    });
    connect(btnReset, &QPushButton::clicked, this, &Forest3DTabWidget::onResetAppearanceDefaults);
    connect(btnSaveDef, &QPushButton::clicked, this, &Forest3DTabWidget::onSaveAppearanceDefaults);
    connect(btnSetupDlg, &QPushButton::clicked, this, &Forest3DTabWidget::openSettingsDialog);
}

void Forest3DTabWidget::syncUiFromState() {
    const auto &rs = mViewport->renderer().settings();

    {
        const QSignalBlocker b0(mCamModeCombo);
        const QSignalBlocker b1(mCbTrees);
        const QSignalBlocker b2(mCbSaplings);
        const QSignalBlocker b3(mCbDeadStanding);
        const QSignalBlocker b4(mCbDeadLying);
        const QSignalBlocker bUs(mCbUnderstory);
        const QSignalBlocker b5(mCbShadows);
        const QSignalBlocker b6(mCbSsao);
        const QSignalBlocker b7(mLodModeCombo);
        mCamModeCombo->setCurrentIndex(
            mViewport->cameraMode() == forest3d::ForestWidget::CameraMode::Orbit ? 0 : 1);
        mCbTrees->setChecked(rs.enable_trees);
        mCbSaplings->setChecked(rs.enable_saplings);
        mCbDeadStanding->setChecked(rs.enable_dead_standing);
        mCbDeadLying->setChecked(rs.enable_dead_lying);
        mCbUnderstory->setChecked(rs.enable_understory);
        mCbShadows->setChecked(rs.enable_shadows);
        mCbSsao->setChecked(rs.enable_ssao);
        mLodModeCombo->setCurrentIndex(std::clamp(mViewport->renderer().forceLod() + 1, 0, 4));
    }

    {
        const QSignalBlocker b1(mFilterEdit);
        const QSignalBlocker b2(mFilterModeCombo);
        const QSignalBlocker b3(mCbDimUnselected);
        const QSignalBlocker b4(mColorModeCombo);
        const QSignalBlocker b5(mRampExprEdit);
        const QSignalBlocker b6(mRampPaletteCombo);
        const QSignalBlocker b7(mCbRampAutoRange);
        const QSignalBlocker b8(mRampMinSpin);
        const QSignalBlocker b9(mRampMaxSpin);
        const QSignalBlocker b10(mOverlayCombo);

        mFilterEdit->setText(mBuildOptions.treeFilterExpression);
        mFilterModeCombo->setCurrentIndex(mFilterModeCombo->findData(static_cast<int>(mBuildOptions.filterMode)));
        mCbDimUnselected->setChecked(mBuildOptions.dimUnselected);
        mCbDimUnselected->setEnabled(mBuildOptions.filterMode == Forest3DFilterMode::HighlightMatching);
        mColorModeCombo->setCurrentIndex(mColorModeCombo->findData(static_cast<int>(mBuildOptions.colorMode)));
        mRampControlsWidget->setVisible(mBuildOptions.colorMode == Forest3DColorMode::ExpressionRamp);
        if (!mBuildOptions.colorExpression.isEmpty()) mRampExprEdit->setText(mBuildOptions.colorExpression);
        mRampPaletteCombo->setCurrentIndex(mRampPaletteCombo->findData(static_cast<int>(mBuildOptions.rampPalette)));
        mCbRampAutoRange->setChecked(mBuildOptions.rampAutoRange);
        mRampMinSpin->setEnabled(!mBuildOptions.rampAutoRange);
        mRampMaxSpin->setEnabled(!mBuildOptions.rampAutoRange);
        mRampMinSpin->setValue(mBuildOptions.rampMin);
        mRampMaxSpin->setValue(mBuildOptions.rampMax);
        mOverlayCombo->setCurrentIndex(mOverlayCombo->findData(static_cast<int>(mOverlayKind)));
    }

    for (const auto &bs : mAppearanceSliders) {
        bs->syncFromGetter();
    }
    updateBookmarksCombo();
}

void Forest3DTabWidget::applyConfigPathsAndMapper() {
    const QString pakPath = mConfig.effectiveAssetPackPath();
    const QString texDir = mConfig.effectiveTerrainTextureDir();

    mPakHeaderValid = false;
    mLastErrorMsg.clear();

    if (!pakPath.isEmpty()) {
        forest3d::PakAssetData meta;
        std::string err;
        if (meta.loadMetadataOnly(pakPath.toStdString(), &err)) {
            mPakHeaderValid = true;
            mCpuMapper.init(meta);
            mConfig.applyOverridesToMapper(mCpuMapper);
            if (pakPath != mLoadedPakPath) {
                mLoadedPakPath = pakPath;
                mViewport->setAssetPackPath(pakPath.toStdString());
            }
            mConfig.applyOverridesToMapper(mViewport->renderer().speciesMapper());
        } else {
            mLastErrorMsg = QString::fromStdString(err);
        }
    }

    if (texDir != mLoadedTerrainTexDir) {
        mLoadedTerrainTexDir = texDir;
        mViewport->setTerrainTextureDir(texDir.toStdString());
    }

    updateSetupBanner();
}

bool Forest3DTabWidget::hasValidAssetPack() const {
    return mPakHeaderValid || mViewport->isAssetPackLoaded();
}

void Forest3DTabWidget::updateSetupBanner() {
    if (mPakHeaderValid && mLastErrorMsg.isEmpty()) {
        mSetupBanner->setVisible(false);
        return;
    }
    const QString pakPath = mConfig.effectiveAssetPackPath();
    if (pakPath.isEmpty()) {
        mSetupBannerLabel->setText(QStringLiteral(
            "<b>3D asset pack (trees.pak) is not configured.</b> "
            "Select a trees.pak file or set the ILAND_FOREST3D_PAK environment variable to enable 3D tree rendering."));
    } else {
        mSetupBannerLabel->setText(
            QStringLiteral("<b>3D asset pack could not be loaded:</b> %1 (%2)")
                .arg(pakPath.toHtmlEscaped(), mLastErrorMsg.isEmpty() ? QStringLiteral("file not found") : mLastErrorMsg.toHtmlEscaped()));
    }
    mSetupBanner->setVisible(true);
}

uint64_t Forest3DTabWidget::computeModelStateFingerprint(const Model *model) {
    if (!model || !model->isSetup()) return 0u;

    uint64_t h = 0xCBF29CE484222325ull;
    h = hashMix64(h, static_cast<uint64_t>(static_cast<uint32_t>(Tree::statCreated())));
    h = hashMix64(h, static_cast<uint64_t>(static_cast<uint32_t>(Tree::statPrints())));

    const QList<ResourceUnit *> &ruList = model->ruList();
    h = hashMix64(h, static_cast<uint64_t>(ruList.size()));

    uint64_t totalTrees = 0u;
    uint64_t totalDeadTrees = 0u;
    uint64_t totalCohorts = 0u;
    uint64_t totalSaplings = 0u;
    uint64_t deadTreeFlagRUs = 0u;
    double   totalVolume = 0.0;
    double   totalBasalArea = 0.0;
    double   totalRegenC = 0.0;
    double   totalSnagCarbon = 0.0;
    double   totalSnagExternC = 0.0;
    double   totalSnagDisturbC = 0.0;
    double   pendingDeadCount = 0.0;
    double   pendingMgmtCount = 0.0;
    double   pendingDeadVol = 0.0;
    double   pendingMgmtVol = 0.0;

    for (const ResourceUnit *ru : ruList) {
        if (!ru) continue;
        const uint64_t nTrees = static_cast<uint64_t>(ru->constTrees().size());
        totalTrees += nTrees;

        const StandStatistics &st = ru->statistics();
        const uint64_t cohorts = static_cast<uint64_t>(std::max(0, st.cohortCount()));
        const uint64_t saplings = static_cast<uint64_t>(std::max(0, st.saplingCount()));
        totalVolume += st.volume();
        totalBasalArea += st.basalArea();
        totalRegenC += st.cRegeneration();
        totalCohorts += cohorts;
        totalSaplings += saplings;

        h = hashMix64(h, nTrees);
        h = hashMix64(h, doubleToBits(st.volume()));
        h = hashMix64(h, doubleToBits(st.height_avg()));
        h = hashMix64(h, cohorts);
        h = hashMix64(h, doubleToBits(st.cRegeneration()));
        h = hashMix64(h, doubleToBits(st.leafAreaIndexSaplings()));
        h = hashMix64(h, doubleToBits(st.saplingAge()));

        if (ru->hasDiedTrees()) {
            ++deadTreeFlagRUs;
            // Mid-year JS kills/harvests mark trees dead before cleanTreeLists() compacts mTrees
            double ruDeadCnt = 0.0;
            double ruMgmtCnt = 0.0;
            double ruDeadVol = 0.0;
            double ruMgmtVol = 0.0;
            for (const ResourceUnitSpecies *rus : ru->ruSpecies()) {
                if (!rus) continue;
                ruDeadCnt += rus->constStatisticsDead().count();
                ruDeadVol += rus->constStatisticsDead().volume();
                ruMgmtCnt += rus->constStatisticsMgmt().count();
                ruMgmtVol += rus->constStatisticsMgmt().volume();
            }
            pendingDeadCount += ruDeadCnt;
            pendingDeadVol += ruDeadVol;
            pendingMgmtCount += ruMgmtCnt;
            pendingMgmtVol += ruMgmtVol;
            h = hashMix64(h, doubleToBits(ruDeadCnt));
            h = hashMix64(h, doubleToBits(ruMgmtCnt));
            h = hashMix64(h, doubleToBits(ruDeadVol + ruMgmtVol));
        }

        if (Snag *snag = ru->snag()) {
            const QVector<DeadTree> &dts = snag->deadTrees();
            const uint64_t nDead = static_cast<uint64_t>(dts.size());
            totalDeadTrees += nDead;
            totalSnagCarbon += snag->totalCarbon();
            totalSnagExternC += snag->fluxToExtern().C;
            totalSnagDisturbC += snag->fluxToDisturbance().C;
            h = hashMix64(h, nDead);
            if (!dts.isEmpty()) {
                const DeadTree &first = dts.front();
                const DeadTree &last = dts.back();
                const uint64_t dtSig =
                    (static_cast<uint64_t>(first.isStanding() ? 1u : 0u)) |
                    (static_cast<uint64_t>(first.decayClass() & 0xFu) << 1u) |
                    (static_cast<uint64_t>(last.isStanding() ? 1u : 0u) << 8u) |
                    (static_cast<uint64_t>(last.decayClass() & 0xFu) << 9u);
                h = hashMix64(h, dtSig);
            }
        }
    }

    if (Model::settings().understoryEnabled && model->understory() && model->understory()->isValid()) {
        Understory *us = model->understory();
        for (const ResourceUnit *ru : ruList) {
            if (!ru || ru->index() < 0) continue;
            const UnderstoryRU *usRu = us->understoryRU(ru->index());
            if (!usRu) continue;
            const UnderstoryStatsCell &ust = usRu->stats().stats;
            h = hashMix64(h, doubleToBits(ust.cellsOccupied));
            h = hashMix64(h, doubleToBits(ust.biomass));
            h = hashMix64(h, doubleToBits(ust.LAI));
            h = hashMix64(h, doubleToBits(ust.height));
        }
    }

    h = hashMix64(h, totalTrees);
    h = hashMix64(h, totalDeadTrees);
    h = hashMix64(h, totalCohorts);
    h = hashMix64(h, totalSaplings);
    h = hashMix64(h, deadTreeFlagRUs);
    h = hashMix64(h, doubleToBits(totalVolume));
    h = hashMix64(h, doubleToBits(totalBasalArea));
    h = hashMix64(h, doubleToBits(totalRegenC));
    h = hashMix64(h, doubleToBits(totalSnagCarbon));
    h = hashMix64(h, doubleToBits(totalSnagExternC));
    h = hashMix64(h, doubleToBits(totalSnagDisturbC));
    h = hashMix64(h, doubleToBits(pendingDeadCount));
    h = hashMix64(h, doubleToBits(pendingMgmtCount));
    h = hashMix64(h, doubleToBits(pendingDeadVol));
    h = hashMix64(h, doubleToBits(pendingMgmtVol));
    return h;
}

int Forest3DTabWidget::completedSimulationYear() const {
    Model *model = GlobalSettings::instance()->model();
    if (!model || !model->isSetup()) return 0;
    ModelController *ctrl = GlobalSettings::instance()->controller();
    if (ctrl && ctrl->isStartingUp()) return 0;
    const int curYr = GlobalSettings::instance()->currentYear();
    if (ctrl && ctrl->isBusy()) return std::max(0, curYr);
    return std::max(0, curYr - 1);
}

void Forest3DTabWidget::applyEffectiveAppearancePreservingViewState() {
    const auto cur = mViewport->renderer().settings();
    auto app = mConfig.effectiveAppearance();
    app.enable_trees = cur.enable_trees;
    app.enable_saplings = cur.enable_saplings;
    app.enable_dead_standing = cur.enable_dead_standing;
    app.enable_dead_lying = cur.enable_dead_lying;
    app.enable_understory = cur.enable_understory;
    app.tint_strength = cur.tint_strength;
    app.tint_foliage_weight = cur.tint_foliage_weight;
    app.tint_wood_weight = cur.tint_wood_weight;
    app.highlight_dim_unselected = cur.highlight_dim_unselected;
    mViewport->renderer().settings() = app;
}

void Forest3DTabWidget::setProjectXmlPath(const QString &xmlPath) {
    if (xmlPath == mProjectXmlPath) return;
    mProjectXmlPath = xmlPath;
    mConfig.loadProjectSidecar(xmlPath);
    applyEffectiveAppearancePreservingViewState();
    applyConfigPathsAndMapper();
    syncUiFromState();
}

void Forest3DTabWidget::prepareForModelCreation(const QString &projectXmlPath) {
    // Runs right after project XML is parsed into GlobalSettings::settings() and BEFORE
    // ModelController::create() executes JS onBeforeCreate() / onAfterCreate(), so Tier 2
    // sidecar and Tier 3 <system><forest3d> XML settings are active inside JS startup hooks
    // and any View3D.* overrides made in onAfterCreate() are never clobbered afterwards.
    mProjectXmlPath = projectXmlPath;
    mConfig.clearRuntimeOverrides();
    mConfig.loadProjectSidecar(projectXmlPath);
    mConfig.loadOptionalXmlOverrides();
    applyEffectiveAppearancePreservingViewState();
    applyConfigPathsAndMapper();

    mBridge.invalidateTerrainCache();
    mLastBuiltModel = nullptr;
    mLastSyncedYear = -1;
    mLastSyncedTask.clear();
    mLastSyncedFingerprint = 0u;
    mHasSyncedFingerprint = false;
    mHasCameraForModel = false;
    mSceneDirty = true;
    mLastSimulatedYear = 0;
    mLastBuildStats = Forest3DBuildStats{};
    mHasClickedTerrain = false;
    syncUiFromState();
}

void Forest3DTabWidget::onModelCreated(const QString &projectXmlPath) {
    if (mProjectXmlPath != projectXmlPath) {
        // Defensive fallback if onModelCreated() was invoked without prepareForModelCreation()
        prepareForModelCreation(projectXmlPath);
    }

    Model *model = GlobalSettings::instance()->model();
    syncUiFromState();
    const bool fingerprintChanged =
        !mSceneDirty && model && model->isSetup() &&
        (!mHasSyncedFingerprint || computeModelStateFingerprint(model) != mLastSyncedFingerprint);
    if (fingerprintChanged) {
        mSceneDirty = true;
    }
    if (mTabActive && (mSceneDirty || mLastBuiltModel != model)) {
        syncNow(mHasCameraForModel);
    } else {
        updateStatusLabel();
    }
}

void Forest3DTabWidget::onYearSimulated(int year) {
    const int completedYear = std::max(0, year - 1);
    mLastSimulatedYear = completedYear;
    if (completedYear != mLastSyncedYear) {
        mSceneDirty = true;
    } else if (!mSceneDirty) {
        Model *model = GlobalSettings::instance()->model();
        if (model && model->isSetup() &&
            (!mHasSyncedFingerprint || computeModelStateFingerprint(model) != mLastSyncedFingerprint)) {
            mSceneDirty = true;
        }
    }
    if (!mTabActive) return;
    if (!mCbAutoUpdate || !mCbAutoUpdate->isChecked()) return;
    const int interval = mUpdateIntervalSpin ? std::max(1, mUpdateIntervalSpin->value()) : 1;
    if (mLastSyncedYear < 0 ||
        (completedYear - mLastSyncedYear) >= interval ||
        (completedYear == mLastSyncedYear && mSceneDirty)) {
        syncNow(true);
    }
}

void Forest3DTabWidget::onModelDestroyed() {
    if (mViewport) {
        mViewport->stopAnimation();
        mViewport->stopVideoRecording();
        mViewport->stopOffscreenVideo();
        mViewport->clearScene();
    }
    mBridge.invalidateTerrainCache();
    mConfig.clearRuntimeOverrides();
    mLastBuiltModel = nullptr;
    mLastSyncedYear = -1;
    mLastSyncedTask.clear();
    mLastSyncedFingerprint = 0u;
    mHasSyncedFingerprint = false;
    mHasCameraForModel = false;
    mSceneDirty = true;
    mLastBuildStats = Forest3DBuildStats{};
    mHasClickedTerrain = false;
    mSpeciesLegendList->clear();
    mStatusInfoLabel->setText(QStringLiteral("No active model."));
    mStatusPerfLabel->clear();
    updateLocationLabel();
}

void Forest3DTabWidget::onTabActivated() {
    mTabActive = true;
    mViewport->setRenderingActive(true);
    Model *model = GlobalSettings::instance()->model();
    const bool fingerprintChanged =
        model && model->isSetup() &&
        (!mHasSyncedFingerprint || computeModelStateFingerprint(model) != mLastSyncedFingerprint);
    if (mSceneDirty || mLastBuiltModel != model || fingerprintChanged) {
        syncNow(mHasCameraForModel);
    }
}

void Forest3DTabWidget::onTabDeactivated() {
    mTabActive = false;
    mViewport->setRenderingActive(false);
}

void Forest3DTabWidget::activateTab() {
    if (mTabActivator) mTabActivator();
}

bool Forest3DTabWidget::ensureTerrainReady() {
    Model *model = GlobalSettings::instance()->model();
    if (!model || !model->isSetup()) return false;
    if (!mBridge.ensureTerrain(model)) return false;
    mBridge.computeDefaultCameras(model, mOverviewCam, mCloseupCam);
    return true;
}

void Forest3DTabWidget::ensureSyncedForCapture(bool forceRebuild) {
    Model *model = GlobalSettings::instance()->model();
    if (!model || !model->isSetup()) return;

    const int completedYear = completedSimulationYear();
    const QString curTask = model->currentTask();
    const uint64_t curFingerprint = computeModelStateFingerprint(model);

    if (forceRebuild ||
        mSceneDirty ||
        mLastBuiltModel != model ||
        mLastSyncedYear != completedYear ||
        (mLastSyncedYear == completedYear && mLastSyncedTask != curTask) ||
        !mHasSyncedFingerprint ||
        mLastSyncedFingerprint != curFingerprint) {
        syncNow(mHasCameraForModel && mLastBuiltModel == model);
    }
}

void Forest3DTabWidget::syncNow(bool keepCamera) {
    Model *model = GlobalSettings::instance()->model();
    if (!model || !model->isSetup()) {
        updateStatusLabel();
        return;
    }

    if (mLastBuiltModel != model) {
        mBridge.invalidateTerrainCache();
        if (!mHasCameraForModel) {
            keepCamera = false;
        }
    }

    mConfig.applyOverridesToMapper(mCpuMapper);
    Forest3DBuildResult res = mBridge.buildScene(model, mCpuMapper, mBuildOptions);
    if (!res.scene) return;

    mLastBuildStats = res.stats;
    mOverviewCam = res.scene->defaultCamera;
    mCloseupCam = res.scene->closeupCamera;

    // Update GPU tint palette, sapling tint IDs, and highlight dimming flag
    mViewport->renderer().setTintPalette(res.tintPalette);
    mViewport->renderer().setSaplingSpeciesTintIds(res.saplingSpeciesTintIds);
    const bool activeHighlight = (mBuildOptions.filterMode == Forest3DFilterMode::HighlightMatching) &&
                                 !mBuildOptions.treeFilterExpression.trimmed().isEmpty() &&
                                 res.stats.filterError.isEmpty();
    mViewport->renderer().settings().highlight_dim_unselected = activeHighlight && mBuildOptions.dimUnselected;

    // Preserve user RenderSettings (layers, atmosphere, tint strength) across syncs
    const bool preserveCam = keepCamera && mHasCameraForModel;
    mViewport->setScene(res.scene, preserveCam, true /* keepSettings */);
    if (!preserveCam) {
        mHasCameraForModel = true;
    }

    updateOverlayOnViewport();
    updateSpeciesLegend(res.speciesLegend);

    // Inline expression feedback
    if (!res.stats.filterError.isEmpty()) {
        mFilterStatusLabel->setText(
            QStringLiteral("<span style='color:#b00020;'>Filter error: %1</span>").arg(res.stats.filterError.toHtmlEscaped()));
        mFilterStatusLabel->setVisible(true);
    } else if (!mBuildOptions.treeFilterExpression.trimmed().isEmpty()) {
        QString msg;
        if (res.stats.saplingFilterApplied) {
            msg = QStringLiteral("<span style='color:#1b6e2d;'>Matched %1 / %2 trees, %3 / %4 sapling cells</span>")
                      .arg(res.stats.matchedLivingTrees)
                      .arg(res.stats.totalLivingTrees)
                      .arg(res.stats.matchedSaplingCells)
                      .arg(res.stats.totalSaplingCells);
        } else {
            msg = QStringLiteral("<span style='color:#1b6e2d;'>Matched %1 / %2 trees%3</span>")
                      .arg(res.stats.matchedLivingTrees)
                      .arg(res.stats.totalLivingTrees)
                      .arg(res.stats.totalSaplingCells > 0 ? QStringLiteral(" (saplings unfiltered)") : QString());
        }
        mFilterStatusLabel->setText(msg);
        mFilterStatusLabel->setVisible(true);
    } else {
        mFilterStatusLabel->setVisible(false);
    }

    if (!res.stats.colorExprError.isEmpty()) {
        mRampRangeLabel->setText(
            QStringLiteral("<span style='color:#b00020;'>Expr error: %1</span>").arg(res.stats.colorExprError.toHtmlEscaped()));
    } else if (mBuildOptions.colorMode == Forest3DColorMode::ExpressionRamp) {
        mRampRangeLabel->setText(
            QStringLiteral("Range: %1 .. %2")
                .arg(res.stats.computedRampMin, 0, 'f', 2)
                .arg(res.stats.computedRampMax, 0, 'f', 2));
    } else {
        mRampRangeLabel->clear();
    }

    mLastBuiltModel = model;
    mLastSyncedYear = completedSimulationYear();
    mLastSyncedTask = model->currentTask();
    mLastSyncedFingerprint = computeModelStateFingerprint(model);
    mHasSyncedFingerprint = true;
    mSceneDirty = false;
    updateStatusLabel();
}

void Forest3DTabWidget::updateOverlayOnViewport() {
    Model *model = GlobalSettings::instance()->model();
    if (!model || !model->isSetup() || mOverlayKind == Forest3DOverlayKind::None || mOverlayOpacity <= 0.001f) {
        mViewport->clearOverlay();
        return;
    }
    if (!ensureTerrainReady()) {
        mViewport->clearOverlay();
        return;
    }
    const forest3d::OverlayImage ov = mBridge.buildOverlay(model, mOverlayKind, mOverlayOpacity);
    if (ov.width > 0 && ov.height > 0 && !ov.rgba.empty()) {
        mViewport->setOverlay(ov);
    } else {
        mViewport->clearOverlay();
    }
}

void Forest3DTabWidget::setOverlayKind(Forest3DOverlayKind kind, float opacity) {
    mOverlayKind = kind;
    mOverlayOpacity = std::clamp(opacity, 0.0f, 1.0f);
    {
        const QSignalBlocker b(mOverlayCombo);
        const int idx = mOverlayCombo->findData(static_cast<int>(kind));
        if (idx >= 0) mOverlayCombo->setCurrentIndex(idx);
    }
    if (mOverlayOpacitySlider) mOverlayOpacitySlider->syncFromGetter();
    updateOverlayOnViewport();
}

void Forest3DTabWidget::updateSpeciesLegend(const QVector<Forest3DSpeciesLegendEntry> &entries) {
    mSpeciesLegendList->clear();
    for (const auto &e : entries) {
        QPixmap sw(12, 12);
        sw.fill(e.displayColor);
        const QString mapTag = e.pakCode.isEmpty()
                                   ? QStringLiteral("auto")
                                   : (e.matchKind == forest3d::SpeciesMatchKind::Direct
                                          ? e.pakCode
                                          : QStringLiteral("-> %1").arg(e.pakCode));
        auto *item = new QListWidgetItem(
            QIcon(sw),
            QStringLiteral("%1 (%2)  [%3]").arg(e.ilandCode, e.ilandName, mapTag),
            mSpeciesLegendList);
        item->setToolTip(QStringLiteral("%1 (%2) — color %3 — 3D prototype: %4 (%5)")
                             .arg(e.ilandCode, e.ilandName, e.displayColor.name(), e.pakCode, e.pakName));
    }
}

void Forest3DTabWidget::updateBookmarksCombo() {
    const QSignalBlocker blk(mBookmarkCombo);
    const QString prev = mBookmarkCombo->currentText();
    mBookmarkCombo->clear();
    for (const auto &bm : mConfig.bookmarks) {
        mBookmarkCombo->addItem(bm.name);
    }
    const int idx = mBookmarkCombo->findText(prev);
    if (idx >= 0) mBookmarkCombo->setCurrentIndex(idx);
}

void Forest3DTabWidget::onTerrainClicked(float wx, float wy, float wz, float distanceM) {
    if (!mBridge.lastMapping().isValid()) return;
    mBridge.lastMapping().forest3dToIland(wx, wy, wz, mClickedIlandX, mClickedIlandY, mClickedIlandZ);
    mClickedDistanceM = distanceM;
    mHasClickedTerrain = true;
    updateLocationLabel();
}

void Forest3DTabWidget::updateLocationLabel() {
    Model *model = GlobalSettings::instance()->model();
    const bool hasModel = (model && model->isSetup());
    if (mSetupBtn) mSetupBtn->setVisible(!hasModel);
    if (mShowIn2DBtn) {
        mShowIn2DBtn->setEnabled(hasModel && mBridge.lastMapping().isValid() && static_cast<bool>(m2DNavigator));
    }
    if (!mStatusLocLabel) return;
    if (!hasModel || !mBridge.lastMapping().isValid()) {
        mStatusLocLabel->clear();
        return;
    }

    const auto cam = mViewport->cameraState();
    double cx = 0.0, cy = 0.0, cz = 0.0;
    mBridge.lastMapping().forest3dToIland(cam.pos[0], cam.pos[1], cam.pos[2], cx, cy, cz);
    const float gH = mBridge.cachedTerrain().isValid()
                         ? mBridge.cachedTerrain().sampleHeight(cam.pos[0], cam.pos[2])
                         : 0.0f;
    const float agl = std::max(0.0f, cam.pos[1] - gH);

    // Compass heading in iLand (+X East, +Y North = -Z in forest3d)
    const double east = static_cast<double>(cam.target[0] - cam.pos[0]);
    const double north = -static_cast<double>(cam.target[2] - cam.pos[2]);
    const double azDeg = std::fmod(std::atan2(east, north) * (180.0 / 3.14159265358979323846) + 360.0, 360.0);
    static const char *kCompass[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    const int dirIdx = static_cast<int>(std::floor((azDeg + 22.5) / 45.0)) % 8;

    QString loc = QStringLiteral("Cam (%1, %2, %3 m, AGL %4 m) %5 %6\u00B0")
                      .arg(cx, 0, 'f', 0)
                      .arg(cy, 0, 'f', 0)
                      .arg(cz, 0, 'f', 0)
                      .arg(agl, 0, 'f', 0)
                      .arg(QLatin1String(kCompass[dirIdx]))
                      .arg(azDeg, 0, 'f', 0);
    if (mHasClickedTerrain) {
        loc += QStringLiteral("  |  Click (%1, %2, %3 m, dist %4 m)")
                   .arg(mClickedIlandX, 0, 'f', 0)
                   .arg(mClickedIlandY, 0, 'f', 0)
                   .arg(mClickedIlandZ, 0, 'f', 0)
                   .arg(mClickedDistanceM, 0, 'f', 0);
    } else {
        loc += QStringLiteral("  |  Click ground to pick location");
    }
    mStatusLocLabel->setText(loc);
}

void Forest3DTabWidget::onShowIn2D() {
    if (!m2DNavigator || !mBridge.lastMapping().isValid()) return;
    const auto cam = mViewport->cameraState();

    double tx = 0.0, ty = 0.0, tz = 0.0;
    double distM = 100.0;
    if (mHasClickedTerrain) {
        tx = mClickedIlandX;
        ty = mClickedIlandY;
        tz = mClickedIlandZ;
        float wx = 0.0f, wy = 0.0f, wz = 0.0f;
        mBridge.lastMapping().ilandToForest3d(tx, ty, tz, wx, wy, wz);
        const double dx = static_cast<double>(wx - cam.pos[0]);
        const double dy = static_cast<double>(wy - cam.pos[1]);
        const double dz = static_cast<double>(wz - cam.pos[2]);
        distM = std::sqrt(dx * dx + dy * dy + dz * dz);
    } else {
        float hx = 0.0f, hy = 0.0f, hz = 0.0f;
        if (mViewport->raycastTerrainAtPixel(
                QPointF(mViewport->width() * 0.5, mViewport->height() * 0.5), hx, hy, hz)) {
            mBridge.lastMapping().forest3dToIland(hx, hy, hz, tx, ty, tz);
            const double dx = static_cast<double>(hx - cam.pos[0]);
            const double dy = static_cast<double>(hy - cam.pos[1]);
            const double dz = static_cast<double>(hz - cam.pos[2]);
            distM = std::sqrt(dx * dx + dy * dy + dz * dz);
        } else {
            mBridge.lastMapping().forest3dToIland(cam.target[0], cam.target[1], cam.target[2], tx, ty, tz);
            const double dx = static_cast<double>(cam.target[0] - cam.pos[0]);
            const double dy = static_cast<double>(cam.target[1] - cam.pos[1]);
            const double dz = static_cast<double>(cam.target[2] - cam.pos[2]);
            distM = std::sqrt(dx * dx + dy * dy + dz * dz);
        }
    }

    const float gH = mBridge.cachedTerrain().isValid()
                         ? mBridge.cachedTerrain().sampleHeight(cam.pos[0], cam.pos[2])
                         : 0.0f;
    const double agl = std::max(0.0, static_cast<double>(cam.pos[1] - gH));
    const double fovRad = std::clamp<double>(cam.fovDeg, 20.0, 100.0) * (3.14159265358979323846 / 180.0);
    const double frustumSpan = 2.0 * distM * std::tan(fovRad * 0.5);
    const double visibleSpanM = std::max(35.0, std::max(frustumSpan * 1.45, agl * 1.8));
    m2DNavigator(QPointF(tx, ty), visibleSpanM);
}

void Forest3DTabWidget::updateStatusLabel(const forest3d::FrameStats *stats) {
    Model *model = GlobalSettings::instance()->model();
    if (!model || !model->isSetup()) {
        mStatusInfoLabel->setText(QStringLiteral("3D View ready — load an iLand model to populate."));
        mStatusPerfLabel->clear();
        updateLocationLabel();
        return;
    }
    const int yr = completedSimulationYear();
    QString info = QStringLiteral("Year %1 | Trees: %2 | Snags: %3 | Logs: %4 | Saplings: %5")
                       .arg(yr)
                       .arg(mLastBuildStats.renderedLivingTrees)
                       .arg(mLastBuildStats.standingSnags)
                       .arg(mLastBuildStats.lyingDeadwood)
                       .arg(mLastBuildStats.saplingCellsPopulated);
    if (mLastBuildStats.understoryCellsPopulated > 0) {
        info += QStringLiteral(" | Understory: %1").arg(mLastBuildStats.understoryCellsPopulated);
    }
    info += QStringLiteral(" | Bridge: %1 ms").arg(mLastBuildStats.buildMs, 0, 'f', 1);
    if (mSceneDirty) info += QStringLiteral(" (pending refresh)");
    mStatusInfoLabel->setText(info);

    if (stats) {
        const float gpuMs = stats->totalGpuMs;
        const float fpsEst = (gpuMs > 0.1f) ? (1000.0f / gpuMs) : 0.0f;
        mStatusPerfLabel->setText(
            QStringLiteral("GPU %1 ms (%2 FPS)")
                .arg(gpuMs, 0, 'f', 1)
                .arg(fpsEst, 0, 'f', 0));
    }
    updateLocationLabel();
}

QImage Forest3DTabWidget::grabCurrentImage() {
    ensureSyncedForCapture(false);
    return mViewport->renderToImage(0, 0, false, 1, nullptr);
}

void Forest3DTabWidget::lookAtOverview() {
    ensureTerrainReady();
    mViewport->clearStepInHistory();
    mViewport->setCameraMode(forest3d::ForestWidget::CameraMode::Orbit);
    mViewport->applyPresetCamera(mOverviewCam);
    mHasCameraForModel = true;
    if (mFovSlider) mFovSlider->syncFromGetter();
}

void Forest3DTabWidget::lookAtCloseup() {
    ensureTerrainReady();
    mViewport->clearStepInHistory();
    mViewport->setCameraMode(forest3d::ForestWidget::CameraMode::Orbit);
    mViewport->applyPresetCamera(mCloseupCam);
    mHasCameraForModel = true;
    if (mFovSlider) mFovSlider->syncFromGetter();
}

void Forest3DTabWidget::stepIntoForest() {
    ensureTerrainReady();
    if (mViewport->canStepOut()) {
        mViewport->stepOutOfForest();
        mViewport->setFocus();
        if (mFovSlider) mFovSlider->syncFromGetter();
        return;
    }
    const auto cam = mViewport->cameraState();
    float tx = cam.target[0];
    float tz = cam.target[2];
    const auto &terrain = mViewport->renderer().terrain();
    if (terrain.isValid()) {
        tx = std::clamp(tx, 0.0f, terrain.worldWidth());
        tz = std::clamp(tz, 0.0f, terrain.worldDepth());
    }
    mViewport->stepIntoForestAt(tx, tz, 1.85f);
    mViewport->setFocus();
    mHasCameraForModel = true;
    if (mFovSlider) mFovSlider->syncFromGetter();
}

void Forest3DTabWidget::syncFrom2DViewport() {
    ensureTerrainReady();
    if (!m2DViewRectProvider || !mBridge.lastMapping().isValid()) {
        lookAtOverview();
        return;
    }
    const QRectF vr = m2DViewRectProvider();
    if (vr.width() <= 1.0 || vr.height() <= 1.0) {
        lookAtOverview();
        return;
    }
    const QPointF c = vr.center();
    const double span = std::max(vr.width(), vr.height());
    const double dist = std::clamp(span * 0.85, 35.0, 35000.0);
    setOrbitIland(c.x(), c.y(), 15.0, dist, 25.0, 42.0, -1.0);
}

void Forest3DTabWidget::setCameraIland(double x, double y, double z,
                                       double targetX, double targetY, double targetZ,
                                       double fovDeg) {
    ensureTerrainReady();
    if (!mBridge.lastMapping().isValid()) return;
    forest3d::CameraState cam = mViewport->cameraState();
    mBridge.lastMapping().ilandToForest3d(x, y, z, cam.pos[0], cam.pos[1], cam.pos[2]);
    mBridge.lastMapping().ilandToForest3d(targetX, targetY, targetZ, cam.target[0], cam.target[1], cam.target[2]);
    if (fovDeg > 0.0) cam.fovDeg = std::clamp(static_cast<float>(fovDeg), 20.0f, 100.0f);
    mViewport->stopAnimation();
    mViewport->setCameraState(cam);
    mHasCameraForModel = true;
    if (mFovSlider) mFovSlider->syncFromGetter();
}

void Forest3DTabWidget::setCameraAGL(double x, double y, double agl,
                                     double targetX, double targetY, double targetAgl,
                                     double fovDeg) {
    ensureTerrainReady();
    const double z = static_cast<double>(mBridge.sampleElevationAtIland(x, y)) + agl;
    const double tz = static_cast<double>(mBridge.sampleElevationAtIland(targetX, targetY)) + targetAgl;
    setCameraIland(x, y, z, targetX, targetY, tz, fovDeg);
}

void Forest3DTabWidget::setOrbitIland(double targetX, double targetY, double targetAgl,
                                      double distance, double yawDeg, double pitchDeg,
                                      double fovDeg) {
    ensureTerrainReady();
    if (!mBridge.lastMapping().isValid()) return;
    const double tz = static_cast<double>(mBridge.sampleElevationAtIland(targetX, targetY)) + targetAgl;
    float tgt[3] = {0.0f, 0.0f, 0.0f};
    mBridge.lastMapping().ilandToForest3d(targetX, targetY, tz, tgt[0], tgt[1], tgt[2]);
    mViewport->stopAnimation();
    mViewport->setOrbitCamera(tgt,
                              static_cast<float>(distance),
                              static_cast<float>(yawDeg),
                              static_cast<float>(pitchDeg),
                              static_cast<float>(fovDeg));
    mHasCameraForModel = true;
    if (mFovSlider) mFovSlider->syncFromGetter();
}

bool Forest3DTabWidget::lookAtStand(int standId, double distance, double yawDeg, double pitchDeg) {
    Model *model = GlobalSettings::instance()->model();
    if (!model || !model->isSetup() || !model->standGrid() || !model->standGrid()->isValid(standId)) {
        return false;
    }
    ensureTerrainReady();
    const QRectF box = model->standGrid()->boundingBox(standId);
    if (box.isEmpty()) return false;
    const double diag = std::hypot(box.width(), box.height());
    const double dist = (distance > 0.0) ? distance : std::clamp(diag * 0.95, 50.0, 5000.0);
    setOrbitIland(box.center().x(), box.center().y(), 15.0, dist, yawDeg, pitchDeg, -1.0);
    return true;
}

bool Forest3DTabWidget::setRuntimeSpeciesMapping(const QString &ilandCode, const QString &pakCode) {
    const QString src = ilandCode.trimmed().toLower();
    const QString dst = pakCode.trimmed().toLower();
    if (src.isEmpty()) return false;
    if (!dst.isEmpty() && mPakHeaderValid && mCpuMapper.findDirectSpeciesIndex(dst.toStdString()) < 0) {
        return false;
    }
    if (dst.isEmpty()) {
        mConfig.runtimeSpeciesOverrides.remove(src);
    } else {
        mConfig.runtimeSpeciesOverrides.insert(src, dst);
    }
    mConfig.applyOverridesToMapper(mCpuMapper);
    mConfig.applyOverridesToMapper(mViewport->renderer().speciesMapper());
    const bool ok = dst.isEmpty() || (mCpuMapper.findDirectSpeciesIndex(dst.toStdString()) >= 0);
    mSceneDirty = true;
    if (mTabActive) syncNow(true);
    return ok;
}

void Forest3DTabWidget::clearRuntimeSpeciesMappings() {
    mConfig.clearRuntimeOverrides();
    mConfig.applyOverridesToMapper(mCpuMapper);
    mConfig.applyOverridesToMapper(mViewport->renderer().speciesMapper());
    mSceneDirty = true;
    if (mTabActive) syncNow(true);
}

void Forest3DTabWidget::openSettingsDialog() {
    ViewportPauseGuard pauseGuard(mViewport);
    Model *model = GlobalSettings::instance()->model();
    Forest3DSettingsDialog dlg(mConfig, model, mCpuMapper, window());
    dlg.exec();
    if (dlg.settingsChanged()) {
        applyConfigPathsAndMapper();
        mSceneDirty = true;
        if (mTabActive || mLastBuiltModel != nullptr) {
            syncNow(mHasCameraForModel);
        }
    }
}

void Forest3DTabWidget::onApplyTreeFilter() {
    mBuildOptions.treeFilterExpression = mFilterEdit->text().trimmed();
    syncNow(true);
}

void Forest3DTabWidget::onClearTreeFilter() {
    mFilterEdit->clear();
    mBuildOptions.treeFilterExpression.clear();
    mFilterStatusLabel->setVisible(false);
    mViewport->renderer().settings().highlight_dim_unselected = false;
    syncNow(true);
}

void Forest3DTabWidget::onColorModeChanged(int index) {
    const auto mode = static_cast<Forest3DColorMode>(mColorModeCombo->itemData(index).toInt());
    mBuildOptions.colorMode = mode;
    mRampControlsWidget->setVisible(mode == Forest3DColorMode::ExpressionRamp);

    auto &rs = mViewport->renderer().settings();
    if (mode == Forest3DColorMode::Natural) {
        rs.tint_strength = 0.0f;
    } else if (mode == Forest3DColorMode::SpeciesColor) {
        if (rs.tint_strength < 0.05f) rs.tint_strength = 0.35f;
    } else if (mode == Forest3DColorMode::ExpressionRamp) {
        mBuildOptions.colorExpression = mRampExprEdit->text().trimmed();
        if (rs.tint_strength < 0.05f) rs.tint_strength = 0.75f;
    }
    if (mTintStrengthSlider) mTintStrengthSlider->syncFromGetter();
    syncNow(true);
}

void Forest3DTabWidget::onOverlayChanged() {
    mOverlayKind = static_cast<Forest3DOverlayKind>(mOverlayCombo->currentData().toInt());
    updateOverlayOnViewport();
}

void Forest3DTabWidget::onToggleFlyAround(bool checked) {
    if (!checked) {
        mViewport->stopAnimation();
        return;
    }
    float tgt[3] = {0.0f, 0.0f, 0.0f};
    float curDist = 250.0f, curYaw = 0.0f, curPitch = 25.0f;
    mViewport->getOrbitParams(tgt, curDist, curYaw, curPitch);
    const float radius = static_cast<float>(mFlyRadiusSpin->value());
    const float pitch = static_cast<float>(mFlyPitchSpin->value());
    const float speed = static_cast<float>(mFlySpeedSpin->value());
    mViewport->startOrbitAnimation(tgt, radius, pitch, curYaw, speed, -1.0f, true);
}

void Forest3DTabWidget::onSaveBookmark() {
    if (!ensureTerrainReady() || !mBridge.lastMapping().isValid()) return;
    bool ok = false;
    const QString name = QInputDialog::getText(
        this, QStringLiteral("Save Camera Bookmark"), QStringLiteral("Bookmark name:"),
        QLineEdit::Normal, QStringLiteral("View %1").arg(mConfig.bookmarks.size() + 1), &ok);
    if (!ok || name.trimmed().isEmpty()) return;

    const auto cam = mViewport->cameraState();
    Forest3DCameraBookmark bm{};
    bm.name = name.trimmed();
    mBridge.lastMapping().forest3dToIland(cam.pos[0], cam.pos[1], cam.pos[2], bm.x, bm.y, bm.z);
    mBridge.lastMapping().forest3dToIland(cam.target[0], cam.target[1], cam.target[2], bm.targetX, bm.targetY, bm.targetZ);
    bm.fov = cam.fovDeg;

    bool replaced = false;
    for (auto &existing : mConfig.bookmarks) {
        if (existing.name == bm.name) {
            existing = bm;
            replaced = true;
            break;
        }
    }
    if (!replaced) mConfig.bookmarks.push_back(bm);
    updateBookmarksCombo();
    mBookmarkCombo->setCurrentText(bm.name);
    if (!mProjectXmlPath.isEmpty()) {
        mConfig.saveProjectSidecar(mProjectXmlPath);
    }
}

void Forest3DTabWidget::onGotoBookmark() {
    const int idx = mBookmarkCombo->currentIndex();
    if (idx < 0 || idx >= mConfig.bookmarks.size()) return;
    const auto &bm = mConfig.bookmarks[idx];
    setCameraIland(bm.x, bm.y, bm.z, bm.targetX, bm.targetY, bm.targetZ, bm.fov);
}

void Forest3DTabWidget::onDeleteBookmark() {
    const int idx = mBookmarkCombo->currentIndex();
    if (idx < 0 || idx >= mConfig.bookmarks.size()) return;
    mConfig.bookmarks.removeAt(idx);
    updateBookmarksCombo();
    if (!mProjectXmlPath.isEmpty()) {
        mConfig.saveProjectSidecar(mProjectXmlPath);
    }
}

void Forest3DTabWidget::onSnapshotPng() {
    ViewportPauseGuard pauseGuard(mViewport);
    const QString path = QFileDialog::getSaveFileName(
        window(), QStringLiteral("Save 3D Viewport Snapshot"), QStringLiteral("iland_3d.png"),
        QStringLiteral("PNG Image (*.png)"), nullptr, QFileDialog::DontUseNativeDialog);
    if (path.isEmpty()) return;
    ensureSyncedForCapture(false);
    std::string err;
    if (!mViewport->saveViewportScreenshot(path.toStdString(), 0, 0, &err)) {
        QMessageBox::warning(window(), QStringLiteral("Snapshot Error"), QString::fromStdString(err));
    }
}

void Forest3DTabWidget::onHqStillPng() {
    ViewportPauseGuard pauseGuard(mViewport);
    const QString path = QFileDialog::getSaveFileName(
        window(), QStringLiteral("Render High-Quality 3D Still"), QStringLiteral("iland_3d_hq.png"),
        QStringLiteral("PNG Image (*.png)"), nullptr, QFileDialog::DontUseNativeDialog);
    if (path.isEmpty()) return;
    ensureSyncedForCapture(false);
    const int samples = mHqSamplesCombo->currentData().toInt();
    QProgressDialog progress(QStringLiteral("Rendering high-quality still..."),
                             QStringLiteral("Cancel"), 0, samples, window());
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setValue(0);
    std::string err;
    const bool ok = mViewport->renderAndSaveHighQualityStill(
        path.toStdString(), samples, &err,
        [&progress](int done, int total) {
            progress.setMaximum(total);
            progress.setValue(done);
            QCoreApplication::processEvents();
            return !progress.wasCanceled();
        });
    progress.close();
    if (!ok && err != "Cancelled") {
        QMessageBox::warning(window(), QStringLiteral("HQ Render Error"), QString::fromStdString(err));
    }
}

void Forest3DTabWidget::onToggleRecordMp4() {
    if (mViewport->isRecording()) {
        mViewport->stopVideoRecording();
        mRecordBtn->setText(QStringLiteral("Record MP4"));
        return;
    }
    QString path;
    {
        ViewportPauseGuard pauseGuard(mViewport);
        path = QFileDialog::getSaveFileName(
            window(), QStringLiteral("Record 3D Video (MP4)"), QStringLiteral("iland_3d.mp4"),
            QStringLiteral("MP4 Video (*.mp4)"), nullptr, QFileDialog::DontUseNativeDialog);
    }
    if (path.isEmpty()) return;
    std::string err;
    if (!mViewport->startVideoRecording(path.toStdString(), 30, &err)) {
        QMessageBox::warning(window(), QStringLiteral("Recording Error"), QString::fromStdString(err));
        return;
    }
    mRecordBtn->setText(QStringLiteral("Stop Recording"));
}

void Forest3DTabWidget::onResetAppearanceDefaults() {
    const auto cur = mViewport->renderer().settings();
    forest3d::RenderSettings def{};
    // Keep current layer visibility and active tint/highlight controls intact
    def.enable_trees = cur.enable_trees;
    def.enable_saplings = cur.enable_saplings;
    def.enable_dead_standing = cur.enable_dead_standing;
    def.enable_dead_lying = cur.enable_dead_lying;
    def.enable_understory = cur.enable_understory;
    def.tint_strength = cur.tint_strength;
    def.tint_foliage_weight = cur.tint_foliage_weight;
    def.tint_wood_weight = cur.tint_wood_weight;
    def.highlight_dim_unselected = cur.highlight_dim_unselected;
    mViewport->renderer().settings() = def;
    mViewport->renderer().setForceLod(-1);
    syncUiFromState();
    mViewport->update();
}

void Forest3DTabWidget::onSaveAppearanceDefaults() {
    mConfig.globalAppearance = mViewport->renderer().settings();
    mConfig.hasGlobalAppearance = true;
    mConfig.saveGlobal();
    // Only update the project sidecar if one already exists (avoid unexpectedly creating
    // forest3d.json in clean project folders when saving global appearance defaults).
    const QString sidecar = Forest3DConfig::sidecarPathForProject(mProjectXmlPath);
    if (!sidecar.isEmpty() && (mConfig.hasProjectAppearance || QFileInfo::exists(sidecar))) {
        mConfig.projectAppearance = mViewport->renderer().settings();
        mConfig.hasProjectAppearance = true;
        mConfig.saveProjectSidecar(mProjectXmlPath);
    }
    mStatusInfoLabel->setText(QStringLiteral("Saved 3D appearance defaults."));
}

void Forest3DTabWidget::onFrameRendered(const forest3d::FrameStats &stats) {
    updateStatusLabel(&stats);
}

void Forest3DTabWidget::onAssetPackLoaded(bool ok, const QString &errMsg) {
    mPakHeaderValid = ok;
    mLastErrorMsg = ok ? QString() : errMsg;
    if (ok) {
        mConfig.applyOverridesToMapper(mViewport->renderer().speciesMapper());
    }
    updateSetupBanner();
}

void Forest3DTabWidget::onRendererError(const QString &errMsg) {
    mLastErrorMsg = errMsg;
    qWarning() << "Forest3D:" << errMsg;
    updateSetupBanner();
}
