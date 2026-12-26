#pragma once

#include "app/project_history.h"

namespace ProjectHistory::Snapshot {
inline constexpr qint64 MaxFileBytes = 4 * 1024 * 1024;
inline constexpr qint64 MaxBytes = 12 * 1024 * 1024;
inline constexpr int MaxFiles = 2048;
bool safeText(const QString &text);
bool safeFile(const QString &absolute);
bool validateContent(const QString &key, const QByteArray &body, QString *error);
bool allowed(const QString &relative);
bool collect(const QString &blueprint, const QString &workspace, const QString &expectedHash,
             Files &files, QString *error);
bool publish(const Files &files, const QString &parent, const QString &folder,
             QString &restoredBlueprint, QString *error);
}
