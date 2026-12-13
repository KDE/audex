/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2007-2026 Marco Nelles
 * <https://userbase.kde.org/Audex>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "cacheprobe.h"

#include <QCoreApplication>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace Audex::Rip
{

namespace
{

struct Tr {
    Q_DECLARE_TR_FUNCTIONS(Audex::CacheProbe)
};

constexpr int Positions = 3; // at 30, 50 and 70 % of the audio area
constexpr int WarmUpReads = 4;

qint64 median(QList<qint64> values)
{
    if (values.isEmpty())
        return 0;
    std::sort(values.begin(), values.end());
    return values.at(values.size() / 2);
}

}

CacheDefeatCalibration
calibrateCacheDefeat(SectorReader &reader, ReadableArea area, int distance, int sectors, const std::function<bool()> &isCanceled, int maxReads, int repetitions)
{
    CacheDefeatCalibration result;
    const int block = std::min(27, std::max(1, reader.maxSectorsPerRead()));
    const int span = std::max(0, area.endLba - area.firstLba - block);

    // A drive that stops answering would let each of the ~30 reads wait for
    // its timeout: the first one ends the measurement.
    const int timeoutsBefore = reader.commandTimeouts();
    const auto timedOut = [&] {
        return reader.commandTimeouts() > timeoutsBefore;
    };
    const auto stopped = [&] {
        return timedOut() || (isCanceled && isCanceled());
    };
    auto timedRead = [&](int lba, int count) {
        return stopped() ? 0 : reader.read(lba, count).elapsedUs;
    };
    auto farReads = [&](int base, int n) {
        for (int i = 0; i < n && !stopped(); ++i)
            reader.read(cacheDefeatTarget(area, base, block, i, n, distance, sectors), sectors);
    };
    const auto stop = [&] {
        result.cachingDetected = false;
        if (!timedOut()) {
            result.canceled = true;
            return result;
        }
        result.timedOut = true;
        result.details << Tr::tr("The drive did not answer a read in time; measurement stopped.");
        return result;
    };

    // A drive that has just spun up, or slows down to save power, needs a few
    // reads to settle at its speed; timings taken before would be off.
    for (int i = 0; i < WarmUpReads && !stopped(); ++i)
        reader.read(area.firstLba + std::min(span, span * 9 / 10 + i * block), block);
    if (stopped())
        return stop();

    // Several positions: one timing can be disturbed by a speed change of the
    // drive, so the verdict is that of the majority.
    QList<qint64> colds;
    int cached = 0;
    int cachedBase = -1;
    for (int k = 0; k < Positions; ++k) {
        const int base = area.firstLba + span * (3 + 2 * k) / 10;
        farReads(base, 1); // the head away from base
        const qint64 coldUs = timedRead(base, block); // never read before: from the disc
        QList<qint64> hot;
        for (int i = 0; i < repetitions; ++i)
            hot << timedRead(base, block);
        // a read without an answer leaves no timing to compare
        if (stopped())
            return stop();
        const qint64 hotUs = median(hot);
        const bool hit = hotUs * 4 < coldUs;
        colds << coldUs;
        if (hit) {
            ++cached;
            if (cachedBase < 0)
                cachedBase = base;
        }
        result.details << (hit ? Tr::tr("Block of %1 sectors at LBA %2: first read %3 us, re-read %4 us (cached)")
                               : Tr::tr("Block of %1 sectors at LBA %2: first read %3 us, re-read %4 us"))
                              .arg(block)
                              .arg(base)
                              .arg(coldUs)
                              .arg(hotUs);
    }
    result.cachingDetected = cached * 2 > Positions;
    if (!result.cachingDetected)
        return result;

    const qint64 coldUs = median(colds);
    const int base = cachedBase;
    for (int n = 1; n <= maxReads; n *= 2) {
        QList<qint64> times;
        for (int i = 0; i < repetitions; ++i) {
            timedRead(base, block); // cached again
            farReads(base, n);
            times << timedRead(base, block);
        }
        if (stopped())
            return stop();
        const qint64 t = median(times);
        result.details << Tr::tr("Re-read after %n far read(s): %1 us", nullptr, n).arg(t);
        if (t * 4 >= coldUs) {
            result.reads = n;
            return result;
        }
    }
    result.defeated = false;
    result.reads = maxReads;
    return result;
}

}
