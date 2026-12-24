/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "device/scsidevice.h"

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QStringList>

namespace Audex
{

// A drive that answers as a real one did in a recording (device/recorder.h).
//
// A read gets for each sector what the recording has: the first time it is
// read what the first read returned, and so on, then always the last one. The
// commands need not be the same: a change to the engine does not make a
// recording useless. How long they took is only right for those that are.
//
// The recording has no audio; that is made up from the address, and other
// versions of it differ in some bytes. The first version of a sector counts as
// the right one. The R-W sub-channel is empty, without CD+G graphics.
class ReplayedDrive : public Scsi::Device
{
public:
    explicit ReplayedDrive(const QString &fileName);

    static QByteArray audio(int lba, int version = 0); // one sector

    int recorded() const // commands; 0: no recording
    {
        return int(m_answers.size());
    }
    const QStringList &notes() const
    {
        return m_notes;
    }

    int commands = 0;
    int unlikeRecorded = 0; // of them not what the recording has next
    int failedReads = 0;

protected:
    Scsi::Result transmit(QByteArrayView cdb, char *data, int length, Scsi::Direction direction, int timeoutMs, QByteArray *sense) override;

private:
    struct Answer {
        QByteArray cdb;
        Scsi::Result result;
        QByteArray sense;
        QByteArray data;
        QByteArray versions, subchannelVersions, c2Errors, q; // as recorded
    };
    struct Outcome { // of one read of a sector
        int error = -1; // index of the answer
        int version = 0;
        int subchannelVersion = 0;
        int c2Errors = 0;
    };
    struct Sector {
        QList<Outcome> reads;
        qsizetype next = 0;
    };

    void learnReads();
    int place(const QByteArray &cdb);
    Scsi::Result readSectors(const QByteArray &cdb, int at, char *data, int length, QByteArray *sense);
    QByteArray subchannelQ(int subchannel, int lba) const;

    QList<Answer> m_answers;
    QHash<QByteArray, QList<int>> m_places; // command -> where it is in the recording
    int m_next = 0;
    QHash<quint64, Sector> m_sectors; // by kind of read and address
    QHash<quint64, QByteArray> m_q; // by kind of sub-channel and address
    int m_shift = 0; // of the raw sub-channel
    int m_leadOut = -1; // not known: any sector can be read
    bool m_counts = false; // a failed read tells how much it delivered
    QStringList m_notes;
};

}
