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

#ifndef FOREST3DTAB_H
#define FOREST3DTAB_H

#include "forest3d/ForestWidget.h"
#include "forest3dbridge.h"
#include "forest3dsettingsdialog.h"

#include <QRectF>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSlider;
class QSpinBox;
class Model;

class Forest3DTabWidget : public QWidget {
    Q_OBJECT
public:
    explicit Forest3DTabWidget(QWidget *parent = nullptr);
    ~Forest3DTabWidget() override;

    QWidget *scenePanel() const noexcept { return mScenePanel; }
    QWidget *appearancePanel() const noexcept { return mAppearancePanel; }
    forest3d::ForestWidget *viewport() const noexcept { return mViewport; }
    Forest3DBridge &bridge() noexcept { return mBridge; }
    const Forest3DBridge &bridge() const noexcept { return mBridge; }
    Forest3DConfig &config() noexcept { return mConfig; }
    const Forest3DConfig &config() const noexcept { return mConfig; }
    Forest3DBuildOptions &buildOptions() noexcept { return mBuildOptions; }
    const Forest3DBuildOptions &buildOptions() const noexcept { return mBuildOptions; }
    const Forest3DBuildStats &lastBuildStats() const noexcept { return mLastBuildStats; }

    bool hasValidAssetPack() const;
    bool isTabActive() const noexcept { return mTabActive; }
    void markSceneDirty() noexcept { mSceneDirty = true; }
    QImage grabCurrentImage();

    void set2DViewportProvider(std::function<QRectF()> provider) { m2DViewRectProvider = std::move(provider); }
    void set2DNavigator(std::function<void(QPointF, double)> navigator) { m2DNavigator = std::move(navigator); }
    void setTabActivator(std::function<void()> activator) { mTabActivator = std::move(activator); }
    void activateTab();

    // Scene & appearance synchronization (used by both GUI controls and View3D JS API)
    bool ensureTerrainReady();
    void syncNow(bool keepCamera = true);
    void ensureSyncedForCapture(bool forceRebuild = false);
    void syncUiFromState();

    // Camera helpers in iLand metric coordinates
    void lookAtOverview();
    void lookAtCloseup();
    void stepIntoForest();
    void syncFrom2DViewport();
    void setCameraIland(double x, double y, double z,
                        double targetX, double targetY, double targetZ,
                        double fovDeg = -1.0);
    void setCameraAGL(double x, double y, double agl,
                      double targetX, double targetY, double targetAgl,
                      double fovDeg = -1.0);
    void setOrbitIland(double targetX, double targetY, double targetAgl,
                       double distance, double yawDeg, double pitchDeg,
                       double fovDeg = -1.0);
    bool lookAtStand(int standId, double distance = -1.0, double yawDeg = 35.0, double pitchDeg = 30.0);

    // Overlay & species mapping updates
    void setOverlayKind(Forest3DOverlayKind kind, float opacity);
    Forest3DOverlayKind overlayKind() const noexcept { return mOverlayKind; }
    float overlayOpacity() const noexcept { return mOverlayOpacity; }
    bool setRuntimeSpeciesMapping(const QString &ilandCode, const QString &pakCode);
    void clearRuntimeSpeciesMappings();

public slots:
    void setProjectXmlPath(const QString &xmlPath);
    void prepareForModelCreation(const QString &projectXmlPath);
    void onModelCreated(const QString &projectXmlPath);
    void onYearSimulated(int year);
    void onModelDestroyed();
    void onTabActivated();
    void onTabDeactivated();
    void openSettingsDialog();

private slots:
    void onApplyTreeFilter();
    void onClearTreeFilter();
    void onColorModeChanged(int index);
    void onOverlayChanged();
    void onToggleFlyAround(bool checked);
    void onSaveBookmark();
    void onGotoBookmark();
    void onDeleteBookmark();
    void onSnapshotPng();
    void onHqStillPng();
    void onToggleRecordMp4();
    void onResetAppearanceDefaults();
    void onSaveAppearanceDefaults();
    void onFrameRendered(const forest3d::FrameStats &stats);
    void onAssetPackLoaded(bool ok, const QString &errMsg);
    void onRendererError(const QString &errMsg);

private:
    struct BoundSlider {
        QSlider *slider = nullptr;
        QLabel  *valueLabel = nullptr;
        float    minVal = 0.0f;
        float    maxVal = 1.0f;
        int      steps = 100;
        int      decimals = 2;
        QString  suffix;
        std::function<float()> getter;
        std::function<void(float)> setter;

        void syncFromGetter() const;
    };

    void buildCenterUi();
    void buildScenePanel();
    void buildAppearancePanel();
    BoundSlider *addBoundSlider(QWidget *parent,
                                class QFormLayout *form,
                                const QString &label,
                                float minVal,
                                float maxVal,
                                int steps,
                                int decimals,
                                const QString &suffix,
                                std::function<float()> getter,
                                std::function<void(float)> setter);

    static uint64_t computeModelStateFingerprint(const Model *model);
    int completedSimulationYear() const;
    void applyEffectiveAppearancePreservingViewState();
    void applyConfigPathsAndMapper();
    void updateSetupBanner();
    void updateSpeciesLegend(const QVector<Forest3DSpeciesLegendEntry> &entries);
    void updateBookmarksCombo();
    void updateOverlayOnViewport();
    void updateStatusLabel(const forest3d::FrameStats *stats = nullptr);
    void updateLocationLabel();
    void onTerrainClicked(float wx, float wy, float wz, float distanceM);
    void onShowIn2D();

    forest3d::ForestWidget *mViewport = nullptr;
    QWidget                *mScenePanel = nullptr;
    QWidget                *mAppearancePanel = nullptr;

    QFrame      *mSetupBanner = nullptr;
    QLabel      *mSetupBannerLabel = nullptr;
    QLabel      *mStatusInfoLabel = nullptr;
    QLabel      *mStatusPerfLabel = nullptr;
    QLabel      *mStatusLocLabel = nullptr;
    QPushButton *mShowIn2DBtn = nullptr;
    QPushButton *mSetupBtn = nullptr;

    // Left dock controls (Scene & Layers)
    QComboBox      *mCamModeCombo = nullptr;
    QPushButton    *mStepInBtn = nullptr;
    BoundSlider    *mFovSlider = nullptr;
    QPushButton    *mFlyAroundBtn = nullptr;
    QDoubleSpinBox *mFlySpeedSpin = nullptr;
    QDoubleSpinBox *mFlyRadiusSpin = nullptr;
    QDoubleSpinBox *mFlyPitchSpin = nullptr;
    QComboBox      *mBookmarkCombo = nullptr;

    QCheckBox   *mCbTrees = nullptr;
    QCheckBox   *mCbSaplings = nullptr;
    QCheckBox   *mCbDeadStanding = nullptr;
    QCheckBox   *mCbDeadLying = nullptr;
    QCheckBox   *mCbUnderstory = nullptr;
    QComboBox   *mOverlayCombo = nullptr;
    BoundSlider *mOverlayOpacitySlider = nullptr;

    QLineEdit      *mFilterEdit = nullptr;
    QLabel         *mFilterStatusLabel = nullptr;
    QComboBox      *mFilterModeCombo = nullptr;
    QCheckBox      *mCbDimUnselected = nullptr;
    QComboBox      *mColorModeCombo = nullptr;
    BoundSlider    *mTintStrengthSlider = nullptr;
    QWidget        *mRampControlsWidget = nullptr;
    QLineEdit      *mRampExprEdit = nullptr;
    QComboBox      *mRampPaletteCombo = nullptr;
    QCheckBox      *mCbRampAutoRange = nullptr;
    QDoubleSpinBox *mRampMinSpin = nullptr;
    QDoubleSpinBox *mRampMaxSpin = nullptr;
    QLabel         *mRampRangeLabel = nullptr;
    QListWidget    *mSpeciesLegendList = nullptr;

    QCheckBox   *mCbAutoUpdate = nullptr;
    QSpinBox    *mUpdateIntervalSpin = nullptr;
    QComboBox   *mHqSamplesCombo = nullptr;
    QPushButton *mRecordBtn = nullptr;

    // Right dock controls (Appearance & Settings)
    QCheckBox   *mCbShadows = nullptr;
    QCheckBox   *mCbSsao = nullptr;
    QComboBox   *mLodModeCombo = nullptr;
    std::vector<std::unique_ptr<BoundSlider>> mAppearanceSliders;

    // State
    Forest3DConfig          mConfig;
    Forest3DBridge          mBridge;
    Forest3DBuildOptions    mBuildOptions;
    forest3d::SpeciesMapper mCpuMapper;
    Forest3DBuildStats      mLastBuildStats;
    forest3d::CameraKeyframe mOverviewCam;
    forest3d::CameraKeyframe mCloseupCam;
    Forest3DOverlayKind     mOverlayKind = Forest3DOverlayKind::None;
    float                   mOverlayOpacity = 0.45f;

    QString      mProjectXmlPath;
    QString      mLoadedPakPath;
    QString      mLoadedTerrainTexDir;
    QString      mLastErrorMsg;
    bool         mPakHeaderValid = false;
    bool         mTabActive = false;
    bool         mSceneDirty = true;
    const Model *mLastBuiltModel = nullptr;
    int          mLastSyncedYear = -1;
    QString      mLastSyncedTask;
    uint64_t     mLastSyncedFingerprint = 0u;
    bool         mHasSyncedFingerprint = false;
    bool         mHasCameraForModel = false;
    int          mLastSimulatedYear = 0;

    bool   mHasClickedTerrain = false;
    double mClickedIlandX = 0.0;
    double mClickedIlandY = 0.0;
    double mClickedIlandZ = 0.0;
    float  mClickedDistanceM = 0.0f;

    std::function<QRectF()>                m2DViewRectProvider;
    std::function<void(QPointF, double)>   m2DNavigator;
    std::function<void()>                  mTabActivator;
};

#endif // FOREST3DTAB_H
