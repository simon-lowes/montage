// Montage — how a farm server (render/FarmServer.h) and its clients (render/FarmStore.h) talk over TCP. Each message is
// a frame: four bytes (big-endian) giving the length of a JSON header, the header, four bytes giving the length of a
// payload (a file's bytes), the payload. The server speaks first, with a random nonce; the client answers with its own
// id and HMAC-SHA256(key, nonce + "|" + id), so the key never crosses the network. Every request carries the client's id and
// a number; a change asked again with the same number (after a lost connection, or the server started again) is answered
// from what the server keeps of its last answer to that client, never made twice.
#pragma once

#include <QByteArray>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageAuthenticationCode>
#include <QtEndian>

namespace montage::farmwire {

constexpr quint16 kDefaultPort = 7451;
// 2: a client says no more than the server's version, so a newer one still reaches a server of version 1. (Before the
// "|" of the proof, also version 1: such a client is told to update, its key being the farm's.)
constexpr int kVersion = 2;
constexpr qint64 kMaxHeader = 16 << 20;    // (a tree's listing of many jobs)
constexpr qint64 kMaxPayload = 1ll << 30;  // (a job's project)
// What a client may send before it has proved it holds the key: its answer to the server's hello, a few hundred bytes
// with no payload. Anything larger is refused before it is read in, so no one without the key can make the server hold
// much memory.
constexpr qint64 kMaxPreAuthHeader = 4 << 10;
constexpr qint64 kMaxPreAuthPayload = 0;

inline QByteArray frame(const QJsonObject& header, const QByteArray& payload = {}) {
    const QByteArray h = QJsonDocument(header).toJson(QJsonDocument::Compact);
    QByteArray out;
    out.reserve(8 + h.size() + payload.size());
    char n[4];
    qToBigEndian<quint32>(quint32(h.size()), n);
    out.append(n, 4);
    out.append(h);
    qToBigEndian<quint32>(quint32(payload.size()), n);
    out.append(n, 4);
    out.append(payload);
    return out;
}

// Takes one whole frame from the front of `buffer` when it holds one: true with `header` and `payload`. `bad` is set
// when the buffer cannot be a frame (longer than `maxHeader` or `maxPayload`, or a header that is not a JSON object),
// as soon as its lengths are there to read.
inline bool takeFrame(QByteArray& buffer, QJsonObject* header, QByteArray* payload, bool* bad, qint64 maxHeader = kMaxHeader,
                      qint64 maxPayload = kMaxPayload) {
    *bad = false;
    if (buffer.size() < 4) return false;
    const qint64 hl = qFromBigEndian<quint32>(buffer.constData());
    if (hl > maxHeader) return *bad = true, false;
    if (buffer.size() < 8 + hl) return false;
    const qint64 pl = qFromBigEndian<quint32>(buffer.constData() + 4 + hl);
    if (pl > maxPayload) return *bad = true, false;
    if (buffer.size() < 8 + hl + pl) return false;
    QJsonParseError e{};
    const QJsonDocument doc = QJsonDocument::fromJson(buffer.mid(4, hl), &e);
    if (e.error != QJsonParseError::NoError || !doc.isObject()) return *bad = true, false;
    *header = doc.object();
    *payload = buffer.mid(8 + hl, pl);
    buffer.remove(0, 8 + hl + pl);
    return true;
}

inline QByteArray proof(const QByteArray& key, const QByteArray& nonce, const QByteArray& client) {
    return QMessageAuthenticationCode::hash(nonce + '|' + client, key, QCryptographicHash::Sha256).toHex();
}

// What a client from before the "|" answers.
inline QByteArray earlyProof(const QByteArray& key, const QByteArray& nonce, const QByteArray& client) {
    return QMessageAuthenticationCode::hash(nonce + client, key, QCryptographicHash::Sha256).toHex();
}
// Compared whole, whatever differs.
inline bool sameProof(const QByteArray& a, const QByteArray& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (qsizetype i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

}  // namespace montage::farmwire
