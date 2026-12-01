#pragma once

#include <QDateTime>
#include <QString>

namespace kmcontrol
{
enum class AdifRetention { Unchanged, Expired, Trimmed, Busy };

// Replacing the file requires all FT logbook writers to be stopped.
AdifRetention retainAdif(const QString& path, const QDateTime& now, bool replace);
}
