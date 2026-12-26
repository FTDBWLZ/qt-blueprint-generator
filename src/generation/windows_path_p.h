#pragma once

#include <QDir>

#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>

namespace WorkspaceIo {
// Match Qt's handling of long local file names in native attribute checks.
// The extended Win32 namespace skips normalization. Only opt in for an
// already validated drive-absolute path, never for UNC or device paths.
inline QString nativeAttributePath(const QString &absolute)
{
    auto path = QDir::toNativeSeparators(absolute);
    if (path.size() < MAX_PATH || path[1] != ':' || path[2] != '\\'
        || path[0].toUpper() < 'A' || path[0].toUpper() > 'Z') return path;
    for (const auto &part : path.mid(3).split('\\')) {
        if (part.isEmpty() || part.endsWith('.') || part.endsWith(' ')
            || part.contains(':') || part.contains(QChar::Null)) return path;
    }
    return QStringLiteral("\\\\?\\") + path;
}
}
#endif
