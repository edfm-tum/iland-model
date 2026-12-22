#pragma once

// =============================================================================
// forest3d — Drop-In Qt6 OpenGL 4.5 Viewport Widget (iLand & EcoViz)
// =============================================================================

#include "forest3d/ForestRenderer.h"
#include "forest3d/VideoRecorder.h"

#include <QElapsedTimer>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLWidget>
#include <QPoint>
#include <QSet>
#include <QTimer>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace forest3d {

class ForestWidget : public QOpenGLWidget {
    Q_OBJECT
public:
    enum class CameraMode {
        Orbit,
        Flyover,
    };

    explicit ForestWidget(QWidget* parent = nullptr);
    ~ForestWidget() override;

    QSize minimumSizeHint() const override;
    QSize sizeHint() const override;

    // Configure asset pack & terrain texture directory (can be called before or after GL init).
    void setAssetPackPath(const std::string& pakPath);
    const std::string& assetPackPath() const noexcept { return m_pakPath; }
    void setTerrainTextureDir(const std::string& dirPath);
    bool isAssetPackLoaded() const noexcept { return m_renderer.isAssetPackLoaded(); }

    // Queue or immediately upload a SceneData bundle.
    // keepCamera=true preserves the current viewpoint; keepSettings=true preserves current RenderSettings.
    void setScene(std::shared_ptr<SceneData> scene, bool keepCamera = false, bool keepSettings = false);
    void clearScene();

    // Queue or immediately upload a 2D RGBA terrain overlay (safe to call without an active GL context).
    void setOverlay(const OverlayImage& overlay);
    void clearOverlay();

    // Pause/resume continuous render loop (hideEvent/showEvent also auto-pause/resume).
    void setRenderingActive(bool active);
    bool isRenderingActive() const noexcept { return m_renderingActive; }

    ForestRenderer& renderer() noexcept { return m_renderer; }
    const ForestRenderer& renderer() const noexcept { return m_renderer; }

    void setCameraState(const CameraState& cam);
    CameraState cameraState() const noexcept { return m_camera; }
    void setOrbitCamera(const float target[3], float distance, float yawDeg, float pitchDeg, float fovDeg = -1.0f);
    void getOrbitParams(float outTarget[3], float& outDistance, float& outYawDeg, float& outPitchDeg) const noexcept;
    void setFovDeg(float fovDeg);
    void applyPresetCamera(const CameraKeyframe& preset);
    void setCameraMode(CameraMode mode);
    CameraMode cameraMode() const noexcept { return m_camMode; }
    void stepIntoForestAt(float wx, float wz, float eyeHeightM = 1.85f);
    bool stepOutOfForest();
    bool canStepOut() const noexcept { return m_hasPreStepInState; }
    void clearStepInHistory();
    bool raycastTerrainAtPixel(const QPointF& widgetPos, float& outX, float& outY, float& outZ) const;

    // Live interactive camera animations (orbit fly-around or Catmull-Rom spline).
    void startOrbitAnimation(const float target[3],
                             float radius,
                             float pitchDeg,
                             float startYawDeg,
                             float degPerSec = 18.0f,
                             float fovDeg = -1.0f,
                             bool loop = true,
                             float endYawDeg = 0.0f);
    void startSplineAnimation(const std::vector<CameraKeyframe>& keyframes, bool loop = false);
    void stopAnimation();
    bool isAnimating() const noexcept;

    // Offscreen-capable rendering (works even when widget is hidden or in an inactive tab).
    QImage renderToImage(int width = 0,
                         int height = 0,
                         bool highQuality = false,
                         int samples = 16,
                         std::string* outError = nullptr);
    QImage renderToImage(int width,
                         int height,
                         const HighQualityStillOptions& hqOpts,
                         std::string* outError = nullptr,
                         std::function<bool(int, int)> progressCb = nullptr);

    // Capture current viewport or render an offline multi-sample high-quality still PNG.
    bool saveViewportScreenshot(const std::string& pngPath, int width = 0, int height = 0, std::string* outError = nullptr);
    bool renderAndSaveHighQualityStill(const std::string& pngPath,
                                       int samples = 16,
                                       std::string* outError = nullptr,
                                       std::function<bool(int, int)> progressCb = nullptr);
    bool renderAndSaveHighQualityStill(const std::string& pngPath,
                                       int width,
                                       int height,
                                       const HighQualityStillOptions& opts,
                                       std::string* outError = nullptr,
                                       std::function<bool(int, int)> progressCb = nullptr);

    // Synchronous offline fly-around / spline export to MP4 (via VideoRecorder) or PNG sequence (when outputPath has '$' or '.png').
    // Optional progressCb(frameIdx1Based, totalFrames) returns false to abort early.
    bool exportOrbitAnimation(const float target[3],
                              float radius,
                              float pitchDeg,
                              float startYawDeg,
                              float endYawDeg,
                              float fovDeg,
                              int width,
                              int height,
                              int frames,
                              int fps,
                              const std::string& outputPath,
                              std::string* outError = nullptr,
                              std::function<bool(int, int)> progressCb = nullptr);
    bool exportSplineAnimation(const std::vector<CameraKeyframe>& keyframes,
                               int width,
                               int height,
                               int frames,
                               int fps,
                               const std::string& outputPath,
                               std::string* outError = nullptr,
                               std::function<bool(int, int)> progressCb = nullptr);

    // Interactive viewport recording (captures painted frames directly to MP4 via ffmpeg).
    bool startVideoRecording(const std::string& outputPath, int fps = 30, std::string* outError = nullptr);
    void stopVideoRecording();
    bool isRecording() const noexcept;

    // Offscreen fixed-resolution time-lapse recording (safe when widget is hidden or resized).
    bool startOffscreenVideo(const std::string& outputPath, int width, int height, int fps = 30, std::string* outError = nullptr);
    bool captureOffscreenVideoFrame(std::string* outError = nullptr);
    bool stopOffscreenVideo();
    bool isOffscreenRecording() const noexcept;

signals:
    void frameRendered(const forest3d::FrameStats& stats);
    void rendererError(const QString& message);
    void assetPackLoaded(bool ok, const QString& errorMessage);
    void animationFinished();
    void cameraModeChanged(forest3d::ForestWidget::CameraMode mode);
    void stepInStateChanged(bool steppedIn);
    void terrainClicked(float wx, float wy, float wz, float distanceM);

protected:
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

private:
    enum class AnimMode {
        None,
        Orbit,
        Spline,
    };

    void syncOrbitFromCamera();
    void updateCameraFromOrbit();
    void updateKeyboardCamera(float dt);
    void clampCameraAboveTerrain(float minClearanceM);
    void updateAnimation(float dt);
    void updateTimerState();
    void uploadPendingData();
    bool acquireGlContext(bool& outUsedOffscreen, std::string* outError = nullptr);
    void releaseGlContext(bool usedOffscreen);
    void destroyOffscreenContext();

    ForestRenderer             m_renderer;
    std::string                m_pakPath;
    std::string                m_terrainTexDir;
    bool                       m_pakDirty = false;
    bool                       m_terrainTexDirty = false;
    std::shared_ptr<SceneData> m_pendingScene;
    bool                       m_sceneDirty = false;
    bool                       m_keepSettingsOnUpload = false;
    OverlayImage               m_pendingOverlay;
    bool                       m_overlayDirty = false;
    bool                       m_renderingActive = true;

    // Fallback offscreen GL context for captures before the widget is ever shown
    std::unique_ptr<QOpenGLContext>    m_offscreenCtx;
    std::unique_ptr<QOffscreenSurface> m_offscreenSurface;
    struct HeadlessEglState;
    std::unique_ptr<HeadlessEglState>  m_eglFallback;

    CameraState                m_camera;
    CameraMode                 m_camMode = CameraMode::Orbit;
    float                      m_orbitYawDeg = 35.0f;
    float                      m_orbitPitchDeg = 22.0f;
    float                      m_orbitDist = 220.0f;
    float                      m_flyYawDeg = 0.0f;
    float                      m_flyPitchDeg = -10.0f;
    float                      m_moveSpeed = 80.0f;
    bool                       m_hasPreStepInState = false;
    CameraState                m_preStepInCamera{};
    CameraMode                 m_preStepInMode = CameraMode::Orbit;
    float                      m_preStepInMoveSpeed = 80.0f;

    // Live animation state
    AnimMode                    m_animMode = AnimMode::None;
    bool                        m_animLoop = false;
    float                       m_animElapsedSec = 0.0f;
    float                       m_animOrbitTarget[3] = {0.0f, 0.0f, 0.0f};
    float                       m_animOrbitRadius = 250.0f;
    float                       m_animOrbitPitchDeg = 25.0f;
    float                       m_animOrbitStartYaw = 0.0f;
    float                       m_animOrbitEndYaw = 360.0f;
    float                       m_animOrbitDegPerSec = 18.0f;
    std::vector<CameraKeyframe> m_animKeyframes;

    QPoint                     m_lastMousePos;
    QPoint                     m_pressPos;
    bool                       m_leftClickCandidate = false;
    Qt::MouseButtons           m_mouseButtons = Qt::NoButton;
    QSet<int>                  m_keysDown;

    QTimer                     m_frameTimer;
    QElapsedTimer              m_clock;
    qint64                     m_lastTickNs = 0;

    VideoRecorder              m_recorder;
    VideoRecorder              m_offscreenRecorder;
    int                        m_offscreenRecW = 0;
    int                        m_offscreenRecH = 0;
    std::vector<uint8_t>       m_readbackBuf;
};

}  // namespace forest3d
