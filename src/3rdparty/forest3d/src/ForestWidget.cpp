#include "forest3d/ForestWidget.h"
#include "forest3d/VideoRecorder.h"

#include <QDir>
#include <QFileInfo>
#include <QHideEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QShowEvent>
#include <QSurfaceFormat>
#include <QWheelEvent>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

#if defined(__linux__)
#  include <dlfcn.h>
#endif

namespace forest3d {

namespace {

void* qtGetProcAddress(const char* name) {
    QOpenGLContext* ctx = QOpenGLContext::currentContext();
    if (!ctx) return nullptr;
    return reinterpret_cast<void*>(ctx->getProcAddress(name));
}

bool isPngSequencePath(const std::string& path) {
    if (path.find('$') != std::string::npos) return true;
    if (path.size() >= 4) {
        std::string tail = path.substr(path.size() - 4);
        for (char& c : tail) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (tail == ".png") return true;
    }
    return false;
}

std::string formatFramePngPath(const std::string& pattern, int frame1Based, int totalFrames) {
    size_t width = 4;
    for (int t = totalFrames; t >= 10000; t /= 10) ++width;
    std::string numStr = std::to_string(std::max(0, frame1Based));
    if (numStr.size() < width) {
        numStr.insert(0, width - numStr.size(), '0');
    }

    const size_t dollar = pattern.find('$');
    if (dollar != std::string::npos) {
        return pattern.substr(0, dollar) + numStr + pattern.substr(dollar + 1);
    }
    const size_t dot = pattern.find_last_of('.');
    if (dot != std::string::npos) {
        return pattern.substr(0, dot) + "_" + numStr + pattern.substr(dot);
    }
    return pattern + "_" + numStr + ".png";
}

QImage rgbaBottomUpToQImage(const std::vector<uint8_t>& bottomUp, int width, int height) {
    if (width <= 0 || height <= 0) return {};
    const size_t rowBytes = static_cast<size_t>(width) * 4u;
    if (bottomUp.size() < rowBytes * static_cast<size_t>(height)) return {};
    QImage img(width, height, QImage::Format_RGBA8888);
    for (int y = 0; y < height; ++y) {
        std::memcpy(img.scanLine(y),
                    bottomUp.data() + static_cast<size_t>(height - 1 - y) * rowBytes,
                    rowBytes);
    }
    return img;
}

CameraState makeOrbitCameraState(const float target[3],
                                 float radius,
                                 float yawDeg,
                                 float pitchDeg,
                                 float fovDeg,
                                 const CameraState& baseCam) {
    CameraState cam = baseCam;
    cam.target[0] = target[0];
    cam.target[1] = target[1];
    cam.target[2] = target[2];
    const float dist = std::clamp(radius, 2.0f, 60000.0f);
    const float yaw = glm::radians(yawDeg);
    const float pitch = glm::radians(std::clamp(pitchDeg, -85.0f, 85.0f));
    const float cp = std::cos(pitch);
    cam.pos[0] = target[0] + cp * std::sin(yaw) * dist;
    cam.pos[1] = target[1] + std::sin(pitch) * dist;
    cam.pos[2] = target[2] + cp * std::cos(yaw) * dist;
    if (fovDeg > 0.0f) {
        cam.fovDeg = std::clamp(fovDeg, 20.0f, 100.0f);
    }
    return cam;
}

}  // namespace

struct ForestWidget::HeadlessEglState {
#if defined(__linux__)
    void* libHandle = nullptr;
    void* display   = nullptr;
    void* context   = nullptr;

    using PfnGetProc      = void* (*)(const char*);
    using PfnInit         = unsigned int (*)(void*, int*, int*);
    using PfnTerminate    = unsigned int (*)(void*);
    using PfnBindApi      = unsigned int (*)(unsigned int);
    using PfnChooseConfig = unsigned int (*)(void*, const int*, void**, int, int*);
    using PfnCreateCtx    = void* (*)(void*, void*, void*, const int*);
    using PfnDestroyCtx   = unsigned int (*)(void*, void*);
    using PfnMakeCurrent  = unsigned int (*)(void*, void*, void*, void*);
    using PfnGetDisplay   = void* (*)(void*);
    using PfnQueryDevs    = unsigned int (*)(int, void**, int*);
    using PfnGetPlatDpy   = void* (*)(unsigned int, void*, const intptr_t*);

    PfnGetProc      pGetProc = nullptr;
    PfnTerminate    pTerminate = nullptr;
    PfnDestroyCtx   pDestroyCtx = nullptr;
    PfnMakeCurrent  pMakeCurrent = nullptr;

    static inline PfnGetProc sActiveGetProc = nullptr;
    static void* eglProcBridge(const char* name) {
        return sActiveGetProc ? sActiveGetProc(name) : nullptr;
    }

    bool init(std::string* outError) {
        libHandle = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (!libHandle) {
            if (outError) *outError = "libEGL.so.1 not available for headless fallback";
            return false;
        }
        auto sym = [&](const char* n) { return dlsym(libHandle, n); };
        pGetProc     = reinterpret_cast<PfnGetProc>(sym("eglGetProcAddress"));
        auto pInit   = reinterpret_cast<PfnInit>(sym("eglInitialize"));
        pTerminate   = reinterpret_cast<PfnTerminate>(sym("eglTerminate"));
        auto pBind   = reinterpret_cast<PfnBindApi>(sym("eglBindAPI"));
        auto pChoose = reinterpret_cast<PfnChooseConfig>(sym("eglChooseConfig"));
        auto pCreate = reinterpret_cast<PfnCreateCtx>(sym("eglCreateContext"));
        pDestroyCtx  = reinterpret_cast<PfnDestroyCtx>(sym("eglDestroyContext"));
        pMakeCurrent = reinterpret_cast<PfnMakeCurrent>(sym("eglMakeCurrent"));
        auto pGetDpy = reinterpret_cast<PfnGetDisplay>(sym("eglGetDisplay"));

        if (!pGetProc || !pInit || !pTerminate || !pBind || !pChoose || !pCreate || !pDestroyCtx || !pMakeCurrent || !pGetDpy) {
            shutdown();
            if (outError) *outError = "Missing required EGL symbols in libEGL.so.1";
            return false;
        }

        constexpr unsigned int kEglPlatformDeviceExt      = 0x313Fu;
        constexpr unsigned int kEglPlatformSurfaceless    = 0x31DDu;
        constexpr unsigned int kEglOpenGlApi              = 0x30A2u;
        constexpr int          kEglSurfaceType            = 0x3033;
        constexpr int          kEglPbufferBit             = 0x0001;
        constexpr int          kEglRedSize                = 0x3024;
        constexpr int          kEglGreenSize              = 0x3023;
        constexpr int          kEglBlueSize               = 0x3022;
        constexpr int          kEglAlphaSize              = 0x3021;
        constexpr int          kEglRenderableType         = 0x3040;
        constexpr int          kEglOpenGlBit              = 0x0008;
        constexpr int          kEglNone                   = 0x3038;
        constexpr int          kEglContextMajor           = 0x3098;
        constexpr int          kEglContextMinor           = 0x30FB;
        constexpr int          kEglProfileMask            = 0x30FD;
        constexpr int          kEglCoreProfileBit         = 0x00000001;

        auto pQueryDevs = reinterpret_cast<PfnQueryDevs>(pGetProc("eglQueryDevicesEXT"));
        auto pGetPlat   = reinterpret_cast<PfnGetPlatDpy>(pGetProc("eglGetPlatformDisplayEXT"));

        if (pQueryDevs && pGetPlat) {
            void* devs[8]{};
            int nDevs = 0;
            if (pQueryDevs(8, devs, &nDevs) && nDevs > 0) {
                for (int i = 0; i < nDevs; ++i) {
                    void* cand = pGetPlat(kEglPlatformDeviceExt, devs[i], nullptr);
                    int maj = 0, min = 0;
                    if (cand && pInit(cand, &maj, &min)) {
                        display = cand;
                        break;
                    }
                }
            }
        }
        if (!display && pGetPlat) {
            void* cand = pGetPlat(kEglPlatformSurfaceless, nullptr, nullptr);
            int maj = 0, min = 0;
            if (cand && pInit(cand, &maj, &min)) display = cand;
        }
        if (!display) {
            void* cand = pGetDpy(nullptr);
            int maj = 0, min = 0;
            if (cand && pInit(cand, &maj, &min)) display = cand;
        }
        if (!display) {
            shutdown();
            if (outError) *outError = "Failed to initialize headless EGL display";
            return false;
        }
        if (!pBind(kEglOpenGlApi)) {
            shutdown();
            if (outError) *outError = "eglBindAPI(EGL_OPENGL_API) failed";
            return false;
        }

        // Explicitly request EGL_PBUFFER_BIT (default EGL_SURFACE_TYPE is EGL_WINDOW_BIT, which has 0 configs headless)
        const int cfgAttribsPbuf[] = {
            kEglRenderableType, kEglOpenGlBit,
            kEglSurfaceType,    kEglPbufferBit,
            kEglRedSize,        8,
            kEglGreenSize,      8,
            kEglBlueSize,       8,
            kEglAlphaSize,      8,
            kEglNone
        };
        const int cfgAttribsAny[] = {
            kEglRenderableType, kEglOpenGlBit,
            kEglSurfaceType,    0,
            kEglNone
        };
        void* cfg = nullptr;
        int numCfg = 0;
        if ((!pChoose(display, cfgAttribsPbuf, &cfg, 1, &numCfg) || numCfg < 1) &&
            (!pChoose(display, cfgAttribsAny, &cfg, 1, &numCfg) || numCfg < 1)) {
            shutdown();
            if (outError) *outError = "No OpenGL-capable EGLConfig found";
            return false;
        }
        const int ctxAttribs[] = {
            kEglContextMajor, 4,
            kEglContextMinor, 5,
            kEglProfileMask,  kEglCoreProfileBit,
            kEglNone
        };
        context = pCreate(display, cfg, nullptr, ctxAttribs);
        if (!context) {
            shutdown();
            if (outError) *outError = "Failed to create headless OpenGL 4.5 Core EGL context";
            return false;
        }
        if (!makeCurrent()) {
            shutdown();
            if (outError) *outError = "Headless EGL eglMakeCurrent failed";
            return false;
        }
        sActiveGetProc = pGetProc;
        return true;
    }

    bool makeCurrent() const {
        if (!display || !context || !pMakeCurrent) return false;
        sActiveGetProc = pGetProc;
        return pMakeCurrent(display, nullptr, nullptr, context) != 0;
    }

    void doneCurrent() const {
        if (display && pMakeCurrent) {
            pMakeCurrent(display, nullptr, nullptr, nullptr);
        }
    }

    void shutdown() {
        if (display && context) {
            if (pMakeCurrent) pMakeCurrent(display, nullptr, nullptr, nullptr);
            if (pDestroyCtx) pDestroyCtx(display, context);
            context = nullptr;
        }
        if (display) {
            if (pTerminate) pTerminate(display);
            display = nullptr;
        }
        if (libHandle) {
            dlclose(libHandle);
            libHandle = nullptr;
        }
    }
    ~HeadlessEglState() { shutdown(); }
#else
    bool init(std::string* outError) {
        if (outError) *outError = "Offscreen OpenGL 4.5 context creation failed";
        return false;
    }
    bool makeCurrent() const { return false; }
    void doneCurrent() const {}
    void shutdown() {}
#endif
};

ForestWidget::ForestWidget(QWidget* parent)
    : QOpenGLWidget(parent) {
    QSurfaceFormat fmt;
    fmt.setVersion(4, 5);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setDepthBufferSize(24);
    fmt.setSwapInterval(1);
    setFormat(fmt);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);

    m_clock.start();
    m_lastTickNs = m_clock.nsecsElapsed();
    connect(&m_frameTimer, &QTimer::timeout, this, [this]() {
        const qint64 now = m_clock.nsecsElapsed();
        const float dt = std::clamp(static_cast<float>((now - m_lastTickNs) * 1e-9), 0.001f, 0.1f);
        m_lastTickNs = now;
        if (m_animMode != AnimMode::None) {
            updateAnimation(dt);
        } else if (!m_keysDown.isEmpty()) {
            updateKeyboardCamera(dt);
        }
        update();
    });
}

ForestWidget::~ForestWidget() {
    if (m_recorder.isRecording()) m_recorder.finish();
    if (m_offscreenRecorder.isRecording()) m_offscreenRecorder.finish();
    m_frameTimer.stop();
    if (m_offscreenCtx || m_eglFallback) {
        destroyOffscreenContext();
    } else if (isValid()) {
        makeCurrent();
        m_renderer.shutdown();
        doneCurrent();
    }
}

void ForestWidget::destroyOffscreenContext() {
    if (m_offscreenCtx && m_offscreenSurface) {
        if (m_offscreenCtx->makeCurrent(m_offscreenSurface.get())) {
            m_renderer.shutdown();
            m_offscreenCtx->doneCurrent();
        }
    }
    m_offscreenCtx.reset();
    m_offscreenSurface.reset();
    if (m_eglFallback) {
        if (m_eglFallback->makeCurrent()) {
            m_renderer.shutdown();
            m_eglFallback->doneCurrent();
        }
        m_eglFallback.reset();
    }
}

void ForestWidget::updateTimerState() {
    const bool shouldRun = m_renderingActive && isVisible() && isValid();
    if (shouldRun) {
        if (!m_frameTimer.isActive()) {
            m_lastTickNs = m_clock.nsecsElapsed();
            m_frameTimer.start(16);
        }
    } else {
        if (m_frameTimer.isActive()) {
            m_frameTimer.stop();
        }
        m_keysDown.clear();
    }
}

void ForestWidget::setRenderingActive(bool active) {
    m_renderingActive = active;
    updateTimerState();
    if (active && isVisible() && !isValid()) {
        update();
    }
}

QSize ForestWidget::minimumSizeHint() const {
    return QSize(200, 150);
}

QSize ForestWidget::sizeHint() const {
    return QSize(640, 400);
}

void ForestWidget::showEvent(QShowEvent* event) {
    QOpenGLWidget::showEvent(event);
    updateTimerState();
    update();
}

void ForestWidget::hideEvent(QHideEvent* event) {
    QOpenGLWidget::hideEvent(event);
    updateTimerState();
}

void ForestWidget::setAssetPackPath(const std::string& pakPath) {
    m_pakPath = pakPath;
    m_pakDirty = true;
    if (isVisible()) update();
}

void ForestWidget::setTerrainTextureDir(const std::string& dirPath) {
    m_terrainTexDir = dirPath;
    m_terrainTexDirty = true;
    if (isVisible()) update();
}

void ForestWidget::setScene(std::shared_ptr<SceneData> scene, bool keepCamera, bool keepSettings) {
    m_pendingScene = std::move(scene);
    m_sceneDirty = true;
    m_keepSettingsOnUpload = keepSettings;
    if (m_pendingScene && !keepCamera) {
        clearStepInHistory();
        CameraState cam{};
        std::copy(std::begin(m_pendingScene->defaultCamera.pos),
                  std::end(m_pendingScene->defaultCamera.pos),
                  std::begin(cam.pos));
        std::copy(std::begin(m_pendingScene->defaultCamera.target),
                  std::end(m_pendingScene->defaultCamera.target),
                  std::begin(cam.target));
        cam.fovDeg = m_pendingScene->defaultCamera.fov_deg;
        setCameraState(cam);
    }
    if (isVisible()) update();
}

void ForestWidget::clearScene() {
    m_pendingScene.reset();
    m_sceneDirty = false;
    m_pendingOverlay = OverlayImage{};
    m_overlayDirty = false;
    bool usedOffscreen = false;
    if (isValid() || m_offscreenCtx || m_eglFallback) {
        if (acquireGlContext(usedOffscreen, nullptr)) {
            std::vector<TreeTileHeader> emptyTiles;
            std::vector<TreeInstance> emptyInst;
            m_renderer.setInstances(emptyTiles, emptyInst);
            m_renderer.setSaplingGrid(SaplingGridData{});
            m_renderer.setUnderstoryGrid(UnderstoryGridData{});
            m_renderer.clearOverlay();
            releaseGlContext(usedOffscreen);
        }
    }
    if (isVisible()) update();
}

void ForestWidget::setOverlay(const OverlayImage& overlay) {
    m_pendingOverlay = overlay;
    m_overlayDirty = true;
    if (isVisible()) update();
}

void ForestWidget::clearOverlay() {
    m_pendingOverlay = OverlayImage{};
    m_overlayDirty = true;
    if (isVisible()) update();
}

void ForestWidget::setCameraState(const CameraState& cam) {
    m_camera = cam;
    syncOrbitFromCamera();
    if (isVisible()) update();
}

void ForestWidget::setOrbitCamera(const float target[3],
                                  float distance,
                                  float yawDeg,
                                  float pitchDeg,
                                  float fovDeg) {
    m_camera.target[0] = target[0];
    m_camera.target[1] = target[1];
    m_camera.target[2] = target[2];
    m_orbitDist = std::clamp(distance, 2.0f, 60000.0f);
    m_orbitYawDeg = yawDeg;
    m_orbitPitchDeg = std::clamp(pitchDeg, -85.0f, 85.0f);
    if (fovDeg > 0.0f) {
        m_camera.fovDeg = std::clamp(fovDeg, 20.0f, 100.0f);
    }
    updateCameraFromOrbit();
    // Keep flyover angles synchronized without wrapping m_orbitYawDeg
    const glm::vec3 p(m_camera.pos[0], m_camera.pos[1], m_camera.pos[2]);
    const glm::vec3 t(m_camera.target[0], m_camera.target[1], m_camera.target[2]);
    const glm::vec3 fwd = glm::normalize(t - p);
    m_flyPitchDeg = glm::degrees(std::asin(std::clamp(fwd.y, -0.99f, 0.99f)));
    m_flyYawDeg = glm::degrees(std::atan2(fwd.x, fwd.z));
    if (isVisible()) update();
}

void ForestWidget::getOrbitParams(float outTarget[3],
                                  float& outDistance,
                                  float& outYawDeg,
                                  float& outPitchDeg) const noexcept {
    outTarget[0] = m_camera.target[0];
    outTarget[1] = m_camera.target[1];
    outTarget[2] = m_camera.target[2];
    outDistance = m_orbitDist;
    outYawDeg = m_orbitYawDeg;
    outPitchDeg = m_orbitPitchDeg;
}

void ForestWidget::setFovDeg(float fovDeg) {
    m_camera.fovDeg = std::clamp(fovDeg, 20.0f, 100.0f);
    if (isVisible()) update();
}

void ForestWidget::applyPresetCamera(const CameraKeyframe& preset) {
    stopAnimation();
    CameraState cam = m_camera;
    std::copy(std::begin(preset.pos), std::end(preset.pos), std::begin(cam.pos));
    std::copy(std::begin(preset.target), std::end(preset.target), std::begin(cam.target));
    cam.fovDeg = preset.fov_deg;
    setCameraState(cam);
}

void ForestWidget::startOrbitAnimation(const float target[3],
                                       float radius,
                                       float pitchDeg,
                                       float startYawDeg,
                                       float degPerSec,
                                       float fovDeg,
                                       bool loop,
                                       float endYawDeg) {
    m_animOrbitTarget[0] = target[0];
    m_animOrbitTarget[1] = target[1];
    m_animOrbitTarget[2] = target[2];
    m_animOrbitRadius = std::clamp(radius, 2.0f, 60000.0f);
    m_animOrbitPitchDeg = std::clamp(pitchDeg, -85.0f, 85.0f);
    m_animOrbitStartYaw = startYawDeg;
    m_animOrbitEndYaw = endYawDeg;
    if (!loop) {
        const float span = endYawDeg - startYawDeg;
        if (std::fabs(span) < 1e-4f || std::fabs(degPerSec) < 1e-6f) {
            m_animMode = AnimMode::None;
            setOrbitCamera(target, m_animOrbitRadius, endYawDeg, m_animOrbitPitchDeg, fovDeg);
            emit animationFinished();
            return;
        }
        m_animOrbitDegPerSec = std::copysign(std::fabs(degPerSec), span);
    } else {
        m_animOrbitDegPerSec = degPerSec;
    }
    m_animMode = AnimMode::Orbit;
    m_animLoop = loop;
    m_animElapsedSec = 0.0f;
    setOrbitCamera(target, m_animOrbitRadius, startYawDeg, m_animOrbitPitchDeg, fovDeg);
    updateTimerState();
}

void ForestWidget::startSplineAnimation(const std::vector<CameraKeyframe>& keyframes, bool loop) {
    if (keyframes.size() < 2) {
        if (keyframes.size() == 1) applyPresetCamera(keyframes.front());
        return;
    }
    m_animKeyframes = keyframes;
    m_animMode = AnimMode::Spline;
    m_animLoop = loop;
    m_animElapsedSec = 0.0f;
    setCameraState(evaluateCameraSpline(m_animKeyframes, m_animKeyframes.front().time_sec));
    updateTimerState();
}

void ForestWidget::stopAnimation() {
    if (m_animMode != AnimMode::None) {
        m_animMode = AnimMode::None;
        emit animationFinished();
    }
}

bool ForestWidget::isAnimating() const noexcept {
    return m_animMode != AnimMode::None;
}

void ForestWidget::updateAnimation(float dt) {
    m_animElapsedSec += dt;
    if (m_animMode == AnimMode::Orbit) {
        float yaw = m_animOrbitStartYaw + m_animOrbitDegPerSec * m_animElapsedSec;
        if (!m_animLoop) {
            const float span = m_animOrbitEndYaw - m_animOrbitStartYaw;
            const bool done = (span >= 0.0f) ? (yaw >= m_animOrbitEndYaw) : (yaw <= m_animOrbitEndYaw);
            if (done) {
                yaw = m_animOrbitEndYaw;
                setOrbitCamera(m_animOrbitTarget, m_animOrbitRadius, yaw, m_animOrbitPitchDeg);
                stopAnimation();
                return;
            }
        }
        setOrbitCamera(m_animOrbitTarget, m_animOrbitRadius, yaw, m_animOrbitPitchDeg);
    } else if (m_animMode == AnimMode::Spline) {
        if (m_animKeyframes.size() < 2) {
            stopAnimation();
            return;
        }
        const float t0 = m_animKeyframes.front().time_sec;
        const float t1 = m_animKeyframes.back().time_sec;
        const float dur = std::max(t1 - t0, 1e-4f);
        float t = t0 + m_animElapsedSec;
        if (m_animLoop) {
            t = t0 + std::fmod(m_animElapsedSec, dur);
        } else if (t >= t1) {
            setCameraState(evaluateCameraSpline(m_animKeyframes, t1));
            stopAnimation();
            return;
        }
        setCameraState(evaluateCameraSpline(m_animKeyframes, t));
    }
}

bool ForestWidget::acquireGlContext(bool& outUsedOffscreen, std::string* outError) {
    outUsedOffscreen = false;
    if (isValid()) {
        makeCurrent();
        if (QOpenGLContext::currentContext() && m_renderer.isInitialized()) {
            uploadPendingData();
            return true;
        }
        doneCurrent();
    }

    // Fallback offscreen OpenGL 4.5 Core context (used when widget has not yet been shown,
    // or on headless Linux QT_QPA_PLATFORM=offscreen via surfaceless EGL 1.5).
    if (!m_offscreenCtx && !m_eglFallback) {
        QSurfaceFormat fmt = format();
        fmt.setVersion(4, 5);
        fmt.setProfile(QSurfaceFormat::CoreProfile);
        fmt.setDepthBufferSize(24);

        bool qtOk = false;
        auto surf = std::make_unique<QOffscreenSurface>();
        surf->setFormat(fmt);
        surf->create();
        if (surf->isValid()) {
            auto ctx = std::make_unique<QOpenGLContext>();
            ctx->setFormat(fmt);
            if (ctx->create() && ctx->makeCurrent(surf.get())) {
                std::string err;
                if (m_renderer.initialize(&qtGetProcAddress, &err)) {
                    m_offscreenSurface = std::move(surf);
                    m_offscreenCtx = std::move(ctx);
                    qtOk = true;
                } else {
                    ctx->doneCurrent();
                }
            }
        }

        if (!qtOk) {
#if defined(__linux__)
            auto egl = std::make_unique<HeadlessEglState>();
            std::string eglErr;
            if (!egl->init(&eglErr)) {
                if (outError) *outError = eglErr;
                return false;
            }
            std::string rErr;
            if (!m_renderer.initialize(&HeadlessEglState::eglProcBridge, &rErr)) {
                egl->shutdown();
                if (outError) *outError = rErr;
                return false;
            }
            m_eglFallback = std::move(egl);
#else
            if (outError) *outError = "Failed to create offscreen OpenGL 4.5 context";
            return false;
#endif
        }

        m_terrainTexDirty = !m_terrainTexDir.empty();
        m_pakDirty = !m_pakPath.empty();
        m_sceneDirty = (m_pendingScene != nullptr);
        m_overlayDirty = !m_pendingOverlay.rgba.empty();
    } else if (m_offscreenCtx) {
        if (!m_offscreenCtx->makeCurrent(m_offscreenSurface.get())) {
            if (outError) *outError = "Failed to bind offscreen OpenGL context";
            return false;
        }
    } else if (m_eglFallback) {
        if (!m_eglFallback->makeCurrent()) {
            if (outError) *outError = "Failed to bind headless EGL context";
            return false;
        }
    }

    outUsedOffscreen = true;
    uploadPendingData();
    if (!m_renderer.isInitialized()) {
        releaseGlContext(true);
        if (outError) *outError = "Renderer is not initialized";
        return false;
    }
    return true;
}

void ForestWidget::releaseGlContext(bool usedOffscreen) {
    if (usedOffscreen) {
        if (m_offscreenCtx) m_offscreenCtx->doneCurrent();
        else if (m_eglFallback) m_eglFallback->doneCurrent();
    } else {
        doneCurrent();
    }
}

QImage ForestWidget::renderToImage(int reqW,
                                   int reqH,
                                   bool highQuality,
                                   int samples,
                                   std::string* outError) {
    HighQualityStillOptions hq{};
    hq.samples = samples;
    if (highQuality) {
        return renderToImage(reqW, reqH, hq, outError);
    }

    const bool wasActive = m_frameTimer.isActive();
    if (wasActive) m_frameTimer.stop();

    bool usedOffscreen = false;
    if (!acquireGlContext(usedOffscreen, outError)) {
        if (wasActive) m_frameTimer.start(16);
        return {};
    }

    const float dpr = static_cast<float>(devicePixelRatio());
    const int w = (reqW > 0) ? reqW : std::max(64, static_cast<int>(width() * dpr));
    const int h = (reqH > 0) ? reqH : std::max(64, static_cast<int>(height() * dpr));
    const float t = static_cast<float>(m_clock.elapsed() * 0.001);

    std::vector<uint8_t> bottomUp;
    const bool ok = m_renderer.renderSingleFrameRgba(m_camera, w, h, bottomUp, t, outError);
    releaseGlContext(usedOffscreen);

    if (wasActive) m_frameTimer.start(16);
    if (isVisible()) update();
    if (!ok) return {};
    return rgbaBottomUpToQImage(bottomUp, w, h);
}

QImage ForestWidget::renderToImage(int reqW,
                                   int reqH,
                                   const HighQualityStillOptions& hqOpts,
                                   std::string* outError,
                                   std::function<bool(int, int)> progressCb) {
    const bool wasActive = m_frameTimer.isActive();
    if (wasActive) m_frameTimer.stop();

    bool usedOffscreen = false;
    if (!acquireGlContext(usedOffscreen, outError)) {
        if (wasActive) m_frameTimer.start(16);
        return {};
    }

    const float dpr = static_cast<float>(devicePixelRatio());
    const int w = (reqW > 0) ? reqW : std::max(64, static_cast<int>(width() * dpr));
    const int h = (reqH > 0) ? reqH : std::max(64, static_cast<int>(height() * dpr));
    const float t = static_cast<float>(m_clock.elapsed() * 0.001);

    std::vector<uint8_t> topDown;
    const bool ok = m_renderer.renderHighQualityStill(m_camera, w, h, hqOpts, topDown, t, outError, std::move(progressCb));
    releaseGlContext(usedOffscreen);

    if (wasActive) m_frameTimer.start(16);
    if (isVisible()) update();
    if (!ok) return {};
    QImage img(topDown.data(), w, h, w * 4, QImage::Format_RGBA8888);
    return img.copy();
}

bool ForestWidget::saveViewportScreenshot(const std::string& pngPath, int w, int h, std::string* outError) {
    // Render cleanly into the dedicated offscreen capture FBO instead of grabFramebuffer(),
    // avoiding re-entrant paintGL()/frameRendered() while QOpenGLWidget's backing FBO is locked.
    QImage img = renderToImage(w, h, false, 1, outError);
    if (img.isNull()) {
        if (outError && outError->empty()) *outError = "Failed to capture 3D viewport image";
        return false;
    }
    const QFileInfo fi(QString::fromStdString(pngPath));
    if (!fi.dir().exists()) fi.dir().mkpath(QStringLiteral("."));
    if (!img.save(fi.filePath(), "PNG")) {
        if (outError) *outError = "Failed to save PNG to " + pngPath;
        return false;
    }
    return true;
}

bool ForestWidget::renderAndSaveHighQualityStill(const std::string& pngPath,
                                                 int samples,
                                                 std::string* outError,
                                                 std::function<bool(int, int)> progressCb) {
    HighQualityStillOptions opts{};
    opts.samples = samples;
    return renderAndSaveHighQualityStill(pngPath, 0, 0, opts, outError, std::move(progressCb));
}

bool ForestWidget::renderAndSaveHighQualityStill(const std::string& pngPath,
                                                 int width,
                                                 int height,
                                                 const HighQualityStillOptions& opts,
                                                 std::string* outError,
                                                 std::function<bool(int, int)> progressCb) {
    const QImage img = renderToImage(width, height, opts, outError, std::move(progressCb));
    if (img.isNull()) return false;
    const QFileInfo fi(QString::fromStdString(pngPath));
    if (!fi.dir().exists()) fi.dir().mkpath(QStringLiteral("."));
    if (!img.save(fi.filePath(), "PNG")) {
        if (outError) *outError = "Failed to save HQ PNG to " + pngPath;
        return false;
    }
    return true;
}

bool ForestWidget::exportOrbitAnimation(const float target[3],
                                        float radius,
                                        float pitchDeg,
                                        float startYawDeg,
                                        float endYawDeg,
                                        float fovDeg,
                                        int reqW,
                                        int reqH,
                                        int frames,
                                        int fps,
                                        const std::string& outputPath,
                                        std::string* outError,
                                        std::function<bool(int, int)> progressCb) {
    if (frames <= 0 || fps <= 0 || outputPath.empty()) {
        if (outError) *outError = "Invalid orbit export parameters";
        return false;
    }
    const bool wasActive = m_frameTimer.isActive();
    if (wasActive) m_frameTimer.stop();

    bool usedOffscreen = false;
    if (!acquireGlContext(usedOffscreen, outError)) {
        if (wasActive) m_frameTimer.start(16);
        return false;
    }

    const float dpr = static_cast<float>(devicePixelRatio());
    int w = (reqW > 0) ? reqW : std::max(64, static_cast<int>(width() * dpr));
    int h = (reqH > 0) ? reqH : std::max(64, static_cast<int>(height() * dpr));
    const bool pngMode = isPngSequencePath(outputPath);
    if (!pngMode) {
        w = std::max(2, w & ~1);
        h = std::max(2, h & ~1);
    }

    const QFileInfo fi(QString::fromStdString(outputPath));
    if (!fi.dir().exists()) fi.dir().mkpath(QStringLiteral("."));

    VideoRecorder rec;
    if (!pngMode) {
        if (!rec.start(outputPath, w, h, fps, 18, outError)) {
            releaseGlContext(usedOffscreen);
            if (wasActive) m_frameTimer.start(16);
            return false;
        }
    }

    const CameraState savedCam = m_camera;
    std::vector<uint8_t> buf;
    bool ok = true;
    bool ctxHeld = true;
    const float denom = static_cast<float>(std::max(frames - 1, 1));
    for (int i = 0; i < frames; ++i) {
        if (!ctxHeld) {
            if (!acquireGlContext(usedOffscreen, outError)) {
                ok = false;
                break;
            }
            ctxHeld = true;
        }
        const float u = (frames == 1) ? 0.0f : static_cast<float>(i) / denom;
        const float yaw = startYawDeg + (endYawDeg - startYawDeg) * u;
        const CameraState cam = makeOrbitCameraState(target, radius, yaw, pitchDeg, fovDeg, savedCam);
        const float tSec = static_cast<float>(i) / static_cast<float>(fps);
        if (!m_renderer.renderSingleFrameRgba(cam, w, h, buf, tSec, outError)) {
            ok = false;
            break;
        }
        if (pngMode) {
            const std::string fp = formatFramePngPath(outputPath, i + 1, frames);
            const QImage img = rgbaBottomUpToQImage(buf, w, h);
            if (!img.save(QString::fromStdString(fp), "PNG")) {
                if (outError) *outError = "Failed to save frame PNG: " + fp;
                ok = false;
                break;
            }
        } else {
            if (!rec.writeFrame(buf.data(), w, h)) {
                if (outError) *outError = "Failed writing video frame to ffmpeg";
                ok = false;
                break;
            }
        }
        if (progressCb) {
            releaseGlContext(usedOffscreen);
            ctxHeld = false;
            if (!progressCb(i + 1, frames)) {
                if (outError) *outError = "Export cancelled";
                ok = false;
                break;
            }
        }
    }

    if (!pngMode) {
        const bool finOk = rec.finish();
        if (ok && !finOk) {
            if (outError) *outError = "ffmpeg exited with non-zero status";
            ok = false;
        }
    }

    if (ctxHeld) releaseGlContext(usedOffscreen);
    if (wasActive) updateTimerState();
    if (isVisible()) update();
    return ok;
}

bool ForestWidget::exportSplineAnimation(const std::vector<CameraKeyframe>& keyframes,
                                         int reqW,
                                         int reqH,
                                         int frames,
                                         int fps,
                                         const std::string& outputPath,
                                         std::string* outError,
                                         std::function<bool(int, int)> progressCb) {
    if (keyframes.empty() || frames <= 0 || fps <= 0 || outputPath.empty()) {
        if (outError) *outError = "Invalid spline export parameters";
        return false;
    }
    const bool wasActive = m_frameTimer.isActive();
    if (wasActive) m_frameTimer.stop();

    bool usedOffscreen = false;
    if (!acquireGlContext(usedOffscreen, outError)) {
        if (wasActive) m_frameTimer.start(16);
        return false;
    }

    const float dpr = static_cast<float>(devicePixelRatio());
    int w = (reqW > 0) ? reqW : std::max(64, static_cast<int>(width() * dpr));
    int h = (reqH > 0) ? reqH : std::max(64, static_cast<int>(height() * dpr));
    const bool pngMode = isPngSequencePath(outputPath);
    if (!pngMode) {
        w = std::max(2, w & ~1);
        h = std::max(2, h & ~1);
    }

    const QFileInfo fi(QString::fromStdString(outputPath));
    if (!fi.dir().exists()) fi.dir().mkpath(QStringLiteral("."));

    VideoRecorder rec;
    if (!pngMode) {
        if (!rec.start(outputPath, w, h, fps, 18, outError)) {
            releaseGlContext(usedOffscreen);
            if (wasActive) m_frameTimer.start(16);
            return false;
        }
    }

    const float t0 = keyframes.front().time_sec;
    const float t1 = keyframes.back().time_sec;
    const float denom = static_cast<float>(std::max(frames - 1, 1));
    std::vector<uint8_t> buf;
    bool ok = true;
    bool ctxHeld = true;
    for (int i = 0; i < frames; ++i) {
        if (!ctxHeld) {
            if (!acquireGlContext(usedOffscreen, outError)) {
                ok = false;
                break;
            }
            ctxHeld = true;
        }
        const float u = (frames == 1) ? 0.0f : static_cast<float>(i) / denom;
        const float tKey = t0 + (t1 - t0) * u;
        const CameraState cam = evaluateCameraSpline(keyframes, tKey);
        const float tSec = static_cast<float>(i) / static_cast<float>(fps);
        if (!m_renderer.renderSingleFrameRgba(cam, w, h, buf, tSec, outError)) {
            ok = false;
            break;
        }
        if (pngMode) {
            const std::string fp = formatFramePngPath(outputPath, i + 1, frames);
            const QImage img = rgbaBottomUpToQImage(buf, w, h);
            if (!img.save(QString::fromStdString(fp), "PNG")) {
                if (outError) *outError = "Failed to save frame PNG: " + fp;
                ok = false;
                break;
            }
        } else {
            if (!rec.writeFrame(buf.data(), w, h)) {
                if (outError) *outError = "Failed writing video frame to ffmpeg";
                ok = false;
                break;
            }
        }
        if (progressCb) {
            releaseGlContext(usedOffscreen);
            ctxHeld = false;
            if (!progressCb(i + 1, frames)) {
                if (outError) *outError = "Export cancelled";
                ok = false;
                break;
            }
        }
    }

    if (!pngMode) {
        const bool finOk = rec.finish();
        if (ok && !finOk) {
            if (outError) *outError = "ffmpeg exited with non-zero status";
            ok = false;
        }
    }

    if (ctxHeld) releaseGlContext(usedOffscreen);
    if (wasActive) updateTimerState();
    if (isVisible()) update();
    return ok;
}

bool ForestWidget::startVideoRecording(const std::string& outputPath, int fps, std::string* outError) {
    const int w = std::max(2, static_cast<int>(width() * devicePixelRatio()) & ~1);
    const int h = std::max(2, static_cast<int>(height() * devicePixelRatio()) & ~1);
    return m_recorder.start(outputPath, w, h, fps, 18, outError);
}

void ForestWidget::stopVideoRecording() {
    if (m_recorder.isRecording()) m_recorder.finish();
}

bool ForestWidget::isRecording() const noexcept {
    return m_recorder.isRecording();
}

bool ForestWidget::startOffscreenVideo(const std::string& outputPath,
                                       int width,
                                       int height,
                                       int fps,
                                       std::string* outError) {
    const int w = std::max(2, (width > 0 ? width : 1280) & ~1);
    const int h = std::max(2, (height > 0 ? height : 720) & ~1);
    const QFileInfo fi(QString::fromStdString(outputPath));
    if (!fi.dir().exists()) fi.dir().mkpath(QStringLiteral("."));
    if (!m_offscreenRecorder.start(outputPath, w, h, fps, 18, outError)) {
        return false;
    }
    m_offscreenRecW = w;
    m_offscreenRecH = h;
    return true;
}

bool ForestWidget::captureOffscreenVideoFrame(std::string* outError) {
    if (!m_offscreenRecorder.isRecording()) {
        if (outError) *outError = "Offscreen video recorder is not active";
        return false;
    }
    bool usedOffscreen = false;
    if (!acquireGlContext(usedOffscreen, outError)) return false;

    const float t = static_cast<float>(m_offscreenRecorder.framesWritten()) / 30.0f;
    std::vector<uint8_t> buf;
    const bool ok = m_renderer.renderSingleFrameRgba(m_camera, m_offscreenRecW, m_offscreenRecH, buf, t, outError);
    releaseGlContext(usedOffscreen);
    if (!ok) return false;
    if (!m_offscreenRecorder.writeFrame(buf.data(), m_offscreenRecW, m_offscreenRecH)) {
        if (outError) *outError = "Failed writing video frame to ffmpeg";
        return false;
    }
    return true;
}

bool ForestWidget::stopOffscreenVideo() {
    m_offscreenRecW = 0;
    m_offscreenRecH = 0;
    return m_offscreenRecorder.finish();
}

bool ForestWidget::isOffscreenRecording() const noexcept {
    return m_offscreenRecorder.isRecording();
}

void ForestWidget::initializeGL() {
    // If an offscreen fallback context previously initialized m_renderer, tear it down cleanly first
    const bool hadOffscreen = (m_offscreenCtx != nullptr || m_eglFallback != nullptr);
    if (hadOffscreen) {
        destroyOffscreenContext();
        // Restore QOpenGLWidget's own context as current
        makeCurrent();
        m_pakDirty = !m_pakPath.empty();
        m_sceneDirty = (m_pendingScene != nullptr);
        m_keepSettingsOnUpload = true;
        m_overlayDirty = !m_pendingOverlay.rgba.empty();
    }
    m_terrainTexDirty = !m_terrainTexDir.empty();

    std::string err;
    if (!m_renderer.initialize(&qtGetProcAddress, &err)) {
        emit rendererError(QString::fromStdString(err));
        return;
    }
    uploadPendingData();
    updateTimerState();
}

void ForestWidget::resizeGL(int, int) {
    update();
}

void ForestWidget::uploadPendingData() {
    if (!m_renderer.isInitialized()) return;
    std::string err;
    if (m_terrainTexDirty) {
        m_renderer.setTerrainTextureDir(m_terrainTexDir);
        m_terrainTexDirty = false;
    }
    if (m_pakDirty && !m_pakPath.empty()) {
        const bool ok = m_renderer.loadAssetPack(m_pakPath, &err);
        m_pakDirty = false;
        emit assetPackLoaded(ok, QString::fromStdString(err));
        if (!ok) {
            emit rendererError(QString::fromStdString(err));
        }
    }
    if (m_sceneDirty && m_pendingScene) {
        err.clear();
        if (!m_renderer.loadScene(*m_pendingScene, &err, !m_keepSettingsOnUpload)) {
            emit rendererError(QString::fromStdString(err));
        }
        m_sceneDirty = false;
        m_keepSettingsOnUpload = false;
    }
    if (m_overlayDirty) {
        if (m_pendingOverlay.width > 0 && m_pendingOverlay.height > 0 && !m_pendingOverlay.rgba.empty() && m_pendingOverlay.opacity > 0.0f) {
            m_renderer.setOverlay(m_pendingOverlay);
        } else {
            m_renderer.clearOverlay();
        }
        m_overlayDirty = false;
    }
}

void ForestWidget::paintGL() {
    uploadPendingData();
    if (!m_renderer.isInitialized()) return;

    const float dpr = static_cast<float>(devicePixelRatio());
    const int w = std::max(1, static_cast<int>(width() * dpr));
    const int h = std::max(1, static_cast<int>(height() * dpr));
    const float t = static_cast<float>(m_clock.elapsed() * 0.001);

    m_renderer.renderFrame(m_camera, w, h, t, defaultFramebufferObject(), false);

    if (m_recorder.isRecording()) {
        const int rw = w & ~1;
        const int rh = h & ~1;
        m_readbackBuf.resize(static_cast<size_t>(rw) * rh * 4u);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, m_readbackBuf.data());
        m_recorder.writeFrame(m_readbackBuf.data(), rw, rh);
    }
    emit frameRendered(m_renderer.lastStats());
}

void ForestWidget::syncOrbitFromCamera() {
    const glm::vec3 p(m_camera.pos[0], m_camera.pos[1], m_camera.pos[2]);
    const glm::vec3 t(m_camera.target[0], m_camera.target[1], m_camera.target[2]);
    const glm::vec3 d = p - t;
    const float len = glm::length(d);
    m_orbitDist = std::max(len, 2.0f);
    if (len > 1e-4f) {
        m_orbitPitchDeg = glm::degrees(std::asin(std::clamp(d.y / len, -0.99f, 0.99f)));
        m_orbitYawDeg = glm::degrees(std::atan2(d.x, d.z));

        const glm::vec3 fwd = (t - p) / len;
        m_flyPitchDeg = glm::degrees(std::asin(std::clamp(fwd.y, -0.99f, 0.99f)));
        m_flyYawDeg = glm::degrees(std::atan2(fwd.x, fwd.z));
    }
}

void ForestWidget::updateCameraFromOrbit() {
    const float yaw = glm::radians(m_orbitYawDeg);
    const float pitch = glm::radians(std::clamp(m_orbitPitchDeg, -85.0f, 85.0f));
    const float cp = std::cos(pitch);
    const glm::vec3 offset(cp * std::sin(yaw) * m_orbitDist,
                           std::sin(pitch) * m_orbitDist,
                           cp * std::cos(yaw) * m_orbitDist);
    m_camera.pos[0] = m_camera.target[0] + offset.x;
    m_camera.pos[1] = m_camera.target[1] + offset.y;
    m_camera.pos[2] = m_camera.target[2] + offset.z;
}

void ForestWidget::setCameraMode(CameraMode mode) {
    if (m_camMode == mode) return;
    m_camMode = mode;
    emit cameraModeChanged(mode);
}

void ForestWidget::clampCameraAboveTerrain(float minClearanceM) {
    const TerrainData& terrain = m_renderer.terrain();
    if (!terrain.isValid()) return;
    const float sx = std::clamp(m_camera.pos[0], 0.0f, terrain.worldWidth());
    const float sz = std::clamp(m_camera.pos[2], 0.0f, terrain.worldDepth());
    const float groundY = terrain.sampleHeight(sx, sz);
    const float minY = groundY + minClearanceM;
    if (m_camera.pos[1] < minY) {
        const float dy = minY - m_camera.pos[1];
        m_camera.pos[1] = minY;
        if (m_camMode == CameraMode::Orbit) {
            m_camera.target[1] += dy;
        }
    }
}

bool ForestWidget::raycastTerrainAtPixel(const QPointF& widgetPos, float& outX, float& outY, float& outZ) const {
    const TerrainData& terrain = m_renderer.terrain();
    if (!terrain.isValid() || width() <= 0 || height() <= 0) return false;

    const float ww = terrain.worldWidth();
    const float wd = terrain.worldDepth();
    const float effFar = std::max(m_camera.farPlane, std::max(std::hypot(ww, wd) * 3.0f, 80000.0f));

    const float aspect = static_cast<float>(width()) / static_cast<float>(std::max(1, height()));
    const glm::vec3 camPos(m_camera.pos[0], m_camera.pos[1], m_camera.pos[2]);
    const glm::vec3 camTgt(m_camera.target[0], m_camera.target[1], m_camera.target[2]);
    const glm::vec3 camUp(m_camera.up[0], m_camera.up[1], m_camera.up[2]);
    const glm::mat4 view = glm::lookAt(camPos, camTgt, camUp);
    const glm::mat4 proj = glm::perspective(glm::radians(m_camera.fovDeg), aspect,
                                            m_camera.nearPlane, effFar);
    const glm::mat4 invVP = glm::inverse(proj * view);

    const float ndcX = static_cast<float>((2.0 * widgetPos.x()) / width() - 1.0);
    const float ndcY = static_cast<float>(1.0 - (2.0 * widgetPos.y()) / height());
    const glm::vec4 pNearH = invVP * glm::vec4(ndcX, ndcY, -1.0f, 1.0f);
    const glm::vec4 pFarH  = invVP * glm::vec4(ndcX, ndcY,  1.0f, 1.0f);
    if (std::fabs(pNearH.w) < 1e-6f || std::fabs(pFarH.w) < 1e-6f) return false;
    const glm::vec3 pNear = glm::vec3(pNearH) / pNearH.w;
    const glm::vec3 pFar  = glm::vec3(pFarH) / pFarH.w;
    const glm::vec3 rayDir = glm::normalize(pFar - pNear);

    const glm::vec3 bMin(0.0f, terrain.minElev - 5.0f, 0.0f);
    const glm::vec3 bMax(ww,   terrain.maxElev + 5.0f, wd);

    float tEnter = m_camera.nearPlane;
    float tExit  = effFar;
    for (int axis = 0; axis < 3; ++axis) {
        if (std::fabs(rayDir[axis]) < 1e-6f) {
            if (camPos[axis] < bMin[axis] || camPos[axis] > bMax[axis]) return false;
        } else {
            const float invD = 1.0f / rayDir[axis];
            float t0 = (bMin[axis] - camPos[axis]) * invD;
            float t1 = (bMax[axis] - camPos[axis]) * invD;
            if (t0 > t1) std::swap(t0, t1);
            tEnter = std::max(tEnter, t0);
            tExit  = std::min(tExit, t1);
            if (tEnter > tExit) return false;
        }
    }

    const float baseStep = std::max(0.75f, (tExit - tEnter) / 2000.0f);
    float prevT = tEnter;
    bool hit = false;
    float loT = tEnter;
    float hiT = tExit;
    for (float t = tEnter; t <= tExit; ) {
        const glm::vec3 p = camPos + rayDir * t;
        if (p.x >= 0.0f && p.x <= ww && p.z >= 0.0f && p.z <= wd) {
            const float h = terrain.sampleHeight(p.x, p.z);
            if (p.y <= h) {
                loT = prevT;
                hiT = t;
                hit = true;
                break;
            }
        }
        prevT = t;
        t += std::max(baseStep, t * 0.0025f);
    }
    if (!hit) return false;

    for (int iter = 0; iter < 10; ++iter) {
        const float midT = 0.5f * (loT + hiT);
        const glm::vec3 p = camPos + rayDir * midT;
        const float h = terrain.sampleHeight(std::clamp(p.x, 0.0f, ww), std::clamp(p.z, 0.0f, wd));
        if (p.y <= h) hiT = midT;
        else loT = midT;
    }
    const glm::vec3 hitP = camPos + rayDir * hiT;
    outX = std::clamp(hitP.x, 0.0f, ww);
    outZ = std::clamp(hitP.z, 0.0f, wd);
    outY = terrain.sampleHeight(outX, outZ);
    return true;
}

void ForestWidget::stepIntoForestAt(float wx, float wz, float eyeHeightM) {
    if (m_animMode != AnimMode::None) {
        stopAnimation();
    }
    if (!m_hasPreStepInState) {
        m_preStepInCamera = m_camera;
        m_preStepInMode = m_camMode;
        m_preStepInMoveSpeed = m_moveSpeed;
        m_hasPreStepInState = true;
        emit stepInStateChanged(true);
    }
    const TerrainData& terrain = m_renderer.terrain();
    float px = wx;
    float pz = wz;
    float groundY = 0.0f;
    if (terrain.isValid()) {
        px = std::clamp(px, 0.0f, terrain.worldWidth());
        pz = std::clamp(pz, 0.0f, terrain.worldDepth());
        groundY = terrain.sampleHeight(px, pz);
    }

    // Preserve horizontal look direction from current camera view
    const float dx = m_camera.target[0] - m_camera.pos[0];
    const float dz = m_camera.target[2] - m_camera.pos[2];
    const float horizLen = std::hypot(dx, dz);
    if (horizLen > 1e-3f) {
        m_flyYawDeg = glm::degrees(std::atan2(dx, dz));
    }
    m_flyPitchDeg = 0.0f;
    const float yaw = glm::radians(m_flyYawDeg);
    const glm::vec3 horizFwd(std::sin(yaw), 0.0f, std::cos(yaw));

    m_camera.pos[0] = px;
    m_camera.pos[1] = groundY + std::max(1.0f, eyeHeightM);
    m_camera.pos[2] = pz;
    m_camera.target[0] = px + horizFwd.x * 50.0f;
    m_camera.target[1] = m_camera.pos[1];
    m_camera.target[2] = pz + horizFwd.z * 50.0f;
    m_moveSpeed = 12.0f;
    setCameraMode(CameraMode::Flyover);
    syncOrbitFromCamera();
    setFocus();
    update();
}

bool ForestWidget::stepOutOfForest() {
    if (!m_hasPreStepInState) return false;
    if (m_animMode != AnimMode::None) {
        stopAnimation();
    }
    m_camera = m_preStepInCamera;
    m_moveSpeed = m_preStepInMoveSpeed;
    setCameraMode(m_preStepInMode);
    clampCameraAboveTerrain(1.6f);
    syncOrbitFromCamera();
    m_hasPreStepInState = false;
    emit stepInStateChanged(false);
    setFocus();
    update();
    return true;
}

void ForestWidget::clearStepInHistory() {
    if (!m_hasPreStepInState) return;
    m_hasPreStepInState = false;
    emit stepInStateChanged(false);
}

void ForestWidget::updateKeyboardCamera(float dt) {
    const float boost = m_keysDown.contains(Qt::Key_Shift) ? 4.0f : 1.0f;
    const bool goUp = m_keysDown.contains(Qt::Key_PageUp) || m_keysDown.contains(Qt::Key_E);
    const bool goDown = m_keysDown.contains(Qt::Key_PageDown) || m_keysDown.contains(Qt::Key_Q);

    if (m_camMode == CameraMode::Orbit) {
        const float elevSpeed = std::max(20.0f, m_orbitDist * 0.45f) * boost;
        float dy = 0.0f;
        if (goUp) dy += elevSpeed * dt;
        if (goDown) dy -= elevSpeed * dt;
        if (dy != 0.0f) {
            m_camera.pos[1] += dy;
            m_camera.target[1] += dy;
            clampCameraAboveTerrain(1.6f);
        }
        return;
    }

    const TerrainData& terrain = m_renderer.terrain();
    const bool hasTerrain = terrain.isValid();
    bool wasNearGround = false;
    if (hasTerrain) {
        const float prevSx = std::clamp(m_camera.pos[0], 0.0f, terrain.worldWidth());
        const float prevSz = std::clamp(m_camera.pos[2], 0.0f, terrain.worldDepth());
        wasNearGround = (m_camera.pos[1] - terrain.sampleHeight(prevSx, prevSz)) <= 2.6f;
    }

    const float yaw = glm::radians(m_flyYawDeg);
    const float pitch = glm::radians(m_flyPitchDeg);
    const glm::vec3 fwd = glm::normalize(glm::vec3(std::cos(pitch) * std::sin(yaw),
                                                   std::sin(pitch),
                                                   std::cos(pitch) * std::cos(yaw)));
    const glm::vec3 right = glm::normalize(glm::cross(fwd, glm::vec3(0, 1, 0)));
    const float speed = m_moveSpeed * boost;

    const bool moveFwd   = m_keysDown.contains(Qt::Key_W) || m_keysDown.contains(Qt::Key_Up);
    const bool moveBack  = m_keysDown.contains(Qt::Key_S) || m_keysDown.contains(Qt::Key_Down);
    const bool moveRight = m_keysDown.contains(Qt::Key_D) || m_keysDown.contains(Qt::Key_Right);
    const bool moveLeft  = m_keysDown.contains(Qt::Key_A) || m_keysDown.contains(Qt::Key_Left);

    glm::vec3 pos(m_camera.pos[0], m_camera.pos[1], m_camera.pos[2]);
    if (moveFwd)   pos += fwd * (speed * dt);
    if (moveBack)  pos -= fwd * (speed * dt);
    if (moveRight) pos += right * (speed * dt);
    if (moveLeft)  pos -= right * (speed * dt);
    if (goUp)      pos.y += speed * dt;
    if (goDown)    pos.y -= speed * dt;

    if (hasTerrain) {
        const float newSx = std::clamp(pos.x, 0.0f, terrain.worldWidth());
        const float newSz = std::clamp(pos.z, 0.0f, terrain.worldDepth());
        const float newGroundY = terrain.sampleHeight(newSx, newSz);
        if (wasNearGround && !goUp && !goDown && std::fabs(m_flyPitchDeg) < 25.0f) {
            pos.y = newGroundY + 1.85f;
        } else {
            pos.y = std::max(pos.y, newGroundY + 1.65f);
        }
    }

    m_camera.pos[0] = pos.x; m_camera.pos[1] = pos.y; m_camera.pos[2] = pos.z;
    const glm::vec3 tgt = pos + fwd * 50.0f;
    m_camera.target[0] = tgt.x; m_camera.target[1] = tgt.y; m_camera.target[2] = tgt.z;
    const glm::vec3 d = pos - tgt;
    const float len = glm::length(d);
    if (len > 1e-4f) {
        m_orbitDist = std::max(len, 2.0f);
        m_orbitPitchDeg = glm::degrees(std::asin(std::clamp(d.y / len, -0.99f, 0.99f)));
        m_orbitYawDeg = glm::degrees(std::atan2(d.x, d.z));
    }
}

void ForestWidget::mousePressEvent(QMouseEvent* event) {
    if (m_animMode != AnimMode::None) {
        stopAnimation();
    }
    m_lastMousePos = event->pos();
    if (event->button() == Qt::LeftButton) {
        m_pressPos = event->pos();
        m_leftClickCandidate = true;
    } else {
        m_leftClickCandidate = false;
    }
    m_mouseButtons = event->buttons();
}

void ForestWidget::mouseMoveEvent(QMouseEvent* event) {
    if (m_leftClickCandidate && (event->pos() - m_pressPos).manhattanLength() > 5) {
        m_leftClickCandidate = false;
    }
    if (m_mouseButtons == Qt::NoButton) return;
    const QPoint delta = event->pos() - m_lastMousePos;
    m_lastMousePos = event->pos();

    if (m_camMode == CameraMode::Orbit) {
        if (m_mouseButtons & Qt::LeftButton) {
            m_orbitYawDeg -= delta.x() * 0.35f;
            m_orbitPitchDeg = std::clamp(m_orbitPitchDeg + delta.y() * 0.35f, -15.0f, 85.0f);
            updateCameraFromOrbit();
            clampCameraAboveTerrain(1.6f);
        } else if (m_mouseButtons & Qt::RightButton) {
            const float panScale = m_orbitDist * 0.0018f;
            const glm::vec3 fwdRaw(m_camera.target[0] - m_camera.pos[0], 0.0f, m_camera.target[2] - m_camera.pos[2]);
            const float fwdLen = glm::length(fwdRaw);
            const glm::vec3 fwd = (fwdLen > 1e-5f)
                                      ? (fwdRaw / fwdLen)
                                      : glm::vec3(-std::sin(glm::radians(m_orbitYawDeg)), 0.0f, -std::cos(glm::radians(m_orbitYawDeg)));
            const glm::vec3 right = glm::normalize(glm::cross(fwd, glm::vec3(0, 1, 0)));
            m_camera.target[0] -= right.x * delta.x() * panScale;
            m_camera.target[2] -= right.z * delta.x() * panScale;
            m_camera.target[0] += fwd.x * delta.y() * panScale;
            m_camera.target[2] += fwd.z * delta.y() * panScale;
            const TerrainData& terrain = m_renderer.terrain();
            if (terrain.isValid()) {
                const float tGround = terrain.sampleHeight(
                    std::clamp(m_camera.target[0], 0.0f, terrain.worldWidth()),
                    std::clamp(m_camera.target[2], 0.0f, terrain.worldDepth()));
                if (m_camera.target[1] < tGround) {
                    m_camera.target[1] = tGround;
                }
            }
            updateCameraFromOrbit();
            clampCameraAboveTerrain(1.6f);
        }
    } else if (m_mouseButtons & Qt::LeftButton) {
        m_flyYawDeg -= delta.x() * 0.25f;
        m_flyPitchDeg = std::clamp(m_flyPitchDeg - delta.y() * 0.25f, -85.0f, 85.0f);
        updateKeyboardCamera(0.0f);
    }
    update();
}

void ForestWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && m_leftClickCandidate) {
        m_leftClickCandidate = false;
        float hx = 0.0f, hy = 0.0f, hz = 0.0f;
        if (raycastTerrainAtPixel(event->position(), hx, hy, hz)) {
            const float dx = hx - m_camera.pos[0];
            const float dy = hy - m_camera.pos[1];
            const float dz = hz - m_camera.pos[2];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            emit terrainClicked(hx, hy, hz, dist);
        }
    }
    m_mouseButtons = event->buttons();
}

void ForestWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    m_leftClickCandidate = false;
    if (event->button() == Qt::LeftButton) {
        float hx = 0.0f, hy = 0.0f, hz = 0.0f;
        if (raycastTerrainAtPixel(event->position(), hx, hy, hz)) {
            stepIntoForestAt(hx, hz, 1.85f);
            event->accept();
            return;
        }
    }
    QOpenGLWidget::mouseDoubleClickEvent(event);
}

void ForestWidget::wheelEvent(QWheelEvent* event) {
    if (m_animMode != AnimMode::None) {
        stopAnimation();
    }
    const float steps = event->angleDelta().y() / 120.0f;
    if (m_camMode == CameraMode::Orbit) {
        m_orbitDist = std::clamp(m_orbitDist * std::pow(0.86f, steps), 4.0f, 45000.0f);
        updateCameraFromOrbit();
        clampCameraAboveTerrain(1.6f);
    } else {
        m_moveSpeed = std::clamp(m_moveSpeed * std::pow(1.2f, steps), 5.0f, 800.0f);
    }
    update();
}

void ForestWidget::keyPressEvent(QKeyEvent* event) {
    const int k = event->key();
    if (k == Qt::Key_Backspace && m_hasPreStepInState) {
        stepOutOfForest();
        event->accept();
        return;
    }
    const bool isNav = (k == Qt::Key_W || k == Qt::Key_A || k == Qt::Key_S || k == Qt::Key_D ||
                        k == Qt::Key_Up || k == Qt::Key_Down || k == Qt::Key_Left || k == Qt::Key_Right ||
                        k == Qt::Key_Q || k == Qt::Key_E || k == Qt::Key_PageUp || k == Qt::Key_PageDown);
    if (isNav && m_animMode != AnimMode::None) {
        stopAnimation();
    }
    if (!event->isAutoRepeat()) m_keysDown.insert(k);
    if (isNav) event->accept();
    else QOpenGLWidget::keyPressEvent(event);
}

void ForestWidget::keyReleaseEvent(QKeyEvent* event) {
    if (!event->isAutoRepeat()) m_keysDown.remove(event->key());
    QOpenGLWidget::keyReleaseEvent(event);
}

}  // namespace forest3d
