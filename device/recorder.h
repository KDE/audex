/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * <https://userbase.kde.org/Audex>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// Records what a drive is asked and what it answers, for bug reports. A text
// file, one line each, written as it happens: after a crash or a hang the last
// line is the command that did it.
//
//   # text                                      notes: versions, disc, settings
//   > time command direction bytes timeout      a command: s since the start, ms
//   < ms bytes [key=value ...]                  its answer: duration, bytes received
//
//   status= host= driver= errno=   what is not 0
//   sense=                         sense data
//   data=                          other data than sectors, also after a command
//                                  that sends some
//
// Sectors are not stored: it would be the music, and 700 MB. Told instead is
//   v=LBA:n,...    audio that differs from the first time the sector was read:
//                  the n-th other version of it (1, 2, ...)
//   sv=LBA:n,...   the same for its raw sub-channel
//   c2=LBA:bits,...  C2 errors
//   q=LBA:data,... Q sub-channel; of raw data the first valid one only

#include "scsidevice.h"

#include <QByteArrayView>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QString>

#include <memory>

namespace Audex::Scsi
{

class Recorder
{
public:
    // Where to put recordings, {} = do not record. Off at first, unless
    // AUDEX_RECORD_DRIVE is set. Thread-safe, for the drives opened from then on.
    static void setFolder(const QString &folder);
    static void setEnabled(bool on); // the default folder; AUDEX_RECORD_DRIVE overrules false
    static QString defaultFolder(); // ~/.cache/audex/recordings

    // A new recording; the oldest ones are removed. Null if turned off or if
    // the file cannot be written.
    static std::shared_ptr<Recorder> create(const QString &device);
    static constexpr int MaxRecordings = 20;

    // The recording moves to another folder (next to the files of the rip) and
    // ends with that.
    bool finish(const QString &folder);
    static QString finalName(); // audex-recording.log

    QString path() const
    {
        return m_file.fileName();
    }

    void note(const QString &text);
    void command(QByteArrayView cdb, QByteArrayView dataOut, int length, Direction direction, int timeoutMs);
    void answer(QByteArrayView cdb, const Result &result, QByteArrayView sense, QByteArrayView dataIn);

private:
    explicit Recorder(const QString &path);
    void writeLine(const QByteArray &line);

    // versions of a sector: the CRC of the first one, and of all others
    struct Versions {
        QHash<int, quint32> first;
        QHash<int, QList<quint32>> others;
        int number(int lba, QByteArrayView data); // 0 = the first one
    };

    QFile m_file;
    QElapsedTimer m_clock;
    Versions m_audio;
    Versions m_subchannel;
};

}
