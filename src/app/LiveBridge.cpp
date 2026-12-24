#include "LiveBridge.h"
#include "../core/Numbers.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpSocket>
#include <iostream>
#include <string>
#ifndef _WIN32
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace montage {

namespace {

bool hasHeaderBreak(const QByteArray& s) {
    return s.contains('\r') || s.contains('\n') || s.contains('\0');
}

bool hasHeaderBreak(const QString& s) {
    return s.contains(QLatin1Char('\r')) || s.contains(QLatin1Char('\n')) || s.contains(QChar(0));
}

bool isLoopbackHost(const QString& host) {
    if (host.isEmpty() || hasHeaderBreak(host)) return false;
    for (const QChar ch : host)
        if (ch.isSpace()) return false;
    if (host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0) return true;
    QString bare = host;
    if (bare.startsWith(QLatin1Char('[')) && bare.endsWith(QLatin1Char(']')) && bare.size() > 2) bare = bare.mid(1, bare.size() - 2);
    const QHostAddress addr(bare);
    return !addr.isNull() && addr.isLoopback();
}

}  // namespace

QString liveConnectionFile() {
    const QByteArray env = qgetenv("MONTAGE_MCP_LIVE_FILE");
    if (!env.isEmpty()) return QString::fromLocal8Bit(env);
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/Montage/mcp-live.json");
}

bool writeLiveConnection(const LiveConnection& c, QString* error) {
    const QString file = liveConnectionFile();
    QDir().mkpath(QFileInfo(file).absolutePath());
    const QJsonObject o{{"url", c.url()}, {"host", c.host}, {"port", int(c.port)}, {"token", c.token}, {"pid", double(c.pid)}, {"project", c.project}};
    const QByteArray data = QJsonDocument(o).toJson();
#ifndef _WIN32
    // Created owner-only (0600) on open, written in full, then atomically renamed into place.
    const QByteArray target = QFile::encodeName(file);
    QByteArray tmp;
    int fd = -1;
    for (int attempt = 0; attempt < 16 && fd < 0; ++attempt) {
        const quint64 rnd = QRandomGenerator::system()->generate64();
        tmp = QFile::encodeName(file + QStringLiteral(".partial.%1.%2").arg(qint64(::getpid())).arg(rnd, 0, 16));
        fd = ::open(tmp.constData(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0 && errno != EEXIST) break;
    }
    if (fd < 0) {
        if (error) *error = QString::fromLocal8Bit(std::strerror(errno));
        return false;
    }
    qsizetype done = 0;
    while (done < data.size()) {
        const ssize_t n = ::write(fd, data.constData() + done, size_t(data.size() - done));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        done += qsizetype(n);
    }
    const bool whole = done == data.size() && ::fsync(fd) == 0;
    const int saved = errno;
    if (::close(fd) != 0 || !whole || ::rename(tmp.constData(), target.constData()) != 0) {
        const int err = whole ? errno : saved;
        ::unlink(tmp.constData());
        if (error) *error = QString::fromLocal8Bit(std::strerror(err));
        return false;
    }
    return true;
#else
    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error) *error = out.errorString();
        return false;
    }
    if (out.write(data) != data.size()) {
        out.cancelWriting();
        if (error) *error = out.errorString();
        return false;
    }
    if (!out.commit()) {
        if (error) *error = out.errorString();
        return false;
    }
    QFile::setPermissions(file, QFileDevice::ReadOwner | QFileDevice::WriteOwner);  // the key is the user's alone
    return true;
#endif
}

bool readLiveConnection(LiveConnection& out, QString* error) {
    QFile f(liveConnectionFile());
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Montage is not running with Tools > Agent Link turned on");
        return false;
    }
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    out.host = o.value("host").toString(QStringLiteral("127.0.0.1"));
    out.port = quint16(o.value("port").toInt());
    out.token = o.value("token").toString();
    out.pid = wholeNumber(o.value("pid").toDouble());
    out.project = o.value("project").toString();
    if (!out.port || out.token.isEmpty()) {
        if (error) *error = QStringLiteral("The agent link file %1 is not readable").arg(f.fileName());
        return false;
    }
    return true;
}

bool postLiveMessage(const LiveConnection& c, const QByteArray& message, QByteArray& response, QString* error, QByteArray* session) {
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    response.clear();
    if (!isLoopbackHost(c.host)) return fail(QStringLiteral("Refusing non-loopback agent link host: %1").arg(c.host));
    if (!c.port) return fail(QStringLiteral("Invalid agent link port"));
    if (hasHeaderBreak(c.host) || hasHeaderBreak(c.token) || (session && hasHeaderBreak(*session)))
        return fail(QStringLiteral("Invalid characters in agent link connection settings"));
    QTcpSocket socket;
    socket.connectToHost(c.host, c.port);
    if (!socket.waitForConnected(10000)) return fail(QStringLiteral("Cannot reach Montage at %1: %2").arg(c.url(), socket.errorString()));
    QByteArray request = "POST /mcp HTTP/1.1\r\nHost: " + c.host.toUtf8() + ':' + QByteArray::number(c.port) +
                         "\r\nContent-Type: application/json\r\nAccept: application/json, text/event-stream\r\nAuthorization: Bearer " +
                         c.token.toUtf8() + (session && !session->isEmpty() ? "\r\nMcp-Session-Id: " + *session : QByteArray()) + "\r\nContent-Length: " + QByteArray::number(message.size()) + "\r\nConnection: close\r\n\r\n" + message;
    socket.write(request);
    if (!socket.waitForBytesWritten(10000)) return fail(socket.errorString());
    // The answer comes when the tool has finished, which can take minutes (transcription, renders).
    QByteArray got;
    int headerEnd = -1;
    qint64 length = -1;
    int status = 0;
    for (;;) {
        if (headerEnd < 0) {
            headerEnd = int(got.indexOf("\r\n\r\n"));
            if (headerEnd >= 0) {
                const QList<QByteArray> lines = got.left(headerEnd).split('\n');
                const QList<QByteArray> first = lines.value(0).trimmed().split(' ');
                status = first.value(1).toInt();
                for (const QByteArray& l : lines) {
                    const int colon = int(l.indexOf(':'));
                    if (colon > 0 && l.left(colon).trimmed().toLower() == "content-length") {
                        bool ok = false;
                        const qint64 n = l.mid(colon + 1).trimmed().toLongLong(&ok);
                        if (ok && n >= 0) length = n;
                    }
                    if (colon > 0 && session && l.left(colon).trimmed().toLower() == "mcp-session-id") *session = l.mid(colon + 1).trimmed();
                }
            }
        }
        if (headerEnd >= 0 && length >= 0 && got.size() - headerEnd - 4 >= length) break;
        if (socket.state() != QAbstractSocket::ConnectedState && !socket.bytesAvailable()) break;
        if (!socket.waitForReadyRead(-1) && !socket.bytesAvailable() && socket.state() != QAbstractSocket::ConnectedState) {
            got += socket.readAll();
            break;
        }
        got += socket.readAll();
    }
    if (headerEnd < 0) return fail(QStringLiteral("Montage closed the connection without answering"));
    response = got.mid(headerEnd + 4, length >= 0 ? length : -1);
    if (status == 202) {
        response.clear();
        return true;
    }
    if (status == 401) return fail(QStringLiteral("Montage refused the agent link key (turn Agent Link off and on again)"));
    if (status != 200) return fail(QStringLiteral("Montage answered HTTP %1").arg(status));
    return true;
}

int runLiveBridge(std::istream& in, std::ostream& out) {
    std::string line;
    QByteArray session;  // (this bridge's, as Montage gave it)
    while (std::getline(in, line)) {
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        const QByteArray message = QByteArray::fromStdString(line);
        LiveConnection c;
        QString err;
        QByteArray response;
        const bool sent = readLiveConnection(c, &err) && postLiveMessage(c, message, response, &err, &session);
        if (sent) {
            if (!response.trimmed().isEmpty()) out << QJsonDocument::fromJson(response).toJson(QJsonDocument::Compact).toStdString() << '\n';
        } else {
            const QJsonObject request = QJsonDocument::fromJson(message).object();
            if (!request.contains("id")) continue;  // a notification: nothing to answer
            const QJsonObject reply{{"jsonrpc", "2.0"}, {"id", request.value("id")}, {"error", QJsonObject{{"code", -32000}, {"message", err}}}};
            out << QJsonDocument(reply).toJson(QJsonDocument::Compact).toStdString() << '\n';
        }
        out.flush();
    }
    return 0;
}

}  // namespace montage
