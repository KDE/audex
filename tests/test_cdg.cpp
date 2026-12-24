/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// CD+G: R-W sub-channel packs, their interleave on the disc and the
// extraction through the simulated drive.

#include "test_framework.h"

#include "core/cdg.h"
#include "core/subchannel.h"
#include "sim/simulatedsectorreader.h"

#include <QRandomGenerator>

#include <algorithm>
#include <utility>

using namespace Audex;
using namespace Audex::Sim;
using namespace Qt::StringLiterals;

namespace
{

// graphics packs (tile blocks, color tables...) with a few empty ones between
QByteArray karaoke(int sectors, quint32 seed)
{
    static const char instructions[] = {1, 2, 6, 20, 24, 28, 30, 31, 38};
    QRandomGenerator rng(seed);
    QByteArray packs(qsizetype(sectors) * Cdda::SubcodeBytes, '\0');
    for (qsizetype p = 0; p < packs.size() / Cdda::CdgPackBytes; ++p) {
        if (rng.bounded(5) == 0)
            continue; // empty pack
        char *pack = packs.data() + p * Cdda::CdgPackBytes;
        pack[0] = 0x09;
        pack[1] = instructions[rng.bounded(int(sizeof(instructions)))];
        for (int i = 2; i < Cdda::CdgPackBytes; ++i)
            pack[i] = char(rng.bounded(64));
    }
    return packs;
}

// The last 4 symbols of every pack: the remainder of the others divided by
// (x + 1)(x + a)(x + a^2)(x + a^3) over GF(2^6), x^6 + x + 1, a = 2
void addParity(QByteArray &packs)
{
    const auto multiply = [](int a, int b) {
        int product = 0;
        for (; b > 0; b >>= 1) {
            if (b & 1)
                product ^= a;
            a <<= 1;
            if (a & 0x40)
                a ^= 0x43;
        }
        return product;
    };
    QList<int> generator{1};
    for (int i = 0, root = 1; i < 4; ++i, root = multiply(root, 2)) {
        generator.append(0);
        for (qsizetype k = generator.size() - 1; k > 0; --k)
            generator[k] ^= multiply(generator.at(k - 1), root);
    }
    for (qsizetype p = 0; p < packs.size(); p += Cdda::CdgPackBytes) {
        char *pack = packs.data() + p;
        QList<int> rest(24, 0);
        for (int i = 0; i < 20; ++i)
            rest[i] = pack[i];
        for (int i = 0; i < 20; ++i)
            for (int k = 4; k >= 0; --k)
                rest[i + k] ^= multiply(rest.at(i), generator.at(k));
        for (int i = 20; i < 24; ++i)
            pack[i] = char(rest.at(i));
    }
}

SimulatedDisc cdgDisc(bool parity = false)
{
    SimulatedDisc disc = SimulatedDisc::generate({600, 500, 400}, 0, 11);
    disc.cdg = karaoke(disc.toc.audioEndLba(), 5);
    if (parity)
        addParity(disc.cdg);
    return disc;
}

QByteArray slice(const QByteArray &packs, int firstLba, int lastLba)
{
    return packs.mid(qsizetype(firstLba) * Cdda::SubcodeBytes, qsizetype(lastLba - firstLba + 1) * Cdda::SubcodeBytes);
}

}

AUDEX_TEST("CD+G: interleave and de-interleave are inverse, the scramble included")
{
    const QByteArray packs = karaoke(20, 3);
    const QByteArray onDisc = Cdda::interleaveCdg(packs);
    AUDEX_CHECK(t, onDisc != packs);
    // symbol 18 of pack 0 is swapped to position 1, which is delayed by one pack
    AUDEX_EQUAL(t, int(onDisc.at(1 * Cdda::CdgPackBytes + 1)), int(packs.at(18)));
    // the last 7 packs lack the symbols of later packs
    const QByteArray back = Cdda::deinterleaveCdg(onDisc);
    const qsizetype full = packs.size() - 7 * Cdda::CdgPackBytes;
    AUDEX_EQUAL_DATA(t, back.first(full), packs.first(full));
    AUDEX_EQUAL(t, Cdda::cdgGraphicsPacks(back.first(full)), Cdda::cdgGraphicsPacks(packs.first(full)));
    AUDEX_CHECK(t, Cdda::cdgGraphicsPacks(onDisc) < Cdda::cdgGraphicsPacks(packs) / 4);
}

AUDEX_TEST("CD+G: the parity of a pack finds wrong symbols and corrects two")
{
    QByteArray packs = karaoke(50, 7);
    addParity(packs);
    QRandomGenerator rng(8);
    int missed = 0;
    int miscorrected = 0;
    for (qsizetype p = 0; p < packs.size(); p += Cdda::CdgPackBytes) {
        const QByteArray pack = packs.mid(p, Cdda::CdgPackBytes);
        AUDEX_CHECK(t, Cdda::cdgParityValid(pack));
        // P and Q are not part of it
        QByteArray withPq = pack;
        withPq[3] = char(withPq.at(3) | 0xC0);
        AUDEX_CHECK(t, Cdda::cdgParityValid(withPq));

        for (int errors = 1; errors <= 3; ++errors) {
            QByteArray wrong = pack;
            const int at = int(rng.bounded(Cdda::CdgPackBytes));
            for (int i = 0; i < errors; ++i)
                wrong[(at + 5 * i) % Cdda::CdgPackBytes] ^= char(1 + rng.bounded(63));
            missed += Cdda::cdgParityValid(wrong) ? 1 : 0;
            for (int allowed = 1; allowed <= 2; ++allowed) {
                QByteArray corrected = wrong;
                const bool ok = Cdda::correctCdgPack(corrected.data(), allowed);
                if (errors <= allowed)
                    AUDEX_CHECK(t, ok && corrected == pack);
                else if (allowed == 1)
                    AUDEX_CHECK(t, !ok && corrected == wrong);
                else
                    miscorrected += ok ? 1 : 0; // three look like two sometimes
            }
        }
    }
    AUDEX_EQUAL(t, missed, 0);
    AUDEX_CHECK_MSG(t, miscorrected < 30, QString::number(miscorrected)); // of 200
}

AUDEX_TEST("CD+G: with parity one read is enough")
{
    const SimulatedDisc original = cdgDisc(true);
    const int last = original.toc.audioEndLba() - 1;
    SimulatedDisc damaged = original; // errors on the disc: the same in every read
    for (qsizetype p = 40; p < damaged.cdg.size() / Cdda::CdgPackBytes; p += 97) {
        damaged.cdg.data()[p * Cdda::CdgPackBytes + p % 24] ^= 0x15;
        if (p % 2 == 0)
            damaged.cdg.data()[p * Cdda::CdgPackBytes + (p + 9) % 24] ^= 0x2A;
    }

    struct Case {
        const char *name;
        const SimulatedDisc &disc;
        double errorRate;
        int errorSymbols;
        bool corrected; // with the parity
        bool again; // sectors have to be read again
    };
    for (const Case &c : {Case{"clean", original, 0, 0, false, false},
                          Case{"single wrong symbols", original, 0.02, 1, true, false},
                          Case{"wrong blocks", original, 0.02, 60, true, true},
                          Case{"errors on the disc", damaged, 0, 0, true, true}}) {
        for (const bool deinterleaved : {false, true}) {
            DriveModel model;
            model.subchannelShift = 1;
            model.rwDeinterleaved = deinterleaved;
            model.rwErrorRate = c.errorRate;
            model.rwErrorSymbols = c.errorSymbols;
            SimulatedSectorReader reader(c.disc, model);
            QList<Cdda::CdgProgress> reports;
            const Cdda::CdgExtraction x = Cdda::extractCdg(reader, c.disc.toc, 10, last - 10, {}, {}, [&reports](const Cdda::CdgProgress &p) {
                reports << p;
            });

            const QString where = QString::fromLatin1(c.name) + (deinterleaved ? u", de-interleaved"_s : QString());
            AUDEX_CHECK_MSG(t, x.parity && x.found && x.error.isEmpty(), where);
            AUDEX_CHECK_MSG(t, x.deinterleavedByDrive == deinterleaved, where);
            AUDEX_CHECK_MSG(t, x.unresolvedSectors == 0 && x.unreadableSectors == 0, where);
            AUDEX_CHECK_MSG(t, (x.correctedPacks > 0) == c.corrected || c.errorSymbols > 1, where + u' ' + QString::number(x.correctedPacks));
            AUDEX_CHECK_MSG(t, x.packs == slice(original.cdg, 10, last - 10), where);
            if (!c.again)
                AUDEX_CHECK_MSG(t, x.rereadSectors < 10, where + u' ' + QString::number(x.rereadSectors)); // two in one pack

            qint64 done = 0;
            bool steady = !reports.isEmpty();
            for (const Cdda::CdgProgress &p : std::as_const(reports)) {
                steady = steady && p.pass != 2 && p.done >= done && p.total == reports.first().total;
                done = p.done;
            }
            AUDEX_CHECK_MSG(t, steady && done == reports.last().total, where); // ends at 100 %
        }
    }
}

AUDEX_TEST("CD+G: a fill pattern without parity is no error")
{
    SimulatedDisc disc = cdgDisc(true);
    const int last = disc.toc.audioEndLba() - 1;
    std::fill(disc.cdg.begin() + 500 * Cdda::SubcodeBytes, disc.cdg.end(), char(0x08)); // most of the disc
    for (const double errorRate : {0.0, 0.02}) {
        DriveModel model;
        model.rwErrorRate = errorRate;
        SimulatedSectorReader reader(disc, model);
        const Cdda::CdgExtraction x = Cdda::extractCdg(reader, disc.toc, 0, last - 10);
        AUDEX_CHECK(t, x.found && x.parity && x.error.isEmpty());
        AUDEX_CHECK(t, (x.rereadSectors == 0) == (errorRate == 0));
        AUDEX_EQUAL(t, x.unresolvedSectors, 0);
        AUDEX_EQUAL_DATA(t, x.packs, slice(disc.cdg, 0, last - 10));
    }
}

AUDEX_TEST("CD+G: detection")
{
    SimulatedSectorReader withCdg(cdgDisc(), DriveModel{});
    AUDEX_CHECK(t, Cdda::detectCdg(withCdg, withCdg.disc().toc));

    const auto plain = SimulatedDisc::generate({600, 500}, 0, 12);
    SimulatedSectorReader withoutCdg(plain, DriveModel{});
    AUDEX_CHECK(t, !Cdda::detectCdg(withoutCdg, plain.toc));

    DriveModel noRw;
    noRw.rwSubchannel = false;
    SimulatedSectorReader cannot(cdgDisc(), noRw);
    AUDEX_CHECK(t, !Cdda::detectCdg(cannot, cannot.disc().toc));
}

AUDEX_TEST("CD+G: extraction corrects the shift and de-interleaves when the drive does not")
{
    const SimulatedDisc disc = cdgDisc();
    for (const int shift : {0, 2, -3}) {
        for (const bool deinterleaved : {false, true}) {
            DriveModel model;
            model.subchannelShift = shift;
            model.rwDeinterleaved = deinterleaved;
            SimulatedSectorReader reader(disc, model);
            const Cdda::Track *track = disc.toc.track(2);
            const Cdda::CdgExtraction x = Cdda::extractCdg(reader, disc.toc, track->firstLba, track->lastLba);

            AUDEX_CHECK_MSG(t, x.error.isEmpty(), x.error);
            AUDEX_CHECK(t, x.found);
            AUDEX_CHECK(t, x.shiftMeasured);
            AUDEX_EQUAL(t, x.shift, shift);
            AUDEX_CHECK(t, x.deinterleavedByDrive == deinterleaved);
            AUDEX_EQUAL_DATA(t, x.packs, slice(disc.cdg, track->firstLba, track->lastLba));
        }
    }
}

AUDEX_TEST("CD+G: extraction of the whole disc, at its end and with read errors")
{
    const SimulatedDisc disc = cdgDisc();
    DriveModel model;
    model.rwErrorRate = 0.02;
    model.subchannelShift = 1;
    SimulatedSectorReader reader(disc, model);
    const int last = disc.toc.audioEndLba() - 1;
    const Cdda::CdgExtraction x = Cdda::extractCdg(reader, disc.toc, 0, last);

    AUDEX_CHECK(t, x.found && x.error.isEmpty());
    AUDEX_CHECK_MSG(t, x.rereadSectors > 0 && x.unresolvedSectors == 0, QString::number(x.rereadSectors) + u'/' + QString::number(x.unresolvedSectors));
    // Sector 0 comes with LBA -1 on this drive, which is not read (lead-in);
    // the last 7 packs need data behind the disc. Compare in between.
    const QByteArray expected = slice(disc.cdg, 1, last - 2);
    AUDEX_EQUAL_DATA(t, x.packs.mid(Cdda::SubcodeBytes, expected.size()), expected);
}

AUDEX_TEST("CD+G: unreadable sectors cost their own packs only")
{
    for (const int shift : {0, 2}) {
        for (const bool deinterleaved : {false, true}) {
            const SimulatedDisc disc = cdgDisc(shift == 0); // with and without parity
            const int last = disc.toc.audioEndLba() - 1;
            DriveModel model;
            model.subchannelShift = shift;
            model.rwDeinterleaved = deinterleaved;
            QList<int> unreadable{100, 1200};
            for (int lba = 700; lba < 740; ++lba)
                unreadable << lba;
            for (int lba : std::as_const(unreadable))
                model.rwUnreadable[lba] = -1;
            model.rwUnreadable[400] = 1; // alone it can be read
            SimulatedSectorReader reader(disc, model);
            const Cdda::CdgExtraction x = Cdda::extractCdg(reader, disc.toc, 10, last - 10);

            QByteArray expected = disc.cdg;
            for (int lba : std::as_const(unreadable)) {
                // the symbols of a pack are spread over 8 packs on the disc
                const qsizetype from = (lba + shift) * Cdda::CdgPacksPerSector - (deinterleaved ? 0 : 7);
                const qsizetype to = qsizetype(lba + shift + 1) * Cdda::CdgPacksPerSector;
                std::fill(expected.begin() + from * Cdda::CdgPackBytes, expected.begin() + to * Cdda::CdgPackBytes, '\0');
            }
            AUDEX_CHECK_MSG(t, x.error.isEmpty(), x.error);
            AUDEX_CHECK(t, x.found && x.deinterleavedByDrive == deinterleaved && x.parity == (shift == 0));
            AUDEX_EQUAL(t, x.shift, shift);
            AUDEX_EQUAL(t, x.rereadSectors, int(unreadable.size()));
            AUDEX_EQUAL(t, x.unreadableSectors, int(unreadable.size()));
            AUDEX_EQUAL(t, x.unresolvedSectors, 0);
            AUDEX_EQUAL_DATA(t, x.packs, slice(expected, 10, last - 10));
        }
    }
}

AUDEX_TEST("CD+G: an unreadable sector named by the drive is not tried again")
{
    const SimulatedDisc disc = cdgDisc(true);
    const int last = disc.toc.audioEndLba() - 1;
    struct Case {
        const char *name;
        QList<int> unreadable;
        int steps; // DriveModel::rwTellsUnreadable
        int failures;
    };
    const QList<int> single{100, 110, 192, 1200, 1400};
    for (const Case &c : {Case{"named", single, 1, 5},
                          Case{"not named", single, 0, 9}, // two of them in one command
                          Case{"the wrong one", single, 4, 10}, // noticed at the first
                          Case{"two in a row", {100, 101, 1200}, 1, 5}}) {
        DriveModel model;
        for (int lba : c.unreadable)
            model.rwUnreadable[lba] = -1;
        model.rwTellsUnreadable = c.steps;
        SimulatedSectorReader reader(disc, model);
        qint64 done = 0;
        bool steady = true;
        const Cdda::CdgExtraction x = Cdda::extractCdg(reader, disc.toc, 0, last - 10, {}, {}, [&](const Cdda::CdgProgress &p) {
            steady = steady && p.done >= done;
            done = p.done;
        });

        QByteArray expected = disc.cdg;
        for (int lba : c.unreadable) {
            const qsizetype from = lba * Cdda::CdgPacksPerSector - 7;
            const qsizetype to = qsizetype(lba + 1) * Cdda::CdgPacksPerSector;
            std::fill(expected.begin() + from * Cdda::CdgPackBytes, expected.begin() + to * Cdda::CdgPackBytes, '\0');
        }
        AUDEX_CHECK_MSG(t, x.found && x.error.isEmpty() && steady, QString::fromLatin1(c.name));
        AUDEX_CHECK_MSG(t, x.unreadableSectors == c.unreadable.size() && x.unresolvedSectors == 0, QString::fromLatin1(c.name));
        AUDEX_CHECK_MSG(t, x.packs == slice(expected, 0, last - 10), QString::fromLatin1(c.name));
        AUDEX_CHECK_MSG(t, reader.statistics().rwFailures == c.failures, QString::fromLatin1(c.name) + u' ' + QString::number(reader.statistics().rwFailures));
    }
}

AUDEX_TEST("CD+G: an unreadable sector beside the range is no loss")
{
    const SimulatedDisc disc = cdgDisc();
    const Cdda::Track *track = disc.toc.track(2);
    DriveModel model;
    model.rwUnreadable = {{track->firstLba - 2, -1}, {track->lastLba + 5, -1}};
    SimulatedSectorReader reader(disc, model);
    const Cdda::CdgExtraction x = Cdda::extractCdg(reader, disc.toc, track->firstLba, track->lastLba);
    AUDEX_CHECK(t, x.found && x.error.isEmpty() && x.rereadSectors == 0);
    AUDEX_EQUAL_DATA(t, x.packs, slice(disc.cdg, track->firstLba, track->lastLba));
}

AUDEX_TEST("CD+G: reading ends when nothing more comes")
{
    const SimulatedDisc disc = cdgDisc();
    const int last = disc.toc.audioEndLba() - 1;

    DriveModel damaged; // from sector 800 on
    for (int lba = 800; lba <= last; ++lba)
        damaged.rwUnreadable[lba] = -1;
    DriveModel unplugged;
    unplugged.unpluggedAfterCommands = 30; // 24 for the first read of the disc
    for (const DriveModel &model : {damaged, unplugged}) {
        SimulatedSectorReader reader(disc, model);
        const Cdda::CdgExtraction x = Cdda::extractCdg(reader, disc.toc, 0, last);
        const int readable = model.rwUnreadable.isEmpty() ? 6 * 64 : 800;
        AUDEX_CHECK(t, !x.error.isEmpty());
        AUDEX_EQUAL_DATA(t, x.packs.first((readable - 2) * Cdda::SubcodeBytes), slice(disc.cdg, 0, readable - 3));
        AUDEX_CHECK_MSG(t, reader.statistics().commands < 400, QString::number(reader.statistics().commands));
    }
}

AUDEX_TEST("CD+G: a disc without graphics and a drive without the raw sub-channel")
{
    const auto plain = SimulatedDisc::generate({600}, 0, 13);
    SimulatedSectorReader reader(plain, DriveModel{});
    const Cdda::CdgExtraction none = Cdda::extractCdg(reader, plain.toc, 0, 599);
    AUDEX_CHECK(t, !none.found && none.error.isEmpty() && none.graphicsPacks == 0);

    DriveModel noRw;
    noRw.rwSubchannel = false;
    SimulatedSectorReader cannot(plain, noRw);
    const Cdda::CdgExtraction failed = Cdda::extractCdg(cannot, plain.toc, 0, 599);
    AUDEX_CHECK(t, !failed.found && !failed.error.isEmpty());
}

AUDEX_TEST("CD+G: progress through both reads and the sectors read again")
{
    const SimulatedDisc disc = cdgDisc();
    DriveModel model;
    model.rwErrorRate = 0.02; // some sectors differ between the two reads
    SimulatedSectorReader reader(disc, model);
    const int last = disc.toc.audioEndLba() - 1;

    QList<Cdda::CdgProgress> reports;
    QStringList messages;
    const Cdda::CdgExtraction x = Cdda::extractCdg(
        reader,
        disc.toc,
        0,
        last,
        [&](const QString &text) {
            messages << text;
        },
        {},
        [&](const Cdda::CdgProgress &p) {
            reports << p;
        });
    AUDEX_CHECK(t, x.found && x.rereadSectors > 0);
    AUDEX_CHECK(t, reports.size() > 10);
    if (reports.isEmpty())
        return;

    // two reads of the whole disc, then the differing sectors
    const qint64 sectors = disc.toc.audioEndLba();
    AUDEX_EQUAL(t, reports.first().pass, 1);
    AUDEX_EQUAL(t, reports.first().done, qint64(0));
    AUDEX_EQUAL(t, reports.last().pass, 3);
    AUDEX_EQUAL(t, reports.last().total, 2 * sectors + x.rereadSectors);
    AUDEX_EQUAL(t, reports.last().done, reports.last().total); // ends at 100 %

    bool ordered = true;
    bool inside = true;
    for (qsizetype i = 0; i < reports.size(); ++i) {
        const Cdda::CdgProgress &p = reports.at(i);
        inside = inside && p.lba >= 0 && p.lba <= sectors && p.done <= p.total;
        if (i > 0)
            ordered = ordered && p.done >= reports.at(i - 1).done && p.pass >= reports.at(i - 1).pass;
    }
    AUDEX_CHECK(t, ordered);
    AUDEX_CHECK(t, inside);
    // the second read starts where the first one ended
    const auto second = std::find_if(reports.cbegin(), reports.cend(), [](const Cdda::CdgProgress &p) {
        return p.pass == 2;
    });
    AUDEX_CHECK(t, second != reports.cend() && second->done == sectors && second->lba == 0);
    AUDEX_EQUAL(t, messages.size(), qsizetype(2)); // 2 of 2, read again
}
