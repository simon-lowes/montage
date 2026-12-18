// Montage tests — what the live review tests in a browser need around Montage (test_render's browserReview*): a
// Firefox driven through geckodriver and a Safari through safaridriver (W3C WebDriver), a UDP relay that holds what
// comes back to a bit rate, HTTPS requests from a chosen address of this computer, the review itself playing a picture
// in real time, and what a reviewer does on its page (following the live picture, holding a frame, writing a note).
#pragma once

#include <QByteArray>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUdpSocket>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "core/History.h"
#include "core/Model.h"
#include "media/Image.h"
#include "render/HeadlessBrowser.h"
#include "render/OGraf.h"
#include "render/ReferenceOutput.h"
#include "render/RemoteReview.h"
#include "render/TurnRelay.h"
#include "render/WebRtcReview.h"

namespace montage::reviewtest {

inline int freeTcpPort() {
    QTcpServer s;
    s.listen(QHostAddress::LocalHost, 0);
    return int(s.serverPort());
}

// A port free for TCP and for UDP alike: a review serves its page over TCP and its media over UDP on the same number,
// and a TCP port the system hands out can be one some other program (a browser's own WebRTC) holds for UDP. Each UDP
// try shares the port with no one, as the review's own socket does not: a shared bind (Qt's default on Windows, or the
// address reuse its default asks for on macOS and Linux) succeeds beside a socket that would keep the review's out.
inline int freeReviewPort() {
    for (int tries = 0; tries < 50; ++tries) {
        const int port = freeTcpPort();
        const auto udpFree = [port](const QHostAddress& at) {
            QUdpSocket udp;
            return udp.bind(at, quint16(port), QAbstractSocket::DontShareAddress);
        };
        if (udpFree(QHostAddress::AnyIPv4) && udpFree(QHostAddress::LocalHost)) return port;
    }
    return freeTcpPort();
}

// What a relay bridge says of its asking the relay for an address, waited for (15 s at most): "" when it has one.
inline std::string allocateAt(output::RelayBridge& bridge) {
    struct Said {
        std::mutex m;
        std::condition_variable cv;
        bool done = false;
        std::string error;
    };
    auto said = std::make_shared<Said>();
    bridge.allocate([said](const std::string& error) {
        std::lock_guard lock(said->m);
        said->done = true;
        said->error = error;
        said->cv.notify_all();
    });
    std::unique_lock lock(said->m);
    return said->cv.wait_for(lock, std::chrono::seconds(15), [&] { return said->done; }) ? said->error : std::string("nothing said");
}

// A script for the review page that reads the frame code burnt into each picture shown (from a canvas) and keeps it
// beside the frame the page's tag names: __montage.checks, [{ code, tag }]. (Each picture copied off the video the way
// the review page copies its own, where it says: __montage.draw.)
inline QString frameCheckScript() {
    return QStringLiteral(
        "(() => { const s = window.__montage; s.checks = []; const c = document.createElement('canvas'); let g = null;"
        "s.onFrame.push((now, meta, v, t) => { const w = v.videoWidth, h = v.videoHeight; if (!w || !h) return;"
        "if (c.width !== w || c.height !== h || !g) { c.width = w; c.height = h; g = c.getContext('2d', { willReadFrequently: true }); }"
        "if (s.draw) s.draw(g, v, w, h); else g.drawImage(v, 0, 0); const b = Math.max(4, Math.floor(h / 30) & ~1), rw = Math.min(w, 26 * b);"
        "const px = g.getImageData(0, 0, rw, 2 * b).data; let code = 0;"
        "for (let bit = 0; bit < 24; ++bit) { const cx = (bit + 1) * b, cy = b; let sum = 0;"
        "for (let dy = -1; dy <= 1; ++dy) for (let dx = -1; dx <= 1; ++dx) { const i = ((cy + dy) * rw + cx + dx) * 4;"
        "sum += (0.2126 * px[i] + 0.7152 * px[i + 1] + 0.0722 * px[i + 2]) / 255; }"
        "sum /= 9; if (sum > 0.3 && sum < 0.7) { code = -1; break; } if (sum >= 0.7) code += 2 ** bit; }"
        "s.checks.push({ code, tag: t ? t.f : -1, timing: s.timing }); if (s.checks.length > 400) s.checks.shift(); }); return true; })()");
}

// A WHEP player of the test's own in the page (no data channel), kept as window[name]: `path` the endpoint ("/whep" or
// "/whep?hdr=1"); with `relayPort`, the offer goes without this browser's candidates and the answer's are moved to that
// port, so the media go through a relay there.
inline QString whepPlayerScript(const QString& name, const QString& passphrase, const QString& path, int montagePort, int relayPort) {
    return QStringLiteral(
               "(async () => { const pc = new RTCPeerConnection(); window.%1 = pc;"
               "pc.addTransceiver('video', { direction: 'recvonly' }); pc.addTransceiver('audio', { direction: 'recvonly' });"
               "pc.ontrack = (e) => { if (e.track.kind === 'video') window.%1Track = e.track; };"
               "await pc.setLocalDescription(await pc.createOffer());"
               "await new Promise(r => { if (pc.iceGatheringState === 'complete') r(); pc.onicegatheringstatechange = () => pc.iceGatheringState === 'complete' && r(); setTimeout(r, 2000); });"
               "let offer = pc.localDescription.sdp; const relay = %5;"
               "if (relay) offer = offer.split('\\r\\n').filter(l => !l.startsWith('a=candidate') && !l.startsWith('a=end-of-candidates')).join('\\r\\n');"
               "const w = await fetch('%3', { method: 'POST', headers: { Authorization: 'Bearer %2', 'Content-Type': 'application/sdp' }, body: offer });"
               "if (w.status !== 201) return 'refused ' + w.status; window.%1At = w.headers.get('Location');"
               "let answer = await w.text();"
               "if (relay) answer = answer.split(' %4 typ host').join(' ' + relay + ' typ host');"
               "await pc.setRemoteDescription({ type: 'answer', sdp: answer }); return 'ok'; })()")
        .arg(name, passphrase, path)
        .arg(montagePort)
        .arg(relayPort);
}

// The size of the last picture a peer connection (window[name]) decoded: "640x360", or "" before one.
inline QString decodedSizeScript(const QString& pc) {
    return QStringLiteral(
               "%1.getStats().then(r => { let s = ''; r.forEach(x => { if (x.type === 'inbound-rtp' && x.kind === 'video' && x.frameWidth) s = x.frameWidth + 'x' + x.frameHeight; }); return s; })")
        .arg(pc);
}

// A UDP relay on this computer for one client: what it sends goes on to `to`, and what comes back is held to `kbps`
// (0: passed at once) through a queue of a tenth of a second, the rest dropped, as a slow link's router does; or,
// `lossless`, through a queue as long as it takes with nothing dropped, as a link with a deep buffer does. It counts
// what it passes each way, and `blocked` passes nothing on from the client (a cut cable).
class ThrottledRelay {
public:
    std::atomic<int> kbps{0};
    std::atomic<bool> lossless{false};
    std::atomic<bool> blocked{false};
    std::atomic<int64_t> dropped{0}, forwarded{0}, returned{0};

    ~ThrottledRelay() { stop(); }
    bool start(quint16 to) {
        std::atomic<int> ready{0};
        thread_ = std::thread([this, to, &ready] { run(to, ready); });
        while (ready == 0) QThread::msleep(5);
        return ready > 0;
    }
    void stop() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
    }
    quint16 port() const { return port_; }

private:
    void run(quint16 to, std::atomic<int>& ready) {
        QUdpSocket front, back;
        front.setProxy(QNetworkProxy::NoProxy);
        back.setProxy(QNetworkProxy::NoProxy);
        if (!front.bind(QHostAddress::LocalHost, 0) || !back.bind(QHostAddress::LocalHost, 0)) {
            ready = -1;
            return;
        }
        port_ = front.localPort();
        ready = 1;
        QHostAddress client;
        quint16 clientPort = 0;
        std::deque<QByteArray> queue;
        qint64 queued = 0;
        double tokens = 0;
        QElapsedTimer clock;
        clock.start();
        qint64 last = 0;
        while (!stop_) {
            front.waitForReadyRead(1);
            while (front.hasPendingDatagrams()) {
                QByteArray d(int(front.pendingDatagramSize()), 0);
                QHostAddress from;
                quint16 fromPort = 0;
                front.readDatagram(d.data(), d.size(), &from, &fromPort);
                client = from, clientPort = fromPort;
                if (blocked) continue;
                back.writeDatagram(d, QHostAddress::LocalHost, to);
                ++forwarded;
            }
            back.waitForReadyRead(1);
            const int rate = kbps;
            while (back.hasPendingDatagrams()) {
                QByteArray d(int(back.pendingDatagramSize()), 0);
                back.readDatagram(d.data(), d.size());
                if (!clientPort) continue;
                ++returned;
                if (rate <= 0) {
                    front.writeDatagram(d, client, clientPort);
                } else if (lossless || queued + d.size() <= qint64(rate) * 125 / 10) {
                    queued += d.size();
                    queue.push_back(std::move(d));
                } else {
                    ++dropped;
                }
            }
            const qint64 now = clock.nsecsElapsed();
            // (what it may send at once: five packets, or with the deep buffer a twentieth of a second's worth, so a
            // loaded machine that runs this loop late still passes the stated rate)
            if (rate > 0) tokens = std::min(lossless ? std::max(6000.0, rate * 6.25) : 6000.0, tokens + double(now - last) * 1e-9 * rate * 125);
            last = now;
            while (!queue.empty() && (rate <= 0 || tokens >= queue.front().size())) {
                if (rate > 0) tokens -= queue.front().size();
                queued -= queue.front().size();
                front.writeDatagram(queue.front(), client, clientPort);
                queue.pop_front();
            }
        }
    }

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<quint16> port_{0};
};

// An HTTPS request to Montage on this computer from one of its addresses (`from`: "127.0.0.2"; on Linux every 127.x
// address is this computer's; "" for any), the passphrase as the bearer token: the whole response, or "" for none in
// time.
inline QByteArray httpsRequest(const QString& from, int port, const QByteArray& method, const QByteArray& path, const QByteArray& bearer,
                               const QByteArray& body = {}, const QByteArray& contentType = {}, int ms = 10000) {
    QSslSocket s;
    s.setProxy(QNetworkProxy::NoProxy);
    s.setPeerVerifyMode(QSslSocket::VerifyNone);
    if (!from.isEmpty() && !s.bind(QHostAddress(from))) return {};
    s.connectToHostEncrypted(QStringLiteral("127.0.0.1"), quint16(port));
    if (!s.waitForEncrypted(ms)) return {};
    QByteArray head = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " + bearer + "\r\nConnection: close\r\n";
    if (!contentType.isEmpty()) head += "Content-Type: " + contentType + "\r\n";
    if (method != "GET") head += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    s.write(head + "\r\n" + body);
    QByteArray in;
    QDeadlineTimer deadline(ms);
    while (!deadline.hasExpired() && s.state() == QAbstractSocket::ConnectedState)
        if (s.waitForReadyRead(int(std::max<qint64>(1, deadline.remainingTime())))) in += s.readAll();
    in += s.readAll();
    return in;
}

// The status of a response from httpsRequest (0 for none), and its body.
inline int httpStatusOf(const QByteArray& response) {
    const QList<QByteArray> first = response.left(response.indexOf("\r\n")).split(' ');
    return first.size() >= 2 ? first[1].toInt() : 0;
}
inline QByteArray httpBodyOf(const QByteArray& response) {
    const qsizetype at = response.indexOf("\r\n\r\n");
    return at < 0 ? QByteArray() : response.mid(at + 4);
}

// An HTTPS GET to Montage on this computer from one of its addresses, the passphrase as the bearer token: the
// response's status, -1 when the address is not this computer's, or 0 for none in time.
inline int httpsStatus(const QString& from, int port, const QByteArray& path, const QByteArray& bearer, int ms = 10000) {
    QSslSocket s;
    s.setProxy(QNetworkProxy::NoProxy);
    s.setPeerVerifyMode(QSslSocket::VerifyNone);
    if (!from.isEmpty() && !s.bind(QHostAddress(from))) return -1;
    s.connectToHostEncrypted(QStringLiteral("127.0.0.1"), quint16(port));
    if (!s.waitForEncrypted(ms)) return 0;
    s.write("GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " + bearer + "\r\nConnection: close\r\n\r\n");
    QByteArray in;
    QDeadlineTimer deadline(ms);
    while (!in.contains("\r\n") && !deadline.hasExpired() && s.state() == QAbstractSocket::ConnectedState)
        if (s.waitForReadyRead(int(std::max<qint64>(1, deadline.remainingTime())))) in += s.readAll();
    in += s.readAll();
    return httpStatusOf(in);
}

// One request to a WebDriver server (geckodriver, safaridriver) on this computer's `port`, on a connection of its
// own; false and why for no answer or a WebDriver error.
inline bool webDriverRequest(const char* who, int port, const QByteArray& method, const QByteArray& where, const QJsonObject& body, QJsonObject* out,
                             std::string* error, int ms) {
    const auto fail = [error](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    QTcpSocket s;
    s.setProxy(QNetworkProxy::NoProxy);
    s.connectToHost(QStringLiteral("127.0.0.1"), quint16(port));
    if (!s.waitForConnected(std::min(ms, 5000))) return fail(std::string("Cannot reach ") + who);
    const QByteArray payload = method == "GET" || method == "DELETE" ? QByteArray() : QJsonDocument(body).toJson(QJsonDocument::Compact);
    s.write(method + " " + where + " HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(port) +
            "\r\nContent-Type: application/json; charset=utf-8\r\nContent-Length: " + QByteArray::number(payload.size()) +
            "\r\nConnection: close\r\n\r\n" + payload);
    QByteArray in;
    QDeadlineTimer deadline(ms);
    qsizetype end = -1, length = -1;
    while (!deadline.hasExpired()) {
        if (end < 0 && (end = in.indexOf("\r\n\r\n")) >= 0) {
            for (const QByteArray& line : in.left(end).split('\n'))
                if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toLongLong();
        }
        if (end >= 0 && length >= 0 && in.size() >= end + 4 + length) break;
        if (s.state() != QAbstractSocket::ConnectedState && !s.bytesAvailable()) break;
        if (s.waitForReadyRead(int(std::clamp<qint64>(deadline.remainingTime(), 1, 1000)))) in += s.readAll();
    }
    in += s.readAll();
    if (end < 0) return fail(std::string(who) + " did not answer " + where.toStdString());
    const QJsonObject r = QJsonDocument::fromJson(in.mid(end + 4, length >= 0 ? length : -1)).object();
    const QJsonObject value = r.value("value").toObject();
    if (value.contains("error")) return fail(value.value("error").toString().toStdString() + ": " + value.value("message").toString().toStdString());
    if (out) *out = r;
    return in.startsWith("HTTP/1.1 2") || fail(std::string(who) + ": " + in.left(in.indexOf("\r\n")).toStdString());
}

// Firefox (MONTAGE_FIREFOX, else firefox on the PATH) headless, through geckodriver (MONTAGE_GECKODRIVER, the runner
// images' $GECKOWEBDRIVER, else geckodriver on the PATH): a session of its own that takes this computer's own
// certificate, plays sound without a gesture, and makes WebRTC candidates on loopback.
class GeckoBrowser {
public:
    ~GeckoBrowser() {
        if (!session_.isEmpty()) request("DELETE", "/session/" + session_.toUtf8(), {}, nullptr, nullptr, 15000);
        if (driver_.state() != QProcess::NotRunning) {
            driver_.terminate();
            if (!driver_.waitForFinished(5000)) driver_.kill();
            driver_.waitForFinished(3000);
        }
    }

    static std::string firefox() {
        const QByteArray env = qgetenv("MONTAGE_FIREFOX");
        if (!env.isEmpty()) return env.toStdString();
        return QStandardPaths::findExecutable(QStringLiteral("firefox")).toStdString();
    }
    static std::string geckodriver() {
        QByteArray env = qgetenv("MONTAGE_GECKODRIVER");
        if (!env.isEmpty()) return env.toStdString();
        env = qgetenv("GECKOWEBDRIVER");
        if (!env.isEmpty()) {
            for (const char* name : {"/geckodriver", "/geckodriver.exe"})
                if (QFile::exists(QString::fromLocal8Bit(env) + name)) return (QString::fromLocal8Bit(env) + name).toStdString();
        }
        return QStandardPaths::findExecutable(QStringLiteral("geckodriver")).toStdString();
    }

    // (`width` by `height`: the window's size, a phone's as well as a desktop's)
    bool start(std::string* error, int width = 800, int height = 600) {
        const std::string exe = geckodriver(), fx = firefox();
        if (exe.empty() || fx.empty()) return fail("No Firefox and geckodriver", error);
        port_ = freeTcpPort();
        driver_.setProcessChannelMode(QProcess::MergedChannels);
        driver_.setStandardOutputFile(logDir_.path() + "/geckodriver.log");
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("MOZ_HEADLESS"), QStringLiteral("1"));
        driver_.setProcessEnvironment(env);
        driver_.start(QString::fromStdString(exe), {QStringLiteral("--port"), QString::number(port_), QStringLiteral("--host"), QStringLiteral("127.0.0.1")});
        if (!driver_.waitForStarted(15000)) return fail("Cannot start geckodriver (" + exe + ")", error);
        QElapsedTimer waited;
        waited.start();
        QJsonObject status;
        while (!request("GET", "/status", {}, &status, nullptr, 2000)) {
            if (waited.elapsed() > 30000 || driver_.state() == QProcess::NotRunning)
                return fail("geckodriver did not answer: " + log().right(800).toStdString(), error);
            QThread::msleep(100);
        }
        const QJsonObject prefs{{"media.peerconnection.ice.loopback", true},
                                {"media.peerconnection.ice.obfuscate_host_addresses", false},
                                {"media.peerconnection.ice.default_address_only", false},
                                {"media.autoplay.default", 0},
                                {"media.autoplay.blocking_policy", 0},
                                {"media.navigator.permission.disabled", true},
                                {"network.proxy.type", 0}};
        const QJsonObject options{{"binary", QString::fromStdString(fx)},
                                  {"args", QJsonArray{"-headless", "-width", QString::number(width), "-height", QString::number(height)}},
                                  {"prefs", prefs}};
        const QJsonObject caps{{"capabilities", QJsonObject{{"alwaysMatch", QJsonObject{{"browserName", "firefox"},
                                                                                       {"acceptInsecureCerts", true},
                                                                                       {"moz:firefoxOptions", options}}}}}};
        QJsonObject r;
        if (!request("POST", "/session", caps, &r, error, 120000)) return false;
        session_ = r.value("value").toObject().value("sessionId").toString();
        if (session_.isEmpty()) return fail("No session: " + QJsonDocument(r).toJson(QJsonDocument::Compact).toStdString(), error);
        version_ = r.value("value").toObject().value("capabilities").toObject().value("browserVersion").toString();
        request("POST", path("/timeouts"), {{"script", 90000}, {"pageLoad", 60000}}, nullptr, nullptr, 15000);
        return true;
    }

    QString version() const { return version_; }

    bool navigate(const QString& url, std::string* error) { return request("POST", path("/url"), {{"url", url}}, nullptr, error, 90000); }

    // An expression's value (a promise's, once settled); null with a warning when it throws.
    QJsonValue js(const QString& expression, int ms = 30000) {
        QJsonObject r;
        std::string why;
        if (!request("POST", path("/execute/sync"), {{"script", "return (" + expression + ");"}, {"args", QJsonArray{}}}, &r, &why, ms + 5000)) {
            qWarning("%s", why.c_str());
            return {};
        }
        return r.value("value");
    }

    QByteArray log() const {
        QFile f(logDir_.path() + "/geckodriver.log");
        return f.open(QIODevice::ReadOnly) ? f.readAll().right(16000) : QByteArray();
    }

private:
    static bool fail(const std::string& why, std::string* error) {
        if (error) *error = why;
        return false;
    }
    QByteArray path(const char* rest) const { return "/session/" + session_.toUtf8() + rest; }

    // One request on a connection of its own; false and why for no answer or a WebDriver error.
    bool request(const QByteArray& method, const QByteArray& where, const QJsonObject& body, QJsonObject* out, std::string* error, int ms) {
        return webDriverRequest("geckodriver", port_, method, where, body, out, error, ms);
    }

    QProcess driver_;
    QTemporaryDir logDir_;
    int port_ = 0;
    QString session_, version_;
};

// Safari through safaridriver (MONTAGE_SAFARIDRIVER, else safaridriver where macOS keeps it or on the PATH), which
// drives Safari only once remote automation is allowed (`safaridriver --enable`, as an administrator). Safari has no
// headless mode and takes no certificate it does not trust, so it is given the review over plain HTTP on this
// computer (a secure context all the same).
class SafariBrowser {
public:
    ~SafariBrowser() {
        if (!session_.isEmpty()) webDriverRequest("safaridriver", port_, "DELETE", "/session/" + session_.toUtf8(), {}, nullptr, nullptr, 15000);
        if (driver_.state() != QProcess::NotRunning) {
            driver_.terminate();
            if (!driver_.waitForFinished(5000)) driver_.kill();
            driver_.waitForFinished(3000);
        }
    }

    static std::string safaridriver() {
        const QByteArray env = qgetenv("MONTAGE_SAFARIDRIVER");
        if (!env.isEmpty()) return env.toStdString();
#ifdef __APPLE__
        if (QFile::exists(QStringLiteral("/usr/bin/safaridriver"))) return "/usr/bin/safaridriver";
#endif
        return QStandardPaths::findExecutable(QStringLiteral("safaridriver")).toStdString();
    }

    bool start(std::string* error, int width = 800, int height = 600) {
        const std::string exe = safaridriver();
        if (exe.empty()) return fail("No safaridriver", error);
        port_ = freeTcpPort();
        driver_.setProcessChannelMode(QProcess::MergedChannels);
        driver_.setStandardOutputFile(logDir_.path() + "/safaridriver.log");
        driver_.start(QString::fromStdString(exe), {QStringLiteral("--port"), QString::number(port_)});
        if (!driver_.waitForStarted(15000)) return fail("Cannot start safaridriver (" + exe + ")", error);
        QElapsedTimer waited;
        waited.start();
        QJsonObject status;
        while (!webDriverRequest("safaridriver", port_, "GET", "/status", {}, &status, nullptr, 2000)) {
            if (waited.elapsed() > 30000 || driver_.state() == QProcess::NotRunning) return fail("safaridriver did not answer: " + log().right(800).toStdString(), error);
            QThread::msleep(100);
        }
        const QJsonObject caps{{"capabilities", QJsonObject{{"alwaysMatch", QJsonObject{{"browserName", "safari"}}}}}};
        QJsonObject r;
        if (!webDriverRequest("safaridriver", port_, "POST", "/session", caps, &r, error, 120000)) return false;
        session_ = r.value("value").toObject().value("sessionId").toString();
        if (session_.isEmpty()) return fail("No session: " + QJsonDocument(r).toJson(QJsonDocument::Compact).toStdString(), error);
        version_ = r.value("value").toObject().value("capabilities").toObject().value("browserVersion").toString();
        webDriverRequest("safaridriver", port_, "POST", path("/timeouts"), {{"script", 90000}, {"pageLoad", 60000}}, nullptr, nullptr, 15000);
        webDriverRequest("safaridriver", port_, "POST", path("/window/rect"), {{"width", width}, {"height", height}}, nullptr, nullptr, 15000);
        return true;
    }

    QString version() const { return version_; }
    bool navigate(const QString& url, std::string* error) {
        return webDriverRequest("safaridriver", port_, "POST", path("/url"), {{"url", url}}, nullptr, error, 90000);
    }
    // An expression's value (a promise's, once settled); null with a warning when it throws.
    QJsonValue js(const QString& expression, int ms = 30000) {
        QJsonObject r;
        std::string why;
        if (!webDriverRequest("safaridriver", port_, "POST", path("/execute/async"),
                              {{"script", "const done = arguments[arguments.length - 1]; Promise.resolve().then(() => (" + expression +
                                              ")).then(done, (e) => done({ thrown: String(e) }));"},
                               {"args", QJsonArray{}}},
                              &r, &why, ms + 5000)) {
            qWarning("%s", why.c_str());
            return {};
        }
        return r.value("value");
    }
    QByteArray log() const {
        QFile f(logDir_.path() + "/safaridriver.log");
        return f.open(QIODevice::ReadOnly) ? f.readAll().right(16000) : QByteArray();
    }

private:
    static bool fail(const std::string& why, std::string* error) {
        if (error) *error = why;
        return false;
    }
    QByteArray path(const char* rest) const { return "/session/" + session_.toUtf8() + rest; }

    QProcess driver_;
    QTemporaryDir logDir_;
    int port_ = 0;
    QString session_, version_;
};

// The review playing a sequence of the size and colour space asked, each frame `picture` makes, in real time by a
// player of its own (parked on `playhead`, or playing from it), with a 1 kHz tone.
struct ReviewRig {
    Project project = makeDefaultProject();
    Sequence* sequence = nullptr;
    std::shared_ptr<output::BrowserReviewBackend> review = std::make_shared<output::BrowserReviewBackend>();
    output::StreamSettings settings;
    std::unique_ptr<output::Scheduler> scheduler;
    std::function<std::shared_ptr<const Image>(FrameTime)> picture;
    std::atomic<bool> playing{false};
    std::atomic<int64_t> playhead{100};
    // The port is picked here and bound only by start(), so something else can take it in between (another rig, a
    // relay, the system): start() then takes another port and tries again, unless this is turned off to see it fail.
    bool anotherPortWhenTaken = true;

    ReviewRig() {
        settings.address = "https://127.0.0.1:" + std::to_string(freeReviewPort());
        settings.passphrase = output::generatePassphrase();
        settings.hardware = false;
        settings.bitrateKbps = 3000;
        settings.frameCode = true;
    }
    ~ReviewRig() { stop(); }

    int port() const { return std::stoi(settings.address.substr(settings.address.rfind(':') + 1)); }
    // (over HTTPS, or plain HTTP where the address asks for it: on this computer only)
    QString page() const { return QStringLiteral("%1://127.0.0.1:%2/").arg(settings.address.rfind("http://", 0) == 0 ? "http" : "https").arg(port()); }
    QString passphrase() const { return QString::fromStdString(settings.passphrase); }

    bool start(int width, int height, const std::string& colorSpace, std::string* why) {
        Sequence& s = *project.active();
        sequence = &s;
        s.width = width, s.height = height, s.fps = {25, 1}, s.sampleRate = 48000, s.colorSpace = colorSpace;
        review->setSettings(settings);
        review->setSequence(s.id);
        const output::Mode mode{"browser", width, height, {25, 1}, false, 0};
        output::Config cfg;
        cfg.depth = 10;
        cfg.audioChannels = 2;
        // (the HDR picture itself for HDR sequences, as the panel sends it with HDR to browsers on)
        cfg.rec709 = !(settings.hdr && (colorSpace == "rec2100pq" || colorSpace == "rec2100hlg"));
        for (int tries = 0;; ++tries) {
            std::string failed;
            scheduler = std::make_unique<output::Scheduler>(review);
            if (scheduler->start(review->devices()[0], mode, s, cfg, &failed)) break;
            const bool taken = failed.find("another program has it") != std::string::npos;
            if (!taken || !anotherPortWhenTaken || tries >= 4) {
                if (why) *why = failed;
                return false;
            }
            qInfo("Review rig: port %d was taken before the review could bind it (%s); trying another", port(), failed.c_str());
            settings.address = settings.address.substr(0, settings.address.rfind(':') + 1) + std::to_string(freeReviewPort());
            review->setSettings(settings);
        }
        scheduler->setAudioSource([](int64_t start, int frames, int channels, float* out) {
            for (int i = 0; i < frames; ++i)
                for (int c = 0; c < channels; ++c) out[size_t(i) * size_t(channels) + size_t(c)] = 0.25f * float(std::sin(2 * M_PI * 1000 * double(start + i) / 48000));
        });
        player_ = std::thread([this] {
            QElapsedTimer clock;
            FrameTime from = 0;
            bool was = false;
            while (!stop_) {
                if (playing && !was) {
                    clock.restart();
                    from = playhead;
                }
                was = playing;
                const FrameTime t = playing ? from + clock.elapsed() * 25 / 1000 : FrameTime(playhead);
                playhead = t;
                scheduler->setPosition(t, playing ? 1 : 0);
                for (FrameTime f = t; f < t + 4; ++f)
                    if (scheduler->wants(f)) scheduler->submit(f, picture(f));
                QThread::msleep(5);
            }
        });
        return true;
    }
    void stop() {
        stop_ = true;
        if (player_.joinable()) player_.join();
        if (scheduler) scheduler->stop();
    }

private:
    std::atomic<bool> stop_{false};
    std::thread player_;
};

// A headless Chrome, Chromium or Edge (MONTAGE_CHROMIUM, or one installed) on a page: as a reviewer's, the certificate
// taken as it is, sound allowed.
class ChromeTab {
public:
    static std::string exe() { return ografBrowser(); }
    bool start(std::string* why, const QStringList& more = {}) {
        bool sandbox = true;
#ifndef _WIN32
        sandbox = geteuid() != 0;
#endif
        HeadlessBrowser::Options options;
        options.offline = false;
        options.extraArgs = QStringList{"--ignore-certificate-errors", "--autoplay-policy=no-user-gesture-required",
                                        "--disable-features=WebRtcHideLocalIpsWithMdns"} + more;
#ifdef __APPLE__
        // (pictures a page sends are encoded in software, as on the other runners: on a Mac runner, which has no
        // graphics processor, the system's encoder gave out one picture in six, 19 of 127 in 15 s, whatever rate it
        // was allowed)
        options.extraArgs << QStringLiteral("--disable-accelerated-video-encode");
#endif
        browser_ = std::make_unique<HeadlessBrowser>();
        if (browser_->start(exe(), 800, 600, sandbox, why, options)) return true;
        if (!sandbox) return false;
        browser_ = std::make_unique<HeadlessBrowser>();
        return browser_->start(exe(), 800, 600, false, why, options);
    }
    bool open(const QString& url, std::string* why) {
        QJsonObject r;
        if (!browser_->call("Page.navigate", {{"url", url}}, &r, why)) return false;
        if (until("document.readyState === 'complete' && !!window.__montage", 20)) return true;
        if (why) *why = "The review page did not load: " + browser_->log().right(1500).toStdString();
        return false;
    }
    QJsonValue js(const QString& expression, int ms = 30000) {
        QJsonObject r;
        std::string err;
        if (!browser_->call("Runtime.evaluate", {{"expression", expression}, {"awaitPromise", true}, {"returnByValue", true}}, &r, &err, true, ms)) {
            qWarning("%s", err.c_str());
            return QJsonValue();
        }
        if (r.contains("exceptionDetails")) qWarning("%s", QJsonDocument(r.value("exceptionDetails").toObject()).toJson().constData());
        return r.value("result").toObject().value("value");
    }
    bool until(const QString& expression, int seconds) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < seconds * 1000) {
            if (js(expression).toBool()) return true;
            QThread::msleep(50);
        }
        return false;
    }
    QByteArray log() const { return browser_ ? browser_->log() : QByteArray(); }
    // One of the page's DevTools commands (Emulation.setDeviceMetricsOverride, say).
    bool call(const QString& method, const QJsonObject& params, std::string* why) {
        QJsonObject r;
        return browser_ && browser_->call(method, params, &r, why);
    }
    // What the page's WHIP sender says of its pictures, for a test that finds none sent: the pictures its source gave,
    // the codec and the encoder, how many it encoded and sent, and what held it back; with the browser's last lines.
    std::string whipVideoStats() {
        const QString stats = js(QStringLiteral(
            "(async () => { const pc = window.__montageWhip && __montageWhip.pc; if (!pc) return 'no connection';"
            " const r = await pc.getStats(), out = [];"
            " r.forEach(s => {"
            "   if (s.type === 'media-source' && s.kind === 'video') out.push('source: ' + s.frames + ' pictures at ' + s.width + 'x' + s.height);"
            "   if (s.type === 'outbound-rtp' && s.kind === 'video')"
            "     out.push((r.get(s.codecId) || {}).mimeType + ' by ' + s.encoderImplementation + ': ' + s.framesEncoded + ' encoded, '"
            "              + s.framesSent + ' sent at ' + Math.round((s.targetBitrate || 0) / 1000) + ' kb/s, held back by '"
            "              + s.qualityLimitationReason);"
            " });"
            " return __montageWhip.stage + '; ' + (out.join('; ') || 'no video sender'); })()")).toString();
        return stats.toStdString() + "\n" + log().right(1500).toStdString();
    }

private:
    std::unique_ptr<HeadlessBrowser> browser_;
};

// A grey ramp across the picture for any frame (Montage burns the frame code in), for rigs of any size.
inline std::shared_ptr<const Image> reviewRamp(FrameTime) {
    static const std::shared_ptr<const Image> ramp = [] {
        auto img = std::make_shared<Image>(320, 180);
        for (int y = 0; y < 180; ++y)
            for (int x = 0; x < 320; ++x) {
                float* px = img->at(x, y);
                px[0] = px[1] = px[2] = float(x) / 319.0f;
                px[3] = 1;
            }
        return std::shared_ptr<const Image>(img);
    }();
    return ramp;
}

// A review page a test drives, in whichever browser: an expression's value there (a promise's, once settled).
struct ReviewPage {
    std::function<QJsonValue(const QString&)> js;
    bool until(const QString& expression, int seconds) const {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < seconds * 1000) {
            if (js(expression).toBool()) return true;
            QThread::msleep(50);
        }
        return false;
    }
};

// Waits up to `seconds` for `done` to hold, here in the test.
inline bool waitFor(const std::function<bool()>& done, int seconds) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < seconds * 1000) {
        if (done()) return true;
        QThread::msleep(20);
    }
    return done();
}

// What the page's layout does wrong at the width it has now: an element reaching past it, a button clipping its text
// and, for fingers, a button under 40 pixels high. "390:" for none at 390 wide.
inline QString reviewLayoutScript(bool fingers) {
    return QStringLiteral(
               "(() => { const w = window.innerWidth, bad = [], fingers = %1;"
               " if (document.documentElement.scrollWidth > w + 0.5) bad.push('the page is ' + document.documentElement.scrollWidth + ' wide');"
               " for (const e of document.querySelectorAll('h1, label, input, button, p, video, canvas, ol, #tc, #state, #noteAt')) {"
               "   if (e.closest('[hidden]') || getComputedStyle(e).display === 'none') continue;"
               "   const r = e.getBoundingClientRect(), name = e.id || e.textContent.trim() || e.tagName;"
               "   if (r.width === 0 && r.height === 0) continue;"
               "   if (r.left < -0.5 || r.right > w + 0.5) bad.push(name + ' at ' + Math.round(r.left) + ' to ' + Math.round(r.right));"
               "   if (e.tagName === 'BUTTON' && (e.scrollWidth > e.clientWidth + 1 || e.scrollHeight > e.clientHeight + 1)) bad.push(name + ' clips its text');"
               "   if (fingers && e.tagName === 'BUTTON' && r.height < 40) bad.push(name + ' is ' + Math.round(r.height) + ' high');"
               " }"
               " return w + ':' + bad.join(', '); })()")
        .arg(fingers ? "true" : "false");
}

// The frame code burnt into the picture a page holds (its #held canvas), read as frameCheckScript reads the video's:
// -2 for none held, -1 for a code not clearly read.
inline QString heldFrameCodeScript() {
    return QStringLiteral(
        "(() => { const c = document.getElementById('held'); if (c.hidden || !c.width) return -2;"
        " const w = c.width, h = c.height, g = c.getContext('2d'); const b = Math.max(4, Math.floor(h / 30) & ~1), rw = Math.min(w, 26 * b);"
        " const px = g.getImageData(0, 0, rw, 2 * b).data; let code = 0;"
        " for (let bit = 0; bit < 24; ++bit) { const cx = (bit + 1) * b, cy = b; let sum = 0;"
        "  for (let dy = -1; dy <= 1; ++dy) for (let dx = -1; dx <= 1; ++dx) { const i = ((cy + dy) * rw + cx + dx) * 4;"
        "   sum += (0.2126 * px[i] + 0.7152 * px[i + 1] + 0.0722 * px[i + 2]) / 255; }"
        "  sum /= 9; if (sum > 0.3 && sum < 0.7) return -1; if (sum >= 0.7) code += 2 ** bit; }"
        " return code; })()");
}

// What the review page holds, should the picture held not show the frame held: the frame code's 24 levels (0 to 1, the
// mean of the nine pixels read for each) and size, or what reading it threw, of the canvas shown and of the copy kept,
// with the video's size and how the page copies its pictures.
inline QString heldDiagnosisScript() {
    return QStringLiteral(
        "(() => { const s = __montage, v = document.querySelector('video');"
        " const read = (c) => { if (!c) return null; const w = c.width, h = c.height; try {"
        "  const g = c.getContext('2d'), b = Math.max(4, Math.floor(h / 30) & ~1), rw = Math.min(w, 26 * b);"
        "  const px = g.getImageData(0, 0, rw, 2 * b).data, levels = [];"
        "  for (let bit = 0; bit < 24; ++bit) { const cx = (bit + 1) * b, cy = b; let sum = 0;"
        "   for (let dy = -1; dy <= 1; ++dy) for (let dx = -1; dx <= 1; ++dx) { const i = ((cy + dy) * rw + cx + dx) * 4;"
        "    sum += (0.2126 * px[i] + 0.7152 * px[i + 1] + 0.0722 * px[i + 2]) / 255; }"
        "   levels.push(Math.round(100 * sum / 9) / 100); }"
        "  return { size: [w, h], alpha: px[(b * rw + b) * 4 + 3], levels }; } catch (e) { return { size: [w, h], thrown: String(e) }; } };"
        " const h = s.held; return JSON.stringify({ shown: read(document.getElementById('held')), kept: h ? read(h.list[h.i].c) : null,"
        "  keptHow: h ? h.list[h.i].c.how : null, video: v ? [v.videoWidth, v.videoHeight] : null, capture: s.capture }); })()");
}

// A note's words typed into the page's note field, as a reviewer types them (the field told of each change).
inline QString typeNoteScript(const QString& text) {
    return QStringLiteral(
               "(() => { const n = document.getElementById('note'); n.focus(); n.value = %1; n.dispatchEvent(new Event('input', { bubbles: true }));"
               " return __montage.draft ? __montage.draft.f : -1; })()")
        .arg(QString::fromUtf8(QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact)).mid(1).chopped(1));
}

// The markers that came back within `seconds` (the first lot).
inline std::vector<output::RemoteMarker> markersWithin(ReviewRig& rig, int seconds) {
    std::vector<output::RemoteMarker> got;
    waitFor([&] { return !(got = rig.review->takeMarkers()).empty(); }, seconds);
    return got;
}

// A reviewer who follows the live picture, holds a frame, is brought back and writes notes, on a page joined through
// its own form (in whichever browser `page` drives). Montage lists them as following or not, with the frame they
// hold; a note begun while holding stays on the frame held after Montage brings them back, and a note begun while
// following stays on the frame shown when it was begun however far the host plays on. The sequence is 25 fps.
inline void checkFollowing(const ReviewPage& page, ReviewRig& rig) {
    using Watcher = output::ReviewStats::Watcher;
    const auto first = [&] {
        const std::vector<Watcher> w = rig.review->stats().watchers;
        return w.empty() ? Watcher{} : w.front();
    };
    const auto tc = [](int frame) { return QString::fromStdString(formatTimecode(frame, {25, 1}, true)); };
    rig.review->takeMarkers();
    // Joined through the page's own form, as a reviewer joins, the review parked on 300.
    rig.playing = false;
    rig.playhead = 300;
    page.js("(() => { document.getElementById('author').value = 'Ana'; document.getElementById('pass').value = '" + rig.passphrase() +
            "'; document.getElementById('join').requestSubmit(); return true; })()");
    QVERIFY2(page.until("!document.getElementById('review').hidden && __montage.stage === 'connected' && __montage.frame === 300", 30),
             qPrintable(page.js("__montage.stage + ' at ' + __montage.frame + ': ' + __montage.error").toString() + " " +
                        QString::fromStdString(rig.review->stats().error)));
    // Montage lists them by name, following, with the size and codec they are sent.
    QVERIFY(waitFor([&] { const Watcher w = first(); return w.page && w.name == "Ana" && w.following; }, 10));
    QCOMPARE(int(rig.review->stats().watchers.size()), 1);
    QVERIFY(!first().id.empty() && first().width > 0 && !first().codec.empty());
    QVERIFY(page.js("document.getElementById('live').hidden && !document.getElementById('hold').hidden").toBool());

    // Playing, then scrolled back over the picture three steps: the page holds the frame two before the one shown, and
    // Montage lists them as not following, holding that frame.
    rig.playing = true;
    // (frames kept as they are shown: a few will do, for a stream slowed down by a busy computer)
    QVERIFY2(page.until("__montage.frame >= 360 && __montage.history.length >= 8", 20),
             qPrintable(page.js("__montage.frame + ', ' + __montage.history.length + ' kept'").toString()));
    const QJsonObject held =
        page.js("(() => { const s = document.getElementById('stage'), shown = __montage.frame;"
                " for (let i = 0; i < 3; ++i) s.dispatchEvent(new WheelEvent('wheel', { deltaY: -100, bubbles: true, cancelable: true }));"
                " const h = __montage.held; return h ? { f: __montage.heldFrame, list: h.list.map((e) => e.tag.f), i: h.i, shown } : null; })()")
            .toObject();
    QVERIFY2(!held.isEmpty(), "Nothing held");
    const QJsonArray list = held.value("list").toArray();
    const int heldFrame = held.value("f").toInt();
    QVERIFY2(list.size() >= 8, qPrintable(QString::number(list.size())));
    QCOMPARE(held.value("i").toInt(), int(list.size()) - 3);
    QCOMPARE(heldFrame, list.at(list.size() - 3).toInt());
    QCOMPARE(list.last().toInt(), held.value("shown").toInt());
    // (each frame kept once, in the order shown: playing on, each later than the one before)
    for (int k = 1; k < list.size(); ++k) QVERIFY2(list.at(k).toInt() > list.at(k - 1).toInt(), QJsonDocument(list).toJson(QJsonDocument::Compact).constData());
    QVERIFY(waitFor([&] { const Watcher w = first(); return !w.following && w.notFollowing == "held" && w.heldFrame == heldFrame; }, 10));
    QCOMPARE(QString::fromStdString(first().heldTimecode), tc(heldFrame));
    QCOMPARE(page.js("__montage.following").toBool(), false);
    // (a way of copying pictures off the video that gives them, in whichever browser)
    QVERIFY2(page.js("__montage.capture.proven").toBool(), qPrintable(page.js("JSON.stringify(__montage.capture)").toString()));
    // The picture shown is that frame (its burnt-in frame code, within the two frames a picture's tag may be from it
    // while playing), and stays on it while the live picture plays on underneath.
    const QJsonValue read = page.js(heldFrameCodeScript());
    const int code = read.toInt(-3);
    // (with what was read, should it show another or none)
    QVERIFY2(std::abs(code - heldFrame) <= 2,
             qPrintable(QStringLiteral("%1 shown for %2 (read %3); %4")
                            .arg(code)
                            .arg(heldFrame)
                            .arg(QString::fromUtf8(QJsonDocument(QJsonArray{read}).toJson(QJsonDocument::Compact)))
                            .arg(page.js(heldDiagnosisScript()).toString())));
    QCOMPARE(page.js("document.getElementById('tc').textContent").toString(), tc(heldFrame));
    const int liveThen = page.js("__montage.frame").toInt();
    QThread::msleep(600);
    QCOMPARE(page.js("document.getElementById('tc').textContent").toString(), tc(heldFrame));
    QCOMPARE(page.js(heldFrameCodeScript()).toInt(), code);
    QVERIFY(page.js("__montage.frame").toInt() > liveThen);
    QVERIFY(page.js("!document.getElementById('live').hidden && document.getElementById('hold').hidden").toBool());
    // A step the other way holds the next frame kept.
    page.js("document.getElementById('stage').dispatchEvent(new WheelEvent('wheel', { deltaY: 100, bubbles: true, cancelable: true })), true");
    const int noteFrame = list.at(list.size() - 2).toInt();
    QCOMPARE(page.js("__montage.heldFrame").toInt(), noteFrame);

    // A note begun while holding is on the frame held. Montage brings the reviewer back to the live picture (them and
    // no one else), and the note being written stays as it is, on its frame.
    QCOMPARE(page.js(typeNoteScript("Too warm")).toInt(), noteFrame);
    QVERIFY(waitFor([&] { return first().heldFrame == noteFrame; }, 10));
    const std::string id = first().id;
    QCOMPARE(rig.review->bringBack("not-anyone"), 0);
    QCOMPARE(rig.review->bringBack(id), 1);
    QVERIFY(page.until("__montage.following && !__montage.held && __montage.broughtBack === 1", 10));
    QVERIFY(waitFor([&] { return first().following; }, 10));
    QCOMPARE(rig.review->bringBack(id), 0);  // (following already)
    QVERIFY(page.js("document.getElementById('live').hidden && document.getElementById('held').hidden && !document.getElementById('hold').hidden").toBool());
    QCOMPARE(page.js("document.getElementById('note').value").toString(), QStringLiteral("Too warm"));
    QCOMPARE(page.js("__montage.draft.f").toInt(), noteFrame);
    QCOMPARE(page.js("document.querySelector('#noteAt b').textContent").toString(), tc(noteFrame));
    page.js("document.getElementById('noteForm').requestSubmit(), true");
    std::vector<output::RemoteMarker> got = markersWithin(rig, 10);
    QCOMPARE(got.size(), size_t(1));
    QCOMPARE(got[0].frame, FrameTime(noteFrame));
    QCOMPARE(QString::fromStdString(got[0].text), QStringLiteral("Too warm"));
    QCOMPARE(QString::fromStdString(got[0].author), QStringLiteral("Ana"));
    QCOMPARE(QString::fromStdString(got[0].timecode), tc(noteFrame));
    QVERIFY(page.until("!__montage.draft && document.getElementById('note').value === '' && document.getElementById('noteAt').hidden", 5));

    // A note begun while following stays on the frame shown when it was begun, while the host plays on a second and
    // more; the reviewer still follows.
    const int begun = page.js(typeNoteScript("The flare drifts")).toInt();
    QVERIFY2(begun > noteFrame, qPrintable(QString::number(begun)));
    QVERIFY(page.until("__montage.frame >= " + QString::number(begun + 25), 10));
    QCOMPARE(page.js("__montage.draft.f").toInt(), begun);
    QCOMPARE(page.js("document.querySelector('#noteAt b').textContent").toString(), tc(begun));
    QVERIFY(first().following);
    page.js("document.getElementById('noteForm').requestSubmit(), true");
    got = markersWithin(rig, 10);
    QCOMPARE(got.size(), size_t(1));
    QCOMPARE(got[0].frame, FrameTime(begun));
    QCOMPARE(QString::fromStdString(got[0].text), QStringLiteral("The flare drifts"));
    QCOMPARE(QString::fromStdString(got[0].timecode), tc(begun));
    // ("This frame" moves a note begun to the frame shown now.)
    const int again = page.js(typeNoteScript("Later")).toInt();
    QVERIFY(page.until("__montage.frame >= " + QString::number(again + 10), 10));
    page.js("document.getElementById('repin').click(), true");
    QVERIFY(page.js("__montage.draft.f").toInt() >= again + 10);
    page.js(typeNoteScript(QString()));
    QVERIFY(page.js("!__montage.draft && document.getElementById('noteAt').hidden").toBool());  // (emptied: no note begun)

    // Away: the page hidden (another tab, a phone locked) shows as not following, and following again once shown.
    page.js("(() => { Object.defineProperty(document, 'hidden', { value: true, configurable: true }); document.dispatchEvent(new Event('visibilitychange')); return true; })()");
    QVERIFY(waitFor([&] { const Watcher w = first(); return !w.following && w.notFollowing == "hidden"; }, 10));
    page.js("(() => { delete document.hidden; document.dispatchEvent(new Event('visibilitychange')); return true; })()");
    QVERIFY(waitFor([&] { return first().following; }, 10));
    rig.playing = false;
}

}  // namespace montage::reviewtest
