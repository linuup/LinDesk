#pragma once

#include <QHash>
#include <QJsonObject>
#include <QtGlobal>

namespace SystemInfo {

class GpuDetector {
public:
    GpuDetector();
    ~GpuDetector();

    QJsonObject snapshot();

private:
#ifdef Q_OS_WIN
    void initPdhCounters();
    QHash<quint64, double> queryPdhUsageByLuid();
    bool queryNvmlPrimary(QJsonObject& gpuObj, double& nvmlGpuUsage, quint64& nvmlUsedVram);

    void* m_pdhQuery = nullptr;
    void* m_pdhUsageCounter = nullptr;
    bool m_hasPdhSample = false;
    bool m_pdhFailed = false;

    void* m_nvmlModule = nullptr;
    bool m_nvmlLoaded = false;
    bool m_nvmlAttempted = false;
#endif
};

}  // namespace SystemInfo
