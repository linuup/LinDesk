#include "services/SystemInfo/detectors/GpuDetector.h"

#include <QtGlobal>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QVarLengthArray>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <dxgi1_4.h>
#include <pdh.h>
#include <pdhmsg.h>
#endif

namespace {

#ifdef Q_OS_WIN
quint64 dxgiLuidKey(const LUID& luid)
{
    return (static_cast<quint64>(static_cast<quint32>(luid.HighPart)) << 32) |
           static_cast<quint32>(luid.LowPart);
}

QString dxgiAdapterIdentityKey(const DXGI_ADAPTER_DESC1& desc)
{
    return QStringLiteral("%1|%2|%3|%4|%5|%6|%7|%8")
        .arg(QString::fromWCharArray(desc.Description).trimmed())
        .arg(desc.VendorId)
        .arg(desc.DeviceId)
        .arg(desc.SubSysId)
        .arg(desc.Revision)
        .arg(static_cast<qulonglong>(desc.DedicatedVideoMemory))
        .arg(static_cast<qulonglong>(desc.DedicatedSystemMemory))
        .arg(static_cast<qulonglong>(desc.SharedSystemMemory));
}

bool parseGpuEngineInstance(const QString& instanceName, quint64& luidKey, QString& engineKey)
{
    // 实例格式示例: pid_1234_luid_0x00000000_0x00012ABC_phys_0_eng_0_engtype_3D
    static const QRegularExpression rx(
        QStringLiteral(R"(luid_0x([0-9a-fA-F]+)_0x([0-9a-fA-F]+)_.*?(eng_\d+_engtype_[^_]+|engtype_[^_]+))"));
    const QRegularExpressionMatch match = rx.match(instanceName);
    if (!match.hasMatch()) {
        return false;
    }

    bool okHigh = false;
    bool okLow = false;
    const quint32 highPart = match.captured(1).toUInt(&okHigh, 16);
    const quint32 lowPart = match.captured(2).toUInt(&okLow, 16);
    if (!okHigh || !okLow) {
        return false;
    }

    luidKey = (static_cast<quint64>(highPart) << 32) | lowPart;
    engineKey = match.captured(3);
    return true;
}
#endif

}  // namespace

namespace SystemInfo {

GpuDetector::GpuDetector()
{
#ifdef Q_OS_WIN
    initPdhCounters();
#endif
}

GpuDetector::~GpuDetector()
{
#ifdef Q_OS_WIN
    if (m_pdhQuery) {
        PdhCloseQuery(reinterpret_cast<PDH_HQUERY>(m_pdhQuery));
        m_pdhQuery = nullptr;
        m_pdhUsageCounter = nullptr;
    }
    if (m_nvmlModule) {
        using NvmlShutdownFunc = int(*)();
        auto nvmlShutdown = reinterpret_cast<NvmlShutdownFunc>(
            GetProcAddress(reinterpret_cast<HMODULE>(m_nvmlModule), "nvmlShutdown"));
        if (nvmlShutdown) {
            nvmlShutdown();
        }
        FreeLibrary(reinterpret_cast<HMODULE>(m_nvmlModule));
        m_nvmlModule = nullptr;
    }
#endif
}

#ifdef Q_OS_WIN
void GpuDetector::initPdhCounters()
{
    if (m_pdhQuery || m_pdhFailed) {
        return;
    }

    PDH_HQUERY query = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS || !query) {
        m_pdhFailed = true;
        return;
    }

    PDH_HCOUNTER counter = nullptr;
    const wchar_t* counterPath = L"\\GPU Engine(*)\\Utilization Percentage";
    if (PdhAddEnglishCounterW(query, counterPath, 0, &counter) != ERROR_SUCCESS &&
        PdhAddCounterW(query, counterPath, 0, &counter) != ERROR_SUCCESS) {
        PdhCloseQuery(query);
        m_pdhFailed = true;
        return;
    }

    m_pdhQuery = query;
    m_pdhUsageCounter = counter;
    if (PdhCollectQueryData(query) == ERROR_SUCCESS) {
        m_hasPdhSample = true;
    }
}

QHash<quint64, double> GpuDetector::queryPdhUsageByLuid()
{
    QHash<quint64, double> result;
    initPdhCounters();
    if (m_pdhFailed || !m_pdhQuery || !m_pdhUsageCounter) {
        return result;
    }

    auto query = reinterpret_cast<PDH_HQUERY>(m_pdhQuery);
    auto counter = reinterpret_cast<PDH_HCOUNTER>(m_pdhUsageCounter);
    if (PdhCollectQueryData(query) != ERROR_SUCCESS) {
        return result;
    }
    if (!m_hasPdhSample) {
        m_hasPdhSample = true;
        return result;
    }

    DWORD bufferSize = 0;
    DWORD itemCount = 0;
    PDH_STATUS status = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bufferSize, &itemCount, nullptr);
    if (status != PDH_MORE_DATA || bufferSize == 0 || itemCount == 0) {
        return result;
    }

    QVarLengthArray<BYTE> buffer(static_cast<int>(bufferSize));
    auto* items = reinterpret_cast<PPDH_FMT_COUNTERVALUE_ITEM_W>(buffer.data());
    status = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bufferSize, &itemCount, items);
    if (status != ERROR_SUCCESS) {
        return result;
    }

    // 任务管理器同款算法：同 LUID 同引擎按进程求和，同 LUID 不同引擎取最大值
    QHash<quint64, QHash<QString, double>> luidEngineSums;
    for (DWORD i = 0; i < itemCount; ++i) {
        if (items[i].FmtValue.CStatus != ERROR_SUCCESS || !items[i].szName) {
            continue;
        }
        const double val = items[i].FmtValue.doubleValue;
        if (val <= 0.0) {
            continue;
        }
        quint64 luidKey = 0;
        QString engineKey;
        if (parseGpuEngineInstance(QString::fromWCharArray(items[i].szName), luidKey, engineKey)) {
            luidEngineSums[luidKey][engineKey] += val;
        }
    }

    for (auto it = luidEngineSums.constBegin(); it != luidEngineSums.constEnd(); ++it) {
        double maxEngineUsage = 0.0;
        for (auto engIt = it.value().constBegin(); engIt != it.value().constEnd(); ++engIt) {
            maxEngineUsage = qMax(maxEngineUsage, engIt.value());
        }
        result.insert(it.key(), qBound(0.0, maxEngineUsage, 100.0));
    }

    return result;
}

bool GpuDetector::queryNvmlPrimary(QJsonObject& gpuObj, double& nvmlGpuUsage, quint64& nvmlUsedVram)
{
    nvmlUsedVram = 0;
    if (!m_nvmlAttempted) {
        m_nvmlAttempted = true;
        HMODULE hMod = LoadLibraryW(L"nvml.dll");
        if (hMod) {
            using NvmlInitFunc = int(*)();
            auto nvmlInit = reinterpret_cast<NvmlInitFunc>(GetProcAddress(hMod, "nvmlInit_v2"));
            if (nvmlInit && nvmlInit() == 0) {
                m_nvmlLoaded = true;
                m_nvmlModule = hMod;
            } else {
                FreeLibrary(hMod);
            }
        }
    }

    if (!m_nvmlLoaded || !m_nvmlModule) {
        return false;
    }

    auto hMod = reinterpret_cast<HMODULE>(m_nvmlModule);
    struct NvmlUtilization {
        unsigned int gpu;
        unsigned int memory;
    };
    struct NvmlMemory {
        unsigned long long total;
        unsigned long long free;
        unsigned long long used;
    };

    using NvmlGetHandleFunc = int(*)(unsigned int, void**);
    using NvmlGetTempFunc = int(*)(void*, int, unsigned int*);
    using NvmlGetClockFunc = int(*)(void*, int, unsigned int*);
    using NvmlGetFanFunc = int(*)(void*, unsigned int*);
    using NvmlGetPowerFunc = int(*)(void*, unsigned int*);
    using NvmlGetUtilFunc = int(*)(void*, NvmlUtilization*);
    using NvmlGetMemoryFunc = int(*)(void*, NvmlMemory*);

    auto nvmlGetHandle = reinterpret_cast<NvmlGetHandleFunc>(GetProcAddress(hMod, "nvmlDeviceGetHandleByIndex_v2"));
    if (!nvmlGetHandle) {
        return false;
    }

    void* device = nullptr;
    if (nvmlGetHandle(0, &device) != 0 || !device) {
        return false;
    }

    auto nvmlGetTemp = reinterpret_cast<NvmlGetTempFunc>(GetProcAddress(hMod, "nvmlDeviceGetTemperature"));
    auto nvmlGetClock = reinterpret_cast<NvmlGetClockFunc>(GetProcAddress(hMod, "nvmlDeviceGetClockInfo"));
    auto nvmlGetFan = reinterpret_cast<NvmlGetFanFunc>(GetProcAddress(hMod, "nvmlDeviceGetFanSpeed"));
    auto nvmlGetPower = reinterpret_cast<NvmlGetPowerFunc>(GetProcAddress(hMod, "nvmlDeviceGetPowerUsage"));
    auto nvmlGetPowerLimit = reinterpret_cast<NvmlGetPowerFunc>(GetProcAddress(hMod, "nvmlDeviceGetEnforcedPowerLimit"));
    auto nvmlGetUtil = reinterpret_cast<NvmlGetUtilFunc>(GetProcAddress(hMod, "nvmlDeviceGetUtilizationRates"));
    auto nvmlGetMemory = reinterpret_cast<NvmlGetMemoryFunc>(GetProcAddress(hMod, "nvmlDeviceGetMemoryInfo"));

    unsigned int temp = 0;
    if (nvmlGetTemp && nvmlGetTemp(device, 0, &temp) == 0) {
        gpuObj.insert(QStringLiteral("temperatureC"), static_cast<double>(temp));
    }

    unsigned int clockGfx = 0;
    if (nvmlGetClock && nvmlGetClock(device, 0, &clockGfx) == 0) {
        gpuObj.insert(QStringLiteral("clockGraphicsMHz"), static_cast<double>(clockGfx));
    }

    unsigned int clockMem = 0;
    if (nvmlGetClock && nvmlGetClock(device, 2, &clockMem) == 0) {
        gpuObj.insert(QStringLiteral("clockMemoryMHz"), static_cast<double>(clockMem));
    }

    unsigned int fanSpeed = 0;
    if (nvmlGetFan && nvmlGetFan(device, &fanSpeed) == 0) {
        gpuObj.insert(QStringLiteral("fanSpeedPercent"), static_cast<double>(fanSpeed));
    }

    unsigned int powerMw = 0;
    if (nvmlGetPower && nvmlGetPower(device, &powerMw) == 0) {
        gpuObj.insert(QStringLiteral("powerWatts"), static_cast<double>(powerMw) / 1000.0);
    }

    unsigned int powerLimitMw = 0;
    if (nvmlGetPowerLimit && nvmlGetPowerLimit(device, &powerLimitMw) == 0) {
        gpuObj.insert(QStringLiteral("powerLimitWatts"), static_cast<double>(powerLimitMw) / 1000.0);
    }

    NvmlMemory mem = {};
    if (nvmlGetMemory && nvmlGetMemory(device, &mem) == 0) {
        nvmlUsedVram = static_cast<quint64>(mem.used);
    }

    NvmlUtilization util = {};
    if (nvmlGetUtil && nvmlGetUtil(device, &util) == 0) {
        nvmlGpuUsage = qBound(0.0, static_cast<double>(util.gpu), 100.0);
        gpuObj.insert(QStringLiteral("memoryControllerUsagePercent"),
                      qBound(0.0, static_cast<double>(util.memory), 100.0));
        return true;
    }

    return false;
}
#endif

QJsonObject GpuDetector::snapshot()
{
    QJsonObject object;
    QJsonArray adapters;
    QString primaryName;
    quint64 dedicatedVideoMemoryBytes = 0;
    quint64 dedicatedSystemMemoryBytes = 0;
    quint64 sharedSystemMemoryBytes = 0;
    quint64 usedVideoMemoryBytes = 0;
    double primaryUsagePercent = 0.0;

#ifdef Q_OS_WIN
    const QHash<quint64, double> pdhUsageByLuid = queryPdhUsageByLuid();
    double nvmlGpuUsage = -1.0;
    quint64 nvmlUsedVram = 0;
    const bool hasNvmlUsage = queryNvmlPrimary(object, nvmlGpuUsage, nvmlUsedVram);

    QSet<QString> seenAdapterKeys;
    IDXGIFactory1* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) && factory) {
        UINT index = 0;
        IDXGIAdapter1* adapter = nullptr;
        while (factory->EnumAdapters1(index, &adapter) != DXGI_ERROR_NOT_FOUND) {
            DXGI_ADAPTER_DESC1 desc = {};
            if (adapter && SUCCEEDED(adapter->GetDesc1(&desc))) {
                const QString adapterKey = dxgiAdapterIdentityKey(desc);
                if (seenAdapterKeys.contains(adapterKey)) {
                    adapter->Release();
                    adapter = nullptr;
                    ++index;
                    continue;
                }
                seenAdapterKeys.insert(adapterKey);

                const bool software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
                const quint64 luid = dxgiLuidKey(desc.AdapterLuid);

                // 对齐 fastfetch gpu_windows.c：通过 IDXGIAdapter3 获取实时动态显存占用
                quint64 adapterUsedVram = 0;
                quint64 adapterBudgetVram = 0;
                IDXGIAdapter3* adapter3 = nullptr;
                if (!software && SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&adapter3))) && adapter3) {
                    DXGI_QUERY_VIDEO_MEMORY_INFO memInfo = {};
                    if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memInfo))) {
                        adapterUsedVram = static_cast<quint64>(memInfo.CurrentUsage);
                        adapterBudgetVram = static_cast<quint64>(memInfo.Budget);
                    }
                    adapter3->Release();
                }

                double adapterUsage = 0.0;
                if (!software) {
                    // 优先使用与 Windows 任务管理器同口径的 PDH 按 LUID 分引擎最大值，未命中时回退 NVML
                    if (pdhUsageByLuid.contains(luid)) {
                        adapterUsage = pdhUsageByLuid.value(luid);
                    } else if (desc.VendorId == 0x10DE && hasNvmlUsage && nvmlGpuUsage >= 0.0) {
                        adapterUsage = nvmlGpuUsage;
                    }
                    if (desc.VendorId == 0x10DE && nvmlUsedVram > 0) {
                        adapterUsedVram = nvmlUsedVram;
                    }
                }

                const QString name = QString::fromWCharArray(desc.Description).trimmed();
                QJsonObject item;
                item.insert(QStringLiteral("name"), name);
                item.insert(QStringLiteral("vendorId"), static_cast<double>(desc.VendorId));
                item.insert(QStringLiteral("deviceId"), static_cast<double>(desc.DeviceId));
                item.insert(QStringLiteral("subSysId"), static_cast<double>(desc.SubSysId));
                item.insert(QStringLiteral("revision"), static_cast<double>(desc.Revision));
                item.insert(QStringLiteral("luid"), QString::number(luid));
                item.insert(QStringLiteral("dedicatedVideoMemoryBytes"), static_cast<double>(desc.DedicatedVideoMemory));
                item.insert(QStringLiteral("usedVideoMemoryBytes"), static_cast<double>(adapterUsedVram));
                item.insert(QStringLiteral("videoMemoryBudgetBytes"), static_cast<double>(adapterBudgetVram));
                item.insert(QStringLiteral("dedicatedSystemMemoryBytes"), static_cast<double>(desc.DedicatedSystemMemory));
                item.insert(QStringLiteral("sharedSystemMemoryBytes"), static_cast<double>(desc.SharedSystemMemory));
                item.insert(QStringLiteral("usagePercent"), qBound(0.0, adapterUsage, 100.0));
                item.insert(QStringLiteral("software"), software);
                adapters.append(item);

                if (!software) {
                    dedicatedVideoMemoryBytes += static_cast<quint64>(desc.DedicatedVideoMemory);
                    dedicatedSystemMemoryBytes += static_cast<quint64>(desc.DedicatedSystemMemory);
                    sharedSystemMemoryBytes = qMax(sharedSystemMemoryBytes, static_cast<quint64>(desc.SharedSystemMemory));
                    usedVideoMemoryBytes += adapterUsedVram;
                    primaryUsagePercent = qMax(primaryUsagePercent, adapterUsage);
                    if (primaryName.isEmpty()) {
                        primaryName = name;
                    }
                }
            }
            if (adapter) {
                adapter->Release();
                adapter = nullptr;
            }
            ++index;
        }
        factory->Release();
    }
#endif

    object.insert(QStringLiteral("name"), primaryName);
    object.insert(QStringLiteral("dedicatedVideoMemoryBytes"), static_cast<double>(dedicatedVideoMemoryBytes));
    object.insert(QStringLiteral("usedVideoMemoryBytes"), static_cast<double>(usedVideoMemoryBytes));
    object.insert(QStringLiteral("dedicatedSystemMemoryBytes"), static_cast<double>(dedicatedSystemMemoryBytes));
    object.insert(QStringLiteral("sharedSystemMemoryBytes"), static_cast<double>(sharedSystemMemoryBytes));
    object.insert(QStringLiteral("usagePercent"), qBound(0.0, primaryUsagePercent, 100.0));
    object.insert(QStringLiteral("adapters"), adapters);
    return object;
}

}  // namespace SystemInfo
