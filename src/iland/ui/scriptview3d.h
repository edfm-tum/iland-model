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

#ifndef SCRIPTVIEW3D_H
#define SCRIPTVIEW3D_H

#include <QJSEngine>
#include <QJSValue>
#include <QObject>
#include <QPointer>
#include <QString>

class Forest3DTabWidget;

// JavaScript global object `View3D` exposed in iLand GUI builds (ILAND_FOREST3D).
// All coordinates use iLand metric coordinates (x East, y North, z MSL or agl above DEM).
class ScriptView3D : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available)
    Q_PROPERTY(QJSValue camera READ camera)
    Q_PROPERTY(QJSValue options READ options)

public:
    explicit ScriptView3D(QObject *parent = nullptr);

    // Attach the live MainWindow 3D tab instance (called once by MainWindow).
    static void setTabWidget(Forest3DTabWidget *tab);
    static Forest3DTabWidget *tabWidget();
    static void markSceneDirty();

    // Register `View3D` on the given QJSEngine.
    static void addToScriptEngine(QJSEngine &engine);

    bool available() const;
    QJSValue camera() const;
    QJSValue options() const;

public slots:
    // Scene sync & UI activation
    void sync();
    void activate();

    // Camera & Zoom (iLand metric coordinates)
    void setCamera(double x, double y, double z,
                   double targetX, double targetY, double targetZ,
                   double fov = -1.0);
    void setCameraAGL(double x, double y, double agl,
                      double targetX, double targetY, double targetAgl,
                      double fov = -1.0);
    void setOrbit(double targetX, double targetY, double targetAgl,
                  double distance, double yawDeg, double pitchDeg,
                  double fov = -1.0);
    bool lookAtStand(int standId, double distance = -1.0, double yawDeg = 35.0, double pitchDeg = 30.0);
    void lookAtExtent();
    void syncFrom2D();

    // Layers, Filtering, Coloring & Appearance
    void setOptions(QJSValue opts);
    bool setSpeciesMapping(QString ilandCode, QString pakCode);
    void clearSpeciesMappings();

    // Screenshots & High-Quality Stills
    bool screenshot(QString fileName, int width = 0, int height = 0);
    bool renderStill(QString fileName, QJSValue opts = QJSValue());

    // Fly-Around, Spline & Time-Lapse Video
    bool flyAround(QJSValue opts = QJSValue());
    bool flyPath(QJSValue keyframes, QJSValue opts = QJSValue());
    void stopAnimation();

    bool startVideo(QString fileName, int fps = 30, int width = 1280, int height = 720);
    bool captureVideoFrame();
    bool stopVideo();

private:
    static QPointer<Forest3DTabWidget> sTab;
    bool mInOfflineCapture = false;
};

#endif // SCRIPTVIEW3D_H
