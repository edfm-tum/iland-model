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
#include "debugtimer.h"
#include <QDateTime>
#include <QThread>
#include <QCoreApplication>
#include <QMutex>

#include <QDateTime>
#include <QMutexLocker>
#include <QHash>

// static members
QHash<QString, double> DebugTimer::mTimingList;

bool DebugTimer::m_responsive_mode = false;
qint64 DebugTimer::ms_since_epoch = 0;

QMutex timer_mutex;


/*
double DebugTimer::m_tick_p_s=0.;

void DebugTimer::sampleClock(int ms)
{
    QTime t;
    t.start();
    ticks now = getticks();

    while (t.elapsed() < ms) {
       int t;
       double x=0.;
       for (t=0; t<100; t++)
           x+=sin(x);
    }
    int el = t.elapsed();
    double tickselapsed = elapsed(getticks(), now);
    m_tick_p_s = tickselapsed / double(el);
    qDebug() << ms << "ms -> ticks/msec" << m_tick_p_s << "ticks elapsed" << tickselapsed;

}*/
DebugTimer::~DebugTimer()
{
    --m_count;
#ifndef FONSTUDIO
    if (responsiveMode()) {
        qint64 diff = QDateTime::currentMSecsSinceEpoch() - ms_since_epoch;
        if (diff > 1000) {
            ms_since_epoch = QDateTime::currentMSecsSinceEpoch();
            // qDebug() << "DebugTimer:: process events after 100ms - now" << ms_since_epoch;
            // process events only if we are currently in the main thread (GUI)
            if (QThread::currentThread() == QCoreApplication::instance()->thread())
                QCoreApplication::processEvents();
        }
    }
#endif

    double t = elapsed();
    if (!m_caption.isEmpty()) {
        QMutexLocker locker(&timer_mutex);
        mTimingList[m_caption]+=t;
    }


    // show message if timer is not set to silent, and if time > 100ms (if timer is set to hideShort (which is the default))
    if (!m_silent && (!m_hideShort || t>1000.))
        showElapsed();
}

DebugTimer::DebugTimer(const QString &caption, bool silent)
{
    ++m_count;

    if (responsiveMode() && m_count==1) {
        // store time of the first call (start of the year)
        ms_since_epoch = QDateTime::currentMSecsSinceEpoch();
    }

    m_silent=silent;
    m_hideShort=true;
    m_caption = caption;
    if (!caption.isEmpty()) {
        if (!mTimingList.contains(caption)) {
            QMutexLocker locker(&timer_mutex);
            if (!mTimingList.contains(caption))
                mTimingList[caption]=0.;
        }
    }
    start();

}

namespace {
// These are kept in a private namespace within the .cpp file to hide
// them completely from the rest of the application.
QElapsedTimer responsivenessTimer;
const int CHECK_INTERVAL_MS = 250; // Process events every 250ms
}

void DebugTimer::checkResponsiveness(qint64 counter, int modulus)
{
    // 1. Caller-side throttling (very cheap integer operation)
    if (counter % modulus != 0) {
        return;
    }

    // 2. Thread safety: Do nothing if not on the main GUI thread
    if (QThread::currentThread() != QCoreApplication::instance()->thread()) {
        return;
    }

    // 3. Time-based check: Only proceed if the timer isn't running
    //    or if enough time has passed.
    if (!responsivenessTimer.isValid() || responsivenessTimer.elapsed() > CHECK_INTERVAL_MS) {
        QCoreApplication::processEvents();
        responsivenessTimer.start();
    }
}

void DebugTimer::clearAllTimers()
{
    QHash<QString, double>::iterator i = mTimingList.begin();
    while (i != mTimingList.end()) {
        i.value() = 0.;
        ++i;
    }
}
void DebugTimer::printAllTimers()
{
    QHash<QString, double>::iterator i = mTimingList.begin();
    qInfo() << "Total timers\n================";
    while (i != mTimingList.end()) {
        if (i.value()>0)
            qInfo() << i.key() << ":" << timeStr(i.value());
        ++i;
    }

}

// pretty formatting of timing information
QString DebugTimer::timeStr(double value_ms, bool exact)
{
    if (exact) {
        if (value_ms<10000)
            return QString("%1ms").arg(value_ms);
        if (value_ms<60000)
            return QString("%1s").arg(value_ms/1000);
        if (value_ms<60000*60)
            return QString("%1m %2s").arg(floor(value_ms/60000)).arg(fmod(value_ms,60000)/1000);

        return QString("%1h %2m %3s").arg(floor(value_ms/3600000)) //h
            .arg(floor(fmod(value_ms,3600000)/60000)) //m
            .arg(qRound(fmod(value_ms,60000)/1000));    //s
    } else {
        if (value_ms<60000)
            return QString("%1s").arg(qRound(value_ms/1000.));
        if (value_ms<60000*60)
            return QString("%1:%2").arg(floor(value_ms/60000), 2, 'f', 0, QLatin1Char('0'))
                .arg(floor(fmod(value_ms,60000)/1000.), 2, 'f', 0, QLatin1Char('0'));

        return QString("%1:%2:%3").arg(floor(value_ms/3600000)) //h
            .arg(floor(fmod(value_ms,3600000)/60000), 2, 'f', 0,  QLatin1Char('0')) //m
            .arg(floor(fmod(value_ms,60000)/1000.), 2, 'f', 0, QLatin1Char('0'));    //s

    }
}

void DebugTimer::interval(const QString &text)
{
    double elapsed_time = elapsed();
    qDebug() << "Timer" << text << timeStr(elapsed_time);
    start();
}

void DebugTimer::showElapsed()
{
    if (!m_shown) {
        qDebug() << "Timer" << m_caption << ":" << timeStr(elapsed());
    }
    m_shown=true;
}


void DebugTimer::start()
{
    t.start();
    m_shown=false;
}
