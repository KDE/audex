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
#include <QSet>

#include <algorithm>
#include <array>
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
constexpr int ExtraReads = 3; // of sectors with errors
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
// unreadable sector can fail the whole command. If the drive tells which one,
// reading goes on after it: another try can take 10 s. If not, what the command
// did not deliver is read sector by sector. read: after commands, with the next LBA.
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
    int named = -1; // told by the drive; right if there is something to read after it
    int doubted = -1;
    bool tells = true;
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
        if (delivered > 0) {
            failed = 0;
            named = -1;
            tells = tells && j != doubted; // it was another one
        }
        if (delivered == n) {
            j += n;
        } else if (named >= 0) {
            singleUntil = j + n;
            j = doubted = std::exchange(named, -1);
            continue;
        } else if (n == 1) {
            ++failed;
            ++j;
        } else if (tells && reader.unreadableSector() == first + j + delivered) {
            named = j + delivered;
            j = named + 1;
        } else {
            singleUntil = j + n;
            j += delivered;
        }
        read(first + j);
    }
    out.complete = j >= sectors ? sectors : int(out.valid.lastIndexOf(true)) + 1;
    return out;
}

// GF(2^6) with x^6 + x + 1, the field of the parity symbols
struct Field {
    std::array<quint8, 126> exp{};
    std::array<quint8, 64> log{};

    constexpr Field()
    {
        int x = 1;
        for (int i = 0; i < 63; ++i) {
            exp[i] = exp[i + 63] = quint8(x);
            log[x] = quint8(i);
            x <<= 1;
            if (x & 0x40)
                x ^= 0x43;
        }
    }
};
constexpr Field Gf64;

quint8 multiply(quint8 a, quint8 b)
{
    return a == 0 || b == 0 ? 0 : Gf64.exp[Gf64.log[a] + Gf64.log[b]];
}

quint8 divide(quint8 a, quint8 b)
{
    return a == 0 ? 0 : Gf64.exp[Gf64.log[a] + 63 - Gf64.log[b]];
}

// All 0 if the pack is right
using Syndromes = std::array<quint8, 4>;

Syndromes syndromes(QByteArrayView pack)
{
    Syndromes s{};
    for (int i = 0; i < CdgPackBytes; ++i)
        for (int k = 0; k < 4; ++k)
            s[k] = multiply(s[k], Gf64.exp[k]) ^ quint8(pack[i] & 0x3F);
    return s;
}

// No graphics: 0, or another symbol throughout, as some discs have it at their
// end. It has no parity then.
bool isBlankPack(QByteArrayView pack)
{
    return std::all_of(pack.begin(), pack.end(), [&pack](char symbol) {
        return ((symbol ^ pack.front()) & 0x3F) == 0;
    });
}

bool sameRw(QByteArrayView a, QByteArrayView b)
{
    for (int i = 0; i < SubcodeBytes; ++i)
        if ((a[i] ^ b[i]) & 0x3F)
            return false;
    return true;
}

// Finds the wrong packs of a stream with their parity and repairs them, also
// with other reads of their sectors
class PackRepair
{
public:
    // stream: R-W as delivered, valid: per sector, false = not read (zeros).
    // Of the sectors behind `sectors` only what the interleave needs.
    PackRepair(const QByteArray &stream, const QList<bool> &valid, int sectors, bool interleaved)
        : m_packs(interleaved ? deinterleaveCdg(stream) : stream)
        , m_stream(stream)
        , m_interleaved(interleaved)
    {
        for (int x = 0; x < sectors * CdgPacksPerSector; ++x) {
            bool complete = true;
            for (int s = firstSector(x); s <= lastSector(x); ++s)
                complete = complete && valid.value(s);
            const QByteArrayView pack = QByteArrayView(m_packs).sliced(qsizetype(x) * CdgPackBytes, CdgPackBytes);
            if (!complete || isBlankPack(pack))
                continue;
            ++m_checked;
            if (!cdgParityValid(pack))
                m_wrong << x;
        }
    }

    // A pack that is right by chance: 1 in 16 million. If half of them are not
    // right, it is the disc and not the reading.
    bool hasParity() const
    {
        return 2 * m_wrong.size() <= m_checked;
    }

    QList<int> wrongSectors() const // sectors with symbols of wrong packs
    {
        QSet<int> sectors;
        for (int x : m_wrong)
            for (int s = firstSector(x); s <= lastSector(x); ++s)
                sectors << s;
        return QList<int>(sectors.cbegin(), sectors.cend());
    }

    void addRead(int sector, const QByteArray &rw)
    {
        QList<QByteArray> &reads = m_reads[sector];
        if (rw != block(sector, 0) && !reads.contains(rw))
            reads << rw;
    }

    // Accepts what is right, then what is with up to maxErrors symbols corrected
    void repair(int maxErrors)
    {
        QList<int> wrong;
        for (int x : std::as_const(m_wrong))
            if (!repairPack(x, maxErrors))
                wrong << x;
        m_wrong = wrong;
    }

    int corrected() const
    {
        return m_corrected;
    }
    QByteArray packs() const
    {
        return m_packs;
    }

private:
    int firstSector(int x) const
    {
        return x / CdgPacksPerSector;
    }
    int lastSector(int x) const
    {
        return (x + (m_interleaved ? InterleaveDepth - 1 : 0)) / CdgPacksPerSector;
    }
    QByteArrayView block(int sector, int version) const // 0: of the stream
    {
        if (version > 0)
            return m_reads.constFind(sector)->at(version - 1);
        return QByteArrayView(m_stream).sliced(qsizetype(sector) * SubcodeBytes, SubcodeBytes);
    }

    bool repairPack(int x, int maxErrors)
    {
        // every combination of the reads of its sectors (3 at most)
        const int first = firstSector(x);
        const int sectors = lastSector(x) - first + 1;
        int combinations = 1;
        for (int s = 0; s < sectors; ++s)
            combinations *= int(m_reads.value(first + s).size()) + 1;
        for (int errors = 0; errors <= maxErrors; ++errors) {
            for (int c = 0; c < combinations; ++c) {
                std::array<QByteArrayView, 3> blocks;
                for (int s = 0, rest = c; s < sectors; ++s) {
                    const int versions = int(m_reads.value(first + s).size()) + 1;
                    blocks[s] = block(first + s, rest % versions);
                    rest /= versions;
                }
                std::array<char, CdgPackBytes> pack;
                for (int i = 0; i < CdgPackBytes; ++i) {
                    const int from = x + (m_interleaved ? i % InterleaveDepth : 0) - first * CdgPacksPerSector;
                    pack[i] = blocks[from / CdgPacksPerSector][from % CdgPacksPerSector * CdgPackBytes + i];
                }
                if (m_interleaved)
                    swapPairs(pack.data());
                const QByteArrayView view(pack.data(), CdgPackBytes);
                if (errors == 0 ? !cdgParityValid(view) && !isBlankPack(view) : !correctCdgPack(pack.data(), errors))
                    continue;
                std::memcpy(m_packs.data() + qsizetype(x) * CdgPackBytes, pack.data(), CdgPackBytes);
                m_corrected += errors > 0 ? 1 : 0;
                return true;
            }
        }
        return false;
    }

    QByteArray m_packs;
    const QByteArray m_stream;
    const bool m_interleaved;
    QHash<int, QList<QByteArray>> m_reads; // sector -> other reads
    QList<int> m_wrong;
    int m_checked = 0;
    int m_corrected = 0;
};

}

bool cdgParityValid(QByteArrayView pack)
{
    return syndromes(pack) == Syndromes{};
}

bool correctCdgPack(char *pack, int maxErrors)
{
    const Syndromes s = syndromes(QByteArrayView(pack, CdgPackBytes));
    if (s == Syndromes{})
        return true;
    // one wrong symbol: its value, and its position as the ratio of the syndromes
    if (s[0] != 0 && s[1] != 0 && multiply(s[1], s[1]) == multiply(s[0], s[2]) && multiply(s[2], s[2]) == multiply(s[1], s[3])) {
        const int position = CdgPackBytes - 1 - Gf64.log[divide(s[1], s[0])];
        if (position < 0)
            return false;
        pack[position] = char(pack[position] ^ s[0]);
        return true;
    }
    if (maxErrors < 2)
        return false;
    // two: their positions are the zeros of x^2 + l1 x + l2
    const quint8 determinant = multiply(s[0], s[2]) ^ multiply(s[1], s[1]);
    if (determinant == 0)
        return false;
    const quint8 l1 = divide(multiply(s[0], s[3]) ^ multiply(s[1], s[2]), determinant);
    const quint8 l2 = divide(multiply(s[1], s[3]) ^ multiply(s[2], s[2]), determinant);
    QList<int> positions;
    for (int position = 0; position < CdgPackBytes; ++position) {
        const quint8 x = Gf64.exp[CdgPackBytes - 1 - position];
        if ((multiply(x, x) ^ multiply(l1, x) ^ l2) == 0)
            positions << position;
    }
    if (positions.size() != 2)
        return false;
    const quint8 x0 = Gf64.exp[CdgPackBytes - 1 - positions.at(0)];
    const quint8 x1 = Gf64.exp[CdgPackBytes - 1 - positions.at(1)];
    const quint8 e1 = divide(s[1] ^ multiply(s[0], x0), x0 ^ x1);
    pack[positions.at(0)] = char(pack[positions.at(0)] ^ s[0] ^ e1);
    pack[positions.at(1)] = char(pack[positions.at(1)] ^ e1);
    return true;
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

    // a share of the progress is left for sectors read again
    const qint64 share = sectors / 20 + 1;
    CdgProgress where;
    where.total = sectors + share;
    const auto report = [&](int pass, int lba, qint64 done) {
        if (!progress)
            return;
        where.pass = pass;
        where.lba = lba;
        where.done = std::min(done, where.total);
        progress(where);
    };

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
    int complete = first.complete;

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

    // --- the R-W stream of [firstLba, lastLba + 2], in disc order ---
    const int streamStart = firstLba - result.shift - readFirst; // requested with the drive's shift
    const int outputSectors = lastLba - firstLba + 1;
    const int streamSectors = outputSectors + 2; // the interleave reaches 7 packs ahead
    QByteArray stream;
    QList<bool> valid;
    const auto assemble = [&] {
        stream = QByteArray(qsizetype(streamSectors) * SubcodeBytes, '\0');
        valid = QList<bool>(streamSectors, false);
        for (int s = std::max(0, -streamStart); s < std::min(streamSectors, complete - streamStart); ++s) {
            valid[s] = first.valid.at(streamStart + s);
            std::memcpy(stream.data() + qsizetype(s) * SubcodeBytes, first.block(streamStart + s).data(), SubcodeBytes);
        }
        stream = rwFromSubcode(stream);
        // most drives deliver the packs as on the disc, a few de-interleave them
        result.deinterleavedByDrive = cdgGraphicsPacks(stream) > cdgGraphicsPacks(deinterleaveCdg(stream));
    };
    assemble();

    // what the stream needs and the disc has; an unreadable sector is not
    // tried again: that can take 10 s each time
    const int neededFirst = std::max(0, streamStart);
    const int discEnd = toc.audioEndLba() - result.shift - readFirst;
    for (int j = neededFirst; j < std::min({complete, streamStart + streamSectors, discEnd}); ++j)
        result.unreadableSectors += first.valid.at(j) ? 0 : 1;
    result.rereadSectors = result.unreadableSectors;

    PackRepair repair(stream, valid, outputSectors, !result.deinterleavedByDrive);
    result.parity = repair.hasParity();
    QByteArray packs;
    if (result.parity) {
        repair.repair(1);
        for (int attempt = 0; attempt < ExtraReads && !stop(); ++attempt) {
            const QList<int> again = repair.wrongSectors();
            if (again.isEmpty())
                break;
            if (attempt == 0) {
                result.rereadSectors += int(again.size());
                say(Tr::tr("Reading %n sector(s) of the CD+G sub-channel again...", nullptr, int(again.size())));
            }
            QList<bool> skip(sectors, true);
            for (int s : again)
                skip[streamStart + s] = false;
            qint64 done = 0;
            const auto read = [&](int lba) {
                ++done;
                report(3, lba, sectors + share * (attempt * again.size() + std::min(done, again.size())) / (ExtraReads * again.size()));
            };
            const RawBlocks reread = readRange(reader, readFirst, complete, stop, read, skip);
            for (int s : again)
                if (reread.valid.at(streamStart + s))
                    repair.addRead(s, rwFromSubcode(reread.block(streamStart + s)));
            repair.repair(1);
        }
        repair.repair(2);
        result.correctedPacks = repair.corrected();
        result.unresolvedSectors = int(repair.wrongSectors().size());
        packs = repair.packs();
    } else {
        // no parity: a second read, and again what differs until two reads agree
        where.total = 2 * qint64(sectors);
        say(Tr::tr("Reading the CD+G sub-channel (2 of 2)..."));
        report(2, readFirst, sectors);
        QList<bool> skip(complete);
        for (int j = 0; j < complete; ++j)
            skip[j] = !first.valid.at(j);
        const RawBlocks second = readRange(
            reader,
            readFirst,
            complete,
            stop,
            [&](int lba) {
                report(2, lba, qint64(sectors) + lba - readFirst);
            },
            skip);
        complete = second.complete;

        QList<int> differing;
        for (int j = neededFirst; j < std::min({complete, streamStart + streamSectors, discEnd}); ++j)
            if (first.valid.at(j) && (!second.valid.at(j) || !sameRw(first.block(j), second.block(j))))
                differing << j;
        result.rereadSectors += int(differing.size());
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
            QList<QByteArray> reads{first.block(j).toByteArray()};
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
            agreedSectors += agreed ? 1 : 0;
        }
        result.unresolvedSectors = int(differing.size()) - agreedSectors;
        assemble();
        packs = result.deinterleavedByDrive ? stream : deinterleaveCdg(stream);
    }
    if (complete < sectors)
        result.error = Tr::tr("the sub-channel could be read up to LBA %1 only").arg(readFirst + complete - 1);
    if (!canceled())
        report(where.pass, readEnd, where.total);

    // a pack has symbols from 8 packs on the disc: better none than one with a part missing
    const int spread = result.deinterleavedByDrive ? 0 : InterleaveDepth - 1;
    for (int s = 0; s < streamSectors; ++s) {
        if (valid.at(s) || streamStart + s < 0 || streamStart + s >= complete)
            continue;
        const qsizetype from = std::max(0, s * CdgPacksPerSector - spread);
        const qsizetype to = qsizetype(s + 1) * CdgPacksPerSector;
        std::memset(packs.data() + from * CdgPackBytes, 0, (to - from) * CdgPackBytes);
    }
    result.graphicsPacks = cdgGraphicsPacks(packs);
    result.found = result.graphicsPacks > 0;
    result.packs = packs.first(qsizetype(outputSectors) * SubcodeBytes);
    return result;
}

}
