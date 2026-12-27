#pragma once

#include <QJsonObject>
#include <QString>
#include <memory>

namespace SystemInfo {

class CpuDetector;
class GpuDetector;
class MemoryDetector;
class NetworkDetector;
class DiskDetector;
class SystemDetector;

class SystemInfoService {
public:
    SystemInfoService();
    ~SystemInfoService();

    SystemInfoService(const SystemInfoService&) = delete;
    SystemInfoService& operator=(const SystemInfoService&) = delete;

    QJsonObject snapshot();
    QJsonObject categorySnapshot(const QString& category);

private:
    std::unique_ptr<SystemDetector> m_systemDetector;
    std::unique_ptr<CpuDetector> m_cpuDetector;
    std::unique_ptr<GpuDetector> m_gpuDetector;
    std::unique_ptr<MemoryDetector> m_memoryDetector;
    std::unique_ptr<NetworkDetector> m_networkDetector;
    std::unique_ptr<DiskDetector> m_diskDetector;

    // 分频采集缓存与时间戳
    qint64 m_lastCpuSampleMs = 0;
    qint64 m_lastGpuSampleMs = 0;
    qint64 m_lastMemorySampleMs = 0;
    qint64 m_lastNetworkSampleMs = 0;
    qint64 m_lastDiskSampleMs = 0;
    qint64 m_lastBatterySampleMs = 0;

    QJsonObject m_cachedCpu;
    QJsonObject m_cachedGpu;
    QJsonObject m_cachedMemory;
    QJsonObject m_cachedNetwork;
    QJsonObject m_cachedDisk;
    QJsonObject m_cachedBattery;
    QString m_cachedOsVersion;
};

}  // namespace SystemInfo
