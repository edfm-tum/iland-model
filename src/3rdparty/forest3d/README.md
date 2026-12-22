# libforest3d (vendored for iLand GUI)

This directory contains the vendored runtime subset of `libforest3d` synced from the standalone `forest3d` repository (commit `3c846c3`).

## Included Files
- `forest3d.pri` — `qmake6` build integration (included only by `src/iland/iland.pro`; headless `src/ilandc` stays free of OpenGL/QtGui/QtWidgets/`libzstd` dependencies).
- `include/forest3d/` — public headers (`ForestRenderer.h`, `ForestWidget.h`, `PakFormat.h`, `PakLoader.h`, `SceneData.h`, `Types.h`, `VideoRecorder.h`).
- `src/` — renderer, Qt6 OpenGL widget, GLSL shaders, PAK/scene loaders, and `ffmpeg` video recorder (`ForestRenderer.cpp`, `ForestWidget.cpp`, `GlLoader.{h,cpp}`, `PakLoader.cpp`, `SceneLoaders.cpp`, `Shaders.h`, `VideoRecorder.cpp`).

## Asset Pack (`trees.pak`)
The baked tree asset pack (`trees.pak`, ~181 MB) is **not** stored in Git. Download it from the `forest3d` GitHub Releases page and configure it in iLand via **View → 3D Setup...** (or `ILAND_FOREST3D_PAK`).

Current verified `trees.pak` SHA-256:
```
540e4f47f91507e37c7cc2c035d32ac3c3ed7df1f3e9b39bbd3dc8208509476c
```

## Updating from `forest3d`
From the `forest3d` repo root:
```bash
cp forest3d.pri /path/to/iland-model/src/3rdparty/forest3d/
cp include/forest3d/*.h /path/to/iland-model/src/3rdparty/forest3d/include/forest3d/
cp src/*.h src/*.cpp /path/to/iland-model/src/3rdparty/forest3d/src/
```
You can also temporarily build iLand against an external checkout with:
```bash
qmake6 ../../iland.pro FOREST3D_DIR=/path/to/forest3d
```
or disable 3D View with `CONFIG+=no_forest3d`.
