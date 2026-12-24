/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2007-2026 Marco Nelles
 * <https://userbase.kde.org/Audex>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// CD+G: graphics in the R-W sub-channels of an audio CD (karaoke discs).
//
// Every sector carries 96 bytes of sub-channel data, one bit of each byte per
// channel (P in bit 7, Q in bit 6, R-W in bits 5..0). The R-W symbols form
// four packs of 24 per sector, 300 per second. On the disc the packs are
// scrambled (three symbol pairs swapped) and interleaved: symbol i of pack x
// travels in pack x + (i mod 8). Drives deliver the raw data that way; a few
// de-interleave it themselves.
//
// A .cdg file holds the de-interleaved packs, 96 bytes per sector, as players
// (FFmpeg, VLC, karaoke software) expect them next to the audio file.

#include <QByteArray>
#include <QString>

#include <functional>

#include "core/toc.h"

namespace Audex::Rip
{
class SectorReader;
}

namespace Audex::Cdda
{

inline constexpr int SubcodeBytes = 96; // raw P-W per sector
inline constexpr int CdgPackBytes = 24;
inline constexpr int CdgPacksPerSector = 4;

// The Q channel of a raw P-W block: a 12 byte frame for parseSubQ()
QByteArray qFrameFromSubcode(QByteArrayView block);

// The R-W symbols (bits 5..0) of raw P-W blocks, same length
QByteArray rwFromSubcode(QByteArrayView blocks);

// Packs as on the disc -> as written (and back, for the simulator). The
// packs at the end that would need later packs get zeros there.
QByteArray deinterleaveCdg(QByteArrayView packs);
QByteArray interleaveCdg(QByteArrayView packs);

// Every pack ends with 4 parity symbols, a Reed-Solomon code (24,20) over
// GF(2^6): it tells whether the pack is right (all but one of 16 million
// wrong ones are found) and corrects one or two wrong symbols.
bool cdgParityValid(QByteArrayView pack);
// Corrects up to maxErrors (1 or 2) symbols; false = more are wrong, the pack
// is left alone. Two corrected symbols can be a mistake: of the packs with
// more wrong ones about 7 % look like that, with one symbol 0.01 %.
bool correctCdgPack(char *pack, int maxErrors);

// Packs of the TV graphics (and extended graphics) mode with a known instruction
int cdgGraphicsPacks(QByteArrayView packs);

// A few seconds of sub-channel at three places: does the disc carry CD+G?
// Sent as probes (short timeout), for drives that cannot do it.
bool detectCdg(Rip::SectorReader &reader, const Toc &toc, const std::function<bool()> &isCanceled = {});

struct CdgExtraction {
    bool found = false; // the range carries CD+G graphics
    QByteArray packs; // 96 bytes per sector of [firstLba, lastLba]: a .cdg file
    int graphicsPacks = 0;
    int shift = 0; // the drive delivers the sub-channel of sector n + shift with sector n
    bool shiftMeasured = false;
    bool deinterleavedByDrive = false;
    bool parity = false; // the packs were checked with their parity, else by reading twice
    int rereadSectors = 0; // the first read had errors or failed, or the first two differed
    int unresolvedSectors = 0; // ... and were read, but with errors left (parity) or no two reads agreed
    int unreadableSectors = 0; // ... and could not be read: their packs are empty
    int correctedPacks = 0; // with their parity
    QString error; // the sub-channel could not be read (completely)
};

// Where extractCdg() is: a read of the whole range takes minutes.
struct CdgProgress {
    int pass = 1; // 1, 2: the reads of the whole range (2 only without parity); 3: some sectors read again
    int lba = 0; // read position
    qint64 done = 0; // of total: sectors, and a share for those read again
    qint64 total = 0; // grows if a second read is needed
};

// Reads the sub-channel of [firstLba, lastLba] at full speed, corrects the
// drive's sub-channel shift (measured with the Q channel of the same data) and
// de-interleaves the packs if the drive did not. The parity of the packs tells
// which are wrong: they are corrected or, with more than one wrong symbol,
// read again. If the disc has no parity, everything is read twice and what
// differs again until two reads agree.
CdgExtraction extractCdg(Rip::SectorReader &reader,
                         const Toc &toc,
                         int firstLba,
                         int lastLba,
                         const std::function<void(const QString &)> &message = {},
                         const std::function<bool()> &isCanceled = {},
                         const std::function<void(const CdgProgress &)> &progress = {});

}
