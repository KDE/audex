/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Whole rips (RipJob) of a simulated disc: files on disk, the databases, the
// repair, and every way a rip ends early. The answers of AccurateRip and the
// CTDB are made from the audio of the disc; nothing is downloaded.

#include "test_framework.h"

#include "core/checksums.h"
#include "core/ctdbparity.h"
#include "device/drivelock.h"
#include "encoding/registry.h"
#include "online/accuraterip.h"
#include "online/blockingfetch.h"
#include "online/ctdb.h"
#include "sim/simulatedsectorreader.h"
#include "utils/ripjob.h"

#include <QDir>
#include <QEventLoop>
#include <QTemporaryDir>
#include <QTimer>
#include <QtEndian>

using namespace Audex;
using namespace Audex::Sim;
using namespace Qt::StringLiterals;

namespace
{

constexpr int Htoa = 40;
constexpr int DriveOffset = 30;
constexpr int TrackSectors = 480; // tracks 1 and 2: long enough to look up the pressing
constexpr int BadLba = Htoa + TrackSectors + 100; // in track 2, not where the pressing is looked up

// The audio is made only once: that takes its time in a debug build with sanitizers
const SimulatedDisc &testDisc()
{
    static const SimulatedDisc disc = SimulatedDisc::generate({TrackSectors, TrackSectors, 200}, Htoa, 56);
    return disc;
}

// A perfect rip of it
const QByteArray &testAudio()
{
    static const QByteArray audio = [] {
        DriveModel model;
        model.readOffset = DriveOffset;
        const int end = testDisc().toc.audioEndLba();
        return expectedAudio(SimulatedSectorReader(testDisc(), model), 0, end - 1, DriveOffset, false, {0, end});
    }();
    return audio;
}

// The audio of another pressing: its sample i is sample i + shift of `audio`
QByteArray pressingOf(const QByteArray &audio, int shift)
{
    QByteArray moved(audio.size(), '\0');
    const qint64 bytes = qint64(std::abs(shift)) * Cdda::BytesPerSample;
    std::memcpy(moved.data() + (shift < 0 ? bytes : 0), audio.constData() + (shift > 0 ? bytes : 0), size_t(audio.size() - bytes));
    return moved;
}

// Both databases know the disc with this audio
class Databases
{
public:
    Databases(const Cdda::Toc &toc, const QByteArray &audio, int confidence = 5)
    {
        const QList<int> tracks = toc.audioTrackNumbers();
        const AccurateRip::DiscIds ids = AccurateRip::discIds(toc);
        const auto append32 = [this](quint32 value) {
            char bytes[4];
            qToLittleEndian(value, bytes);
            accurateRip.append(bytes, 4);
        };
        accurateRip.append(char(tracks.size()));
        append32(ids.id1);
        append32(ids.id2);
        append32(ids.cddbId);

        QStringList trackCrcs;
        for (int number : tracks) {
            const Cdda::Track *track = toc.track(number);
            const bool first = number == tracks.first();
            const bool last = number == tracks.last();
            const qint64 samples = qint64(track->sectorCount()) * Cdda::SamplesPerSector;
            const QByteArrayView pcm = QByteArrayView(audio).sliced(qsizetype(track->firstLba) * Cdda::SectorBytes, samples * Cdda::BytesPerSample);
            Rip::AccurateRipChecksum checksum(samples, first, last);
            checksum.update(pcm);
            accurateRip.append(char(confidence));
            append32(checksum.v2());
            append32(checksum.frame450());
            Rip::ClippedCrc32 crc(samples, first ? Ctdb::StrideSamples : 0, last ? Ctdb::skipLast(toc) : 0);
            crc.update(pcm);
            trackCrcs << QString::number(crc.value(), 16);
        }

        constexpr int WordsPerSector = Cdda::SectorBytes / 2;
        const int start = toc.track(tracks.first())->firstLba;
        Ctdb::Parity disc(qint64(start) * WordsPerSector, qint64(toc.audioEndLba() - start) * WordsPerSector);
        disc.update(audio);
        parity = disc.syndromeData(Ctdb::MaxParity);
        QByteArray column0;
        for (quint16 syndrome : disc.syndromes(0, 0)) {
            char bytes[2];
            qToLittleEndian(syndrome, bytes);
            column0.append(bytes, 2);
        }
        ctdb =
            u"<ctdb><entry id=\"1\" crc32=\"%1\" confidence=\"%2\" stride=\"%3\" npar=\"%4\" syndrome=\"%5\" hasparity=\"/parity/1\" toc=\"%6\" trackcrcs=\"%7\"/></ctdb>"_s
                .arg(QString::number(disc.crc(0), 16))
                .arg(confidence)
                .arg(Ctdb::StrideSamples)
                .arg(Ctdb::MaxParity)
                .arg(QString::fromLatin1(column0.toBase64()), Ctdb::tocString(toc), trackCrcs.join(u' '))
                .toUtf8();

        Online::setFetcher([this](const QUrl &url, Text *error, bool *notFound) {
            requests << url.toString();
            if (onRequest)
                onRequest();
            if (url.host() == u"www.accuraterip.com") {
                if (accurateRip.isEmpty() && notFound)
                    *notFound = true;
                if (!accurateRipError.isEmpty())
                    *error = Text::plain(accurateRipError);
                return accurateRipError.isEmpty() ? accurateRip : QByteArray();
            }
            return url.path().startsWith(u"/parity/") ? parity : ctdb;
        });
    }
    ~Databases()
    {
        Online::setFetcher({});
    }
    Q_DISABLE_COPY_MOVE(Databases)

    QByteArray accurateRip; // dBAR file; empty: 404
    QString accurateRipError;
    QByteArray ctdb;
    QByteArray parity;
    std::function<void()> onRequest;
    QStringList requests;
};

// The disc in a drive that reads one sector of track 2 wrong at first
class Drive
{
public:
    explicit Drive(DriveModel model = {})
    {
        model.readOffset = DriveOffset;
        Demo::setReader([model] {
            auto reader = std::make_unique<SimulatedSectorReader>(testDisc(), model);
            reader->addDefect(BadLba, Defect{DefectKind::Noisy, 1.0, 0, {true, false, false, false, false, false, false, false}});
            return reader;
        });
    }
    ~Drive()
    {
        Demo::setReader({});
        clearDriveStalled(QString::fromLatin1(DemoDriveId));
    }
    Q_DISABLE_COPY_MOVE(Drive)

    QByteArray audio(int track) const // 0: the hidden track
    {
        const Cdda::Toc &toc = testDisc().toc;
        const int first = track == 0 ? 0 : toc.track(track)->firstLba;
        const int last = track == 0 ? toc.track(1)->firstLba - 1 : toc.track(track)->lastLba;
        return testAudio().mid(qsizetype(first) * Cdda::SectorBytes, qsizetype(last - first + 1) * Cdda::SectorBytes);
    }
};

const Encoding::WavEncoderFactory Wave;

// secure mode, all tracks and the hidden one, both databases
RipRequest request(const SimulatedDisc &disc, const QTemporaryDir &dir, bool image)
{
    RipRequest rq;
    rq.drive = DriveEntry{QString::fromLatin1(DemoDriveId), u"Simulated drive"_s};
    rq.disc = CDInfo(disc.toc);
    rq.tracks = {0, 1, 2, 3};
    rq.options.mode = Rip::ReadMode::Secure;
    rq.options.readOffset = DriveOffset;
    rq.options.cacheDefeat = false;
    rq.outputDirectory = dir.path();
    rq.encoders = std::make_shared<Encoding::EncoderRegistry>();
    rq.writeTags = false;
    rq.imageFile = image;
    rq.accurateRipLookup = true;
    rq.ctdbLookup = true;
    rq.keepConfirmedTracks = true;
    for (int track : std::as_const(rq.tracks))
        rq.filePaths[track] = image ? u"disc.wav"_s : u"%1.wav"_s.arg(track);
    rq.logFilePath = dir.filePath(u"rip.log"_s);
    return rq;
}

struct Outcome {
    bool finished = false;
    RipSummary summary;
    QStringList messages;
    QStringList statuses; // "track:status", in this order
    QString log;
    QStringList files; // in the output folder at the end, hidden ones too
};

// Both hooks run in the thread of the rip, at that very point of it
struct Hooks {
    std::function<void(RipJob &, int track, Rip::SegmentStatus)> status;
    std::function<void(RipJob &, const QString &)> message;
};

Outcome run(const RipRequest &rq, const Hooks &hooks = {}, const std::function<void(RipJob &)> &prepare = {})
{
    Outcome o;
    RipJob job(rq);
    QEventLoop loop;
    QObject::connect(
        &job,
        &RipJob::trackStatus,
        &job,
        [&](int track, int status) {
            static const char *const names[] = {"confirmed", "unconfirmed", "rereading", "done", "suspicious"};
            o.statuses << u"%1:%2"_s.arg(track).arg(QLatin1String(names[status]));
            if (hooks.status)
                hooks.status(job, track, Rip::SegmentStatus(status));
        },
        Qt::DirectConnection);
    QObject::connect(
        &job,
        &RipJob::message,
        &job,
        [&](int, const QString &text) {
            o.messages << text;
            if (hooks.message)
                hooks.message(job, text);
        },
        Qt::DirectConnection);
    // what is on disk when the rip says it is finished
    QObject::connect(
        &job,
        &RipJob::finished,
        &job,
        [&] {
            o.files = QDir(rq.outputDirectory).entryList(QDir::Files | QDir::Hidden, QDir::Name);
        },
        Qt::DirectConnection);
    QObject::connect(&job, &RipJob::finished, &loop, [&](const RipSummary &summary) {
        o.finished = true;
        o.summary = summary;
        loop.quit();
    });
    QTimer::singleShot(20000, &loop, &QEventLoop::quit); // it hangs
    if (prepare)
        prepare(job);
    job.start();
    loop.exec();
    job.cancel(); // no effect on a finished one
    job.wait();

    QFile log(rq.logFilePath);
    if (log.open(QIODevice::ReadOnly))
        o.log = QString::fromUtf8(log.readAll());
    return o;
}

QByteArray audioOf(const QTemporaryDir &dir, const QString &name)
{
    const auto decoder = Wave.createDecoder();
    Text error;
    if (!decoder->open(dir.filePath(name), &error))
        return {};
    QByteArray all;
    QByteArray pcm;
    while (decoder->read(pcm, &error) && !pcm.isEmpty())
        all += pcm;
    return all;
}

qsizetype count(const QStringList &lines, const QString &text)
{
    return lines.filter(text).size();
}

const auto BothDatabases = u"Read once, confirmed by AccurateRip and the CUETools database"_s;

}

AUDEX_TEST("rip job: tracks a database confirms are kept, the others read again")
{
    const SimulatedDisc &disc = testDisc();
    const Drive drive;
    // the databases know this pressing, or only another one of the disc
    for (const int shift : {0, 300, -300}) {
        const Databases db(disc.toc, pressingOf(disc.audio, shift));
        const QTemporaryDir dir;
        const Outcome o = run(request(disc, dir, false));

        AUDEX_CHECK_MSG(t, o.summary.completed, o.summary.error);
        AUDEX_EQUAL(t, o.files, QStringList({u"0.wav"_s, u"1.wav"_s, u"2.wav"_s, u"3.wav"_s, u"rip.log"_s}));
        for (int track = 0; track <= 3; ++track)
            AUDEX_EQUAL_DATA(t, audioOf(dir, u"%1.wav"_s.arg(track)), drive.audio(track));
        AUDEX_EQUAL(t, o.summary.files.size(), 4);

        // the hidden track is read securely at once; the window of track 2 in
        // the other pressing reaches into one neighbor, which is read again too
        const int neighbor = shift == 0 ? 0 : shift > 0 ? 3 : 1;
        for (int track = 0; track <= 3; ++track) {
            const bool again = track != 0 && (track == 2 || track == neighbor);
            AUDEX_CHECK_MSG(t, o.statuses.contains(u"%1:rereading"_s.arg(track)) == again, o.statuses.join(u' '));
            AUDEX_CHECK_MSG(t, o.statuses.contains(track == 0 ? u"0:done"_s : u"%1:confirmed"_s.arg(track)), o.statuses.join(u' '));
        }

        AUDEX_EQUAL(t, db.requests.size(), 2); // each database once, before the extraction
        AUDEX_EQUAL(t, o.summary.accurateRipConfirmed, 3);
        AUDEX_EQUAL(t, o.summary.verifiedTracks, 3);
        AUDEX_EQUAL(t, o.summary.verifiableTracks, 3);
        AUDEX_EQUAL(t, o.summary.accurateRipMismatches + o.summary.ctdbMismatches + o.summary.suspiciousPositions, 0);
        AUDEX_CHECK(t, o.summary.extraction.status == JobStatus::Success);
        AUDEX_CHECK(t, o.summary.verification.status == JobStatus::Success);
        AUDEX_CHECK(t, o.summary.output.status == JobStatus::Success);
        AUDEX_EQUAL(t, count(o.messages, u"knows another pressing"_s), shift == 0 ? 0 : 1);
        AUDEX_CHECK_MSG(t, o.log.contains(BothDatabases), o.log);
    }
}

AUDEX_TEST("rip job: a track read again replaces its first read in the image")
{
    const SimulatedDisc &disc = testDisc();
    const Drive drive;
    const Databases db(disc.toc, disc.audio);
    const QTemporaryDir dir;
    const Outcome o = run(request(disc, dir, true));

    AUDEX_CHECK_MSG(t, o.summary.completed, o.summary.error);
    AUDEX_EQUAL_DATA(t, audioOf(dir, u"disc.wav"_s), testAudio());
    AUDEX_EQUAL(t, o.files, QStringList({u"disc.wav"_s, u"rip.log"_s})); // no raw PCM left
    AUDEX_CHECK_MSG(t, o.messages.contains(u"Tracks 2 were replaced in the image by their secure extraction."_s), o.messages.join(u'\n'));
    AUDEX_EQUAL(t, o.summary.verifiedTracks, 3);
    AUDEX_CHECK(t, o.summary.verification.status == JobStatus::Success);
}

AUDEX_TEST("rip job: an image the CTDB contradicts is repaired")
{
    // what the databases know differs from the disc in track 2, for good
    const SimulatedDisc &disc = testDisc();
    const Drive drive;
    QByteArray known = disc.audio;
    constexpr qsizetype Damaged = qsizetype(Htoa + TrackSectors + 400) * Cdda::SectorBytes + 100;
    for (qsizetype i = 0; i < 5000; ++i)
        known[Damaged + i] = char(known.at(Damaged + i) ^ 0x5a);
    QByteArray repaired = testAudio();
    repaired.replace(Damaged, 5000, known.mid(Damaged, 5000));

    for (const bool repair : {true, false}) {
        const Databases db(disc.toc, known);
        const QTemporaryDir dir;
        RipRequest rq = request(disc, dir, true);
        rq.ctdbRepair = repair;
        rq.ctdbRepairKeepOriginal = true;
        const Outcome o = run(rq);

        AUDEX_CHECK_MSG(t, o.summary.completed, o.summary.error);
        AUDEX_CHECK_MSG(t, o.statuses.contains(u"2:rereading"_s), o.statuses.join(u' '));
        AUDEX_EQUAL_DATA(t, audioOf(dir, u"disc.wav"_s), repair ? repaired : testAudio());
        AUDEX_EQUAL(t, o.summary.ctdbMismatches, repair ? 0 : 1);
        AUDEX_EQUAL(t, o.summary.accurateRipMismatches, repair ? 0 : 1);
        AUDEX_EQUAL(t, o.summary.verifiedTracks, repair ? 3 : 2);
        AUDEX_CHECK(t, o.summary.verification.status == (repair ? JobStatus::Success : JobStatus::Warning));
        AUDEX_EQUAL(t, db.requests.size(), repair ? 3 : 2);
        AUDEX_EQUAL(t, qsizetype(o.log.contains(u"after the repair"_s)), qsizetype(repair));
        if (repair) {
            AUDEX_EQUAL(t, o.summary.ctdbCorrections, 2500);
            AUDEX_EQUAL(t, o.files, QStringList({u"disc.unrepaired.wav"_s, u"disc.wav"_s, u"rip.log"_s}));
            AUDEX_EQUAL_DATA(t, audioOf(dir, u"disc.unrepaired.wav"_s), testAudio());
        } else {
            AUDEX_EQUAL(t, o.files, QStringList({u"disc.wav"_s, u"rip.log"_s}));
        }
    }
}

AUDEX_TEST("rip job: without an answer of the databases every track is read securely")
{
    const SimulatedDisc &disc = testDisc();
    const Drive drive;
    for (const bool failure : {true, false}) { // no connection, or a disc nobody submitted
        Databases db(disc.toc, disc.audio);
        db.accurateRip.clear();
        if (failure)
            db.accurateRipError = u"no route to host"_s;
        db.ctdb = failure ? QByteArray("<html>busy</html>") : QByteArray("<ctdb/>");
        const QTemporaryDir dir;
        const Outcome o = run(request(disc, dir, false));

        AUDEX_CHECK_MSG(t, o.summary.completed, o.summary.error);
        for (int track = 0; track <= 3; ++track)
            AUDEX_EQUAL_DATA(t, audioOf(dir, u"%1.wav"_s.arg(track)), drive.audio(track));
        AUDEX_EQUAL(t, o.statuses, QStringList({u"0:done"_s, u"1:done"_s, u"2:done"_s, u"3:done"_s}));
        AUDEX_EQUAL(t, qsizetype(!o.summary.accurateRipError.isEmpty()), qsizetype(failure));
        AUDEX_EQUAL(t, qsizetype(!o.summary.ctdbError.isEmpty()), qsizetype(failure));
        AUDEX_EQUAL(t, o.summary.verifiedTracks, 0);
        AUDEX_CHECK(t, o.summary.extraction.status == JobStatus::Success);
        AUDEX_CHECK(t, o.summary.verification.status == JobStatus::Warning);
        AUDEX_EQUAL(t, o.log.count(u"Lookup failed"_s), failure ? 2 : 0);
    }
}

AUDEX_TEST("rip job: the log tells whether the drive reads accurately")
{
    for (const bool accurate : {true, false}) {
        const QTemporaryDir dir;
        RipRequest rq = request(testDisc(), dir, false);
        rq.stream = {accurate ? Rip::Feature::Yes : Rip::Feature::No, true, accurate ? 0 : 12};
        rq.noCache = true;
        rq.options.cacheDefeat = false;
        const Outcome o = run(rq);
        AUDEX_CHECK(t, o.finished && o.summary.completed);
        AUDEX_CHECK(t, o.summary.extraction.status == (accurate ? JobStatus::Success : JobStatus::Warning));
        AUDEX_CHECK_MSG(t, o.log.contains(accurate ? u"Accurate stream         : Yes (measured"_s : u"Accurate stream         : No (measured"_s), o.log);
        AUDEX_CHECK_MSG(t, o.log.contains(u"Defeat audio cache      : No (not needed"_s), o.log);
    }
}

AUDEX_TEST("rip job: canceled while another reader has the drive")
{
    const QTemporaryDir dir;
    const QTemporaryDir devices;
    const QString node = devices.filePath(u"sr0"_s);
    QFile f(node);
    AUDEX_CHECK(t, f.open(QIODevice::WriteOnly));
    f.close();
    const DriveLock busy = DriveLock::acquireAlone(node);
    RipRequest rq = request(testDisc(), dir, false);
    rq.drive = DriveEntry{node, u"busy drive"_s};
    const Outcome o = run(rq, {.status = {}, .message = [](RipJob &job, const QString &text) {
                                   if (text.contains(u"busy drive"))
                                       job.cancel();
                               }});
    AUDEX_CHECK(t, busy.isLocked() && o.finished);
    AUDEX_CHECK(t, o.summary.canceled && !o.summary.completed && o.summary.error.isEmpty());
    AUDEX_CHECK(t, o.summary.extraction.status == JobStatus::Canceled && o.summary.output.status == JobStatus::Canceled);
    AUDEX_CHECK(t, o.files.isEmpty());
}

AUDEX_TEST("rip job: canceled at any point, no broken file is left")
{
    const SimulatedDisc &disc = testDisc();
    const Drive drive;
    Databases db(disc.toc, disc.audio);
    enum class Point {
        Lookup,
        FirstRead,
        SecondRead,
        ImagePatch
    };
    struct Case {
        Point point;
        bool image;
    };
    for (const Case &c : {Case{Point::Lookup, false},
                          Case{Point::FirstRead, false},
                          Case{Point::FirstRead, true},
                          Case{Point::SecondRead, false},
                          Case{Point::SecondRead, true},
                          Case{Point::ImagePatch, true}}) {
        const QString where = u"point %1, %2"_s.arg(int(c.point)).arg(c.image ? u"image"_s : u"tracks"_s);
        db.requests.clear();
        db.onRequest = {};
        const QTemporaryDir dir;
        bool reached = false;
        const auto cancel = [&reached](RipJob &job) {
            reached = true;
            job.cancel();
        };
        Hooks hooks;
        hooks.status = [&](RipJob &job, int track, Rip::SegmentStatus status) {
            if ((c.point == Point::FirstRead && track == 1) || (c.point == Point::SecondRead && status == Rip::SegmentStatus::Rereading))
                cancel(job);
        };
        hooks.message = [&](RipJob &job, const QString &text) {
            if (c.point == Point::ImagePatch && text.startsWith(u"Writing the tracks read again"))
                cancel(job);
        };
        const Outcome o = run(request(disc, dir, c.image), hooks, [&](RipJob &job) {
            if (c.point == Point::Lookup)
                db.onRequest = [&] {
                    cancel(job);
                };
        });

        AUDEX_CHECK_MSG(t, o.finished && reached, where);
        AUDEX_CHECK_MSG(t, o.summary.canceled && !o.summary.completed, where);
        AUDEX_CHECK_MSG(t, o.summary.output.status == JobStatus::Canceled, where);
        AUDEX_CHECK_MSG(t, o.summary.verification.status == JobStatus::Skipped, where);
        AUDEX_CHECK_MSG(t, o.files.contains(u"rip.log"_s), where); // written for a canceled rip as well
        if (c.point == Point::Lookup)
            AUDEX_CHECK_MSG(t, db.requests.size() == 1 && o.files.size() == 1, where + u": "_s + o.files.join(u' '));

        // a track that was complete may stay, everything else is gone
        for (const QString &name : o.files) {
            if (name == u"rip.log")
                continue;
            if (c.image) {
                // the image with the first read of track 2, as the error says
                AUDEX_CHECK_MSG(t, c.point == Point::ImagePatch && name == u"disc.wav", where + u": "_s + name);
                AUDEX_CHECK_MSG(t, audioOf(dir, name).size() == testAudio().size(), where);
                AUDEX_CHECK_MSG(t, o.summary.error.contains(u"still contains their first read"_s), o.summary.error);
            } else {
                const int track = name.section(u'.', 0, 0).toInt();
                AUDEX_CHECK_MSG(t, name == u"%1.wav"_s.arg(track), where + u": "_s + name);
                AUDEX_CHECK_MSG(t, audioOf(dir, name) == drive.audio(track), where + u": "_s + name);
            }
        }
        if (c.point == Point::ImagePatch)
            AUDEX_CHECK_MSG(t, o.files.contains(u"disc.wav"_s), where);
    }
}

AUDEX_TEST("rip job: a drive that is gone or stops answering ends the rip")
{
    const SimulatedDisc &disc = testDisc();
    for (const bool unplugged : {true, false}) {
        DriveModel model;
        if (unplugged)
            model.unpluggedAfterCommands = 40;
        else {
            model.stallsAfterTimeouts = 1;
            model.overreadTimesOut = true;
        }
        const Drive drive(model);
        const Databases db(disc.toc, disc.audio);
        const QTemporaryDir dir;
        RipRequest rq = request(disc, dir, false);
        rq.options.overread = !unplugged; // the lead-out read is the command without an answer
        const Outcome o = run(rq);

        AUDEX_CHECK(t, o.finished && !o.summary.completed && !o.summary.canceled);
        AUDEX_CHECK_MSG(t, o.summary.error.contains(unplugged ? u"disconnected"_s : u"stopped answering"_s), o.summary.error);
        AUDEX_CHECK(t, o.summary.extraction.status == JobStatus::Failed);
        AUDEX_CHECK(t, o.summary.verification.status == JobStatus::Skipped);
        AUDEX_CHECK_MSG(t, o.log.contains(o.summary.error), o.log);
        // it is left alone until it is switched off and on
        AUDEX_CHECK(t, isDriveStalled(QString::fromLatin1(DemoDriveId)) == !unplugged);
        for (const QString &name : o.files) {
            const int track = name.section(u'.', 0, 0).toInt();
            AUDEX_CHECK_MSG(t, name == u"rip.log" || (name == u"%1.wav"_s.arg(track) && audioOf(dir, name) == drive.audio(track)), name);
        }
    }
}
