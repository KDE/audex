/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "test_framework.h"

#include "core/cdda.h"
#include "core/checksums.h"

#include <QRandomGenerator>

#include <utility>

using namespace Audex;
using namespace Audex::Rip;

AUDEX_TEST("sliding CRC-32 equals the CRC of the moved window")
{
    constexpr int S = Cdda::BytesPerSample;
    constexpr int range = 300;
    constexpr qint64 first = 1000; // window in samples
    constexpr qint64 samples = 5000;
    QByteArray pcm(qsizetype(first + samples + range + 10) * S, '\0');
    QRandomGenerator rng(3);
    for (char &c : pcm)
        c = char(rng.bounded(256));

    const auto window = [&](qint64 from) {
        return QByteArrayView(pcm).sliced(from * S, samples * S);
    };
    const QList<quint32> crcs = slidingCrc32(Crc32::compute(window(first)),
                                             samples * S,
                                             QByteArrayView(pcm).sliced((first - range) * S, 2 * range * S),
                                             QByteArrayView(pcm).sliced((first + samples - range) * S, 2 * range * S),
                                             range);
    AUDEX_EQUAL(t, crcs.size(), 2 * range + 1);
    for (int shift : {-range, -range + 1, -1, 0, 1, 137, range})
        AUDEX_EQUAL(t, qint64(crcs.value(shift + range)), qint64(Crc32::compute(window(first + shift))));
}

AUDEX_TEST("checksums of a track in which a part is replaced")
{
    constexpr int S = Cdda::BytesPerSample;
    constexpr int samples = 460 * Cdda::SamplesPerSector; // beyond sector 450
    QRandomGenerator rng(4);
    const auto random = [&rng](qsizetype size) {
        QByteArray data(size, '\0');
        for (char &c : data)
            c = char(rng.bounded(256));
        return data;
    };
    const QByteArray track = random(qsizetype(samples) * S);

    for (const bool first : {false, true}) {
        for (const bool last : {false, true}) {
            const auto checksums = [&](const QByteArray &data) {
                std::pair result(AccurateRipChecksum(samples, first, last), ClippedCrc32(samples, first ? 5880 : 0, last ? 7000 : 0));
                result.first.update(data);
                result.second.update(data);
                return result;
            };
            // at the start, across the skipped samples, in sector 450, at the end
            for (const int at : {0, 2900, 5870, 450 * Cdda::SamplesPerSector - 10, samples - 7010, samples - 100}) {
                const QByteArray part = random(100 * S);
                QByteArray changed = track;
                changed.replace(qsizetype(at) * S, part.size(), part);
                const auto expected = checksums(changed);

                auto [accurateRip, ctdb] = checksums(track);
                const QByteArrayView before = QByteArrayView(track).sliced(qsizetype(at) * S, part.size());
                accurateRip.replace(qint64(at) * S, before, part);
                ctdb.replace(qint64(at) * S, before, part);
                const QString where = QStringLiteral("sample %1, first %2, last %3").arg(at).arg(first).arg(last);
                AUDEX_CHECK_MSG(t, accurateRip.v1() == expected.first.v1() && accurateRip.v2() == expected.first.v2(), where);
                AUDEX_CHECK_MSG(t, accurateRip.frame450() == expected.first.frame450(), where);
                AUDEX_CHECK_MSG(t, ctdb.value() == expected.second.value(), where);
            }
        }
    }
}
