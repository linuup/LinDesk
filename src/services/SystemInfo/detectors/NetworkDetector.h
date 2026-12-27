#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QtGlobal>

namespace SystemInfo {

class NetworkDetector {
public:
    QJsonObject snapshot();

private:
    bool m_hasSample = false;
    quint64 m_lastInBytes = 0;
    quint64 m_lastOutBytes = 0;
    QElapsedTimer m_elapsedTimer;
};

}  // namespace SystemInfo
