#include "services/SystemInfo/detectors/MemoryDetector.h"

#include <QtGlobal>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QVarLengthArray>
#include <cstring>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace {

#ifdef Q_OS_WIN
quint16 readLe16(const BYTE* data, int offset)
{
    return static_cast<quint16>(data[offset]) |
           (static_cast<quint16>(data[offset + 1]) << 8);
}

quint32 readLe32(const BYTE* data, int offset)
{
    return static_cast<quint32>(data[offset]) |
           (static_cast<quint32>(data[offset + 1]) << 8) |
           (static_cast<quint32>(data[offset + 2]) << 16) |
           (static_cast<quint32>(data[offset + 3]) << 24);
}

QString cleanSmbiosString(QString value)
{
    value = value.trimmed();
    if (value.compare(QStringLiteral("Unknown"), Qt::CaseInsensitive) == 0 ||
        value.compare(QStringLiteral("None"), Qt::CaseInsensitive) == 0 ||
        value.compare(QStringLiteral("Not Specified"), Qt::CaseInsensitive) == 0 ||
        value.compare(QStringLiteral("To Be Filled By O.E.M."), Qt::CaseInsensitive) == 0) {
        return QString();
    }
    return value;
}

QString sanitizeMemoryVendor(QString value)
{
    value = value.trimmed();
    static const QRegularExpression reg(
        QStringLiteral(R"(\b(International|Co\.?,?\s*Ltd\.?|Corporation|Corp\.?|Technology|Electronics|Semiconductor|Memory|Holdings?)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    value.replace(reg, QString());
    return value.simplified();
}

QString smbiosString(const BYTE* stringsStart, const BYTE* stringsEnd, quint8 index)
{
    if (index == 0) {
        return QString();
    }

    quint8 currentIndex = 1;
    const BYTE* current = stringsStart;
    while (current < stringsEnd && *current) {
        const char* text = reinterpret_cast<const char*>(current);
        const int length = static_cast<int>(std::strlen(text));
        if (currentIndex == index) {
            return cleanSmbiosString(QString::fromLatin1(text, length));
        }
        current += length + 1;
        ++currentIndex;
    }
    return QString();
}

quint64 smbiosMemorySizeBytes(const BYTE* formatted, quint8 length)
{
    if (length < 0x0E) {
        return 0;
    }

    const quint16 size = readLe16(formatted, 0x0C);
    if (size == 0 || size == 0xFFFF) {
        return 0;
    }

    if (size == 0x7FFF && length >= 0x20) {
        const quint32 extendedSizeMb = readLe32(formatted, 0x1C) & 0x7FFFFFFFU;
        return static_cast<quint64>(extendedSizeMb) * 1024ULL * 1024ULL;
    }

    if ((size & 0x8000U) != 0) {
        return static_cast<quint64>(size & 0x7FFFU) * 1024ULL;
    }

    return static_cast<quint64>(size) * 1024ULL * 1024ULL;
}

int smbiosSpeedMHz(const BYTE* formatted, quint8 length, int baseOffset, int extendedOffset)
{
    if (length < baseOffset + 2) {
        return 0;
    }
    const quint16 speed = readLe16(formatted, baseOffset);
    if (speed == 0xFFFF && length >= extendedOffset + 4) {
        return static_cast<int>(readLe32(formatted, extendedOffset));
    }
    if (speed == 0xFFFF) {
        return 0;
    }
    return static_cast<int>(speed);
}
#endif

}  // namespace

namespace SystemInfo {

#ifdef Q_OS_WIN
QJsonObject MemoryDetector::decodeSmbiosModules() const
{
    QJsonObject object;
    QJsonArray modules;
    QStringList names;
    QSet<QString> seenNames;
    int maxFrequencyMHz = 0;

    const DWORD provider = static_cast<DWORD>('RSMB');
    const UINT size = GetSystemFirmwareTable(provider, 0, nullptr, 0);
    if (size >= 8) {
        QVarLengthArray<BYTE> buffer(static_cast<int>(size));
        if (GetSystemFirmwareTable(provider, 0, buffer.data(), size) == size) {
            const BYTE* raw = buffer.constData();
            const DWORD tableLength = readLe32(raw, 4);
            const BYTE* cursor = raw + 8;
            const BYTE* end = cursor + qMin<DWORD>(tableLength, size - 8);

            while (cursor + 4 <= end) {
                const quint8 type = cursor[0];
                const quint8 length = cursor[1];
                if (length < 4 || cursor + length > end) {
                    break;
                }

                const BYTE* stringsStart = cursor + length;
                const BYTE* stringsEnd = stringsStart;
                while (stringsEnd + 1 < end && !(stringsEnd[0] == 0 && stringsEnd[1] == 0)) {
                    ++stringsEnd;
                }
                if (stringsEnd + 1 >= end) {
                    break;
                }

                if (type == 17) {
                    const quint64 sizeBytes = smbiosMemorySizeBytes(cursor, length);
                    if (sizeBytes > 0) {
                        const QString locator = length > 0x10 ? smbiosString(stringsStart, stringsEnd, cursor[0x10]) : QString();
                        const QString manufacturer = length > 0x17 ? smbiosString(stringsStart, stringsEnd, cursor[0x17]) : QString();
                        const QString partNumber = length > 0x1A ? smbiosString(stringsStart, stringsEnd, cursor[0x1A]) : QString();
                        const QString cleanManufacturer = sanitizeMemoryVendor(manufacturer);

                        // SMBIOS 3.2+ supports 32-bit ExtendedSpeed (0x54) and ExtendedConfiguredMemorySpeed (0x58)
                        const int speedMHz = smbiosSpeedMHz(cursor, length, 0x15, 0x54);
                        const int configuredSpeedMHz = smbiosSpeedMHz(cursor, length, 0x20, 0x58);
                        const int frequencyMHz = configuredSpeedMHz > 0 ? configuredSpeedMHz : speedMHz;

                        QString name = QStringList({cleanManufacturer.isEmpty() ? manufacturer : cleanManufacturer, partNumber})
                                           .join(QLatin1Char(' '))
                                           .trimmed();
                        if (name.isEmpty()) {
                            name = locator;
                        }
                        if (!name.isEmpty() && !seenNames.contains(name)) {
                            seenNames.insert(name);
                            names.append(name);
                        }
                        maxFrequencyMHz = qMax(maxFrequencyMHz, frequencyMHz);

                        QJsonObject module;
                        module.insert(QStringLiteral("name"), name);
                        module.insert(QStringLiteral("locator"), locator);
                        module.insert(QStringLiteral("manufacturer"), manufacturer);
                        module.insert(QStringLiteral("cleanManufacturer"), cleanManufacturer);
                        module.insert(QStringLiteral("partNumber"), partNumber);
                        module.insert(QStringLiteral("sizeBytes"), static_cast<double>(sizeBytes));
                        module.insert(QStringLiteral("speedMHz"), speedMHz);
                        module.insert(QStringLiteral("configuredSpeedMHz"), configuredSpeedMHz);
                        module.insert(QStringLiteral("frequencyMHz"), frequencyMHz);
                        modules.append(module);
                    }
                }

                cursor = stringsEnd + 2;
                if (type == 127) {
                    break;
                }
            }
        }
    }

    object.insert(QStringLiteral("name"), names.join(QStringLiteral(" / ")));
    object.insert(QStringLiteral("frequencyMHz"), maxFrequencyMHz);
    object.insert(QStringLiteral("modules"), modules);
    return object;
}
#endif

QJsonObject MemoryDetector::snapshot() const
{
    QJsonObject object;
#ifdef Q_OS_WIN
    if (!m_hasCachedModules) {
        m_cachedModules = decodeSmbiosModules();
        m_hasCachedModules = true;
    }
    for (auto it = m_cachedModules.constBegin(); it != m_cachedModules.constEnd(); ++it) {
        object.insert(it.key(), it.value());
    }

    quint64 total = 0;
    quint64 avail = 0;
    quint64 used = 0;
    quint64 committed = 0;
    quint64 commitLimit = 0;

    // 对齐 fastfetch memory_windows.c 与任务管理器内存口径
    PERFORMANCE_INFORMATION perf = {};
    perf.cb = sizeof(perf);
    if (GetPerformanceInfo(&perf, sizeof(perf)) && perf.PhysicalTotal > 0 && perf.PageSize > 0) {
        const quint64 pageSize = static_cast<quint64>(perf.PageSize);
        total = static_cast<quint64>(perf.PhysicalTotal) * pageSize;
        avail = static_cast<quint64>(perf.PhysicalAvailable) * pageSize;
        used = total > avail ? total - avail : 0ULL;
        committed = static_cast<quint64>(perf.CommitTotal) * pageSize;
        commitLimit = static_cast<quint64>(perf.CommitLimit) * pageSize;
    } else {
        MEMORYSTATUSEX status = {};
        status.dwLength = sizeof(status);
        if (GlobalMemoryStatusEx(&status)) {
            total = status.ullTotalPhys;
            avail = status.ullAvailPhys;
            used = total > avail ? total - avail : 0ULL;
            commitLimit = status.ullTotalPageFile;
            committed = commitLimit > status.ullAvailPageFile ? commitLimit - status.ullAvailPageFile : 0ULL;
        }
    }

    object.insert(QStringLiteral("totalBytes"), static_cast<double>(total));
    object.insert(QStringLiteral("usedBytes"), static_cast<double>(used));
    object.insert(QStringLiteral("availableBytes"), static_cast<double>(avail));
    object.insert(QStringLiteral("committedBytes"), static_cast<double>(committed));
    object.insert(QStringLiteral("commitLimitBytes"), static_cast<double>(commitLimit));
    object.insert(QStringLiteral("usagePercent"),
                  total > 0 ? static_cast<double>(used) * 100.0 / static_cast<double>(total) : 0.0);
    return object;
#else
    object.insert(QStringLiteral("totalBytes"), 0.0);
    object.insert(QStringLiteral("usedBytes"), 0.0);
    object.insert(QStringLiteral("availableBytes"), 0.0);
    object.insert(QStringLiteral("committedBytes"), 0.0);
    object.insert(QStringLiteral("commitLimitBytes"), 0.0);
    object.insert(QStringLiteral("usagePercent"), 0.0);
    object.insert(QStringLiteral("name"), QString());
    object.insert(QStringLiteral("frequencyMHz"), 0);
    object.insert(QStringLiteral("modules"), QJsonArray());
    return object;
#endif
}

}  // namespace SystemInfo
