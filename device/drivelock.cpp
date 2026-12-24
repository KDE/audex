/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * <https://userbase.kde.org/Audex>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "drivelock.h"

#include <QCoreApplication>
#include <QFile>
#include <QHash>
#include <QMutex>
#include <QWaitCondition>

#include <utility>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace Audex
{

namespace
{

struct Held {
    int fd = -1;
    int count = 0;
    bool alone = false;
};

struct Tr {
    Q_DECLARE_TR_FUNCTIONS(Audex::DriveLock)
};

// never deleted: a drive thread may still release a lock while Audex quits
QMutex &mutex()
{
    static auto *m = new QMutex;
    return *m;
}

QWaitCondition &released()
{
    static auto *c = new QWaitCondition;
    return *c;
}

QHash<QString, Held> &held()
{
    static auto *h = new QHash<QString, Held>;
    return *h;
}

}

DriveLock::~DriveLock()
{
    release();
}

DriveLock::DriveLock(DriveLock &&other) noexcept
    : m_device(std::exchange(other.m_device, QString()))
    , m_alone(std::exchange(other.m_alone, false))
{
}

DriveLock &DriveLock::operator=(DriveLock &&other) noexcept
{
    if (this != &other) {
        release();
        m_device = std::exchange(other.m_device, QString());
        m_alone = std::exchange(other.m_alone, false);
    }
    return *this;
}

DriveLock DriveLock::acquire(const QString &device, QString *error)
{
    const QMutexLocker locker(&mutex());
    return hold(device, error);
}

DriveLock DriveLock::acquireAlone(const QString &device, QString *error, const std::function<bool()> &isCanceled)
{
    constexpr int CheckMs = 100;
    QMutexLocker locker(&mutex());
    while (held().value(device).alone) {
        released().wait(&mutex(), CheckMs);
        locker.unlock();
        if (isCanceled && isCanceled())
            return {};
        locker.relock();
    }
    DriveLock lock = hold(device, error);
    if (lock.isLocked())
        held()[device].alone = lock.m_alone = true;
    return lock;
}

// with the mutex locked
DriveLock DriveLock::hold(const QString &device, QString *error)
{
    DriveLock lock;
    auto it = held().find(device);
    if (it != held().end()) {
        ++it->count;
        lock.m_device = device;
        return lock;
    }

    Held h;
#ifdef Q_OS_UNIX
    // the lock needs no access rights beyond opening the node
    h.fd = ::open(QFile::encodeName(device).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (h.fd < 0) {
        if (error)
            *error = Tr::tr("Cannot open %1: %2").arg(device, QString::fromLocal8Bit(std::strerror(errno)));
        return lock;
    }
    if (::flock(h.fd, LOCK_EX | LOCK_NB) != 0) {
        const int e = errno;
        ::close(h.fd);
        if (error)
            *error = e == EWOULDBLOCK ? Tr::tr("%1 is in use by another Audex program (Audex or audex-cli).").arg(device)
                                      : Tr::tr("Cannot lock %1: %2").arg(device, QString::fromLocal8Bit(std::strerror(e)));
        return lock;
    }
#endif
    h.count = 1;
    held().insert(device, h);
    lock.m_device = device;
    return lock;
}

void DriveLock::release()
{
    if (m_device.isEmpty())
        return;
    const QMutexLocker locker(&mutex());
    auto it = held().find(m_device);
    if (m_alone && it != held().end()) {
        it->alone = false;
        released().wakeAll();
    }
    m_alone = false;
    if (it != held().end() && --it->count <= 0) {
#ifdef Q_OS_UNIX
        if (it->fd >= 0)
            ::close(it->fd); // drops the flock
#endif
        held().erase(it);
    }
    m_device.clear();
}

}
