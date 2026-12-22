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


#include <QApplication>
#include <QIcon>
#include <QSettings>
#ifdef ILAND_FOREST3D
#include <QQuickWindow>
#include <QSGRendererInterface>
#endif
#include "mainwindow.h"

#include <locale.h>

int main(int argc, char *argv[])
{
// Can be used for additional debugging
//    #ifdef QT_DEBUG
//        qputenv("QT_FATAL_WARNINGS", "1");
//        qputenv("QT_MESSAGE_PATTERN",
//                "Type: %{type}\nProduct Name: %{appname}\nFile: %{file}\nLine: %{line}\nMethod: %{function}\nThreadID: %{threadid}\nThreadPtr: %{qthreadptr}\nMessage: %{message}");
//    #endif

#ifdef ILAND_FOREST3D
    // Ensure Qt Quick (mRuler QQuickWidget) shares OpenGL with QOpenGLWidget (ForestWidget),
    // preventing D3D11/OpenGL graphics API conflicts on Windows.
    QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
#endif
    QGuiApplication::setDesktopFileName("iland");
    QApplication a(argc, argv);
    a.setWindowIcon(QIcon(":/iLand512.png"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QCoreApplication::setOrganizationName(QStringLiteral("iLand"));
    QCoreApplication::setOrganizationDomain(QStringLiteral("iland-model.org"));
    QCoreApplication::setApplicationName(QStringLiteral("iLand"));
    setlocale(LC_ALL,"C");
    MainWindow w;
    w.show();
     return a.exec();
}
