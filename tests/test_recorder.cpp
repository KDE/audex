/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "test_framework.h"

#include "core/cdda.h"
#include "device/mmc.h"
#include "device/mmcsectorreader.h"
#include "device/recorder.h"
#include "device/scsidevice.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtEndian>

#include <cerrno>
#include <cstring>

using namespace Audex;
using namespace Qt::StringLiterals;

namespace
{

QStringList lines(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(file.readAll()).split(u'\n', Qt::SkipEmptyParts);
}

// Answers what the recorder has to describe
class FakeDrive : public Scsi::Device
{
public:
    QString recording;
    QString lastLine; // of the recording, when the command arrived
    int reads = 0;

protected:
    Scsi::Result transmit(QByteArrayView cdb, char *data, int length, Scsi::Direction, int, QByteArray *sense) override
    {
        if (!recording.isEmpty())
            lastLine = lines(recording).value(lines(recording).size() - 1);
        Scsi::Result r;
        r.elapsedUs = 1500;
        r.transferred = length;
        if (quint8(cdb[0]) == 0x12) { // INQUIRY
            std::memset(data, 0x41, length);
            return r;
        }
        if (quint8(cdb[0]) != 0xBE)
            return r;

        const int lba = qFromBigEndian<qint32>(cdb.data() + 2);
        const int count = quint8(cdb[8]);
        const bool c2 = cdb[9] & 0x02;
        if (lba == 900) { // unreadable
            r.status = 0x02;
            r.transferred = 0;
            *sense = QByteArray::fromHex("70000300000000");
            r.sense = Mmc::parseSense(*sense);
            return r;
        }
        if (lba == 901) {
            r.hostStatus = 3; // timeout
            r.transferred = 0;
            return r;
        }
        ++reads;
        const int bytes = Cdda::SectorBytes + (c2 ? Cdda::C2Bytes : 0);
        for (int i = 0; i < count; ++i) {
            char *sector = data + qsizetype(i) * bytes;
            std::memset(sector, 0, bytes);
            sector[0] = char(lba + i);
            if (lba + i == 101)
                sector[1] = char(reads % 3); // another version in every read, the first one again in the 4th
            if (c2 && lba + i == 102)
                sector[Cdda::SectorBytes] = 0x05;
        }
        return r;
    }
};

struct Folder {
    Folder()
    {
        Scsi::Recorder::setFolder(dir.path());
    }
    ~Folder()
    {
        Scsi::Recorder::setFolder({});
    }
    QTemporaryDir dir;
};

}

AUDEX_TEST("recording: nothing unless it is turned on")
{
    AUDEX_CHECK(t, Scsi::Recorder::create(u"/dev/sr0"_s) == nullptr);
}

AUDEX_TEST("recording: turned on by the setting or the environment")
{
    const QTemporaryDir cache;
    const QByteArray cacheBefore = qgetenv("XDG_CACHE_HOME");
    const bool wasSet = qEnvironmentVariableIsSet("AUDEX_RECORD_DRIVE");
    qputenv("XDG_CACHE_HOME", cache.path().toLocal8Bit());
    for (const bool environment : {false, true}) {
        if (environment)
            qputenv("AUDEX_RECORD_DRIVE", "1");
        else
            qunsetenv("AUDEX_RECORD_DRIVE");
        for (const bool setting : {true, false}) {
            Scsi::Recorder::setEnabled(setting);
            const QString device = u"/dev/sr%1"_s.arg(int(environment) * 2 + int(setting)); // the names only differ in ms
            const std::shared_ptr<Scsi::Recorder> recorder = Scsi::Recorder::create(device);
            AUDEX_CHECK(t, (recorder != nullptr) == (setting || environment));
            AUDEX_CHECK(t, !recorder || recorder->path().startsWith(cache.filePath(u"audex/recordings/"_s)));
        }
    }
    if (!wasSet)
        qunsetenv("AUDEX_RECORD_DRIVE");
    if (cacheBefore.isNull())
        qunsetenv("XDG_CACHE_HOME");
    else
        qputenv("XDG_CACHE_HOME", cacheBefore);
    Scsi::Recorder::setFolder({});
}

AUDEX_TEST("recording: commands and their answers, sectors only by what changes")
{
    const Folder folder;
    const std::shared_ptr<Scsi::Recorder> recorder = Scsi::Recorder::create(u"/dev/sr0"_s);
    AUDEX_CHECK(t, recorder != nullptr);
    if (!recorder)
        return;
    FakeDrive drive;
    drive.setRecorder(recorder);
    drive.recording = recorder->path();
    recorder->note(u"two\nlines in "_s + QDir::homePath() + u"/Music"_s);

    QByteArray data;
    Mmc::inquiry(drive, data);
    // written before the drive answers: after a hang it is the last line
    AUDEX_CHECK_MSG(t, drive.lastLine.startsWith(u"> "_s) && drive.lastLine.endsWith(u" 120000006000 in 96 10000"_s), drive.lastLine);
    Mmc::setStreaming(drive, 1000);

    Mmc::MmcSectorReader reader(drive, true, u"fake"_s);
    for (int i = 0; i < 4; ++i)
        reader.read(100, 3);
    reader.setC2Enabled(true);
    reader.read(100, 3);
    reader.read(900, 1);
    reader.read(901, 1);

    QStringList l = lines(recorder->path());
    AUDEX_CHECK_MSG(t, l.value(0) == u"# audex recording 1"_s, l.value(0));
    AUDEX_CHECK(t, l.value(1).endsWith(u"/dev/sr0"_s));
    l = l.mid(3); // without the versions
    static const QRegularExpression time(u"^> [0-9.]+ "_s);
    l.replaceInStrings(time, u"> "_s);
    const QString read = u"> be0400000064000003100000 in 7056 30000"_s;
    const QStringList expected{
        u"# two"_s,
        u"# lines in ~/Music"_s,
        u"> 120000006000 in 96 10000"_s,
        u"< 1.5 96 data="_s + u"41"_s.repeated(96),
        u"> b60000000000000000001c00 out 28 10000 data=0000000000000000ffffffff000003e8000003e8000003e8000003e8"_s,
        u"< 1.5 28"_s,
        read,
        u"< 1.5 7056"_s,
        read,
        u"< 1.5 7056 v=101:1"_s,
        read,
        u"< 1.5 7056 v=101:2"_s,
        read,
        u"< 1.5 7056"_s,
        u"> be0400000064000003120000 in 7938 30000"_s,
        u"< 1.5 7938 v=101:1 c2=102:2"_s,
        u"> be0400000384000001120000 in 2646 30000"_s,
        u"< 1.5 0 status=2 sense=70000300000000"_s,
        u"> be0400000385000001120000 in 2646 30000"_s,
        u"< 1.5 0 host=3"_s,
    };
    AUDEX_EQUAL(t, l.size(), expected.size());
    for (qsizetype i = 0; i < expected.size(); ++i)
        AUDEX_CHECK_MSG(t, l.value(i) == expected.at(i), l.value(i) + u" instead of "_s + expected.at(i));
    AUDEX_EQUAL(t, drive.timeouts(), 1);
}

AUDEX_TEST("recording: it ends in the folder of the rip")
{
    const Folder folder;
    const QTemporaryDir rip;
    for (int i = 0; i < 2; ++i) { // the second one replaces the first
        const std::shared_ptr<Scsi::Recorder> recorder = Scsi::Recorder::create(u"/dev/sr0"_s);
        AUDEX_CHECK(t, recorder != nullptr);
        if (!recorder)
            return;
        recorder->note(u"rip %1"_s.arg(i));
        AUDEX_CHECK(t, recorder->finish(rip.path()));
        recorder->note(u"too late"_s);
    }
    AUDEX_CHECK(t, QDir(folder.dir.path()).isEmpty());
    AUDEX_EQUAL(t, QDir(rip.path()).entryList(QDir::Files), QStringList{u"audex-recording.log"_s});
    AUDEX_CHECK(t, lines(rip.filePath(u"audex-recording.log"_s)).value(3) == u"# rip 1"_s);

    // no folder: it stays where it is
    const std::shared_ptr<Scsi::Recorder> recorder = Scsi::Recorder::create(u"/dev/sr0"_s);
    AUDEX_CHECK(t, recorder && !recorder->finish(rip.filePath(u"missing"_s)));
    AUDEX_EQUAL(t, QDir(folder.dir.path()).entryList(QDir::Files).size(), qsizetype(1));
}

AUDEX_TEST("recording: only the latest ones are kept")
{
    const Folder folder;
    const auto files = [&folder] {
        return QDir(folder.dir.path()).entryList(QDir::Files, QDir::Name);
    };
    for (int i = 0; i < Scsi::Recorder::MaxRecordings; ++i) {
        QFile file(folder.dir.filePath(u"20260101-0000%1-000-sr0.log"_s.arg(i, 2, 10, QChar(u'0'))));
        AUDEX_CHECK(t, file.open(QIODevice::WriteOnly));
    }
    const QStringList before = files();
    const std::shared_ptr<Scsi::Recorder> recorder = Scsi::Recorder::create(u"sim:demo"_s);
    AUDEX_CHECK(t, recorder && recorder->path().endsWith(u"-sim-demo.log"_s));
    AUDEX_EQUAL(t, files().size(), qsizetype(Scsi::Recorder::MaxRecordings));
    AUDEX_EQUAL(t, files().mid(0, Scsi::Recorder::MaxRecordings - 1), before.mid(1));
}
