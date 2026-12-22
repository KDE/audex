/* AUDEX CDDA EXTRACTOR
 * SPDX-FileCopyrightText: Copyright (C) 2026 Marco Nelles
 * <https://userbase.kde.org/Audex>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <KConfigBase>
#include <kconfig_version.h>

namespace Audex
{

// Writes pending changes to disk before returning. KConfig 6.33 renamed
// sync() to syncNow() and deprecated the old name, while Audex still builds
// against older frameworks.
inline bool syncConfig(KConfigBase &config)
{
#if KCONFIG_VERSION >= QT_VERSION_CHECK(6, 33, 0)
    return config.syncNow();
#else
    return config.sync();
#endif
}

}
