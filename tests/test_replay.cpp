/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The drive test and the engine with recordings of real drives. In tests/
// recordings the reads of most sectors are left out, and of the drive tests
// the measuring of the read offset, which needs the audio.

#include "test_framework.h"

#include "replayeddrive.h"

#include "core/cdg.h"
#include "core/drivefeatures.h"
#include "core/ripengine.h"
#include "device/mmc.h"
#include "device/mmcsectorreader.h"

using namespace Audex;
using namespace Qt::StringLiterals;

namespace
{

QString recording(const char *name)
{
    return QStringLiteral(AUDEX_TEST_RECORDINGS_DIR) + u'/' + QString::fromLatin1(name);
}

QByteArray expectedAudio(int firstLba, int lastLba, int offset)
{
    QByteArray audio;
    for (int lba = firstLba; lba <= lastLba + 1 + offset / Cdda::SamplesPerSector; ++lba)
        audio += ReplayedDrive::audio(lba);
    return audio.mid(offset * Cdda::BytesPerSample, qsizetype(lastLba - firstLba + 1) * Cdda::SectorBytes);
}

}

AUDEX_TEST("replay: the test of real drives")
{
    using Rip::Feature;
    struct Case {
        const char *file;
        QString model;
        int leadOut;
        Feature leadIn;
        int rwShift;
        bool c2; // advertised
        bool c2Works;
        QString stalledAfter;
    };
    const Case cases[] = {
        {"hl-dt-st-ct21n-test.log", u"BDDVDRW CT21N"_s, 194438, Feature::Yes, 1, false, false, {}},
        {"hp-ds8a5lh-test.log", u"DVD A DS8A5LH"_s, 226097, Feature::No, 0, true, true, {}},
        // reads with C2 pointers hang it
        {"slimtype-da8a5sh-test.log", u"DVD A DA8A5SH"_s, 186105, Feature::No, 0, true, false, u"c2"_s},
    };
    for (const Case &c : cases) {
        ReplayedDrive drive(recording(c.file));
        AUDEX_CHECK_MSG(t, drive.recorded() > 0, recording(c.file));
        QString error;
        const auto inquiry = Mmc::readInquiry(drive, &error);
        const auto capabilities = Mmc::readCapabilities(drive, &error);
        const auto toc = Mmc::readToc(drive, &error);
        AUDEX_CHECK_MSG(t, inquiry && capabilities && toc, c.model + u' ' + error);
        if (!inquiry || !capabilities || !toc)
            continue;
        AUDEX_EQUAL(t, inquiry->model, c.model);
        AUDEX_EQUAL(t, toc->leadOutLba, c.leadOut);
        AUDEX_CHECK_MSG(t, capabilities->c2Pointers == c.c2, c.model);

        Mmc::MmcSectorReader reader(drive, capabilities->c2Pointers, inquiry->model);
        const Rip::DriveFeatures f = Rip::detectDriveFeatures(reader, *toc);
        // the times only fit if the commands do
        const QString where = c.model + u", %1 of %2 commands unlike the recording"_s.arg(drive.unlikeRecorded).arg(drive.commands);
        AUDEX_CHECK_MSG(t, f.burstSectors == 27, where);
        AUDEX_CHECK_MSG(t, f.caching == Feature::No, where);
        AUDEX_CHECK_MSG(t, f.accurateStream == Feature::Yes, where);
        AUDEX_CHECK_MSG(t, f.subchannelQ == Feature::Yes, where);
        AUDEX_CHECK_MSG(t, f.rwSubchannel == Feature::Yes && f.rwShift == c.rwShift, where);
        AUDEX_CHECK_MSG(t, f.leadIn == c.leadIn && f.leadOut == Feature::No, where);
        AUDEX_CHECK_MSG(t, f.c2Supported == c.c2Works, where);
        AUDEX_CHECK_MSG(t, f.driveStalled == !c.stalledAfter.isEmpty() && f.stalledAfter == c.stalledAfter, where);
    }
}

AUDEX_TEST("replay: a rip with two sectors that differ from read to read")
{
    ReplayedDrive drive(recording("slimtype-da8a5sh-rip.log"));
    Mmc::MmcSectorReader reader(drive, false, u"replay"_s);
    Rip::RipOptions options;
    options.readOffset = 6;
    options.burstSectors = 27;
    options.cacheDefeat = true;
    options.cacheDefeatReads = 1;
    const QList<Rip::Segment> segments{{1, 38700, 38849}, {2, 51650, 51799}};
    QList<QByteArray> audio(segments.size());
    Rip::RipCallbacks callbacks;
    callbacks.write = [&audio](int segment, QByteArrayView pcm) {
        audio[segment] += pcm;
        return true;
    };
    Rip::RipEngine engine(reader, {0, 186105}, options, callbacks);
    const Rip::RipResult result = engine.run(segments);
    AUDEX_CHECK_MSG(t, result.completed, result.error.toString());
    AUDEX_EQUAL(t, drive.failedReads, 0);

    // the first read of both was the wrong one
    const QList<int> recovered{38774, 51726};
    for (int i = 0; i < int(segments.size()) && result.completed; ++i) {
        const Rip::Segment &s = segments.at(i);
        AUDEX_EQUAL(t, result.segments.at(i).passMismatches, 1);
        AUDEX_CHECK(t, result.segments.at(i).suspicious.isEmpty());
        QByteArray expected = expectedAudio(s.firstLba, s.lastLba, options.readOffset);
        const qsizetype at = qsizetype(recovered.at(i) - s.firstLba) * Cdda::SectorBytes - options.readOffset * Cdda::BytesPerSample;
        expected.replace(at, Cdda::SectorBytes, ReplayedDrive::audio(recovered.at(i), 1));
        AUDEX_EQUAL_DATA(t, audio.at(i), expected);
    }
}

AUDEX_TEST("replay: a drive that fails at the lead-out and with the raw sub-channel")
{
    ReplayedDrive drive(recording("hl-dt-st-ct21n-rip.log"));
    Mmc::MmcSectorReader reader(drive, false, u"replay"_s);
    Rip::RipOptions options;
    options.readOffset = 1457;
    options.overread = true;
    options.burstSectors = 27;
    options.cacheDefeat = false;
    QByteArray audio;
    Rip::RipCallbacks callbacks;
    callbacks.write = [&audio](int, QByteArrayView pcm) {
        audio += pcm;
        return true;
    };
    Rip::RipEngine engine(reader, {0, 194438}, options, callbacks);
    const Rip::RipResult result = engine.run({{10, 194425, 194437}});
    AUDEX_CHECK_MSG(t, result.completed, result.error.toString());
    AUDEX_EQUAL(t, result.segments.value(0).paddedSectors, 3);
    QByteArray expected = expectedAudio(194425, 194437, options.readOffset);
    const qsizetype readable = 13 * Cdda::SectorBytes - options.readOffset * Cdda::BytesPerSample;
    std::fill(expected.begin() + readable, expected.end(), '\0');
    AUDEX_EQUAL_DATA(t, audio, expected);

    // 2669, 2695 and 4181 fail, each try took the drive 8 s
    Cdda::Toc toc;
    toc.tracks << Cdda::Track{.number = 1, .firstLba = 0, .lastLba = 194437};
    toc.leadOutLba = 194438;
    drive.failedReads = 0;
    const Cdda::CdgExtraction cdg = Cdda::extractCdg(reader, toc, 2640, 4219);
    AUDEX_CHECK_MSG(t, cdg.error.isEmpty(), cdg.error);
    AUDEX_EQUAL(t, cdg.shift, 1);
    AUDEX_EQUAL(t, cdg.unreadableSectors, 3);
    AUDEX_EQUAL(t, drive.failedReads, 3);
}
