#include "services/SystemInfo/detectors/DiskDetector.h"

#include <QtGlobal>
#include <QJsonArray>
#include <QString>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cwchar>
#endif

namespace SystemInfo {

QJsonObject DiskDetector::snapshot() const
{
    QJsonObject object;
    QJsonArray drives;
    quint64 totalBytes = 0;
    quint64 freeBytes = 0;

#ifdef Q_OS_WIN
    wchar_t driveBuffer[512] = {};
    const DWORD maxLen = static_cast<DWORD>(sizeof(driveBuffer) / sizeof(driveBuffer[0]));
    const DWORD length = GetLogicalDriveStringsW(maxLen, driveBuffer);
    if (length > 0 && length < maxLen) {
        const wchar_t* cursor = driveBuffer;
        const wchar_t* end = driveBuffer + length;
        while (cursor < end && *cursor) {
            const QString root = QString::fromWCharArray(cursor);
            cursor += wcslen(cursor) + 1;
            const auto* rootW = reinterpret_cast<LPCWSTR>(root.utf16());
            if (GetDriveTypeW(rootW) != DRIVE_FIXED) {
                continue;
            }

            ULARGE_INTEGER freeToCaller = {};
            ULARGE_INTEGER total = {};
            ULARGE_INTEGER free = {};
            if (!GetDiskFreeSpaceExW(rootW, &freeToCaller, &total, &free)) {
                continue;
            }

            totalBytes += total.QuadPart;
            freeBytes += free.QuadPart;

            QJsonObject drive;
            drive.insert(QStringLiteral("root"), root);
            drive.insert(QStringLiteral("totalBytes"), static_cast<double>(total.QuadPart));
            drive.insert(QStringLiteral("freeBytes"), static_cast<double>(free.QuadPart));
            drive.insert(QStringLiteral("usedBytes"),
                         static_cast<double>(total.QuadPart > free.QuadPart ? total.QuadPart - free.QuadPart : 0ULL));
            drives.append(drive);
        }
    }
#endif

    object.insert(QStringLiteral("totalBytes"), static_cast<double>(totalBytes));
    object.insert(QStringLiteral("freeBytes"), static_cast<double>(freeBytes));
    object.insert(QStringLiteral("usedBytes"),
                  static_cast<double>(totalBytes > freeBytes ? totalBytes - freeBytes : 0ULL));
    object.insert(QStringLiteral("drives"), drives);

    QJsonObject mainDrive;
    for (const auto& dVal : drives) {
        const QJsonObject dObj = dVal.toObject();
        if (dObj.value(QStringLiteral("root")).toString().startsWith(QStringLiteral("C:"), Qt::CaseInsensitive)) {
            mainDrive = dObj;
            break;
        }
    }
    if (mainDrive.isEmpty() && !drives.isEmpty()) {
        mainDrive = drives.first().toObject();
    }
    object.insert(QStringLiteral("mainDrive"), mainDrive);
    return object;
}

}  // namespace SystemInfo
