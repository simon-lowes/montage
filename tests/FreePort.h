// Montage — a port number for a test's own server.
#pragma once

#include <QRandomGenerator>
#include <QTcpServer>
#include <QUdpSocket>

namespace montage {

// A port of this computer free for TCP and, not shared, for UDP, on its own address and on any (a review or an endpoint
// holds both on one number); 0 where none is found. Taken here and there from below the range the system hands out by
// itself: Windows hands those out in turn, and sets whole runs of them aside for UDP, so that fifty asked for one after
// another could all be in such a run.
inline int freeTcpAndUdpPort() {
    for (int tries = 0; tries < 200; ++tries) {
        const quint16 p = quint16(QRandomGenerator::global()->bounded(20000, 30000));
        QTcpServer tcp;
        if (!tcp.listen(QHostAddress::LocalHost, p)) continue;
        const auto udpFree = [p](QHostAddress::SpecialAddress at) { return QUdpSocket().bind(QHostAddress(at), p, QAbstractSocket::DontShareAddress); };
        if (udpFree(QHostAddress::AnyIPv4) && udpFree(QHostAddress::LocalHost)) return p;
    }
    return 0;
}

}  // namespace montage
