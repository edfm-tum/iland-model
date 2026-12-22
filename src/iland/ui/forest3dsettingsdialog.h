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

#ifndef FOREST3DSETTINGSDIALOG_H
#define FOREST3DSETTINGSDIALOG_H

#include "forest3d/PakLoader.h"
#include "forest3d/Types.h"

#include <QDialog>
#include <QMap>
#include <QString>
#include <QVector>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTabWidget;
class Model;

struct Forest3DCameraBookmark {
    QString name;
    double  x       = 0.0;
    double  y       = 0.0;
    double  z       = 0.0;
    double  targetX = 0.0;
    double  targetY = 0.0;
    double  targetZ = 0.0;
    double  fov     = 48.0;
};

// Three-tier 3D configuration manager:
//   Tier 1: Per-iLand-instance QSettings INI ([Forest3D])
//   Tier 2: Optional per-project sidecar (<projectDir>/forest3d.json)
//   Tier 3: Optional XML (<system><forest3d>) + runtime JS overrides
struct Forest3DConfig {
    // Tier 1: Global (per-machine QSettings)
    QString                globalAssetPackPath;
    QString                globalTerrainTextureDir;
    QMap<QString, QString> globalSpeciesOverrides;
    forest3d::RenderSettings globalAppearance;
    bool                   hasGlobalAppearance = false;

    // Tier 2: Project sidecar (<projectDir>/forest3d.json)
    QString                projectXmlPath;
    QString                projectAssetPackPath;
    QString                projectTerrainTextureDir;
    QMap<QString, QString> projectSpeciesOverrides;
    forest3d::RenderSettings projectAppearance;
    bool                   hasProjectAppearance = false;
    QVector<Forest3DCameraBookmark> bookmarks;

    // Tier 3: Optional XML & Runtime JS overrides
    QString                xmlAssetPackPath;
    QString                xmlTerrainTextureDir;
    QMap<QString, QString> runtimeSpeciesOverrides;

    void loadGlobal();
    void saveGlobal() const;

    void clearProjectSidecar();
    bool loadProjectSidecar(const QString &xmlPath);
    bool saveProjectSidecar(const QString &xmlPath) const;

    void loadOptionalXmlOverrides();
    void clearRuntimeOverrides() { runtimeSpeciesOverrides.clear(); }

    QString effectiveAssetPackPath() const;
    QString effectiveTerrainTextureDir() const;
    QMap<QString, QString> effectiveSpeciesOverrides() const;
    forest3d::RenderSettings effectiveAppearance() const;

    void applyOverridesToMapper(forest3d::SpeciesMapper &mapper) const;

    static QString sidecarPathForProject(const QString &xmlPath);
    static QVector<forest3d::PakSpeciesInfo> readPakSpeciesList(const QString &pakPath, QString *outError = nullptr);
};

class Forest3DSettingsDialog : public QDialog {
    Q_OBJECT
public:
    Forest3DSettingsDialog(Forest3DConfig &config,
                           Model *model,
                           const forest3d::SpeciesMapper &activeMapper,
                           QWidget *parent = nullptr);

    bool settingsChanged() const noexcept { return mChanged; }

private slots:
    void onBrowsePak();
    void onBrowseTerrainDir();
    void onClearTerrainDir();
    void onPakPathEdited();
    void onTerrainDirEdited();
    void onResetProjectOverrides();
    void onSaveGlobal();
    void onSaveProject();

private:
    void buildUi();
    void validatePakPath();
    void validateTerrainDir();
    void populateSpeciesTable();
    QMap<QString, QString> collectTableOverrides() const;

    Forest3DConfig               &mConfig;
    Model                        *mModel = nullptr;
    const forest3d::SpeciesMapper &mActiveMapper;
    QVector<forest3d::PakSpeciesInfo> mPakSpecies;
    QString                       mLastValidatedPak;
    QString                       mLastValidatedTerrainDir;
    bool                          mChanged = false;

    QTabWidget   *mTabs = nullptr;
    QLineEdit    *mPakEdit = nullptr;
    QLabel       *mPakStatusLabel = nullptr;
    QLineEdit    *mTerrainDirEdit = nullptr;
    QLabel       *mTerrainStatusLabel = nullptr;
    QLabel       *mSidecarInfoLabel = nullptr;

    QTableWidget *mSpeciesTable = nullptr;
    QLabel       *mSpeciesHintLabel = nullptr;
    QPushButton  *mBtnSaveProject = nullptr;
    QPushButton  *mBtnResetProject = nullptr;
};

#endif // FOREST3DSETTINGSDIALOG_H
