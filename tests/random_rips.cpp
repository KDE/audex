/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Random discs, drives, defects and options: every rip is compared with the
// audio of the disc, sector by sector, and so are its checksums. The number of
// a rip is the seed of its random numbers, so a finding can be repeated.
//     audex_random_rips 1 3000   a long run, e.g. after changes to the engine
//     audex_random_rips 632      this rip only
// ctest runs a few of them only, to keep the program working: it takes
// hundreds or thousands to find a mistake in the engine.

#include "core/cdda.h"
#include "core/checksums.h"
#include "core/ripengine.h"
#include "online/ctdb.h"
#include "sim/simulatedsectorreader.h"

#include <QCoreApplication>
#include <QRandomGenerator>
#include <QStringList>
#include <QTextStream>

#include <algorithm>
#include <cstdlib>

using namespace Audex;
using namespace Audex::Rip;
using namespace Audex::Sim;

using namespace Qt::StringLiterals;

namespace
{

struct Checksums {
    quint32 v1 = 0;
    quint32 v2 = 0;
    quint32 ctdb = 0;

    bool operator==(const Checksums &) const = default;
};

class RandomRip
{
public:
    explicit RandomRip(quint32 number)
        : m_random(number)
        , m_disc(randomDisc(number))
        , m_area{m_disc.toc.audioStartLba(), m_disc.toc.audioEndLba()}
        , m_reader(m_disc, randomDrive(number))
    {
        randomOptions();
        randomDefects();
        randomSegments();
    }

    QStringList run();
    QString description() const;

private:
    // One random number per statement: the order of evaluation within an
    // expression is up to the compiler.
    int random(int from, int to)
    {
        return m_random.bounded(from, to + 1);
    }
    bool oneIn(int n)
    {
        return m_random.bounded(n) == 0;
    }

    SimulatedDisc randomDisc(quint32 number);
    DriveModel randomDrive(quint32 number);
    void randomOptions();
    void randomDefects();
    void randomSegments();

    Checksums expectedChecksums(const Segment &segment, int shift) const;
    bool confirms(const SegmentResult &r) const; // what the databases say
    void checkAudio(const SegmentResult &r, const QByteArray &audio, QStringList &findings) const;
    void checkChecksums(const SegmentResult &r, QStringList &findings) const;

    QRandomGenerator m_random;
    const SimulatedDisc m_disc;
    const ReadableArea m_area;
    SimulatedSectorReader m_reader;
    RipOptions m_options;
    QList<Segment> m_segments;
    int m_unreadable = 0; // defects
    int m_noisy = 0;
    int m_knownShift = 0; // the pressing the databases know, 0: this disc
    bool m_knownByCtdb = false; // instead of AccurateRip
};

SimulatedDisc RandomRip::randomDisc(quint32 number)
{
    QList<int> tracks(random(1, 5));
    for (int &sectors : tracks)
        sectors = random(20, 170);
    const int hiddenTrack = oneIn(3) ? random(1, 120) : 0;
    const bool enhancedCd = oneIn(6);
    return SimulatedDisc::generate(tracks, hiddenTrack, number, enhancedCd);
}

DriveModel RandomRip::randomDrive(quint32 number)
{
    DriveModel drive;
    drive.seed = number;
    drive.readOffset = oneIn(4) ? 0 : random(-2000, 2000);
    drive.leadInReadable = oneIn(2);
    drive.leadOutReadable = oneIn(2);
    drive.cacheSectors = oneIn(2) ? random(1, 1 + (m_area.endLba - m_area.firstLba) / 8) : 0;
    drive.cacheSegments = random(1, 3);
    drive.maxSectorsPerRead = random(1, 30);
    drive.c2Capable = oneIn(2);
    return drive;
}

void RandomRip::randomOptions()
{
    m_options.mode = oneIn(3) ? ReadMode::Fast : ReadMode::Secure;
    m_options.verifyFirst = oneIn(2);
    m_options.readOffset = m_reader.model().readOffset;
    m_options.overread = oneIn(2);
    m_options.useC2 = oneIn(2);
    m_options.secureWindow = random(1, 80);
    m_options.burstSectors = oneIn(2) ? 0 : random(1, 30);
    // the cache keeps at least what the last command read
    m_options.cacheDefeatDistance = std::max(m_reader.model().cacheSectors, m_reader.maxSectorsPerRead()) + random(1, 20);
    m_options.cacheDefeatReads = 1 + m_reader.model().cacheSegments;
    m_options.ctdbShiftRange = oneIn(2) ? 0 : random(1, Ctdb::ShiftRange);
    for (int pressings = random(0, 2); pressings > 0; --pressings)
        m_options.accurateRipShifts << random(-AccurateRipShiftRange, AccurateRipShiftRange);
    m_knownShift = oneIn(2) ? 0 : m_options.accurateRipShifts.value(0);
    m_knownByCtdb = oneIn(2);
}

void RandomRip::randomDefects()
{
    // The borders of the tracks are where mistakes hide: every other defect
    // goes there.
    QList<int> borders{m_area.endLba};
    for (int track : m_disc.toc.audioTrackNumbers())
        borders << m_disc.toc.track(track)->firstLba;

    for (int defects = random(0, 11); defects > 0; --defects) {
        int lba = random(m_area.firstLba, m_area.endLba - 1);
        if (oneIn(2)) {
            const int border = borders.at(random(0, int(borders.size()) - 1));
            lba = std::clamp(border + random(-12, 11), m_area.firstLba, m_area.endLba - 1);
        }
        if (oneIn(2)) {
            m_reader.addDefect(lba, Defect(DefectKind::Unreadable, oneIn(3) ? 1.0 : 0.4));
            ++m_unreadable;
        } else {
            m_reader.addDefect(lba, Defect(DefectKind::Noisy, random(5, 45) / 100.0, 4));
            ++m_noisy;
        }
    }
}

void RandomRip::randomSegments()
{
    const Cdda::Toc &toc = m_disc.toc;
    const int first = toc.firstAudioTrackNumber();
    const int last = toc.lastAudioTrackNumber();
    const int hiddenTrackEnd = toc.track(first)->firstLba;
    if (hiddenTrackEnd > 0 && oneIn(2)) {
        Segment s;
        s.lastLba = hiddenTrackEnd - 1;
        s.accurateRip = false;
        m_segments << s;
    }
    const bool allTracks = !oneIn(3);
    for (int track : toc.audioTrackNumbers()) {
        if (!allTracks && track != last && oneIn(3))
            continue;
        Segment s;
        s.trackNumber = track;
        s.firstLba = toc.track(track)->firstLba;
        s.lastLba = toc.track(track)->lastLba;
        s.accurateRipFirst = track == first;
        s.accurateRipLast = track == last;
        s.ctdbSkipFirst = s.accurateRipFirst ? Ctdb::StrideSamples : 0;
        s.ctdbSkipLast = s.accurateRipLast ? Ctdb::skipLast(toc) : 0;
        m_segments << s;
    }
    if (oneIn(2)) {
        QMap<int, int> index00;
        for (int track : toc.audioTrackNumbers()) {
            if (track == first || oneIn(2))
                continue;
            const int longest = std::min(150, toc.track(track - 1)->sectorCount() - 1);
            index00[track] = toc.track(track)->firstLba - random(1, longest);
        }
        keepPregapsWithTrack(m_segments, index00, first);
    }
}

Checksums RandomRip::expectedChecksums(const Segment &s, int shift) const
{
    constexpr int Margin = 12; // sectors, more than any shift
    const QByteArray audio = expectedAudio(m_reader, s.checksumFirst() - Margin, s.checksumLast() + Margin, m_options.readOffset, m_options.overread, m_area);
    const qsizetype start = (qsizetype(Margin) * Cdda::SamplesPerSector + shift) * Cdda::BytesPerSample;
    const QByteArrayView window = QByteArrayView(audio).sliced(start, s.checksumByteCount());
    const qint64 samples = s.checksumByteCount() / Cdda::BytesPerSample;
    AccurateRipChecksum accurateRip(samples, s.accurateRipFirst, s.accurateRipLast);
    ClippedCrc32 ctdb(samples, s.ctdbSkipFirst, s.ctdbSkipLast);
    accurateRip.update(window);
    ctdb.update(window);
    return {accurateRip.v1(), accurateRip.v2(), ctdb.value()};
}

bool RandomRip::confirms(const SegmentResult &r) const
{
    if (!r.suspicious.isEmpty())
        return false;
    const Checksums known = expectedChecksums(r.segment, m_knownShift);
    if (m_knownShift == 0)
        return m_knownByCtdb ? r.ctdbCrc == known.ctdb : r.accurateRipV2 == known.v2;
    const ShiftedChecksums &pressing = r.accurateRipShifted.at(0);
    return m_knownByCtdb ? pressing.ctdb == known.ctdb : pressing.v2 == known.v2;
}

QStringList RandomRip::run()
{
    QStringList findings;
    QList<QByteArray> audio(m_segments.size());
    bool suspicious = false; // also in what only the shifted checksums need
    bool cacheDefeated = true;

    RipCallbacks callbacks;
    callbacks.write = [&audio](int segment, QByteArrayView pcm) {
        audio[segment].append(pcm);
        return true;
    };
    callbacks.verify = [this](int, const SegmentResult &r) {
        return confirms(r);
    };
    callbacks.discard = [&audio](int segment) {
        audio[segment].clear();
        return true;
    };
    callbacks.progress = [&findings](qint64 done, qint64 total, int, qint64) {
        if (done > total)
            findings << u"progress: %1 of %2 sectors"_s.arg(done).arg(total);
    };
    callbacks.log = [&](LogLevel, const QString &message) {
        suspicious = suspicious || message.startsWith(u"Suspicious position"_s);
        cacheDefeated = cacheDefeated && !message.contains(u"may be served from the drive cache"_s);
    };
    RipEngine engine(m_reader, m_area, m_options, std::move(callbacks));
    const RipResult result = engine.run(m_segments);
    if (!result.completed)
        return findings << u"not completed: "_s + result.error.toEnglish();

    // the engine cannot tell a wrong sector from the cache, and says so
    if (!cacheDefeated && m_reader.model().cacheSectors > 0)
        return findings;

    for (qsizetype i = 0; i < m_segments.size(); ++i) {
        const SegmentResult &r = result.segments.at(i);
        checkAudio(r, audio.at(i), findings);
        if (!suspicious && r.segment.accurateRip && (m_options.mode == ReadMode::Secure || m_noisy == 0))
            checkChecksums(r, findings);
    }
    return findings;
}

void RandomRip::checkAudio(const SegmentResult &r, const QByteArray &audio, QStringList &findings) const
{
    const Segment &s = r.segment;
    const QString track = u"track %1: "_s.arg(s.trackNumber);
    if (audio.size() != s.byteCount() || r.bytesWritten != s.byteCount()) {
        findings << track + u"%1 bytes written, %2 reported, %3 expected"_s.arg(audio.size()).arg(r.bytesWritten).arg(s.byteCount());
        return;
    }
    if (r.crc32 != Crc32::compute(audio))
        findings << track + u"copy CRC"_s;

    QSet<int> reported; // a drive sector is in two of the disc with a read offset
    for (const SuspiciousPosition &p : r.suspicious) {
        reported << p.lba - 1 << p.lba << p.lba + 1;
        if (p.lba < s.firstLba || p.lba > s.lastLba)
            findings << track + u"suspicious position %1 outside"_s.arg(p.lba);
    }
    // reading once does not find a wrong sector, unless the drive reports it
    if (m_options.mode == ReadMode::Fast && m_noisy > 0 && !(m_options.useC2 && m_reader.model().c2Capable))
        return;
    const QByteArray expected = expectedAudio(m_reader, s.firstLba, s.lastLba, m_options.readOffset, m_options.overread, m_area);
    for (int lba = s.firstLba; lba <= s.lastLba; ++lba) {
        const qsizetype at = qsizetype(lba - s.firstLba) * Cdda::SectorBytes;
        if (!reported.contains(lba) && QByteArrayView(audio).sliced(at, Cdda::SectorBytes) != QByteArrayView(expected).sliced(at, Cdda::SectorBytes))
            findings << track + u"wrong sector %1 not reported"_s.arg(lba);
    }
}

void RandomRip::checkChecksums(const SegmentResult &r, QStringList &findings) const
{
    const Segment &s = r.segment;
    const auto check = [&](const QString &what, int shift, const Checksums &checksums) {
        if (checksums != expectedChecksums(s, shift))
            findings << u"track %1: %2, shift %3"_s.arg(s.trackNumber).arg(what).arg(shift);
    };
    check(u"checksums"_s, 0, {r.accurateRipV1, r.accurateRipV2, r.ctdbCrc});
    for (const ShiftedChecksums &c : r.accurateRipShifted)
        check(u"checksums of a pressing"_s, c.shift, {c.v1, c.v2, c.ctdb});

    const int range = m_options.ctdbShiftRange;
    const qint64 window = s.checksumByteCount() - qint64(s.ctdbSkipFirst + s.ctdbSkipLast) * Cdda::BytesPerSample;
    if (range == 0 || window < Cdda::BytesPerSample)
        return;
    const QList<quint32> sliding = slidingCrc32(r.ctdbCrc, window, r.ctdbHead, r.ctdbTail, range);
    for (int shift : {-range, range / 3, range})
        if (sliding.value(shift + range) != expectedChecksums(s, shift).ctdb)
            findings << u"track %1: CTDB CRC moved by %2"_s.arg(s.trackNumber).arg(shift);
}

QString RandomRip::description() const
{
    QStringList segments;
    for (const Segment &s : m_segments)
        segments << u"%1 (%2-%3)"_s.arg(s.trackNumber).arg(s.firstLba).arg(s.lastLba);
    QStringList l{u"tracks "_s + segments.join(u", "_s)};
    l << (m_options.mode == ReadMode::Fast ? u"fast"_s : m_options.verifyFirst ? u"secure, confirmed tracks kept"_s : u"secure"_s);
    if (m_options.useC2 && m_reader.model().c2Capable)
        l << u"C2"_s;
    if (m_options.overread)
        l << u"overread"_s;
    l << u"offset %1"_s.arg(m_options.readOffset);
    for (int shift : m_options.accurateRipShifts)
        l << u"pressing %1"_s.arg(shift);
    l << u"%1 knows %2"_s.arg(m_knownByCtdb ? u"CTDB"_s : u"AccurateRip"_s, m_knownShift == 0 ? u"the disc"_s : u"pressing %1"_s.arg(m_knownShift));
    l << u"%1 unreadable and %2 noisy sectors"_s.arg(m_unreadable).arg(m_noisy);
    return l.join(u", "_s);
}

}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    const QStringList arguments = app.arguments().mid(1);
    const quint32 first = arguments.value(0).toUInt();
    const quint32 last = arguments.size() > 1 ? arguments.at(1).toUInt() : first;
    if (arguments.size() > 2 || first == 0 || last < first) {
        out << "Usage: audex_random_rips <first> [<last>]" << Qt::endl;
        return EXIT_FAILURE;
    }

    int failed = 0;
    for (quint32 number = first; number <= last; ++number) {
        RandomRip rip(number);
        const QStringList findings = rip.run();
        if (findings.isEmpty())
            continue;
        ++failed;
        out << "FAIL rip " << number << ": " << rip.description() << Qt::endl;
        for (const QString &finding : findings)
            out << "     " << finding << Qt::endl;
    }
    out << last - first + 1 << " rip(s), " << failed << " failure(s)" << Qt::endl;
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
