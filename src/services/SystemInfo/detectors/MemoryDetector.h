#pragma once

#include <QJsonObject>

namespace SystemInfo {

class MemoryDetector {
public:
    QJsonObject snapshot() const;

private:
#ifdef Q_OS_WIN
    QJsonObject decodeSmbiosModules() const;
#endif
    mutable QJsonObject m_cachedModules;
    mutable bool m_hasCachedModules = false;
};

}  // namespace SystemInfo
