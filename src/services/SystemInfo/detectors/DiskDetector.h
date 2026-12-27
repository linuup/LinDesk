#pragma once

#include <QJsonObject>

namespace SystemInfo {

class DiskDetector {
public:
    QJsonObject snapshot() const;
};

}  // namespace SystemInfo
