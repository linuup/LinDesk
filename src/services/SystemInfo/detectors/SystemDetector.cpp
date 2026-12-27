#include "services/SystemInfo/detectors/SystemDetector.h"

#include <QtGlobal>
#include <QDateTime>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winternl.h>
#endif

namespace SystemInfo {

QString SystemDetector::osVersionText() const
{
#ifdef Q_OS_WIN
    using RtlGetVersionPtr = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto rtlGetVersion = ntdll
        ? reinterpret_cast<RtlGetVersionPtr>(GetProcAddress(ntdll, "RtlGetVersion"))
        : nullptr;

    if (rtlGetVersion) {
        RTL_OSVERSIONINFOW version = {};
        version.dwOSVersionInfoSize = sizeof(version);
        if (rtlGetVersion(&version) == 0) {
            QString productLabel;
            if (version.dwMajorVersion == 10 && version.dwBuildNumber >= 22000) {
                productLabel = QStringLiteral("Windows 11");
            } else if (version.dwMajorVersion == 10) {
                productLabel = QStringLiteral("Windows 10");
            } else {
                productLabel = QStringLiteral("Windows %1.%2")
                    .arg(version.dwMajorVersion)
                    .arg(version.dwMinorVersion);
            }

            QString displayVersion;
            DWORD ubr = 0;
            bool hasUbr = false;
            HKEY key = nullptr;
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                              L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                              0,
                              KEY_READ,
                              &key) == ERROR_SUCCESS) {
                wchar_t buf[128] = {};
                DWORD bufSize = sizeof(buf);
                if (RegQueryValueExW(key, L"DisplayVersion", nullptr, nullptr,
                                     reinterpret_cast<LPBYTE>(buf), &bufSize) == ERROR_SUCCESS) {
                    displayVersion = QString::fromWCharArray(buf).trimmed();
                }
                DWORD ubrSize = sizeof(ubr);
                if (RegQueryValueExW(key, L"UBR", nullptr, nullptr,
                                     reinterpret_cast<LPBYTE>(&ubr), &ubrSize) == ERROR_SUCCESS) {
                    hasUbr = true;
                }
                RegCloseKey(key);
            }

            QString buildText = QStringLiteral("%1.%2.%3")
                .arg(version.dwMajorVersion)
                .arg(version.dwMinorVersion)
                .arg(version.dwBuildNumber);
            if (hasUbr) {
                buildText.append(QStringLiteral(".%1").arg(ubr));
            }
            if (!displayVersion.isEmpty()) {
                return QStringLiteral("%1 %2 %3").arg(productLabel, displayVersion, buildText);
            }
            return QStringLiteral("%1 %2").arg(productLabel, buildText);
        }
    }
#endif
    return QStringLiteral("Windows");
}

QJsonObject SystemDetector::uptimeSnapshot() const
{
    QJsonObject object;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

#ifdef Q_OS_WIN
    struct SysTimeOfDayInfo {
        LARGE_INTEGER BootTime;
        LARGE_INTEGER CurrentTime;
        LARGE_INTEGER TimeZoneBias;
        ULONG TimeZoneId;
        ULONG Reserved;
        ULONGLONG BootId;
    };

    using PfnNtQuery = NTSTATUS(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
    static auto pfnNtQueryTime = reinterpret_cast<PfnNtQuery>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));

    SysTimeOfDayInfo tod = {};
    ULONG retLen = 0;
    quint64 kernelUptimeSec = 0;
    qint64 kernelBootMs = 0;
    if (pfnNtQueryTime &&
        pfnNtQueryTime(3, &tod, sizeof(tod), &retLen) >= 0 &&
        tod.CurrentTime.QuadPart > tod.BootTime.QuadPart) {
        const quint64 diff100ns = static_cast<quint64>(tod.CurrentTime.QuadPart - tod.BootTime.QuadPart);
        kernelUptimeSec = diff100ns / 10000000ULL;
        kernelBootMs = static_cast<qint64>(
            (static_cast<quint64>(tod.BootTime.QuadPart) - 116444736000000000ULL) / 10000ULL);
    } else {
        kernelUptimeSec = GetTickCount64() / 1000ULL;
        kernelBootMs = nowMs - static_cast<qint64>(kernelUptimeSec * 1000ULL);
    }

    const quint64 activeUptimeSec = GetTickCount64() / 1000ULL;
    const qint64 activeBootMs = nowMs - static_cast<qint64>(activeUptimeSec * 1000ULL);

    object.insert(QStringLiteral("kernelUptimeSeconds"), static_cast<double>(kernelUptimeSec));
    object.insert(QStringLiteral("kernelBootTimestampMs"), static_cast<double>(kernelBootMs));
    object.insert(QStringLiteral("activeUptimeSeconds"), static_cast<double>(activeUptimeSec));
    object.insert(QStringLiteral("activeBootTimestampMs"), static_cast<double>(activeBootMs));
    object.insert(QStringLiteral("uptimeSeconds"), static_cast<double>(activeUptimeSec));
    object.insert(QStringLiteral("bootTimestampMs"), static_cast<double>(activeBootMs));
#else
    object.insert(QStringLiteral("kernelUptimeSeconds"), 0.0);
    object.insert(QStringLiteral("kernelBootTimestampMs"), 0.0);
    object.insert(QStringLiteral("activeUptimeSeconds"), 0.0);
    object.insert(QStringLiteral("activeBootTimestampMs"), 0.0);
    object.insert(QStringLiteral("uptimeSeconds"), 0.0);
    object.insert(QStringLiteral("bootTimestampMs"), 0.0);
#endif

    object.insert(QStringLiteral("timestampMs"), static_cast<double>(nowMs));
    return object;
}

QJsonObject SystemDetector::batterySnapshot() const
{
    QJsonObject object;
#ifdef Q_OS_WIN
    SYSTEM_POWER_STATUS status = {};
    if (GetSystemPowerStatus(&status)) {
        const bool hasBattery = (status.BatteryFlag != 128) && (status.BatteryFlag != 255);
        const bool acOnline = (status.ACLineStatus == 1);
        const bool charging = hasBattery && ((status.BatteryFlag & 8) != 0 || acOnline);
        const int percent = (hasBattery && status.BatteryLifePercent <= 100)
            ? static_cast<int>(status.BatteryLifePercent)
            : -1;
        const int lifeSeconds = (hasBattery && status.BatteryLifeTime != static_cast<DWORD>(-1))
            ? static_cast<int>(status.BatteryLifeTime)
            : -1;

        object.insert(QStringLiteral("available"), hasBattery);
        object.insert(QStringLiteral("charging"), charging);
        object.insert(QStringLiteral("acLineOnline"), acOnline);
        object.insert(QStringLiteral("percent"), percent);
        object.insert(QStringLiteral("lifeSeconds"), lifeSeconds);
        return object;
    }
#endif
    object.insert(QStringLiteral("available"), false);
    object.insert(QStringLiteral("charging"), false);
    object.insert(QStringLiteral("acLineOnline"), false);
    object.insert(QStringLiteral("percent"), -1);
    object.insert(QStringLiteral("lifeSeconds"), -1);
    return object;
}

}  // namespace SystemInfo
