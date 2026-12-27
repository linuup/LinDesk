#include "services/SystemInfo/detectors/NetworkDetector.h"

#include <QtGlobal>
#include <QString>
#include <QVarLengthArray>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#endif

namespace SystemInfo {

QJsonObject NetworkDetector::snapshot()
{
    QJsonObject object;
    quint64 inBytes = 0;
    quint64 outBytes = 0;
    double downloadBytesPerSecond = 0.0;
    double uploadBytesPerSecond = 0.0;

    QString connectionType = QStringLiteral("以太网");
    QString adapterName = QStringLiteral("Ethernet");
    QString localIp = QStringLiteral("127.0.0.1");
    QString gatewayIp;
    double linkSpeedMbps = 0.0;

#ifdef Q_OS_WIN
    // 对齐 fastfetch netio_windows.c：使用 64 位 GetIfTable2 彻底规避 32 位计数器溢出
    PMIB_IF_TABLE2 ifTable = nullptr;
    if (GetIfTable2(&ifTable) == NO_ERROR && ifTable) {
        quint64 hwInBytes = 0;
        quint64 hwOutBytes = 0;
        bool hasHardwareInterface = false;

        quint64 fallbackInBytes = 0;
        quint64 fallbackOutBytes = 0;

        for (ULONG i = 0; i < ifTable->NumEntries; ++i) {
            const MIB_IF_ROW2& row = ifTable->Table[i];
            if (row.OperStatus != IfOperStatusUp) {
                continue;
            }
            if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK || row.Type == IF_TYPE_TUNNEL) {
                continue;
            }
            if (row.InterfaceAndOperStatusFlags.FilterInterface) {
                continue;
            }

            if (row.InterfaceAndOperStatusFlags.HardwareInterface) {
                hasHardwareInterface = true;
                hwInBytes += static_cast<quint64>(row.InOctets);
                hwOutBytes += static_cast<quint64>(row.OutOctets);
            } else {
                fallbackInBytes += static_cast<quint64>(row.InOctets);
                fallbackOutBytes += static_cast<quint64>(row.OutOctets);
            }
        }

        if (hasHardwareInterface) {
            inBytes = hwInBytes;
            outBytes = hwOutBytes;
        } else {
            inBytes = fallbackInBytes;
            outBytes = fallbackOutBytes;
        }

        FreeMibTable(ifTable);
    }

    if (m_hasSample) {
        const qint64 elapsedNs = m_elapsedTimer.nsecsElapsed();
        if (elapsedNs > 0) {
            const double seconds = static_cast<double>(elapsedNs) / 1e9;
            if (inBytes >= m_lastInBytes) {
                downloadBytesPerSecond = static_cast<double>(inBytes - m_lastInBytes) / seconds;
            }
            if (outBytes >= m_lastOutBytes) {
                uploadBytesPerSecond = static_cast<double>(outBytes - m_lastOutBytes) / seconds;
            }
        }
    }
    m_lastInBytes = inBytes;
    m_lastOutBytes = outBytes;
    m_elapsedTimer.restart();
    m_hasSample = true;

    ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG outBufLen = 16384;
    QVarLengthArray<BYTE> addrBuffer(static_cast<int>(outBufLen));
    auto* pAddresses = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(addrBuffer.data());
    DWORD dwRetVal = GetAdaptersAddresses(AF_INET, flags, nullptr, pAddresses, &outBufLen);
    if (dwRetVal == ERROR_BUFFER_OVERFLOW) {
        addrBuffer.resize(static_cast<int>(outBufLen));
        pAddresses = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(addrBuffer.data());
        dwRetVal = GetAdaptersAddresses(AF_INET, flags, nullptr, pAddresses, &outBufLen);
    }

    if (dwRetVal == NO_ERROR && pAddresses) {
        for (auto* curr = pAddresses; curr != nullptr; curr = curr->Next) {
            if (curr->IfType == IF_TYPE_SOFTWARE_LOOPBACK ||
                curr->IfType == IF_TYPE_TUNNEL ||
                curr->OperStatus != IfOperStatusUp) {
                continue;
            }

            if (curr->FirstGatewayAddress != nullptr || localIp == QStringLiteral("127.0.0.1")) {
                adapterName = QString::fromWCharArray(curr->FriendlyName);
                if (curr->IfType == IF_TYPE_IEEE80211) {
                    connectionType = QStringLiteral("Wi-Fi 无线");
                } else if (curr->IfType == IF_TYPE_ETHERNET_CSMACD) {
                    connectionType = QStringLiteral("以太网有线");
                } else {
                    connectionType = QStringLiteral("局域网连接");
                }

                if (curr->TransmitLinkSpeed > 0 &&
                    curr->TransmitLinkSpeed != static_cast<ULONG64>(-1)) {
                    linkSpeedMbps = static_cast<double>(curr->TransmitLinkSpeed) / 1000000.0;
                }

                if (curr->FirstUnicastAddress && curr->FirstUnicastAddress->Address.lpSockaddr) {
                    auto* sockAddr = reinterpret_cast<sockaddr_in*>(curr->FirstUnicastAddress->Address.lpSockaddr);
                    const auto& b = sockAddr->sin_addr.S_un.S_un_b;
                    localIp = QStringLiteral("%1.%2.%3.%4").arg(b.s_b1).arg(b.s_b2).arg(b.s_b3).arg(b.s_b4);
                }

                if (curr->FirstGatewayAddress && curr->FirstGatewayAddress->Address.lpSockaddr) {
                    auto* sockAddr = reinterpret_cast<sockaddr_in*>(curr->FirstGatewayAddress->Address.lpSockaddr);
                    const auto& b = sockAddr->sin_addr.S_un.S_un_b;
                    gatewayIp = QStringLiteral("%1.%2.%3.%4").arg(b.s_b1).arg(b.s_b2).arg(b.s_b3).arg(b.s_b4);
                }

                if (curr->FirstGatewayAddress != nullptr) {
                    break;
                }
            }
        }
    }
#endif

    object.insert(QStringLiteral("downloadBytesPerSecond"), downloadBytesPerSecond);
    object.insert(QStringLiteral("uploadBytesPerSecond"), uploadBytesPerSecond);
    object.insert(QStringLiteral("totalReceivedBytes"), static_cast<double>(inBytes));
    object.insert(QStringLiteral("totalSentBytes"), static_cast<double>(outBytes));
    object.insert(QStringLiteral("connectionType"), connectionType);
    object.insert(QStringLiteral("adapterName"), adapterName);
    object.insert(QStringLiteral("localIp"), localIp);
    object.insert(QStringLiteral("gatewayIp"), gatewayIp);
    object.insert(QStringLiteral("linkSpeedMbps"), linkSpeedMbps);
    return object;
}

}  // namespace SystemInfo
