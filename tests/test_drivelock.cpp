/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "test_framework.h"

#include "device/drivelock.h"
#include "utils/discsource.h"

#include <QFile>
#include <QTemporaryDir>

#include <atomic>
#include <thread>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

using namespace Audex;
using namespace Qt::StringLiterals;

#ifdef Q_OS_UNIX
AUDEX_TEST("drive lock: shared in the process, refused to another holder")
{
    QTemporaryDir dir;
    const QString node = dir.filePath(u"sr0"_s); // flock works on any file
    QFile f(node);
    AUDEX_CHECK(t, f.open(QIODevice::WriteOnly));
    f.close();

    {
        DriveLock first = DriveLock::acquire(node);
        DriveLock second = DriveLock::acquire(node); // another thread of the same program
        AUDEX_CHECK(t, first.isLocked());
        AUDEX_CHECK(t, second.isLocked());

        // another process: an open file description of its own
        const int other = ::open(QFile::encodeName(node).constData(), O_RDONLY);
        AUDEX_CHECK(t, other >= 0);
        AUDEX_CHECK(t, ::flock(other, LOCK_EX | LOCK_NB) != 0);

        first.release();
        AUDEX_CHECK(t, ::flock(other, LOCK_EX | LOCK_NB) != 0); // second still holds it
        second.release();
        AUDEX_CHECK(t, ::flock(other, LOCK_EX | LOCK_NB) == 0);

        QString error;
        const DriveLock refused = DriveLock::acquire(node, &error);
        AUDEX_CHECK(t, !refused.isLocked());
        AUDEX_CHECK(t, error.contains(u"in use"_s));
        ::close(other);
    }

    DriveLock again = DriveLock::acquire(node);
    AUDEX_CHECK(t, again.isLocked());
    DriveLock moved = std::move(again);
    AUDEX_CHECK(t, moved.isLocked() && !again.isLocked());
}

AUDEX_TEST("drive lock: one reader at a time")
{
    QTemporaryDir dir;
    const QString node = dir.filePath(u"sr0"_s);
    QFile f(node);
    AUDEX_CHECK(t, f.open(QIODevice::WriteOnly));
    f.close();

    DriveLock first = DriveLock::acquireAlone(node);
    AUDEX_CHECK(t, first.isLocked());
    AUDEX_CHECK(t, DriveLock::acquire(node).isLocked()); // the table of contents can be read
    DriveLock moved = std::move(first);
    first.release();

    QString error;
    int asked = 0;
    const auto isCanceled = [&asked] {
        return ++asked > 1;
    };
    AUDEX_CHECK(t, !DriveLock::acquireAlone(node, &error, isCanceled).isLocked());
    AUDEX_CHECK(t, error.isEmpty() && asked == 2);
    const DriveEntry drive{node, node};
    const OpenedReader canceled = openReader(drive, isCanceled);
    AUDEX_CHECK(t, !canceled.reader && canceled.error.isEmpty());

    std::atomic_bool waiting = false;
    std::atomic_bool locked = false;
    std::thread second([&] {
        const DriveLock lock = DriveLock::acquireAlone(node, nullptr, [&waiting] {
            waiting = true;
            return false;
        });
        locked = lock.isLocked();
    });
    while (!waiting)
        std::this_thread::yield();
    AUDEX_CHECK(t, !locked);
    moved.release();
    second.join();
    AUDEX_CHECK(t, locked);
    AUDEX_CHECK(t, DriveLock::acquireAlone(node).isLocked()); // free again

    // the drive stopped answering while the next reader waited
    DriveLock hanging = DriveLock::acquireAlone(node);
    const OpenedReader refused = openReader(drive, [&] {
        markDriveStalled(node);
        hanging.release();
        return false;
    });
    AUDEX_CHECK(t, !refused.reader && !refused.error.isEmpty());
    AUDEX_CHECK(t, isDriveStalled(node));
    clearDriveStalled(node);
}
#endif
