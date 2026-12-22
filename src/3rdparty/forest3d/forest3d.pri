# ------------------------------------------------------------------------------
# forest3d.pri — qmake6 include file for embedding libforest3d into iLand GUI
# ------------------------------------------------------------------------------
# Include ONLY from src/iland/iland.pro (keep headless src/ilandc untouched):
#     include($$PWD/../3rdparty/forest3d/forest3d.pri)
# ------------------------------------------------------------------------------

CONFIG += c++17
QT += core gui widgets opengl openglwidgets

FOREST3D_ROOT = $$PWD

INCLUDEPATH += \
    $$FOREST3D_ROOT/include \
    $$FOREST3D_ROOT/src

HEADERS += \
    $$FOREST3D_ROOT/include/forest3d/Types.h \
    $$FOREST3D_ROOT/include/forest3d/PakFormat.h \
    $$FOREST3D_ROOT/include/forest3d/PakLoader.h \
    $$FOREST3D_ROOT/include/forest3d/SceneData.h \
    $$FOREST3D_ROOT/include/forest3d/ForestRenderer.h \
    $$FOREST3D_ROOT/include/forest3d/ForestWidget.h \
    $$FOREST3D_ROOT/include/forest3d/VideoRecorder.h \
    $$FOREST3D_ROOT/src/GlLoader.h \
    $$FOREST3D_ROOT/src/Shaders.h

SOURCES += \
    $$FOREST3D_ROOT/src/GlLoader.cpp \
    $$FOREST3D_ROOT/src/PakLoader.cpp \
    $$FOREST3D_ROOT/src/SceneLoaders.cpp \
    $$FOREST3D_ROOT/src/ForestRenderer.cpp \
    $$FOREST3D_ROOT/src/ForestWidget.cpp \
    $$FOREST3D_ROOT/src/VideoRecorder.cpp

unix {
    LIBS += -lzstd -lGL
}

win32 {
    DEFINES += NOMINMAX WIN32_LEAN_AND_MEAN
    # Adjust ZSTD_DIR if zstd is installed outside default library paths
    exists($$FOREST3D_ROOT/3rdparty/zstd/include) {
        INCLUDEPATH += $$FOREST3D_ROOT/3rdparty/zstd/include
        LIBS += -L$$FOREST3D_ROOT/3rdparty/zstd/lib
    }
    LIBS += -lzstd -lopengl32
}
