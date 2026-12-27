#include "services/SystemInfo/SystemInfoService.h"

#include "services/SystemInfo/detectors/CpuDetector.h"
#include "services/SystemInfo/detectors/DiskDetector.h"
#include "services/SystemInfo/detectors/GpuDetector.h"
#include "services/SystemInfo/detectors/MemoryDetector.h"
#include "services/SystemInfo/detectors/NetworkDetector.h"
#include "services/SystemInfo/detectors/SystemDetector.h"

#include <QDateTime>
#include <exception>

namespace {

QJsonObject failedSnapshot(const QString& message)
{
    QJsonObject object;
    object.insert(QStringLiteral("available"), false);
    object.insert(QStringLiteral("error"), message);
    object.insert(QStringLiteral("timestampMs"), static_cast<double>(QDateTime::currentMSecsSinceEpoch()));
    return object;
}

}  // namespace

namespace SystemInfo {

SystemInfoService::SystemInfoService()
    : m_systemDetector(std::make_unique<SystemDetector>())
    , m_cpuDetector(std::make_unique<CpuDetector>())
    , m_gpuDetector(std::make_unique<GpuDetector>())
    , m_memoryDetector(std::make_unique<MemoryDetector>())
    , m_networkDetector(std::make_unique<NetworkDetector>())
    , m_diskDetector(std::make_unique<DiskDetector>())
{
}

SystemInfoService::~SystemInfoService() = default;

QJsonObject SystemInfoService::snapshot()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    // 1. CPU 高频采样：1000ms 刷新
    if (m_cachedCpu.isEmpty() || (now - m_lastCpuSampleMs >= 950)) {
        try {
            m_cachedCpu = m_cpuDetector->snapshot(*m_systemDetector);
            m_lastCpuSampleMs = now;
        } catch (...) {
            if (m_cachedCpu.isEmpty()) {
                m_cachedCpu = failedSnapshot(QStringLiteral("CPU query failed"));
            }
        }
    }

    // 2. GPU 高频采样：1000ms 刷新
    if (m_cachedGpu.isEmpty() || (now - m_lastGpuSampleMs >= 950)) {
        try {
            m_cachedGpu = m_gpuDetector->snapshot();
            m_lastGpuSampleMs = now;
        } catch (...) {
            if (m_cachedGpu.isEmpty()) {
                m_cachedGpu = failedSnapshot(QStringLiteral("GPU query failed"));
            }
        }
    }

    // 3. Network 高频采样：1000ms 刷新
    if (m_cachedNetwork.isEmpty() || (now - m_lastNetworkSampleMs >= 950)) {
        try {
            m_cachedNetwork = m_networkDetector->snapshot();
            m_lastNetworkSampleMs = now;
        } catch (...) {
            if (m_cachedNetwork.isEmpty()) {
                m_cachedNetwork = failedSnapshot(QStringLiteral("Network query failed"));
            }
        }
    }

    // 4. Memory 中频采样：2000ms 刷新
    if (m_cachedMemory.isEmpty() || (now - m_lastMemorySampleMs >= 1950)) {
        try {
            m_cachedMemory = m_memoryDetector->snapshot();
            m_lastMemorySampleMs = now;
        } catch (...) {
            if (m_cachedMemory.isEmpty()) {
                m_cachedMemory = failedSnapshot(QStringLiteral("Memory query failed"));
            }
        }
    }

    // 5. Disk 低频采样：3000ms 刷新
    if (m_cachedDisk.isEmpty() || (now - m_lastDiskSampleMs >= 2950)) {
        try {
            m_cachedDisk = m_diskDetector->snapshot();
            m_lastDiskSampleMs = now;
        } catch (...) {
            if (m_cachedDisk.isEmpty()) {
                m_cachedDisk = failedSnapshot(QStringLiteral("Disk query failed"));
            }
        }
    }

    // 6. Battery 超低频采样：5000ms 刷新
    if (m_cachedBattery.isEmpty() || (now - m_lastBatterySampleMs >= 4950)) {
        try {
            m_cachedBattery = m_systemDetector->batterySnapshot();
            m_lastBatterySampleMs = now;
        } catch (...) {
            if (m_cachedBattery.isEmpty()) {
                m_cachedBattery = failedSnapshot(QStringLiteral("Battery query failed"));
            }
        }
    }

    // 7. 静态系统版本仅检测一次
    if (m_cachedOsVersion.isEmpty()) {
        try {
            m_cachedOsVersion = m_systemDetector->osVersionText();
        } catch (...) {
            m_cachedOsVersion = QStringLiteral("Windows");
        }
    }

    QJsonObject object;
    object.insert(QStringLiteral("cpu"), m_cachedCpu);
    object.insert(QStringLiteral("gpu"), m_cachedGpu);
    object.insert(QStringLiteral("network"), m_cachedNetwork);
    object.insert(QStringLiteral("memory"), m_cachedMemory);
    object.insert(QStringLiteral("disk"), m_cachedDisk);
    object.insert(QStringLiteral("battery"), m_cachedBattery);
    object.insert(QStringLiteral("osVersion"), m_cachedOsVersion);

    const QJsonObject uptime = m_systemDetector->uptimeSnapshot();
    object.insert(QStringLiteral("uptimeSeconds"), uptime.value(QStringLiteral("uptimeSeconds")));
    object.insert(QStringLiteral("bootTimestampMs"), uptime.value(QStringLiteral("bootTimestampMs")));
    object.insert(QStringLiteral("kernelUptimeSeconds"), uptime.value(QStringLiteral("kernelUptimeSeconds")));
    object.insert(QStringLiteral("kernelBootTimestampMs"), uptime.value(QStringLiteral("kernelBootTimestampMs")));
    object.insert(QStringLiteral("activeUptimeSeconds"), uptime.value(QStringLiteral("activeUptimeSeconds")));
    object.insert(QStringLiteral("activeBootTimestampMs"), uptime.value(QStringLiteral("activeBootTimestampMs")));
    object.insert(QStringLiteral("timestampMs"), static_cast<double>(now));
    return object;
}

QJsonObject SystemInfoService::categorySnapshot(const QString& category)
{
    try {
        const QString key = category.trimmed().toLower();
        if (key == QStringLiteral("cpu")) {
            return m_cpuDetector->snapshot(*m_systemDetector);
        }
        if (key == QStringLiteral("memory")) {
            return m_memoryDetector->snapshot();
        }
        if (key == QStringLiteral("gpu")) {
            return m_gpuDetector->snapshot();
        }
        if (key == QStringLiteral("disk")) {
            return m_diskDetector->snapshot();
        }
        if (key == QStringLiteral("network")) {
            return m_networkDetector->snapshot();
        }
        if (key == QStringLiteral("battery")) {
            return m_systemDetector->batterySnapshot();
        }
        if (key == QStringLiteral("os")) {
            QJsonObject object = m_systemDetector->uptimeSnapshot();
            object.insert(QStringLiteral("osVersion"), m_systemDetector->osVersionText());
            return object;
        }
        if (key == QStringLiteral("uptime")) {
            return m_systemDetector->uptimeSnapshot();
        }
    } catch (const std::exception& error) {
        return failedSnapshot(QString::fromLocal8Bit(error.what()));
    } catch (...) {
        return failedSnapshot(QStringLiteral("Unknown system information error."));
    }
    return QJsonObject();
}

}  // namespace SystemInfo
