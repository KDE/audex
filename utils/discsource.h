/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2007-2026 Marco Nelles
 * <https://userbase.kde.org/Audex>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <optional>

#include "core/cdtext.h"
#include "core/sectorreader.h"
#include "metadata/candidate.h"
#include "metadata/cdinfo.h"

class QThreadPool;

namespace Audex
{

namespace Scsi
{
class Recorder;
}

inline constexpr auto DemoDriveId = "sim:demo";

struct DriveEntry {
    QString id; // device node or DemoDriveId
    QString displayName;
    int burstSectors = 0; // largest read command the drive assistant measured, 0 = not measured

    bool isSimulated() const
    {
        return id.startsWith(u"sim:");
    }
};

struct DiscReadResult {
    bool ok = false;
    QString error;
    QStringList notes;
    QString driveName;
    QString driveModel; // vendor and model, without the firmware revision; empty if unknown
    bool c2Capable = false;
    bool c2Known = false; // false: the capability page could not be read
    CDInfo info;
    MetadataCandidates discCandidates; // from CD-Text
    bool htoaSilent = false; // hidden track one audio is digital silence
};

// Hidden track one audio is usually a short pregap of digital silence. Reads
// at most 10 s; longer or unreadable ones count as audio.
bool isHtoaSilent(Rip::SectorReader &reader, const Cdda::Toc &toc);

// Blocking: identification, TOC and CD-Text. Run it in a worker thread.
// Like openReader() it fails at once if another Audex process holds the
// drive (DriveLock); the lock is kept while the opened reader exists.
DiscReadResult readDisc(const DriveEntry &drive);

// Opens a sector reader for the drive. For real drives the returned object
// owns the device handle. Blocking; call it in the thread that reads. Waits
// while another reader of the drive is open in this process; no reader and no
// error: isCanceled ended that.
struct OpenedReader {
    std::unique_ptr<Rip::SectorReader> reader;
    std::function<void()> release; // unlocks the tray etc.
    QString driveName;
    QString error;
    std::shared_ptr<Scsi::Recorder> recorder; // null: nothing is recorded
};
OpenedReader openReader(const DriveEntry &drive, const std::function<bool()> &isCanceled = {});

// Drives that stopped answering: a command timed out and the drive did not
// recover. readDisc() and openReader() refuse them until they are removed
// from the system (switched off and on, unplugged). Keyed by device node,
// kept for this session, thread-safe.
void markDriveStalled(const QString &device);
void clearDriveStalled(const QString &device);
bool isDriveStalled(const QString &device);

// What the drive reports about "accurate stream" on its capabilities page,
// noted by readDisc(); nothing if not read (yet). Keyed by device node,
// thread-safe. The drive test measures it (DriveFeatures::accurateStream).
std::optional<bool> reportedAccurateStream(const QString &device);
QThreadPool *driveThreadPool();

// The demo disc: 4 tracks with a hidden track, CD-Text, a drive with read
// offset +6, an audio cache and a slightly noisy sector.
namespace Demo
{
inline constexpr int ReadOffset = 6;
Cdda::Toc toc();
Cdda::CdText cdText();
std::unique_ptr<Rip::SectorReader> reader();
// For tests: openReader() opens this simulated drive instead; {} = the demo
// drive again. Not while a drive is being opened.
void setReader(std::function<std::unique_ptr<Rip::SectorReader>()> create);
QByteArray expectedAudio(int firstLba, int lastLba, int correctionOffset);
}

}
