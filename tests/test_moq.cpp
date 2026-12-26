// Montage — what a Media over QUIC peer can make the other end hold (render/Moq.h): publishers and subscribers that
// break the protocol on purpose, written here on picoquic itself, against Montage's, and honest ones that the limits
// are not to be noticed by.
#include <QtTest>
#include <QCryptographicHash>
#include <QFile>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "render/Moq.h"
#include "render/WebRtcReview.h"

using namespace montage;

#ifdef MONTAGE_TEST_MOQ
#include <QSslCertificate>  // (QtNetwork is linked only for this)
#include <picoquic.h>
#include <picoquic_internal.h>
#include <picoquic_packet_loop.h>
#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

namespace {

using Bytes = std::vector<uint8_t>;
using Clock = std::chrono::steady_clock;

Bytes message(uint64_t type, const Bytes& body) {
    Bytes m;
    moq::putVarint(m, type);
    moq::putVarint(m, body.size());
    m.insert(m.end(), body.begin(), body.end());
    return m;
}

void putText(Bytes& o, const std::string& s) {
    moq::putVarint(o, s.size());
    o.insert(o.end(), s.begin(), s.end());
}

const Bytes kSetupMessage = message(0x2F00, {});
constexpr uint64_t kNoStream = ~uint64_t(0);

// SUBSCRIBE to a track from its group's start, giving a passphrase.
Bytes subscribeMessage(const std::vector<std::string>& ns, const std::string& track, const std::string& passphrase) {
    Bytes b;
    moq::putVarint(b, 0);
    moq::putVarint(b, ns.size());
    for (const std::string& n : ns) putText(b, n);
    putText(b, track);
    moq::putVarint(b, 2);
    moq::putVarint(b, 0x03);
    Bytes token;
    moq::putVarint(token, 3);
    moq::putVarint(token, 0);
    token.insert(token.end(), passphrase.begin(), passphrase.end());
    moq::putVarint(b, token.size());
    b.insert(b.end(), token.begin(), token.end());
    moq::putVarint(b, 0x21 - 0x03);
    moq::putVarint(b, 1);
    moq::putVarint(b, 1);
    return message(0x3, b);
}

// A QUIC end of the test's own: everything about its connections is done on picoquic's thread, by functions given to
// it, and it writes down what the other end did.
struct Peer {
    struct Connection {
        picoquic_cnx_t* cnx = nullptr;
        bool ready = false, closed = false;
        std::map<uint64_t, Bytes> got;
        std::set<uint64_t> finished, stopped;
        int64_t bytes = 0;
    };
    picoquic_quic_t* quic = nullptr;
    picoquic_network_thread_ctx_t* thread = nullptr;
    picoquic_packet_loop_param_t param{};
    std::mutex m;
    std::condition_variable cv;
    std::deque<std::function<void()>> work;
    std::deque<Connection> all;  // (never moved: their addresses are picoquic's contexts)
    int boundPort = 0;
    // On picoquic's thread: called for each event (after it was written down), as it can send on a stream, and as time
    // passes (every few milliseconds, when set).
    std::function<void(Connection&, uint64_t stream, picoquic_call_back_event_t, size_t length)> on;
    std::function<void(Connection&, uint64_t stream, void* context, size_t room)> send;
    std::function<void()> tick;

    static int event(picoquic_cnx_t* cnx, uint64_t stream, uint8_t* bytes, size_t length, picoquic_call_back_event_t ev, void* ctx, void*) {
        auto* c = static_cast<Connection*>(ctx);
        Peer* p = static_cast<Peer*>(picoquic_get_default_callback_context(picoquic_get_quic_ctx(cnx)));
        if (ev == picoquic_callback_prepare_to_send) {
            if (p->send) p->send(*c, stream, bytes, length);
            else picoquic_provide_stream_data_buffer(bytes, 0, 0, 0);
            return 0;
        }
        {
            std::lock_guard lock(p->m);
            if (ev == picoquic_callback_ready || ev == picoquic_callback_almost_ready) c->ready = true;
            if (ev == picoquic_callback_close || ev == picoquic_callback_application_close || ev == picoquic_callback_stateless_reset) c->closed = true;
            if (ev == picoquic_callback_stream_data || ev == picoquic_callback_stream_fin) {
                Bytes& b = c->got[stream];
                if (b.size() < 65536) b.insert(b.end(), bytes, bytes + length);
                c->bytes += int64_t(length);
            }
            if (ev == picoquic_callback_stream_fin || ev == picoquic_callback_stream_reset) c->finished.insert(stream);
            if (ev == picoquic_callback_stop_sending) c->stopped.insert(stream);
            p->cv.notify_all();
        }
        if (p->on) p->on(*c, stream, ev, length);
        return 0;
    }

    static int accepted(picoquic_cnx_t* cnx, uint64_t stream, uint8_t* bytes, size_t length, picoquic_call_back_event_t ev, void* ctx, void* s) {
        auto* p = static_cast<Peer*>(ctx);
        if (ev == picoquic_callback_close || ev == picoquic_callback_application_close || ev == picoquic_callback_stateless_reset) return 0;
        Connection* c = nullptr;
        {
            std::lock_guard lock(p->m);
            p->all.emplace_back();
            c = &p->all.back();
        }
        c->cnx = cnx;
        picoquic_set_callback(cnx, event, c);
        return event(cnx, stream, bytes, length, ev, c, s);
    }

    static int loop(picoquic_quic_t*, picoquic_packet_loop_cb_enum mode, void* ctx, void* arg) {
        auto* p = static_cast<Peer*>(ctx);
        if (mode == picoquic_packet_loop_ready) static_cast<picoquic_packet_loop_options_t*>(arg)->do_time_check = 1;
        if (mode == picoquic_packet_loop_port_update) {
            std::lock_guard lock(p->m);
            p->boundPort = static_cast<const sockaddr_in*>(arg)->sin_port;
            p->cv.notify_all();
        }
        if (mode == picoquic_packet_loop_time_check && p->tick) {
            p->tick();
            auto* check = static_cast<packet_loop_time_check_arg_t*>(arg);
            check->delta_t = std::min<int64_t>(check->delta_t, 5000);
        }
        if (mode == picoquic_packet_loop_wake_up) {
            std::deque<std::function<void()>> todo;
            {
                std::lock_guard lock(p->m);
                todo.swap(p->work);
            }
            for (auto& f : todo) f();
        }
        return 0;
    }

    // A server when given a certificate, else a client.
    bool start(const QString& cert = {}, const QString& key = {}, const std::function<void(picoquic_quic_t*)>& prepare = {}) {
        quic = picoquic_create(512, cert.isEmpty() ? nullptr : cert.toUtf8().constData(), key.isEmpty() ? nullptr : key.toUtf8().constData(), nullptr,
                               "moqt-23", accepted, this, nullptr, nullptr, nullptr, picoquic_current_time(), nullptr, nullptr, nullptr, 0);
        if (!quic) return false;
        picoquic_set_null_verifier(quic);
        if (prepare) prepare(quic);
        param.local_af = AF_INET;
        int ret = 0;
        thread = picoquic_start_network_thread(quic, &param, loop, this, &ret);
        std::unique_lock lock(m);
        return thread && cv.wait_for(lock, std::chrono::seconds(5), [&] { return boundPort != 0; });
    }

    void run(std::function<void()> f) {
        {
            std::lock_guard lock(m);
            work.push_back(std::move(f));
        }
        picoquic_wake_up_network_thread(thread);
    }

    // ...and until it has: to change `on`, `send` or `tick` while its thread runs.
    void runNow(const std::function<void()>& f) {
        bool done = false;
        run([&] {
            f();
            std::lock_guard lock(m);
            done = true;
            cv.notify_all();
        });
        std::unique_lock lock(m);
        cv.wait(lock, [&] { return done; });
    }

    // A connection to a port of this computer. (SETUP goes first on it, unless not wanted.)
    Connection* connect(int port, bool setup = true) {
        Connection* c = nullptr;
        {
            std::lock_guard lock(m);
            all.emplace_back();
            c = &all.back();
        }
        run([this, c, port, setup] {
            sockaddr_in to{};
            to.sin_family = AF_INET;
            to.sin_port = htons(uint16_t(port));
            to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            c->cnx = picoquic_create_client_cnx(quic, reinterpret_cast<sockaddr*>(&to), picoquic_current_time(), 0, "localhost", "moqt-23", event, c);
            if (setup) write(*c, picoquic_get_next_local_stream_id(c->cnx, 1), kSetupMessage, false);
        });
        return c;
    }
    static void write(Connection& c, uint64_t stream, const Bytes& b, bool fin) { picoquic_add_to_stream(c.cnx, stream, b.data(), b.size(), fin); }

    bool waitFor(const std::function<bool()>& what, int ms) {
        std::unique_lock lock(m);
        return cv.wait_for(lock, std::chrono::milliseconds(ms), what);
    }
    bool closed(Connection* c, int ms) {
        return waitFor([&] { return c->closed; }, ms);
    }

    // Its thread ended and its connections let go. A test whose `on`, `send` or `tick` use what is declared after the
    // Peer stops it (AtEnd) before those are gone: they are called until here, and by picoquic_free itself.
    void stop() {
        if (thread) picoquic_delete_network_thread(thread);
        thread = nullptr;
        if (quic) picoquic_free(quic);
        quic = nullptr;
    }
    struct AtEnd {
        Peer& peer;
        ~AtEnd() { peer.stop(); }
    };
    ~Peer() { stop(); }
};

// Whether this program's memory grew: what it holds now, in bytes (Linux; 0 elsewhere).
int64_t residentBytes() {
#ifdef __linux__
    QFile f(QStringLiteral("/proc/self/statm"));
    if (f.open(QIODevice::ReadOnly)) return f.readAll().split(' ').value(1).toLongLong() * 4096;
#endif
    return 0;
}

// How much slower everything goes under a memory checker.
bool checked() { return qEnvironmentVariableIsSet("VALGRIND_LIB") || QByteArray(qgetenv("LD_PRELOAD")).contains("vgpreload"); }

}  // namespace
#endif

class TestMoq : public QObject {
    Q_OBJECT

private slots:
#ifndef MONTAGE_TEST_MOQ
    void notInThisBuild() { QSKIP("This build has no Media over QUIC"); }
#else
    void initTestCase() {
        QVERIFY(dir_.isValid());
        std::string cert, key, why;
        QVERIFY2(output::makeReviewCertificate({"localhost", "127.0.0.1"}, cert, key, &why), why.c_str());
        cert_ = dir_.filePath("moq.pem"), key_ = dir_.filePath("moq.key");
        for (const auto& [file, text] : {std::pair{cert_, cert}, std::pair{key_, key}}) {
            QFile f(file);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray::fromStdString(text));
        }
        fingerprint_ = QSslCertificate(QByteArray::fromStdString(cert), QSsl::Pem).digest(QCryptographicHash::Sha256).toHex().toStdString();
    }

    // Somebody without the passphrase opens stream after stream, each with most of a long message and then its end or
    // a reset: the publisher keeps none of it, lets a client that never finishes a message go, and goes on serving
    // its viewers. (It once kept up to 1 MB for every such stream, for as long as the stream was published.)
    void messagesCutShortAreNotKept() {
        moq::Publisher pub;
        startPublisher(pub);
        Peer bad;
        QVERIFY(bad.start());
        // Half of a 60 KB SUBSCRIBE, and the stream reset, 600 times on one connection.
        Bytes half = message(0x3, Bytes(60000, 0x41));
        half.resize(30000);
        const int64_t before = residentBytes();
        Peer::Connection* c = bad.connect(pub.port());
        QVERIFY(bad.waitFor([&] { return c->ready; }, 5000));
        std::atomic<int> sent{0};
        const int streams = checked() ? 60 : 600;
        const Peer::AtEnd stopped{bad};
        auto open = [&, c] {
            // (each reset only once its bytes are there: a stream's window lets them through at once)
            static uint64_t stream = 0;
            static Clock::time_point at;
            if (sent >= streams || c->closed) return;
            if (at != Clock::time_point{} && Clock::now() - at < std::chrono::milliseconds(3)) return;
            if (at != Clock::time_point{}) picoquic_reset_stream(c->cnx, stream, 0), ++sent;
            stream = picoquic_get_next_local_stream_id(c->cnx, 0);
            Peer::write(*c, stream, half, false);
            at = Clock::now();
        };
        bad.runNow([&] { bad.tick = open; });
        QTRY_VERIFY_WITH_TIMEOUT(sent >= streams || c->closed, 60000);
        QVERIFY(!c->closed);  // (each stream given up: clumsy, but nothing is held)
        QTRY_VERIFY2_WITH_TIMEOUT(pub.stats().heldBytes <= 65536, std::to_string(pub.stats().heldBytes).c_str(), 5000);
        // (it had kept 18 MB of them)
        if (!checked()) QVERIFY2(residentBytes() - before < 12 << 20, std::to_string(residentBytes() - before).c_str());
        // ...one that ends a stream in the middle of a message is not speaking MOQT: let go.
        Peer::Connection* cut = bad.connect(pub.port());
        bad.run([&, cut] { Peer::write(*cut, 0, half, true); });
        QVERIFY(bad.closed(cut, 5000));
        // ...as is one that has more waiting than any request comes to, spread over many streams.
        Peer::Connection* spread = bad.connect(pub.port());
        bad.run([&, spread] {
            for (int i = 0; i < 8; ++i) Peer::write(*spread, uint64_t(i) * 4, half, false);
        });
        QVERIFY(bad.closed(spread, 5000));
        // ...and one whose namespace has more parts than the draft allows.
        Peer::Connection* parts = bad.connect(pub.port());
        bad.run([&, parts] { Peer::write(*parts, 0, subscribeMessage(std::vector<std::string>(33, "a"), "review", kPassphrase), false); });
        QVERIFY(bad.closed(parts, 5000));
        // A viewer comes in meanwhile and sees the stream.
        moq::Subscriber viewer;
        std::string why;
        QVERIFY2(viewer.start({url(pub), fingerprint_, 5000, kPassphrase}, &why), why.c_str());
        const Bytes object(1000, 7);
        QVERIFY(plays(pub, viewer, object));
    }

    // The same connection may ask again and again (a player that stops and starts): each subscription ended leaves
    // nothing behind that keeps it from the next.
    void subscribingAgainOnOneConnection() {
        moq::Publisher pub;
        startPublisher(pub);
        Peer peer;
        QVERIFY(peer.start());
        Peer::Connection* c = peer.connect(pub.port());
        for (int i = 0; i < 60; ++i) {
            uint64_t stream = 0;
            peer.run([&, c] {
                stream = picoquic_get_next_local_stream_id(c->cnx, 0);
                Peer::write(*c, stream, subscribeMessage({"montage"}, "review", kPassphrase), false);
            });
            QVERIFY2(peer.waitFor([&] { return c->got.count(uint64_t(i) * 4) && c->got[uint64_t(i) * 4][0] == 0x4; }, 5000), std::to_string(i).c_str());
            QCOMPARE(pub.stats().subscribers, 1);
            peer.run([&, c] { picoquic_reset_stream(c->cnx, stream, 0), picoquic_stop_sending(c->cnx, stream, 0); });
            QTRY_COMPARE_WITH_TIMEOUT(pub.stats().subscribers, 0, 5000);
        }
        QVERIFY(!c->closed);
    }

    // Somebody guessing passphrases gets three tries a connection, and after the first ten wrong ones from an address
    // four a second, however many connections; a viewer behind the same address with the right one is still let in.
    void guessingThePassphraseIsSlow() {
        moq::Publisher pub;
        startPublisher(pub);
        Peer peer;
        QVERIFY(peer.start());
        QElapsedTimer clock;
        clock.start();
        std::vector<Peer::Connection*> guessers;
        // (24 guesses on 12 connections, all at once: ten are answered at once, the rest wait their turn)
        for (int k = 0; k < 12; ++k) {
            Peer::Connection* c = peer.connect(pub.port());
            peer.run([&, c, k] {
                for (int i = 0; i < 2; ++i) Peer::write(*c, uint64_t(i) * 4, subscribeMessage({"montage"}, "review", "wrong guess " + std::to_string(k * 2 + i)), false);
            });
            guessers.push_back(c);
        }
        QTRY_VERIFY_WITH_TIMEOUT(pub.stats().wrongPassphrases >= 10, 5000);
        moq::Subscriber viewer;
        std::string why;
        bool in = false;
        QElapsedTimer waited;
        waited.start();
        // (told to come back when as many as that wait already, as a viewer does by itself)
        while (!in && waited.elapsed() < 15000) in = viewer.start({url(pub), fingerprint_, 5000, kPassphrase}, &why);
        QVERIFY2(in, why.c_str());
        const Bytes object(1000, 7);
        QVERIFY(plays(pub, viewer, object));
        QTRY_VERIFY_WITH_TIMEOUT(pub.stats().wrongPassphrases >= 18, 15000);
        QVERIFY2(clock.elapsed() >= 8 * 250 - 250, std::to_string(clock.elapsed()).c_str());
        // Three wrong on one connection, and it is let go.
        Peer::Connection* three = peer.connect(pub.port());
        peer.run([&, three] {
            for (int i = 0; i < 3; ++i) Peer::write(*three, uint64_t(i) * 4, subscribeMessage({"montage"}, "review", "again"), false);
        });
        QVERIFY(peer.closed(three, 15000));
    }

    // Connections that never set a session up are let go after ten seconds, and one address has no more than 32 that
    // are not viewers yet; meanwhile viewers from that same address come in, more of them than that, and none is
    // turned away.
    void idleConnectionsLeaveRoomForViewers() {
        moq::Publisher pub;
        startPublisher(pub);
        Peer peer;
        QVERIFY(peer.start());
        std::vector<Peer::Connection*> idle;
        for (int i = 0; i < 60; ++i) idle.push_back(peer.connect(pub.port(), false));
        auto left = [&] {
            std::lock_guard lock(peer.m);
            return std::count_if(idle.begin(), idle.end(), [](const auto* c) { return !c->closed; });
        };
        QTRY_VERIFY2_WITH_TIMEOUT(left() <= 32, std::to_string(left()).c_str(), 5000);
        QElapsedTimer clock;
        clock.start();
        std::vector<std::unique_ptr<moq::Subscriber>> viewers;
        const int count = checked() ? 6 : 45;
        for (int i = 0; i < count; ++i) {
            viewers.push_back(std::make_unique<moq::Subscriber>());
            std::string why;
            QVERIFY2(viewers.back()->start({url(pub), fingerprint_, 5000, kPassphrase}, &why), qPrintable(QString("%1: %2").arg(i).arg(why.c_str())));
        }
        QCOMPARE(pub.stats().subscribers, count);
        QTRY_VERIFY2_WITH_TIMEOUT(left() == 0, std::to_string(left()).c_str(), 20000);
        // The viewers stay (they have what they came for).
        QTest::qWait(500);
        QCOMPARE(pub.stats().subscribers, count);
        for (const auto& v : viewers) QVERIFY2(v->status().error.empty(), v->status().error.c_str());
    }

    // A viewer slower than the stream falls behind only so far: then what waits for it is dropped and it goes
    // on from the newest group. One that stops for a second and then catches up loses nothing.
    void aSlowViewerIsNotWaitedForWithoutEnd() {
        moq::Publisher pub;
        moq::PublisherSettings s = settings();
        s.maxBehindBytes = 400000;
        std::string why;
        QVERIFY2(pub.start(s, &why), why.c_str());
        Peer peer;
        // (each stream's window opened by the test as fast as this viewer reads: 300 KB/s, so little that a computer
        // that sleeps two or three times as long as it is asked to publishes faster still)
        std::atomic<int> rate{300000};
        std::map<uint64_t, uint64_t> granted;
        double allowance = 0;
        Clock::time_point last = Clock::now();
        std::atomic<Peer::Connection*> c{nullptr};
        const Peer::AtEnd stopped{peer};
        peer.on = [&](Peer::Connection& c, uint64_t stream, picoquic_call_back_event_t ev, size_t length) {
            if (ev == picoquic_callback_stream_reset) granted.erase(stream);  // (a group dropped)
            // (3: the control stream)
            if ((stream & 3) != 3 || stream == 3 || (ev != picoquic_callback_stream_data && ev != picoquic_callback_stream_fin)) return;
            if (!granted.count(stream)) picoquic_set_app_flow_control(c.cnx, stream, 1);
            granted[stream] += length;
            if (ev == picoquic_callback_stream_fin) granted.erase(stream);
        };
        peer.tick = [&] {
            const auto now = Clock::now();
            // (no more saved up than 40 KB, but all that a tick that came late has earned)
            const double earned = rate * std::chrono::duration<double>(now - last).count();
            allowance = std::min(allowance + earned, std::max(earned, 40000.0));
            last = now;
            Peer::Connection* const viewer = c;
            if (!viewer || !viewer->cnx || viewer->closed) return;
            for (auto it = granted.begin(); it != granted.end() && allowance > 5000;) {
                const uint64_t stream = it->first;
                const size_t open = std::min<size_t>(size_t(allowance), 100000);  // (a group)
                allowance -= double(open);
                if (picoquic_open_flow_control(viewer->cnx, stream, open) != 0) it = granted.erase(it);
                else ++it;
                break;  // (the oldest first)
            }
        };
        QVERIFY(peer.start({}, {}, [](picoquic_quic_t* q) { picoquic_set_default_tp_value(q, picoquic_tp_initial_max_stream_data_uni, 4096); }));
        c = peer.connect(pub.port());
        peer.run([&] { Peer::write(*c.load(), 0, subscribeMessage({"montage"}, "review", kPassphrase), false); });
        QTRY_COMPARE_WITH_TIMEOUT(pub.stats().subscribers, 1, 5000);
        // One megabyte a second: ten groups a second of 100 KB. (Each object when it is due, those overdue at once: a
        // computer that wakes a sleeper late publishes as much. Under a memory checker, no more than it can.)
        const Bytes object(10000, 1);
        auto publish = [&](int groups) {
            int64_t worst = 0;
            auto due = Clock::now();
            for (int g = 0; g < groups; ++g) {
                pub.startGroup();
                for (int i = 0; i < 10; ++i) {
                    pub.publish(object.data(), object.size());
                    due = checked() ? Clock::now() + std::chrono::milliseconds(10) : due + std::chrono::milliseconds(10);
                    std::this_thread::sleep_until(due);
                }
                worst = std::max(worst, pub.stats().behindBytes);
            }
            return worst;
        };
        const int64_t worst = publish(checked() ? 30 : 80);
        const auto st = pub.stats();
        QVERIFY2(st.groupsDropped > 0, "nothing dropped");
        QVERIFY2(worst <= 400000, std::to_string(worst).c_str());
        if (checked()) return;
        // (it goes on: what comes now is from the newest groups)
        const int64_t had = [&] {
            std::lock_guard lock(peer.m);
            return c.load()->bytes;
        }();
        publish(5);
        QVERIFY(peer.waitFor([&] { return c.load()->bytes > had + 100000; }, 2000));
        // Fast enough again but for a stop of 0.3 s: nothing lost.
        rate = 3000000;
        publish(10);
        const int64_t dropped = pub.stats().groupsDropped;
        rate = 0;
        publish(3);
        rate = 3000000;
        publish(10);
        QCOMPARE(pub.stats().groupsDropped, dropped);
        QVERIFY(!c.load()->closed);
    }

    // Groups a publisher drops for a slow viewer have bytes that never come (lost on the way, and not sent again): the
    // viewer's window counts them, so 40 MB of them later it still has as much room as at first.
    void groupsCutShortDoNotUseUpTheWindow() {
        Peer pub;
        std::atomic<bool> subscribed{false};
        Peer::Connection* viewer = nullptr;
        pub.on = [&](Peer::Connection& c, uint64_t stream, picoquic_call_back_event_t ev, size_t) {
            if (ev == picoquic_callback_ready || ev == picoquic_callback_almost_ready) {
                if (picoquic_get_next_local_stream_id(c.cnx, 1) == 3) Peer::write(c, 3, kSetupMessage, false);
            } else if (stream == 0 && ev == picoquic_callback_stream_data && !subscribed) {
                Bytes ok;
                moq::putVarint(ok, 0);
                moq::putVarint(ok, 0);
                Peer::write(c, 0, message(0x4, ok), false);
                viewer = &c;
                subscribed = true;
            }
        };
        auto group = [](uint64_t number, size_t size) {
            Bytes b{0x18};
            moq::putVarint(b, 0);
            moq::putVarint(b, number);
            b.push_back(128);
            moq::putVarint(b, 0);
            moq::putVarint(b, size);
            b.resize(b.size() + size, uint8_t(7));
            return b;
        };
        constexpr int kCut = 1000;
        constexpr uint64_t kLost = 40000;  // (of each, as if sent and lost)
        std::atomic<int> cut{0};
        uint64_t stream = kNoStream;
        Clock::time_point at;
        const Peer::AtEnd stopped{pub};
        pub.tick = [&] {
            if (!subscribed || cut >= kCut || viewer->closed) return;
            picoquic_cnx_t* cnx = viewer->cnx;
            if (stream == kNoStream) {
                Bytes start = group(uint64_t(cut), 100000);
                start.resize(500);
                stream = picoquic_get_next_local_stream_id(cnx, 1);
                Peer::write(*viewer, stream, start, false);
                at = Clock::now();
                return;
            }
            picoquic_stream_head_t* s = picoquic_find_stream(cnx, stream);
            if (!s || s->sent_offset < 500 || Clock::now() - at < std::chrono::milliseconds(1)) return;
            if (cnx->data_sent + kLost > cnx->maxdata_remote || s->sent_offset + kLost > s->maxdata_remote) return;  // (no room: wait for it)
            s->sent_offset += kLost;
            cnx->data_sent += kLost;
            picoquic_reset_stream(cnx, stream, 0);
            stream = kNoStream;
            ++cut;
        };
        QVERIFY(pub.start(cert_, key_));
        moq::Subscriber s;
        std::string why;
        QVERIFY2(s.start({"moqt://127.0.0.1:" + std::to_string(pub.boundPort) + "/montage/review", fingerprint_, 5000, ""}, &why), why.c_str());
        QTRY_VERIFY2_WITH_TIMEOUT(cut >= kCut, std::to_string(cut).c_str(), 60000);
        // ...and a whole group comes through.
        pub.run([&] { Peer::write(*viewer, picoquic_get_next_local_stream_id(viewer->cnx, 1), group(kCut, 200000), true); });
        size_t got = 0;
        Bytes buf(65536);
        QElapsedTimer t;
        t.start();
        while (got < 200000 && t.elapsed() < 5000) got += size_t(std::max(0, s.read(buf.data(), int(buf.size()), 100)));
        QCOMPARE(got, size_t(200000));
        QVERIFY2(s.status().error.empty(), s.status().error.c_str());
    }

    // A publisher behind a link can send what it likes: an object said to be larger than any picture, more than its
    // viewer reads, groups never finished, group numbers of any size. The viewer holds only so much, says what was
    // wrong, or passes over groups and goes on.
    void aSubscriberHoldsOnlySoMuch() {
        Peer pub;
        std::atomic<bool> subscribed{false};
        std::function<void(Peer::Connection&)> play;  // what is sent once somebody subscribed
        const Peer::AtEnd stopped{pub};
        pub.on = [&](Peer::Connection& c, uint64_t stream, picoquic_call_back_event_t ev, size_t) {
            if (ev == picoquic_callback_ready || ev == picoquic_callback_almost_ready) {
                if (picoquic_get_next_local_stream_id(c.cnx, 1) == 3) Peer::write(c, 3, kSetupMessage, false);
            } else if (stream == 0 && ev == picoquic_callback_stream_data && !subscribed) {
                Bytes ok;
                moq::putVarint(ok, 0);
                moq::putVarint(ok, 0);
                Peer::write(c, 0, message(0x4, ok), false);
                subscribed = true;
                if (play) play(c);
            }
        };
        QVERIFY(pub.start(cert_, key_));
        const std::string at = "moqt://127.0.0.1:" + std::to_string(pub.boundPort) + "/montage/review";
        std::string why;
        auto group = [](uint64_t number) {
            Bytes b{0x18};
            moq::putVarint(b, 0);
            moq::putVarint(b, number);
            b.push_back(128);
            return b;
        };
        auto object = [](Bytes& b, const Bytes& what) {
            moq::putVarint(b, 0);
            moq::putVarint(b, what.size());
            b.insert(b.end(), what.begin(), what.end());
        };
        auto readAll = [](moq::Subscriber& s, int ms) {
            Bytes all, buf(1 << 20);
            for (int n = 0; (n = s.read(buf.data(), int(buf.size()), ms)) > 0;) all.insert(all.end(), buf.begin(), buf.begin() + n);
            return all;
        };
        // An object of a gigabyte.
        {
            play = [&](Peer::Connection& c) {
                Bytes b = group(1);
                moq::putVarint(b, 0);
                moq::putVarint(b, uint64_t(1) << 30);
                b.resize(b.size() + 5000);
                Peer::write(c, picoquic_get_next_local_stream_id(c.cnx, 1), b, false);
            };
            moq::Subscriber s;
            (void)s.start({at, fingerprint_, 5000, ""}, &why);
            QTRY_VERIFY_WITH_TIMEOUT(!s.status().error.empty(), 5000);
            QVERIFY2(QString::fromStdString(s.status().error).contains("larger than"), s.status().error.c_str());
        }
        // Groups with numbers past the middle of what 64 bits hold come in order, and one that is before them is late;
        // one left unfinished is told to stop when two later ones have come.
        {
            subscribed = false;
            const uint64_t big = (uint64_t(1) << 63) + 10;
            std::vector<uint64_t> streams;
            play = [&](Peer::Connection& c) {
                auto send = [&](uint64_t number, char what, bool fin) {
                    Bytes b = group(number);
                    object(b, Bytes(3, uint8_t(what)));
                    streams.push_back(picoquic_get_next_local_stream_id(c.cnx, 1));
                    Peer::write(c, streams.back(), b, fin);
                };
                send(big, 'a', true);
                send(5, 'x', true);
                send(big + 1, 'b', false);
                send(big + 2, 'c', true);
                send(big + 3, 'd', true);
            };
            moq::Subscriber s;
            QVERIFY2(s.start({at, fingerprint_, 5000, ""}, &why), why.c_str());
            const Bytes got = readAll(s, 1000);
            QCOMPARE(std::string(got.begin(), got.end()), std::string("aaabbbcccddd"));
            Peer::Connection& c = pub.all.back();
            QVERIFY(pub.waitFor([&] { return c.stopped.count(streams[2]) == 1; }, 5000));
            QCOMPARE(s.status().heldBytes, 0);
        }
        // 240 MB in groups of 4 MB, to a viewer that reads nothing meanwhile: it holds 96 MB at most, and reading
        // again goes on with the newest.
        if (checked()) return;
        {
            subscribed = false;
            constexpr int kGroups = 60, kObjects = 64;
            const Bytes piece(65536, 9);
            std::map<uint64_t, std::pair<Bytes, size_t>> out;
            std::atomic<int> sentGroups{0};
            std::function<void(Peer::Connection&)> next = [&](Peer::Connection& c) {
                const int n = sentGroups++;
                Bytes b = group(uint64_t(n));
                for (int i = 0; i < kObjects; ++i) object(b, piece);
                const uint64_t stream = picoquic_get_next_local_stream_id(c.cnx, 1);
                out[stream] = {std::move(b), 0};
                picoquic_mark_active_stream(c.cnx, stream, 1, nullptr);
            };
            auto send = [&](Peer::Connection& c, uint64_t stream, void* context, size_t room) {
                const auto it = out.find(stream);
                if (it == out.end()) return void(picoquic_provide_stream_data_buffer(context, 0, 0, 0));
                auto& [b, done] = it->second;
                const size_t n = std::min(room, b.size() - done);
                const bool fin = done + n == b.size();
                if (uint8_t* to = picoquic_provide_stream_data_buffer(context, n, fin, !fin)) std::memcpy(to, b.data() + done, n);
                done += n;
                if (fin) {
                    out.erase(it);
                    if (sentGroups < kGroups) next(c);
                }
            };
            const auto before = pub.on;
            auto on = [&](Peer::Connection& c, uint64_t stream, picoquic_call_back_event_t ev, size_t length) {
                before(c, stream, ev, length);
                if (ev == picoquic_callback_stop_sending && out.count(stream)) {  // (a group passed over: the next)
                    picoquic_reset_stream(c.cnx, stream, 0);
                    out.erase(stream);
                    if (sentGroups < kGroups) next(c);
                }
            };
            const Peer::AtEnd over{pub};
            pub.runNow([&] { pub.send = send, pub.on = on, play = next; });
            moq::Subscriber s;
            QVERIFY2(s.start({at, fingerprint_, 5000, ""}, &why), why.c_str());
            QTRY_VERIFY_WITH_TIMEOUT(sentGroups >= kGroups, 60000);
            QTest::qWait(300);
            const auto st = s.status();
            QVERIFY2(st.heldBytes <= int64_t(96) << 20, std::to_string(st.heldBytes).c_str());
            QVERIFY(st.groupsSkipped > 0);
            const Bytes got = readAll(s, 300);
            QVERIFY2(got.size() <= size_t(97) << 20 && got.size() > size_t(60) << 20, std::to_string(got.size()).c_str());
            // (still connected, and the next group is given out)
            pub.run([&] { next(pub.all.back()); });
            const Bytes more = readAll(s, 2000);
            QCOMPARE(more.size(), size_t(kObjects) * piece.size());
        }
    }

private:
    const std::string kPassphrase = "review over QUIC";
    QTemporaryDir dir_;
    QString cert_, key_;
    std::string fingerprint_;

    moq::PublisherSettings settings() const {
        moq::PublisherSettings s;
        s.host = "127.0.0.1";
        s.port = 0;
        s.trackNamespace = {"montage"};
        s.track = "review";
        s.certificateFile = cert_.toStdString();
        s.keyFile = key_.toStdString();
        s.passphrase = kPassphrase;
        return s;
    }
    void startPublisher(moq::Publisher& p) {
        std::string why;
        QVERIFY2(p.start(settings(), &why), why.c_str());
    }
    std::string url(const moq::Publisher& p) const { return "moqt://127.0.0.1:" + std::to_string(p.port()) + "/montage/review"; }
    // What is published reaches a subscriber.
    static bool plays(moq::Publisher& pub, moq::Subscriber& viewer, const Bytes& object) {
        pub.startGroup();
        for (int i = 0; i < 20; ++i) pub.publish(object.data(), object.size());
        size_t got = 0;
        Bytes buf(65536);
        QElapsedTimer t;
        t.start();
        while (got < 20 * object.size() && t.elapsed() < 5000) got += size_t(std::max(0, viewer.read(buf.data(), int(buf.size()), 100)));
        return got == 20 * object.size();
    }
#endif
};

QTEST_GUILESS_MAIN(TestMoq)
#include "test_moq.moc"
