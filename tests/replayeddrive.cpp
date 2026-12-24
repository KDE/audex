/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "replayeddrive.h"

#include "core/cdda.h"
#include "core/cdg.h"
#include "core/subchannel.h"

#include <QFile>
#include <QSet>
#include <QtEndian>

#include <algorithm>
#include <cstring>
#include <optional>
#include <utility>

using namespace Qt::StringLiterals;

namespace Audex
{

namespace
{

constexpr quint8 OpReadCd = 0xBE;
constexpr quint8 CheckCondition = 0x02;
constexpr quint8 MediumError = 0x03;
constexpr quint16 DriverSense = 0x08;

// READ CD: what is read, and the size of a sector with it
struct ReadCd {
    explicit ReadCd(const QByteArray &cdb)
        : lba(qFromBigEndian<qint32>(cdb.constData() + 2))
        , count(quint8(cdb.at(6)) << 16 | quint8(cdb.at(7)) << 8 | quint8(cdb.at(8)))
        , c2((cdb.at(9) & 0x06) == 0x02)
        , subchannel(cdb.at(10) & 0x07)
    {
    }
    int c2Bytes() const
    {
        return c2 ? Cdda::C2Bytes : 0;
    }
    int sectorBytes() const
    {
        return Cdda::SectorBytes + c2Bytes() + (subchannel == 1 ? Cdda::SubcodeBytes : subchannel == 2 ? 16 : 0);
    }
    quint64 key(int sector) const
    {
        return quint64(c2) << 40 | quint64(subchannel) << 32 | quint32(sector);
    }

    int lba;
    int count;
    bool c2;
    int subchannel; // 1: raw P-W, 2: formatted Q
};

bool isReadCd(const QByteArray &cdb)
{
    return cdb.size() >= 12 && quint8(cdb.at(0)) == OpReadCd;
}

// "LBA:value,LBA:value,..."
QHash<int, QByteArray> values(const QByteArray &list)
{
    QHash<int, QByteArray> result;
    if (!list.isEmpty())
        for (const QByteArray &item : list.split(','))
            result.insert(item.left(item.indexOf(':')).toInt(), item.mid(item.indexOf(':') + 1));
    return result;
}

Scsi::Result checkCondition(const QByteArray &senseData, QByteArray *sense)
{
    Scsi::Result r;
    r.status = CheckCondition;
    r.driverStatus = DriverSense;
    r.sense = Mmc::parseSense(senseData);
    *sense = senseData;
    return r;
}

}

ReplayedDrive::ReplayedDrive(const QString &fileName)
{
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly))
        return;
    QByteArray cdb;
    while (!file.atEnd()) {
        const QByteArray line = file.readLine().trimmed();
        if (line.startsWith("# ")) {
            m_notes << QString::fromUtf8(line.mid(2));
            if (line.startsWith("# lead-out "))
                m_leadOut = line.mid(11).toInt();
            continue;
        }
        const QByteArrayList fields = line.split(' ');
        if (line.startsWith("> ") && fields.size() >= 3)
            cdb = QByteArray::fromHex(fields.at(2));
        if (!line.startsWith("< ") || fields.size() < 3 || cdb.isEmpty())
            continue;
        Answer a;
        a.cdb = std::exchange(cdb, {});
        a.result.elapsedUs = qint64(fields.at(1).toDouble() * 1000);
        a.result.transferred = fields.at(2).toInt();
        for (const QByteArray &field : fields.sliced(3)) {
            const QByteArray key = field.left(field.indexOf('='));
            const QByteArray value = field.mid(field.indexOf('=') + 1);
            if (key == "status")
                a.result.status = quint8(value.toUInt());
            else if (key == "host")
                a.result.hostStatus = quint16(value.toUInt());
            else if (key == "driver")
                a.result.driverStatus = quint16(value.toUInt());
            else if (key == "errno")
                a.result.transportErrno = value.toInt();
            else if (key == "sense")
                a.sense = QByteArray::fromHex(value);
            else if (key == "data")
                a.data = QByteArray::fromHex(value);
            else if (key == "v")
                a.versions = value;
            else if (key == "sv")
                a.subchannelVersions = value;
            else if (key == "c2")
                a.c2Errors = value;
            else if (key == "q")
                a.q = value;
        }
        a.result.sense = Mmc::parseSense(a.sense);
        m_places[a.cdb] << int(m_answers.size());
        m_answers << a;
    }
    learnReads();
}

void ReplayedDrive::learnReads()
{
    QSet<quint64> unreadable; // failed alone
    for (const Answer &a : std::as_const(m_answers)) {
        if (!isReadCd(a.cdb) || a.result.dataUsable())
            continue;
        const ReadCd read(a.cdb);
        if (read.count == 1)
            unreadable << read.key(read.lba);
        m_counts = m_counts || (a.result.transferred > 0 && a.result.transferred < read.count * read.sectorBytes());
    }

    for (int at = 0; at < int(m_answers.size()); ++at) {
        const Answer &a = m_answers.at(at);
        if (!isReadCd(a.cdb))
            continue;
        const ReadCd read(a.cdb);
        if (!a.result.dataUsable()) {
            // one of the sectors is to blame
            int sector = a.result.transferred / read.sectorBytes();
            if (sector == 0 || sector >= read.count)
                for (sector = 0; sector < read.count && !unreadable.contains(read.key(read.lba + sector));)
                    ++sector;
            m_sectors[read.key(read.lba + (sector < read.count ? sector : 0))].reads << Outcome{at};
            continue;
        }
        const QHash<int, QByteArray> versions = values(a.versions);
        const QHash<int, QByteArray> subchannelVersions = values(a.subchannelVersions);
        const QHash<int, QByteArray> c2Errors = values(a.c2Errors);
        for (int lba = read.lba; lba < read.lba + a.result.transferred / read.sectorBytes(); ++lba)
            m_sectors[read.key(lba)].reads << Outcome{-1, versions.value(lba).toInt(), subchannelVersions.value(lba).toInt(), c2Errors.value(lba).toInt()};
        const QHash<int, QByteArray> q = values(a.q);
        for (auto it = q.cbegin(); it != q.cend(); ++it) {
            const QByteArray frame = QByteArray::fromHex(it.value());
            m_q.insert(quint64(read.subchannel) << 32 | quint32(it.key()), frame);
            const std::optional<Cdda::SubQ> parsed = Cdda::parseSubQ(frame);
            if (read.subchannel == 1 && parsed && parsed->adr == 1)
                m_shift = parsed->absoluteLba - it.key();
        }
    }
}

QByteArray ReplayedDrive::audio(int lba, int version)
{
    QByteArray sector(Cdda::SectorBytes, '\0');
    quint64 x = quint64(quint32(lba) + 1) * 0x9E3779B97F4A7C15U;
    for (int i = 0; i < Cdda::SectorBytes; i += int(sizeof(x))) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        std::memcpy(sector.data() + i, &x, sizeof(x));
    }
    for (int i = 0; version > 0 && i < 8; ++i)
        sector[1000 + i] = char(sector.at(1000 + i) ^ version);
    return sector;
}

QByteArray ReplayedDrive::subchannelQ(int subchannel, int lba) const
{
    const auto known = m_q.constFind(quint64(subchannel) << 32 | quint32(lba));
    if (known != m_q.cend())
        return *known;
    Cdda::SubQ q;
    q.adr = 1;
    q.track = 1;
    q.index = 1;
    q.absoluteLba = lba + (subchannel == 1 ? m_shift : 0);
    return Cdda::formatSubQ(q);
}

// The next place of the command in the recording, else the last one
int ReplayedDrive::place(const QByteArray &cdb)
{
    const QList<int> places = m_places.value(cdb);
    const auto next = std::lower_bound(places.cbegin(), places.cend(), m_next);
    const int at = next != places.cend() ? *next : places.value(places.size() - 1, -1);
    unlikeRecorded += at == m_next ? 0 : 1;
    m_next = std::max(m_next, at + 1);
    return at;
}

Scsi::Result ReplayedDrive::transmit(QByteArrayView cdbView, char *data, int length, Scsi::Direction direction, int timeoutMs, QByteArray *sense)
{
    Q_UNUSED(timeoutMs)
    ++commands;
    const QByteArray cdb = cdbView.toByteArray();
    const int at = place(cdb);
    if (isReadCd(cdb))
        return readSectors(cdb, at, data, length, sense);
    if (at < 0) {
        if (direction == Scsi::Direction::FromDevice)
            return checkCondition(QByteArray::fromHex("700005000000000a00000000200000000000"), sense); // invalid command
        Scsi::Result r;
        r.transferred = length;
        return r;
    }
    const Answer &a = m_answers.at(at);
    if (direction == Scsi::Direction::FromDevice)
        std::memcpy(data, a.data.constData(), std::min<qsizetype>(length, a.data.size()));
    *sense = a.sense;
    return a.result;
}

Scsi::Result ReplayedDrive::readSectors(const QByteArray &cdb, int at, char *data, int length, QByteArray *sense)
{
    const ReadCd read(cdb);
    const auto outcome = [&](int lba) {
        const auto sector = m_sectors.constFind(read.key(lba));
        return sector == m_sectors.cend() ? Outcome() : sector->reads.at(std::min(sector->next, sector->reads.size() - 1));
    };
    const auto wasRead = [&](int lba) {
        const auto sector = m_sectors.find(read.key(lba));
        if (sector != m_sectors.end())
            ++sector->next;
    };

    for (int i = 0; i < read.count; ++i) {
        const int lba = read.lba + i;
        const Outcome o = outcome(lba);
        const bool known = m_sectors.contains(read.key(lba));
        if (!known && m_leadOut >= 0 && (lba < 0 || lba >= m_leadOut)) {
            ++failedReads;
            return checkCondition(QByteArray::fromHex("700005000000000a00000000210000000000"), sense); // address out of range
        }
        if (o.error < 0)
            continue;
        ++failedReads;
        wasRead(lba);
        const Answer &a = m_answers.at(o.error);
        Scsi::Result r = a.result;
        if (a.result.sense.valid && a.result.sense.key == MediumError)
            r.transferred = m_counts ? i * read.sectorBytes() : a.result.transferred > 0 ? length : 0;
        *sense = a.sense;
        return r;
    }

    for (int i = 0; i < read.count; ++i) {
        const int lba = read.lba + i;
        const Outcome o = outcome(lba);
        wasRead(lba);
        QByteArray sector = audio(lba, o.version);
        QByteArray c2(read.c2Bytes(), '\0');
        for (int bit = 0; bit < std::min<qsizetype>(o.c2Errors, c2.size() * 8); ++bit)
            c2[bit / 8] = char(c2.at(bit / 8) | (0x80 >> (bit % 8)));
        sector += c2;
        if (read.subchannel == 2) {
            sector += subchannelQ(2, lba) + QByteArray(4, '\0');
        } else if (read.subchannel == 1) {
            const QByteArray q = subchannelQ(1, lba);
            QByteArray raw(Cdda::SubcodeBytes, '\0');
            for (int bit = 0; bit < Cdda::SubcodeBytes; ++bit)
                raw[bit] = q.at(bit / 8) & (0x80 >> (bit % 8)) ? 0x40 : 0;
            raw[50] = char(raw.at(50) ^ (o.subchannelVersion & 0x3F)); // one wrong symbol
            sector += raw;
        }
        std::memcpy(data + qsizetype(i) * read.sectorBytes(), sector.constData(), sector.size());
    }
    Scsi::Result r;
    r.transferred = length;
    r.elapsedUs = at >= 0 ? m_answers.at(at).result.elapsedUs : read.count * 1000;
    return r;
}

}
