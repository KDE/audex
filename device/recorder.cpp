/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * <https://userbase.kde.org/Audex>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "recorder.h"

#include "core/cdda.h"
#include "core/cdg.h"
#include "core/checksums.h"
#include "core/subchannel.h"

#include <QDateTime>
#include <QDir>
#include <QMutex>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>
#include <QtEndian>

#include <bit>

using namespace Qt::StringLiterals;

namespace Audex::Scsi
{

namespace
{

constexpr quint8 OpReadCd = 0xBE;

QMutex &folderMutex()
{
    static QMutex mutex;
    return mutex;
}

QString folderIf(bool on)
{
    return on || qEnvironmentVariableIsSet("AUDEX_RECORD_DRIVE") ? Recorder::defaultFolder() : QString();
}

QString &folder()
{
    static QString path = folderIf(false);
    return path;
}

// " key=a,b,c"
void append(QByteArray &line, const char *key, const QByteArrayList &values)
{
    if (!values.isEmpty())
        line += ' ' + QByteArray(key) + '=' + values.join(',');
}

QByteArray at(int lba, const QByteArray &value)
{
    return QByteArray::number(lba) + ':' + value;
}

}

QString Recorder::defaultFolder()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + u"/audex/recordings"_s;
}

QString Recorder::finalName()
{
    return u"audex-recording.log"_s;
}

void Recorder::setFolder(const QString &path)
{
    const QMutexLocker lock(&folderMutex());
    folder() = path;
}

void Recorder::setEnabled(bool on)
{
    setFolder(folderIf(on));
}

std::shared_ptr<Recorder> Recorder::create(const QString &device)
{
    const QMutexLocker lock(&folderMutex());
    if (folder().isEmpty())
        return nullptr;
    const QDir dir(folder());
    if (!dir.mkpath(u"."_s))
        return nullptr;

    // the names start with the time: the oldest come first
    QStringList files = dir.entryList({u"*.log"_s}, QDir::Files, QDir::Name);
    while (files.size() >= MaxRecordings)
        QFile::remove(dir.filePath(files.takeFirst()));

    static const QRegularExpression special(u"[^A-Za-z0-9]+"_s);
    const QDateTime now = QDateTime::currentDateTime();
    const QString name = now.toString(u"yyyyMMdd-HHmmss-zzz"_s) + u'-' + device.section(u'/', -1).replace(special, u"-"_s) + u".log"_s;
    std::shared_ptr<Recorder> recorder(new Recorder(dir.filePath(name)));
    if (!recorder->m_file.isOpen())
        return nullptr;
    recorder->note(u"audex recording 1"_s);
    recorder->note(u"%1 %2"_s.arg(now.toString(Qt::ISODate), device));
    recorder->note(u"%1, %2 %3, Qt %4"_s.arg(QSysInfo::prettyProductName(), QSysInfo::kernelType(), QSysInfo::kernelVersion(), QLatin1StringView(qVersion())));
    return recorder;
}

Recorder::Recorder(const QString &path)
    : m_file(path)
{
    if (m_file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        m_clock.start();
}

bool Recorder::finish(const QString &path)
{
    m_file.close();
    const QString target = QDir(path).filePath(finalName());
    if (!QFileInfo(path).isDir())
        return false;
    QFile::remove(target);
    return m_file.rename(target);
}

void Recorder::writeLine(const QByteArray &line)
{
    if (!m_file.isOpen())
        return;
    // a full disk ends the recording, not the rip
    if (m_file.write(line + '\n') < 0 || !m_file.flush())
        m_file.close();
}

void Recorder::note(const QString &text)
{
    // the name of the user is nobody's business in a bug report
    for (const QString &line : QString(text).replace(QDir::homePath(), u"~"_s).split(u'\n'))
        writeLine("# " + line.toUtf8());
}

void Recorder::command(QByteArrayView cdb, QByteArrayView dataOut, int length, Direction direction, int timeoutMs)
{
    QByteArray line = "> " + QByteArray::number(double(m_clock.elapsed()) / 1000, 'f', 3) + ' ' + cdb.toByteArray().toHex();
    line += direction == Direction::None ? " none " : direction == Direction::FromDevice ? " in " : " out ";
    line += QByteArray::number(length) + ' ' + QByteArray::number(timeoutMs);
    if (!dataOut.isEmpty())
        append(line, "data", {dataOut.toByteArray().toHex()});
    writeLine(line);
}

void Recorder::answer(QByteArrayView cdb, const Result &result, QByteArrayView sense, QByteArrayView dataIn)
{
    QByteArray line = "< " + QByteArray::number(double(result.elapsedUs) / 1000, 'f', 1) + ' ' + QByteArray::number(result.transferred);
    const auto number = [&line](const char *key, int value) {
        if (value != 0)
            append(line, key, {QByteArray::number(value)});
    };
    number("status", result.status);
    number("host", result.hostStatus);
    number("driver", result.driverStatus);
    number("errno", result.transportErrno);
    if (!sense.isEmpty())
        append(line, "sense", {sense.toByteArray().toHex()});

    const auto byte = [&cdb](int index) {
        return index < cdb.size() ? quint8(cdb[index]) : quint8(0);
    };
    if (!result.dataUsable() || dataIn.isEmpty()) {
        writeLine(line);
        return;
    }
    if (byte(0) != OpReadCd) {
        append(line, "data", {dataIn.toByteArray().toHex()});
        writeLine(line);
        return;
    }

    // READ CD: audio, then C2 error flags and the sub-channel if asked for
    const bool c2 = (byte(9) & 0x06) == 0x02;
    const int subchannel = byte(10) & 0x07; // 1: raw P-W, 2: formatted Q
    const int subchannelBytes = subchannel == 1 ? 96 : subchannel == 2 ? 16 : 0;
    const int sectorBytes = Cdda::SectorBytes + (c2 ? Cdda::C2Bytes : 0) + subchannelBytes;
    const int first = qFromBigEndian<qint32>(cdb.data() + 2);
    QByteArrayList versions, subchannelVersions, c2Errors, q;
    for (int i = 0; i < int(dataIn.size() / sectorBytes); ++i) {
        const QByteArrayView sector = dataIn.sliced(qsizetype(i) * sectorBytes, sectorBytes);
        const int lba = first + i;
        if (const int n = m_audio.number(lba, sector.first(Cdda::SectorBytes)))
            versions << at(lba, QByteArray::number(n));
        if (c2) {
            int bits = 0;
            for (const char flags : sector.sliced(Cdda::SectorBytes, Cdda::C2Bytes))
                bits += std::popcount(quint8(flags));
            if (bits > 0)
                c2Errors << at(lba, QByteArray::number(bits));
        }
        const QByteArrayView sub = sector.last(subchannelBytes);
        if (subchannel == 2) {
            q << at(lba, sub.first(Cdda::SubQBytes).toByteArray().toHex());
        } else if (subchannel == 1) {
            if (const int n = m_subchannel.number(lba, sub))
                subchannelVersions << at(lba, QByteArray::number(n));
            const QByteArray frame = Cdda::qFrameFromSubcode(sub);
            if (q.isEmpty() && Cdda::parseSubQ(frame))
                q << at(lba, frame.toHex());
        }
    }
    append(line, "v", versions);
    append(line, "sv", subchannelVersions);
    append(line, "c2", c2Errors);
    append(line, "q", q);
    writeLine(line);
}

int Recorder::Versions::number(int lba, QByteArrayView data)
{
    const quint32 crc = Rip::Crc32::compute(data);
    const auto known = first.constFind(lba);
    if (known == first.cend()) {
        first.insert(lba, crc);
        return 0;
    }
    if (*known == crc)
        return 0;
    QList<quint32> &list = others[lba];
    if (!list.contains(crc))
        list << crc;
    return int(list.indexOf(crc)) + 1;
}

}
