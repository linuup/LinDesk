#include "services/SystemInfo/detectors/CpuDetector.h"
#include "services/SystemInfo/detectors/SystemDetector.h"

#include <QtGlobal>
#include <QJsonArray>
#include <QVarLengthArray>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <winternl.h>
#endif

namespace {

#ifdef Q_OS_WIN
struct SysProcPerfInfo {
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER DpcTime;
    LARGE_INTEGER InterruptTime;
    ULONG InterruptCount;
};

struct ProcPowerInfo {
    ULONG Number;
    ULONG MaxMhz;
    ULONG CurrentMhz;
    ULONG MhzLimit;
    ULONG MaxIdleState;
    ULONG CurrentIdleState;
};

bool queryProcessorPerf(int coreCount, QVarLengthArray<SysProcPerfInfo>& buffer)
{
    if (coreCount <= 0) {
        return false;
    }
    using PfnNtQuery = NTSTATUS(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
    static auto pfnNtQuery = reinterpret_cast<PfnNtQuery>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
    if (!pfnNtQuery) {
        return false;
    }
    buffer.resize(coreCount);
    ULONG returnLength = 0;
    return pfnNtQuery(8, buffer.data(),
                      static_cast<ULONG>(sizeof(SysProcPerfInfo) * coreCount),
                      &returnLength) >= 0;
}
#endif

}  // namespace

namespace SystemInfo {

CpuDetector::CpuDetector()
{
#ifdef Q_OS_WIN
    initStaticInfo();
    initPdhCounters();
    warmupCoreSamples();
#endif
}

CpuDetector::~CpuDetector()
{
#ifdef Q_OS_WIN
    if (m_pdhQuery) {
        PdhCloseQuery(reinterpret_cast<PDH_HQUERY>(m_pdhQuery));
        m_pdhQuery = nullptr;
        m_pdhPerfCounter = nullptr;
    }
    if (m_powrProfModule) {
        FreeLibrary(reinterpret_cast<HMODULE>(m_powrProfModule));
        m_powrProfModule = nullptr;
    }
#endif
}

#ifdef Q_OS_WIN
void CpuDetector::initStaticInfo()
{
    if (m_staticInitialized) {
        return;
    }
    m_staticInitialized = true;

    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                      0,
                      KEY_READ,
                      &key) == ERROR_SUCCESS) {
        wchar_t buffer[512] = {};
        DWORD size = sizeof(buffer);
        if (RegQueryValueExW(key, L"ProcessorNameString", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(buffer), &size) == ERROR_SUCCESS &&
            size > 0) {
            m_cpuName = QString::fromWCharArray(buffer).simplified();
        }
        DWORD mhz = 0;
        DWORD mhzSize = sizeof(mhz);
        if (RegQueryValueExW(key, L"~MHz", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(&mhz), &mhzSize) == ERROR_SUCCESS &&
            mhz > 0) {
            m_baseFrequencyMHz = mhz;
        }
        RegCloseKey(key);
    }
    if (m_cpuName.isEmpty()) {
        m_cpuName = QStringLiteral("Unknown CPU");
    }

    DWORD length = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &length);
    if (length > 0) {
        QVarLengthArray<BYTE> buffer(static_cast<int>(length));
        auto* info = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer.data());
        if (GetLogicalProcessorInformationEx(RelationAll, info, &length)) {
            BYTE* cursor = buffer.data();
            BYTE* end = buffer.data() + length;
            while (cursor < end) {
                auto* current = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(cursor);
                if (current->Size == 0) {
                    break;
                }
                if (current->Relationship == RelationProcessorCore) {
                    ++m_physicalCores;
                } else if (current->Relationship == RelationProcessorPackage) {
                    ++m_sockets;
                } else if (current->Relationship == RelationCache) {
                    const CACHE_RELATIONSHIP& cache = current->Cache;
                    if (cache.Level == 1) {
                        m_l1CacheBytes += cache.CacheSize;
                    } else if (cache.Level == 2) {
                        m_l2CacheBytes += cache.CacheSize;
                    } else if (cache.Level == 3) {
                        m_l3CacheBytes += cache.CacheSize;
                    }
                }
                cursor += current->Size;
            }
        }
    }

    m_logicalCores = static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    if (m_physicalCores <= 0) {
        m_physicalCores = m_logicalCores;
    }
    if (m_sockets <= 0) {
        m_sockets = 1;
    }

    m_virtualizationEnabled = IsProcessorFeaturePresent(PF_VIRT_FIRMWARE_ENABLED) != 0;
    m_powrProfModule = LoadLibraryW(L"powrprof.dll");
}

void CpuDetector::initPdhCounters()
{
    if (m_pdhInitialized) {
        return;
    }
    m_pdhInitialized = true;

    PDH_HQUERY query = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS && query) {
        m_pdhQuery = query;
        PDH_HCOUNTER perfCounter = nullptr;
        if (PdhAddEnglishCounterW(query,
                                  L"\\Processor Information(_Total)\\% Processor Performance",
                                  0,
                                  &perfCounter) == ERROR_SUCCESS) {
            m_pdhPerfCounter = perfCounter;
        }
        if (PdhCollectQueryData(query) == ERROR_SUCCESS) {
            m_hasPdhSample = true;
        }
    }
}

void CpuDetector::warmupCoreSamples()
{
    const int coreCount = m_logicalCores > 0
        ? m_logicalCores
        : static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    QVarLengthArray<SysProcPerfInfo> perfBuffer;
    if (!queryProcessorPerf(coreCount, perfBuffer)) {
        return;
    }

    m_lastCoreSamples.resize(coreCount);
    for (int i = 0; i < coreCount; ++i) {
        m_lastCoreSamples[i].idle = static_cast<quint64>(perfBuffer[i].IdleTime.QuadPart);
        m_lastCoreSamples[i].kernel = static_cast<quint64>(perfBuffer[i].KernelTime.QuadPart);
        m_lastCoreSamples[i].user = static_cast<quint64>(perfBuffer[i].UserTime.QuadPart);
    }
    m_hasCoreSamples = true;
}
#endif

QJsonObject CpuDetector::snapshot(const SystemDetector& systemDetector)
{
    QJsonObject object;

#ifdef Q_OS_WIN
    initStaticInfo();
    initPdhCounters();

    const int coreCount = m_logicalCores > 0
        ? m_logicalCores
        : static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));

    QVarLengthArray<SysProcPerfInfo> perfBuffer;
    const bool hasPerfData = queryProcessorPerf(coreCount, perfBuffer);

    QVarLengthArray<ProcPowerInfo> powerBuffer(coreCount);
    bool hasPowerData = false;
    if (coreCount > 0 && m_powrProfModule) {
        using PfnCallNtPower = NTSTATUS(NTAPI*)(int, PVOID, ULONG, PVOID, ULONG);
        auto pfnPower = reinterpret_cast<PfnCallNtPower>(
            GetProcAddress(reinterpret_cast<HMODULE>(m_powrProfModule), "CallNtPowerInformation"));
        if (pfnPower &&
            pfnPower(11, nullptr, 0, powerBuffer.data(),
                     static_cast<ULONG>(sizeof(ProcPowerInfo) * coreCount)) >= 0) {
            hasPowerData = true;
            if (powerBuffer[0].MaxMhz > 0) {
                m_baseFrequencyMHz = powerBuffer[0].MaxMhz;
            }
        }
    }

    double perfRatio = 0.0;
    if (m_pdhQuery) {
        auto query = reinterpret_cast<PDH_HQUERY>(m_pdhQuery);
        if (PdhCollectQueryData(query) == ERROR_SUCCESS && m_hasPdhSample) {
            if (m_pdhPerfCounter) {
                PDH_FMT_COUNTERVALUE val = {};
                if (PdhGetFormattedCounterValue(reinterpret_cast<PDH_HCOUNTER>(m_pdhPerfCounter),
                                                PDH_FMT_DOUBLE, nullptr, &val) == ERROR_SUCCESS &&
                    val.CStatus == ERROR_SUCCESS && val.doubleValue > 0.0) {
                    perfRatio = val.doubleValue / 100.0;
                }
            }
        }
        m_hasPdhSample = true;
    }

    double avgCoreMhz = 0.0;
    if (hasPowerData && coreCount > 0) {
        double sumMhz = 0.0;
        int validCores = 0;
        for (int i = 0; i < coreCount; ++i) {
            if (powerBuffer[i].CurrentMhz > 0) {
                sumMhz += static_cast<double>(powerBuffer[i].CurrentMhz);
                ++validCores;
            }
        }
        if (validCores > 0) {
            avgCoreMhz = sumMhz / static_cast<double>(validCores);
        }
    }

    double currentFrequencyMHz = avgCoreMhz;
    if (perfRatio > 0.05 && m_baseFrequencyMHz > 0) {
        currentFrequencyMHz = static_cast<double>(m_baseFrequencyMHz) * perfRatio;
    } else if (currentFrequencyMHz <= 0.0) {
        currentFrequencyMHz = static_cast<double>(m_baseFrequencyMHz);
    }

    double totalUsage = 0.0;
    QJsonArray coresArray;
    if (hasPerfData) {
        if (m_lastCoreSamples.size() != coreCount) {
            m_lastCoreSamples.resize(coreCount);
            m_hasCoreSamples = false;
        }

        quint64 sumBusyDelta = 0;
        quint64 sumTotalDelta = 0;

        for (int i = 0; i < coreCount; ++i) {
            const auto& item = perfBuffer[i];
            const quint64 idle = static_cast<quint64>(item.IdleTime.QuadPart);
            const quint64 kernel = static_cast<quint64>(item.KernelTime.QuadPart);
            const quint64 user = static_cast<quint64>(item.UserTime.QuadPart);

            double coreUsage = 0.0;
            if (m_hasCoreSamples) {
                const quint64 idleDelta = idle >= m_lastCoreSamples[i].idle ? idle - m_lastCoreSamples[i].idle : 0ULL;
                const quint64 kernelDelta = kernel >= m_lastCoreSamples[i].kernel ? kernel - m_lastCoreSamples[i].kernel : 0ULL;
                const quint64 userDelta = user >= m_lastCoreSamples[i].user ? user - m_lastCoreSamples[i].user : 0ULL;
                const quint64 totalDelta = kernelDelta + userDelta;
                if (totalDelta > 0 && totalDelta >= idleDelta) {
                    const quint64 busyDelta = totalDelta - idleDelta;
                    coreUsage = (static_cast<double>(busyDelta) * 100.0) / static_cast<double>(totalDelta);
                    sumBusyDelta += busyDelta;
                    sumTotalDelta += totalDelta;
                }
            }

            m_lastCoreSamples[i].idle = idle;
            m_lastCoreSamples[i].kernel = kernel;
            m_lastCoreSamples[i].user = user;

            double coreFreq = currentFrequencyMHz;
            if (hasPowerData && powerBuffer[i].CurrentMhz > 0) {
                coreFreq = (perfRatio > 1.0 && powerBuffer[i].CurrentMhz == powerBuffer[i].MaxMhz)
                    ? currentFrequencyMHz
                    : static_cast<double>(powerBuffer[i].CurrentMhz);
            }

            QJsonObject coreObj;
            coreObj.insert(QStringLiteral("id"), i);
            coreObj.insert(QStringLiteral("name"), QStringLiteral("C%1").arg(i));
            coreObj.insert(QStringLiteral("usage"), qBound(0.0, coreUsage, 100.0));
            coreObj.insert(QStringLiteral("frequencyMHz"), coreFreq);
            coresArray.append(coreObj);
        }

        if (m_hasCoreSamples && sumTotalDelta > 0) {
            totalUsage = (static_cast<double>(sumBusyDelta) * 100.0) / static_cast<double>(sumTotalDelta);
        }
        m_hasCoreSamples = true;
    }

    int processCount = 0;
    int threadCount = 0;
    int handleCount = 0;
    PERFORMANCE_INFORMATION perfInfo = {};
    perfInfo.cb = sizeof(perfInfo);
    if (GetPerformanceInfo(&perfInfo, sizeof(perfInfo))) {
        processCount = static_cast<int>(perfInfo.ProcessCount);
        threadCount = static_cast<int>(perfInfo.ThreadCount);
        handleCount = static_cast<int>(perfInfo.HandleCount);
    }

    const bool isThrottling = (totalUsage > 80.0 && perfRatio > 0.05 && perfRatio < 0.7);
    const QJsonObject uptime = systemDetector.uptimeSnapshot();

    object.insert(QStringLiteral("name"), m_cpuName);
    object.insert(QStringLiteral("physicalCores"), m_physicalCores);
    object.insert(QStringLiteral("logicalCores"), m_logicalCores);
    object.insert(QStringLiteral("sockets"), m_sockets);
    object.insert(QStringLiteral("usagePercent"), qBound(0.0, totalUsage, 100.0));
    object.insert(QStringLiteral("baseFrequencyMHz"), static_cast<double>(m_baseFrequencyMHz));
    object.insert(QStringLiteral("currentFrequencyMHz"), currentFrequencyMHz);
    object.insert(QStringLiteral("temperatureC"), 0.0);
    object.insert(QStringLiteral("temperatureAvailable"), false);
    object.insert(QStringLiteral("powerWatts"), 0.0);
    object.insert(QStringLiteral("powerAvailable"), false);
    object.insert(QStringLiteral("isThrottling"), isThrottling);
    object.insert(QStringLiteral("tempWarning"), false);
    object.insert(QStringLiteral("processCount"), processCount);
    object.insert(QStringLiteral("threadCount"), threadCount);
    object.insert(QStringLiteral("handleCount"), handleCount);
    object.insert(QStringLiteral("virtualizationEnabled"), m_virtualizationEnabled);

    object.insert(QStringLiteral("kernelUptimeSeconds"), uptime.value(QStringLiteral("kernelUptimeSeconds")));
    object.insert(QStringLiteral("kernelBootTimestampMs"), uptime.value(QStringLiteral("kernelBootTimestampMs")));
    object.insert(QStringLiteral("activeUptimeSeconds"), uptime.value(QStringLiteral("activeUptimeSeconds")));
    object.insert(QStringLiteral("activeBootTimestampMs"), uptime.value(QStringLiteral("activeBootTimestampMs")));
    object.insert(QStringLiteral("uptimeSeconds"), uptime.value(QStringLiteral("uptimeSeconds")));
    object.insert(QStringLiteral("bootTimestampMs"), uptime.value(QStringLiteral("bootTimestampMs")));

    object.insert(QStringLiteral("l1CacheKB"), static_cast<double>(m_l1CacheBytes) / 1024.0);
    object.insert(QStringLiteral("l2CacheMB"), static_cast<double>(m_l2CacheBytes) / (1024.0 * 1024.0));
    object.insert(QStringLiteral("l3CacheBytes"), static_cast<double>(m_l3CacheBytes));
    object.insert(QStringLiteral("l3CacheMB"), static_cast<double>(m_l3CacheBytes) / (1024.0 * 1024.0));
    object.insert(QStringLiteral("cores"), coresArray);
#else
    object.insert(QStringLiteral("name"), QStringLiteral("Unknown CPU"));
    object.insert(QStringLiteral("physicalCores"), 0);
    object.insert(QStringLiteral("logicalCores"), 0);
    object.insert(QStringLiteral("usagePercent"), 0.0);
    object.insert(QStringLiteral("baseFrequencyMHz"), 0.0);
    object.insert(QStringLiteral("currentFrequencyMHz"), 0.0);
    object.insert(QStringLiteral("temperatureC"), 0.0);
    object.insert(QStringLiteral("temperatureAvailable"), false);
    object.insert(QStringLiteral("powerWatts"), 0.0);
    object.insert(QStringLiteral("powerAvailable"), false);
    object.insert(QStringLiteral("isThrottling"), false);
    object.insert(QStringLiteral("tempWarning"), false);
    object.insert(QStringLiteral("processCount"), 0);
    object.insert(QStringLiteral("uptimeSeconds"), 0.0);
#endif
    return object;
}

}  // namespace SystemInfo
