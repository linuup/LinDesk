#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>
#include <QtGlobal>

namespace SystemInfo {

class SystemDetector;

class CpuDetector {
public:
    CpuDetector();
    ~CpuDetector();

    QJsonObject snapshot(const SystemDetector& systemDetector);

private:
#ifdef Q_OS_WIN
    void initStaticInfo();
    void initPdhCounters();
    void warmupCoreSamples();

    struct CorePerfSample {
        quint64 idle = 0;
        quint64 kernel = 0;
        quint64 user = 0;
    };

    bool m_staticInitialized = false;
    QString m_cpuName;
    int m_physicalCores = 0;
    int m_logicalCores = 0;
    int m_sockets = 0;
    quint32 m_baseFrequencyMHz = 0;
    quint64 m_l1CacheBytes = 0;
    quint64 m_l2CacheBytes = 0;
    quint64 m_l3CacheBytes = 0;
    bool m_virtualizationEnabled = false;

    QVector<CorePerfSample> m_lastCoreSamples;
    bool m_hasCoreSamples = false;

    void* m_pdhQuery = nullptr;
    void* m_pdhPerfCounter = nullptr;
    bool m_pdhInitialized = false;
    bool m_hasPdhSample = false;

    void* m_powrProfModule = nullptr;
#endif
};

}  // namespace SystemInfo
