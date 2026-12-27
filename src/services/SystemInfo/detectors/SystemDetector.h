#pragma once

#include <QJsonObject>
#include <QString>

namespace SystemInfo {

class SystemDetector {
public:
    QString osVersionText() const;
    QJsonObject uptimeSnapshot() const;
    QJsonObject batterySnapshot() const;
};

}  // namespace SystemInfo
