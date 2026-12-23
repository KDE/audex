/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2007-2026 Marco Nelles
 * <https://userbase.kde.org/Audex>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "cdg.h"

#include "sectorreader.h"
#include "subchannel.h"

#include <QCoreApplication>
#include <QHash>
#include <QMap>

#include <algorithm>
#include <cstring>
#include <utility>

using namespace Qt::StringLiterals;

namespace Audex::Cdda
{

namespace
{

struct Tr {
    Q_DECLARE_TR_FUNCTIONS(Audex::Cdg)
};

constexpr int ScrambledPairs[3][2] = {{1, 18}, {2, 5}, {3, 23}};
constexpr int InterleaveDepth = 8; // packs
constexpr int ReadMargin = 10; // sectors around a range: shift of the sub-channel, interleave
constexpr int ChunkSectors = 64;
constexpr int ExtraReads = 3; // after two reads that differ
constexpr int GiveUpSectors = 300; // unreadable in a row (4 s): no disc, or the rest of it is gone

void swapPairs(char *pack)
{
    for (const auto &pair : ScrambledPairs)
        std::swap(pack[pair[0]], pack[pair[1]]);
}

bool isGraphicsPack(const char *pack)
{
    const int mode = pack[0] & 0x3F;
    if (mode != 0x09 && mode != 0x0A) // TV graphics, extended TV graphics
        return false;
    switch (pack[1] & 0x3F) {
    case 1: // memory preset
    case 2: // border preset
    case 6: // tile block
    case 20: // scroll preset
    case 24: // scroll copy
    case 28: // transparent color
    case 30: // color table, low
    case 31: // color table, high
    case 38: // tile block (XOR)
        return true;
    default:
        return false;
    }
}

// Raw sub-channel of some sectors, zeros for those that could not be read
struct RawBlocks {
    QByteArray data;
    QList<bool> valid;
    int complete = 0; // sectors covered: all, unless reading had to stop

    explicit RawBlocks(int sectors)
        : data(qsizetype(sectors) * SubcodeBytes, '\0')
        , valid(sectors, false)
    {
    }
    QByteArrayView block(int index) const
    {
        return QByteArrayView(data).sliced(qsizetype(index) * SubcodeBytes, SubcodeBytes);
    }
    void set(int index, QByteArrayView block)
    {
        std::memcpy(data.data() + qsizetype(index) * SubcodeBytes, block.data(), SubcodeBytes);
        valid[index] = true;
    }
};

// Reads `sectors` sectors from `first` on, without those marked in `skip`. One
// unreadable sector can fail the whole command: what it did not deliver is
// then read sector by sector. read: after every command, with the next LBA.
RawBlocks readRange(Rip::SectorReader &reader,
                    int first,
                    int sectors,
                    const std::function<bool()> &stop,
                    const std::function<void(int)> &read,
                    const QList<bool> &skip = {})
{
    RawBlocks out(sectors);
    int singleUntil = 0;
    int failed = 0; // in a row
    int j = 0;
    while (j < sectors && failed < GiveUpSectors && !stop()) {
        if (skip.value(j)) {
            ++j;
            continue;
        }
        int n = 1;
        while (j >= singleUntil && n < ChunkSectors && j + n < sectors && !skip.value(j + n))
            ++n;
        const QByteArray part = reader.readSubchannelRaw(first + j, n);
        const int delivered = std::min(n, int(part.size() / SubcodeBytes));
        for (int i = 0; i < delivered; ++i)
            out.set(j + i, QByteArrayView(part).sliced(qsizetype(i) * SubcodeBytes, SubcodeBytes));
        if (delivered > 0)
            failed = 0;
        if (delivered < n && n > 1) {
            singleUntil = j + n;
            j += delivered;
        } else {
            failed += delivered == 0 ? 1 : 0;
            j += n;
        }
        read(first + j);
    }
    out.complete = j >= sectors ? sectors : int(out.valid.lastIndexOf(true)) + 1;
    return out;
}

bool sameRw(QByteArrayView a, QByteArrayView b)
{
    for (int i = 0; i < SubcodeBytes; ++i)
        if ((a[i] ^ b[i]) & 0x3F)
            return false;
    return true;
}

}

QByteArray qFrameFromSubcode(QByteArrayView block)
{
    QByteArray q(SubQBytes, '\0');
    for (int bit = 0; bit < SubQBytes * 8 && bit < block.size(); ++bit)
        if (block[bit] & 0x40)
            q[bit / 8] = char(q.at(bit / 8) | (0x80 >> (bit % 8)));
    return q;
}

QByteArray rwFromSubcode(QByteArrayView blocks)
{
    QByteArray rw(blocks.size(), '\0');
    for (qsizetype i = 0; i < blocks.size(); ++i)
        rw[i] = char(blocks[i] & 0x3F);
    return rw;
}

QByteArray deinterleaveCdg(QByteArrayView packs)
{
    const qsizetype count = packs.size() / CdgPackBytes;
    QByteArray out(count * CdgPackBytes, '\0');
    for (qsizetype x = 0; x < count; ++x) {
        char *pack = out.data() + x * CdgPackBytes;
        for (int i = 0; i < CdgPackBytes; ++i) {
            const qsizetype from = x + i % InterleaveDepth;
            if (from < count)
                pack[i] = packs[from * CdgPackBytes + i];
        }
        swapPairs(pack);
    }
    return out;
}

QByteArray interleaveCdg(QByteArrayView packs)
{
    const qsizetype count = packs.size() / CdgPackBytes;
    QByteArray scrambled = packs.first(count * CdgPackBytes).toByteArray();
    for (qsizetype x = 0; x < count; ++x)
        swapPairs(scrambled.data() + x * CdgPackBytes);
    QByteArray out(count * CdgPackBytes, '\0');
    for (qsizetype y = 0; y < count; ++y)
        for (int i = 0; i < CdgPackBytes; ++i) {
            const qsizetype from = y - i % InterleaveDepth;
            if (from >= 0)
                out[y * CdgPackBytes + i] = scrambled.at(from * CdgPackBytes + i);
        }
    return out;
}

int cdgGraphicsPacks(QByteArrayView packs)
{
    int n = 0;
    for (qsizetype p = 0; p + CdgPackBytes <= packs.size(); p += CdgPackBytes)
        n += isGraphicsPack(packs.data() + p) ? 1 : 0;
    return n;
}

bool detectCdg(Rip::SectorReader &reader, const Toc &toc, const std::function<bool()> &isCanceled)
{
    const int first = toc.audioStartLba();
    const int end = toc.audioEndLba();
    constexpr int Sectors = 77; // one second plus the interleave
    if (end - first < Sectors)
        return false;

    const int timeouts = reader.commandTimeouts();
    reader.setProbeMode(true);
    int graphics = 0;
    for (int k = 1; k <= 3 && graphics < 8; ++k) {
        if ((isCanceled && isCanceled()) || reader.commandTimeouts() > timeouts)
            break;
        const int lba = first + (end - first - Sectors) * k / 4;
        const QByteArray rw = rwFromSubcode(reader.readSubchannelRaw(lba, Sectors));
        graphics += std::max(cdgGraphicsPacks(rw), cdgGraphicsPacks(deinterleaveCdg(rw)));
    }
    reader.setProbeMode(false);
    return graphics >= 8;
}

CdgExtraction extractCdg(Rip::SectorReader &reader,
                         const Toc &toc,
                         int firstLba,
                         int lastLba,
                         const std::function<void(const QString &)> &message,
                         const std::function<bool()> &isCanceled,
                         const std::function<void(const CdgProgress &)> &progress)
{
    CdgExtraction result;
    const auto canceled = [&] {
        return isCanceled && isCanceled();
    };
    const auto say = [&](const QString &text) {
        if (message)
            message(text);
    };
    if (lastLba < firstLba)
        return result;

    // outside the audio area many drives do not answer, some only after a timeout
    const int readFirst = std::max(toc.audioStartLba(), firstLba - ReadMargin);
    const int readEnd = std::min(toc.audioEndLba(), lastLba + 1 + ReadMargin);
    const int sectors = readEnd - readFirst;

    // a drive that does not answer would let every further read wait for its timeout
    const int timeouts = reader.commandTimeouts();
    const auto timedOut = [&] {
        return reader.commandTimeouts() > timeouts;
    };

    CdgProgress where;
    where.total = 2 * qint64(sectors);
    const auto report = [&](int pass, int lba, qint64 done) {
        if (!progress)
            return;
        where.pass = pass;
        where.lba = lba;
        where.done = done;
        progress(where);
    };

    say(Tr::tr("Reading the CD+G sub-channel (1 of 2)..."));
    report(1, readFirst, 0);
    const auto stop = [&] {
        return canceled() || timedOut() || reader.deviceLost();
    };
    RawBlocks first = readRange(reader, readFirst, sectors, stop, [&](int lba) {
        report(1, lba, lba - readFirst);
    });
    if (timedOut()) {
        result.error = Tr::tr("the drive did not answer a read of the raw sub-channel in time");
        return result;
    }
    if (!first.valid.contains(true)) {
        result.error = Tr::tr("the drive does not deliver the raw sub-channel");
        return result;
    }
    if (canceled())
        return result;
    say(Tr::tr("Reading the CD+G sub-channel (2 of 2)..."));
    report(2, readFirst, sectors);
    // what failed now is read again below
    QList<bool> skip(first.complete);
    for (int j = 0; j < first.complete; ++j)
        skip[j] = !first.valid.at(j);
    const RawBlocks second = readRange(
        reader,
        readFirst,
        first.complete,
        stop,
        [&](int lba) {
            report(2, lba, qint64(sectors) + lba - readFirst);
        },
        skip);
    const int complete = second.complete;
    if (complete < sectors)
        result.error = Tr::tr("the sub-channel could be read up to LBA %1 only").arg(readFirst + complete - 1);

    // --- the drive's shift: the Q channel of the same data tells where a block belongs ---
    QHash<int, int> shifts;
    for (int j = 0; j < complete; ++j) {
        if (!first.valid.at(j))
            continue;
        const std::optional<SubQ> q = parseSubQ(qFrameFromSubcode(first.block(j)));
        if (q && q->adr == 1)
            ++shifts[q->absoluteLba - (readFirst + j)];
    }
    for (auto it = shifts.cbegin(); it != shifts.cend(); ++it)
        if (!result.shiftMeasured || it.value() > shifts.value(result.shift)) {
            result.shift = it.key();
            result.shiftMeasured = true;
        }

    // the R-W stream of [firstLba, lastLba + 2] starts here: requested with the drive's shift
    const int streamStart = firstLba - result.shift - readFirst;
    const int streamSectors = lastLba - firstLba + 1 + 2; // the interleave reaches 7 packs ahead

    // --- sectors whose two reads differ or failed: read again until two reads agree ---
    // (only what the stream needs and the disc has)
    const int neededEnd = std::min({complete, streamStart + streamSectors, toc.audioEndLba() - result.shift - readFirst});
    QList<int> differing;
    for (int j = std::max(0, streamStart); j < neededEnd; ++j)
        if (!first.valid.at(j) || !second.valid.at(j) || !sameRw(first.block(j), second.block(j)))
            differing << j;
    result.rereadSectors = int(differing.size());
    if (!differing.isEmpty()) {
        say(Tr::tr("Reading %n sector(s) of the CD+G sub-channel again...", nullptr, int(differing.size())));
        where.total = 2 * qint64(sectors) + differing.size();
    }
    qint64 reread = 0;
    int agreedSectors = 0;
    for (const int j : std::as_const(differing)) {
        if (stop())
            break;
        report(3, readFirst + j, 2 * qint64(sectors) + reread++);
        QList<QByteArray> reads;
        if (first.valid.at(j))
            reads << first.block(j).toByteArray();
        if (second.valid.at(j))
            reads << second.block(j).toByteArray();
        bool agreed = false;
        for (int attempt = 0; attempt < ExtraReads && !agreed; ++attempt) {
            const QByteArray again = reader.readSubchannelRaw(readFirst + j, 1);
            if (again.size() < SubcodeBytes)
                break;
            for (const QByteArray &earlier : std::as_const(reads)) {
                if (sameRw(earlier, again)) {
                    first.set(j, again);
                    agreed = true;
                    break;
                }
            }
            reads << again;
        }
        if (agreed)
            ++agreedSectors;
        else if (!first.valid.at(j) && !reads.isEmpty())
            first.set(j, reads.first());
    }
    for (const int j : std::as_const(differing))
        result.unreadableSectors += first.valid.at(j) ? 0 : 1;
    result.unresolvedSectors = int(differing.size()) - agreedSectors - result.unreadableSectors;
    if (!canceled())
        report(differing.isEmpty() ? 2 : 3, readEnd, where.total);

    // --- the stream in disc order ---
    QByteArray stream(qsizetype(streamSectors) * SubcodeBytes, '\0');
    QList<int> missing;
    for (int s = 0; s < streamSectors; ++s) {
        const int j = streamStart + s;
        if (j < 0 || j >= complete)
            continue;
        if (first.valid.at(j))
            std::memcpy(stream.data() + qsizetype(s) * SubcodeBytes, first.block(j).data(), SubcodeBytes);
        else
            missing << s;
    }
    stream = rwFromSubcode(stream);

    // most drives deliver the packs as on the disc, a few de-interleave them
    QByteArray packs = deinterleaveCdg(stream);
    result.deinterleavedByDrive = cdgGraphicsPacks(stream) > cdgGraphicsPacks(packs);
    if (result.deinterleavedByDrive)
        packs = stream;
    // a pack has symbols from 8 packs on the disc: better none than one with a part missing
    const int spread = result.deinterleavedByDrive ? 0 : InterleaveDepth - 1;
    for (const int s : std::as_const(missing)) {
        const qsizetype from = std::max(0, s * CdgPacksPerSector - spread);
        const qsizetype to = qsizetype(s + 1) * CdgPacksPerSector;
        std::memset(packs.data() + from * CdgPackBytes, 0, (to - from) * CdgPackBytes);
    }
    result.graphicsPacks = cdgGraphicsPacks(packs);
    result.found = result.graphicsPacks > 0;
    result.packs = packs.first(qsizetype(lastLba - firstLba + 1) * SubcodeBytes);
    return result;
}

}
