// Montage — tests of the live paths' newer parts: ST 2110 narrow pacing and kernel-bypass sending, streams in the
// layouts other makers' senders use, ADM-OSC, a WHEP server's program played into Capture, and MXL flows.
#include <QtTest>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSslCertificate>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUuid>
#include <QNetworkInterface>
#include <QUdpSocket>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef __linux__
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#ifndef _WIN32
#include <unistd.h>
#endif

#include "automation/McpServer.h"
#include "control/AdmOsc.h"
#include "core/Model.h"
#include "media/Capture.h"
#include "media/Decoder.h"
#include "media/Image.h"
#include "media/JpegXs.h"
#include "media/WhipEndpoint.h"
#include "render/Adm.h"
#include "render/FarmServer.h"
#include "render/FarmService.h"
#include "render/FarmWire.h"
#include "render/LivePackage.h"
#include "render/Mxl.h"
#include "render/Nmos.h"
#include "render/OGraf.h"
#include "render/ReferenceOutput.h"
#include "render/RemoteReview.h"
#include "render/St2110.h"
#include "render/St2110Bypass.h"
#include "render/St2110Receive.h"
#include "render/StreamingPackage.h"
#include "render/VideoPacking.h"
#include "render/WebRtcReview.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
}

using namespace montage;
using output::PixelFormat;

namespace {

namespace st = montage::st2110;

// A UDP socket that receives datagrams with the time each arrived: on Linux the kernel's receive timestamp (on the
// loopback interface, the moment the packet was handed to it); elsewhere the moment it was read.
class TimedSocket {
public:
    bool open(int* port) {
#ifdef __linux__
        fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd_ < 0) return false;
        int on = 1, size = 16 << 20;
        ::setsockopt(fd_, SOL_SOCKET, SO_TIMESTAMPNS, &on, sizeof on);
        ::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &size, sizeof size);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        if (::bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) return false;
        socklen_t len = sizeof a;
        ::getsockname(fd_, reinterpret_cast<sockaddr*>(&a), &len);
        *port = ntohs(a.sin_port);
        return true;
#else
        if (!r_.open({"0.0.0.0", 0})) return false;
        *port = r_.port();
        return true;
#endif
    }
    ~TimedSocket() {
#ifdef __linux__
        if (fd_ >= 0) ::close(fd_);
#endif
    }
    static constexpr bool kernelTimes =
#ifdef __linux__
        true;
#else
        false;
#endif
    // The next datagram within `ms`, and when it arrived (ns, steady or the system's real-time clock).
    bool receive(std::vector<uint8_t>& out, int64_t& atNs, int ms) {
#ifdef __linux__
        pollfd p{fd_, POLLIN, 0};
        if (::poll(&p, 1, ms) <= 0) return false;
        out.resize(65536);
        iovec v{out.data(), out.size()};
        alignas(cmsghdr) char control[256];
        msghdr m{};
        m.msg_iov = &v, m.msg_iovlen = 1, m.msg_control = control, m.msg_controllen = sizeof control;
        const ssize_t n = ::recvmsg(fd_, &m, 0);
        if (n < 0) return false;
        out.resize(size_t(n));
        atNs = 0;
        for (cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_TIMESTAMPNS) {
                timespec t;
                std::memcpy(&t, CMSG_DATA(c), sizeof t);
                atNs = int64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
            }
        return atNs != 0;
#else
        if (!r_.receive(out, ms)) return false;
        atNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        return true;
#endif
    }

private:
#ifdef __linux__
    int fd_ = -1;
#else
    st::Receiver r_;
#endif
};

int64_t steadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Linux's count of UDP datagrams its sockets have sent (/proc/net/snmp's Udp OutDatagrams); -1 elsewhere.
int64_t udpDatagramsSent() {
    std::ifstream in("/proc/net/snmp");
    std::string names, values;
    while (std::getline(in, names) && std::getline(in, values)) {
        if (names.rfind("Udp:", 0) != 0) continue;
        std::istringstream n(names), v(values);
        for (std::string a, b; n >> a && v >> b;)
            if (a == "OutDatagrams") return std::atoll(b.c_str());
    }
    return -1;
}

// RTP packet bytes: a version-2 header with `csrcs` contributing sources, an optional header extension of `extWords`
// words and padding of `pad` bytes (the "other makers" variations RFC 3550 allows), then `payload`.
std::vector<uint8_t> rtpBytes(int pt, uint16_t seq, uint32_t ts, bool marker, const std::vector<uint8_t>& payload, int csrcs = 0,
                              int extWords = -1, int pad = 0) {
    std::vector<uint8_t> d;
    d.push_back(uint8_t(0x80 | (pad ? 0x20 : 0) | (extWords >= 0 ? 0x10 : 0) | csrcs));
    d.push_back(uint8_t((marker ? 0x80 : 0) | pt));
    d.push_back(uint8_t(seq >> 8)), d.push_back(uint8_t(seq));
    for (int s = 24; s >= 0; s -= 8) d.push_back(uint8_t(ts >> s));
    for (int s = 24; s >= 0; s -= 8) d.push_back(uint8_t(0x5EED1234u >> s));
    for (int c = 0; c < csrcs; ++c)
        for (int s = 24; s >= 0; s -= 8) d.push_back(uint8_t((0x1000u + uint32_t(c)) >> s));
    if (extWords >= 0) {
        d.insert(d.end(), {0xBE, 0xDE, uint8_t(extWords >> 8), uint8_t(extWords)});
        for (int w = 0; w < extWords * 4; ++w) d.push_back(uint8_t(0x10 + w));
    }
    d.insert(d.end(), payload.begin(), payload.end());
    for (int i = 1; i < pad; ++i) d.push_back(0);
    if (pad) d.push_back(uint8_t(pad));
    return d;
}

void put32(std::vector<uint8_t>& d, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) d.push_back(uint8_t(v >> s));
}

// How many slots before its own the earliest of a narrow sender's packets went, of the frame that began at `start`: 0
// when none did. The slots are the sender's: from 43 lines of 1125 into the frame, one every TRS. A packet held up, the
// first among them, is late and those after it catch up to their slots, never past them: whatever the machine does, only
// a sender that paces its packets too fast sends one early.
double slotsEarly(const std::vector<int64_t>& t, int64_t start, const st::VideoFormat& f) {
    const double trs = st::measurePacing(t, f, true).trsUs * 1000, first = double(f.fps.den) / double(f.fps.num) * 1e9 * 43 / 1125;
    double early = 0;
    for (size_t k = 0; k < t.size(); ++k) early = std::max(early, (first + double(k) * trs - double(t[k] - start)) / trs);
    return early;
}
constexpr double kSlotEarly = 0.1;  // (more than the clock's reading and rounding can make)

#ifdef __linux__
// st2110BypassOnAnInterfaceOfItsOwn's own process: "ok", "skip: why" or what went wrong.
std::string bypassAlone() {
    namespace bp = st::bypass;
    std::string why;
    if (!bp::supported(&why)) return "skip: " + why;
    // (its own network, and its own /sys, which shows it)
    if (::unshare(CLONE_NEWNET | CLONE_NEWNS) != 0 || ::mount("none", "/", "none", MS_REC | MS_PRIVATE, nullptr) != 0 ||
        ::mount("sysfs", "/sys", "sysfs", 0, nullptr) != 0)
        return std::string("skip: no network of its own: ") + std::strerror(errno);
    const int s = ::socket(AF_INET, SOCK_DGRAM, 0);
    auto up = [&](const char* name, bool on) {
        ifreq r{};
        std::strncpy(r.ifr_name, name, IFNAMSIZ - 1);
        if (::ioctl(s, SIOCGIFFLAGS, &r) != 0) return false;
        r.ifr_flags = short(on ? r.ifr_flags | IFF_UP : r.ifr_flags & ~IFF_UP);
        return ::ioctl(s, SIOCSIFFLAGS, &r) == 0;
    };
    // How many packets have gone out on the loopback interface.
    auto gone = [] {
        std::ifstream f("/proc/self/net/dev");
        for (std::string line; std::getline(f, line);)
            if (const size_t at = line.find("lo:"); at != std::string::npos) {
                std::istringstream in(line.substr(at + 3));
                long long v = -1;
                for (int k = 0; k < 10; ++k) in >> v;  // (the tenth number: packets sent)
                return v;
            }
        return -1LL;
    };
    if (!up("lo", true)) return std::string("skip: no loopback interface: ") + std::strerror(errno);
    {
        bp::Queue q;
        if (!q.open("127.0.0.1", {}, &why)) return "skip: " + why;
        const int route = q.addRoute("203.0.113.7", 5000, "127.0.0.1", 5004, 1, 34, {}, &why);
        if (route < 0) return why;
        const uint8_t payload[64] = {};
        const long long before = gone();
        for (int k = 0; k < 3; ++k)
            if (q.send(route, payload, sizeof payload) != bp::Queue::Result::Sent) return "a packet did not go with the interface up";
        if (gone() != before + 3) return "3 packets sent, " + std::to_string(gone() - before) + " gone";
        if (!up("lo", false)) return "the interface could not be put down";
        for (int k = 0; k < 10; ++k)
            if (q.send(route, payload, sizeof payload) != bp::Queue::Result::Failed) return "a packet was said to go with the interface down";
        if (!up("lo", true)) return "the interface could not be put up again";
        if (q.send(route, payload, sizeof payload) != bp::Queue::Result::Sent) return "a packet did not go with the interface up again";
        if (gone() != before + 4) return "4 packets sent and 10 failed, " + std::to_string(gone() - before) + " gone";
        // (and the queue is whole: as many as its ring holds, several times over)
        for (int k = 0; k < 5000; ++k)
            if (q.send(route, payload, sizeof payload) != bp::Queue::Result::Sent) return "packet " + std::to_string(k) + " did not go";
        if (gone() != before + 5004 || q.sent() != 5004) return "5004 packets sent, " + std::to_string(gone() - before) + " gone";
        // Put down in the middle of sending, many times: each time the first packet after it is up again goes, and the
        // packet memory's frames all come back, each once.
        std::string trouble;
        for (int round = 0; round < 40 && trouble.empty(); ++round) {
            std::atomic<bool> started{false};
            bp::Queue::Result last = bp::Queue::Result::Sent;
            std::thread sending([&] {
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (last != bp::Queue::Result::Failed && std::chrono::steady_clock::now() < until) last = q.send(route, payload, sizeof payload), started = true;
            });
            while (!started) std::this_thread::yield();
            std::this_thread::sleep_for(std::chrono::microseconds(100 + 37 * round));
            const bool down = up("lo", false);
            sending.join();
            const long long then = gone();
            if (!down || !up("lo", true)) trouble = "the interface could not be put down and up again";
            else if (last != bp::Queue::Result::Failed) trouble = "a packet was said to go with the interface down";
            else if (q.send(route, payload, sizeof payload) != bp::Queue::Result::Sent) trouble = "the first packet with the interface up again did not go";
            else if (gone() != then + 1) trouble = "the first packet with the interface up again was said to go, and " + std::to_string(gone() - then) + " went";
            std::vector<uint64_t> frames;
            for (int k = 0; k < 500 && (frames = q.freeFrames()).size() < 2048; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            std::sort(frames.begin(), frames.end());
            if (trouble.empty() && (frames.size() != 2048 || std::adjacent_find(frames.begin(), frames.end()) != frames.end()))
                trouble = "of 2048 frames " + std::to_string(frames.size()) + " came back, " +
                          std::to_string(std::unique(frames.begin(), frames.end()) - frames.begin()) + " of them different";
        }
        if (!trouble.empty()) return trouble;
    }
    // An interface whose other end is this test: it answers who has an address, and sees what is sent.
    const int tap = ::open("/dev/net/tun", O_RDWR | O_CLOEXEC);
    ifreq r{};
    r.ifr_flags = IFF_TAP | IFF_NO_PI;
    std::strncpy(r.ifr_name, "wire0", IFNAMSIZ - 1);
    if (tap < 0 || ::ioctl(tap, TUNSETIFF, &r) != 0) return std::string("skip: no interface of its own: ") + std::strerror(errno);
    auto address = [&](unsigned long what, const char* text) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        ::inet_pton(AF_INET, text, &a.sin_addr);
        std::memcpy(&r.ifr_addr, &a, sizeof a);
        return ::ioctl(s, what, &r) == 0;
    };
    if (!address(SIOCSIFADDR, "10.77.0.1") || !address(SIOCSIFNETMASK, "255.255.255.0") || !up("wire0", true)) return "the interface could not be set up";
    std::atomic<bool> stop{false};
    std::vector<std::pair<int, int>> datagrams;  // (each one's destination port and payload size)
    std::thread wire([&] {
        uint8_t f[2048];
        pollfd p{tap, POLLIN, 0};
        while (!stop) {
            if (::poll(&p, 1, 20) <= 0) continue;
            const ssize_t n = ::read(tap, f, sizeof f);
            if (n >= 42 && f[12] == 0x08 && f[13] == 0x06 && f[21] == 1) {
                // (who has 10.77.0.9: told)
                uint8_t a[42];
                const uint8_t mac[6] = {0x02, 0, 0, 0, 0, 0x09};
                std::memcpy(a, f + 6, 6), std::memcpy(a + 6, mac, 6), std::memcpy(a + 12, f + 12, 8);
                a[20] = 0, a[21] = 2;
                std::memcpy(a + 22, mac, 6), std::memcpy(a + 28, f + 38, 4), std::memcpy(a + 32, f + 22, 10);
                (void)!::write(tap, a, sizeof a);
            } else if (n >= 42 && f[12] == 0x08 && f[13] == 0x00 && f[14] == 0x45 && f[23] == 17) {
                datagrams.emplace_back(f[36] << 8 | f[37], (f[38] << 8 | f[39]) - 8);
            }
        }
    });
    std::string result = "ok";
    {
        st::SenderOptions o;
        o.video = {"10.77.0.9", 5004};
        o.sendAudio = o.sendAnc = false;
        o.kernelBypass = true;
        o.interfaceAddress = "10.77.0.1";
        st::VideoFormat format;
        format.width = 320, format.height = 180, format.fps = {25, 1};
        st::Sender snd;
        if (!snd.open(o, format, st::AudioFormat{}, &why)) result = why;
        else if (!snd.kernelBypassing()) result = "not bypassing: " + snd.kernelBypassNote();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    stop = true;
    wire.join();
    if (result != "ok") return result;
    if (datagrams.empty()) return "nothing asked for the next hop";
    for (const auto& [port, size] : datagrams)
        if (port == 5004) return "a datagram of " + std::to_string(size) + " bytes went to the stream's port";
    return "ok";
}
#endif

}  // namespace

class TestLive : public QObject {
    Q_OBJECT

private slots:
    // ST 2110-21's timing models, measured: packets one every TRS fit the narrow type's; the same packets in bursts of
    // five fit only the wide type's; one held up long enough fills a narrow receiver's buffer past its limit.
    void st2110PacingMeasure() {
        st::VideoFormat f;
        f.width = 1920, f.height = 1080, f.fps = {50, 1};
        QCOMPARE(st::activeShare(f), 1080.0 / 1125);
        f.height = 720;
        QCOMPARE(st::activeShare(f), 720.0 / 750);
        f.height = 1080;
        const int n = 4000;
        const double trs = 0.02 * 1080 / 1125 / n * 1e9;
        std::vector<int64_t> even(n), bursts(n), held(n);
        for (int i = 0; i < n; ++i) {
            even[size_t(i)] = 1000000 + int64_t(i * trs);
            bursts[size_t(i)] = 1000000 + int64_t((i / 5) * 5 * trs);
            held[size_t(i)] = 1000000 + int64_t(i * trs) + (i >= 100 ? 200000 : 0);  // (0.2 ms late from the 100th)
        }
        const st::PacingMeasure e = st::measurePacing(even, f, true);
        QVERIFY2(e.fits() && e.cinstMax <= 2 && e.vrxMax <= 2, qPrintable(QString("%1 %2").arg(e.cinstMax).arg(e.vrxMax)));
        QCOMPARE(e.cmax, 4);
        QCOMPARE(e.vrxFull, 8);
        QVERIFY(std::abs(e.trsUs - trs / 1000) < 1e-6 && std::abs(e.meanGapUs - trs / 1000) < 0.01);
        const st::PacingMeasure b = st::measurePacing(bursts, f, true), bw = st::measurePacing(bursts, f, false);
        QVERIFY2(!b.fits() && b.cinstMax >= 5, qPrintable(QString::number(b.cinstMax)));
        QVERIFY2(bw.fits() && bw.cmax == 16 && bw.vrxFull == 720, qPrintable(QString("%1 %2").arg(bw.cinstMax).arg(bw.vrxMax)));
        const st::PacingMeasure h = st::measurePacing(held, f, true);
        QVERIFY2(!h.fits() && h.vrxMax > 8 && h.cinstMax <= 4, qPrintable(QString("%1 %2").arg(h.cinstMax).arg(h.vrxMax)));
        // (a large raster's limits grow with its packets: 4K at 50p in 1,200-byte packets)
        std::vector<int64_t> many(17000);
        for (size_t i = 0; i < many.size(); ++i) many[i] = int64_t(double(i) * 0.02 * 1080 / 1125 / 17000 * 1e9);
        f.width = 3840, f.height = 2160;
        const st::PacingMeasure m = st::measurePacing(many, f, true);
        QVERIFY(m.fits() && m.cmax == std::max(4, int(17000 / (43200 * (1080.0 / 1125) * 0.02))) && m.vrxFull == int(17000 / (27000 * 0.02)));
        QVERIFY(!st::measurePacing({}, f, true).fits());
        // The SDP says which type a stream is, and a receiver reads it back; so does NMOS's sender.
        f.width = 1280, f.height = 720, f.narrow = true;
        st::SdpOptions so;
        const std::string sdp = st::videoSdp(f, {"239.1.1.1", 5004}, 96, so);
        QVERIFY2(sdp.find("TP=2110TPN") != std::string::npos, sdp.c_str());
        auto back = st::parseSdp(sdp);
        QVERIFY(back.size() == 1 && back[0].video.narrow);
        f.narrow = false;
        back = st::parseSdp(st::videoSdp(f, {"239.1.1.1", 5004}, 96, so));
        QVERIFY(back.size() == 1 && !back[0].video.narrow);
    }

    // ADM-OSC as object-based audio tools send it: polar and cartesian positions, whole or in part, gain and mute,
    // read into what moves a track's panner; parameters Montage has no use for pass, malformed messages are refused.
    void admOscMessages() {
        namespace adm = montage::admosc;
        adm::Change c;
        std::string why;
        auto near = [](double a, double b) { return std::abs(a - b) < 1e-6; };
        // Polar: azimuth round to the left, so 90 degrees is hard left; elevation 30 and above overhead.
        QVERIFY(adm::parse({"/adm/obj/2/aed", {osc::float32(90), osc::float32(15), osc::float32(0.5f)}}, c, &why));
        QVERIFY(c.object == 2 && c.azimuth && *c.azimuth == 90 && *c.elevation == 15 && *c.distance == 0.5 && !c.x);
        SurroundPan start;
        start.object = true, start.width = 0.3, start.lfeDb = -12;
        SurroundPan p = adm::apply(c, start);
        QVERIFY2(near(p.x, -0.5) && near(p.y, 0) && near(p.z, 0.5), qPrintable(QString("%1 %2 %3").arg(p.x).arg(p.y).arg(p.z)));
        QVERIFY(p.object && p.width == 0.3 && p.lfeDb == -12);  // (the rest of the panner kept)
        // In part: the azimuth alone keeps the distance and height.
        QVERIFY(adm::parse({"/adm/obj/2/azim", {osc::int32(-90)}}, c));
        p = adm::apply(c, p);
        QVERIFY(near(p.x, 0.5) && near(p.y, 0) && near(p.z, 0.5));
        QVERIFY(adm::parse({"/adm/obj/2/dist", {osc::float32(1)}}, c) && adm::parse({"/adm/obj/2/dist", {osc::float32(1)}}, c));
        p = adm::apply(c, p);
        QVERIFY(near(p.x, 1) && near(p.y, 0));
        QVERIFY(adm::parse({"/adm/obj/2/elev", {osc::float32(90)}}, c));
        QVERIFY(near(adm::apply(c, p).z, 1));
        // Cartesian: placed as an ADM file's object at that point is, the inverse of how the panner writes them, so
        // writing it back out gives the point again.
        for (const std::array<double, 3> at : {std::array<double, 3>{0, 1, 0}, {-1, 1, 0}, {1, -1, 1}, {0.4, 0.7, 0.25}, {-0.3, -0.2, 0.6}}) {
            QVERIFY(adm::parse({"/adm/obj/1/xyz", {osc::float32(float(at[0])), osc::float32(float(at[1])), osc::float32(float(at[2]))}}, c));
            const SurroundPan q = adm::apply(c, start);
            const AdmPoint back = admPanPoint(q);
            QVERIFY2(std::abs(back.x - float(at[0])) < 1e-4 && std::abs(back.y - float(at[1])) < 1e-4 && std::abs(back.z - float(at[2])) < 1e-4,
                     qPrintable(QString("%1 %2 %3 -> %4 %5 %6").arg(at[0]).arg(at[1]).arg(at[2]).arg(back.x).arg(back.y).arg(back.z)));
            // (and ADM-OSC's own report of where it is says the same)
            const auto out = adm::positionMessages(1, q);
            QVERIFY(out.size() == 2 && out[0].address == "/adm/obj/1/xyz" && std::abs(out[0].args.at(0).f - at[0]) < 1e-4 && out[1].address == "/adm/obj/1/aed");
            adm::Change again;
            QVERIFY(adm::parse(out[1], again));
            const SurroundPan r = adm::apply(again, start);
            QVERIFY(std::abs(r.x - q.x) < 1e-4 && std::abs(r.y - q.y) < 1e-4 && std::abs(r.z - q.z) < 1e-4);
        }
        // X alone keeps Y and Z; Z below the ear is at the ear (a panner's height is 0 to 1).
        QVERIFY(adm::parse({"/adm/obj/1/xyz", {osc::float32(0), osc::float32(1), osc::float32(0.5f)}}, c));
        p = adm::apply(c, start);
        QVERIFY(adm::parse({"/adm/obj/1/x", {osc::float32(-1)}}, c));
        p = adm::apply(c, p);
        AdmPoint at = admPanPoint(p);
        QVERIFY(std::abs(at.x + 1) < 1e-4 && std::abs(at.y - 1) < 1e-4 && std::abs(at.z - 0.5) < 1e-4);
        QVERIFY(adm::parse({"/adm/obj/1/z", {osc::float32(-1)}}, c));
        QVERIFY(adm::apply(c, p).z == 0);
        // Gain (linear) as decibels, mute.
        QVERIFY(adm::parse({"/adm/obj/3/gain", {osc::float32(0.5f)}}, c) && c.gainDb && std::abs(*c.gainDb + 6.0206) < 1e-3 && !c.positions());
        QVERIFY(adm::parse({"/adm/obj/3/gain", {osc::float32(0)}}, c) && *c.gainDb == -100);
        QVERIFY(adm::parse({"/adm/obj/3/mute", {osc::int32(1)}}, c) && c.mute && *c.mute);
        // Not used: no change. Malformed: refused, saying why.
        QVERIFY(adm::parse({"/adm/obj/3/name", {osc::string("Voice")}}, c) && c.object == 3 && !c.positions() && !c.gainDb && !c.mute);
        QVERIFY(!adm::parse({"/adm/obj/0/x", {osc::float32(0)}}, c, &why) && why.find("from 1") != std::string::npos);
        QVERIFY(!adm::parse({"/adm/obj/x/x", {osc::float32(0)}}, c, &why));
        QVERIFY(!adm::parse({"/adm/obj/1/xyz", {osc::float32(0), osc::float32(1)}}, c, &why) && why.find("3 numbers") != std::string::npos);
        QVERIFY(!adm::parse({"/adm/obj/1/azim", {osc::string("left")}}, c, &why));
        QVERIFY(!adm::parse({"/adm/obj/1", {}}, c, &why));
        QVERIFY(adm::isAdmAddress("/adm/obj/1/x") && !adm::isAdmAddress("/montage/play"));
    }

    // The rule the narrow sender's test holds its packets to: a frame paced too fast has packets before their slots, and
    // one the machine held up, however late it began and however long it takes to catch up, has none.
    void st2110EarlyPacketsAreTheSendersOwn() {
        st::VideoFormat format;
        format.width = 640, format.height = 360, format.fps = {50, 1};
        const size_t n = 480;
        const int64_t frame = 20000000, start = 1766640000000000000 / frame * frame, first = start + frame * 43 / 1125;
        const double trs = st::measurePacing(std::vector<int64_t>(n, 0), format, true).trsUs * 1000, drain = double(frame) / double(n) / 1.1;
        QVERIFY(trs > 30000 && trs < drain * 1.1);
        // Packets a slot apart by `pace`, the first `held` late, and those behind their slots caught up as the sender
        // does: no faster than a bucket of 4 drained every TFRAME / NPACKETS / 1.1 allows.
        auto sent = [&](double pace, double held) {
            std::vector<int64_t> t;
            double level = 0, last = 0;
            for (size_t k = 0; k < n; ++k) {
                double at = std::max(double(k) * trs * pace, k ? last : held);
                if (k > 0 && level - (at - last) / drain > 2) at = last + (level - 2) * drain;
                level = (k ? std::max(0.0, level - (at - last) / drain) : 0.0) + 1;
                last = at;
                t.push_back(first + int64_t(at));
            }
            return t;
        };
        QVERIFY(slotsEarly(sent(1, 0), start, format) < kSlotEarly);
        for (const double held : {1e6, 1.5e6, 5e6}) {
            const std::vector<int64_t> t = sent(1, held);
            // (ahead of the slots its own first packet would give it, as a frame paced too fast is)
            QVERIFY(slotsEarly(t, start + (t[0] - first), format) > 2);
            QVERIFY2(slotsEarly(t, start, format) < kSlotEarly, qPrintable(QString::number(held)));
        }
        QVERIFY(slotsEarly(sent(0.95, 0), start, format) > 20);
        QVERIFY(slotsEarly(sent(0.98, 0), start, format) > 5);
    }

    // A narrow sender over the loopback interface: each frame's packets one every TRS, so the frames measured where
    // they were sent (and, on Linux, where the kernel received them) fit the narrow type's models (every frame's
    // network model, and both models in every frame the machine did not hold up), as a wide sender's bursts do not;
    // the pictures arrive exact. Then the same through kernel bypass (AF_XDP), where the system allows
    // it (CAP_NET_RAW): the packets go round the system's UDP layer and keep the narrow timing; where it does not, the
    // sender says why and sends through its sockets as before.
    void st2110NarrowAndKernelBypass() {
        const int w = 640, h = 360, frames = 40;
        std::mt19937 rng(2121);
        video::Ycbcr422 y(w, h);
        std::uniform_int_distribution<int> code(4, 1019);
        for (auto* plane : {&y.y, &y.cb, &y.cr})
            for (auto& v : *plane) v = uint16_t(code(rng) << 6);
        std::vector<uint8_t> pic(frameBytes(PixelFormat::V210, w, h));
        video::packV210(y, pic.data(), rowBytes(PixelFormat::V210, w));
        const int perFrame = st::videoPacketCount(w, h, 10, false, 1200);
        st::VideoFormat format;
        format.width = w, format.height = h, format.fps = {50, 1};

        struct Run {
            // Frames measured where they were sent and where they arrived: all of them, those the machine did not hold
            // up (steady: no packet, the first among them, more than two slots behind its own), those of them that fit
            // the narrow models, and those whose bucket stayed within CMAX.
            int sentFrames = 0, sentSteady = 0, sentFit = 0, sentWithin = 0, recvFrames = 0, recvSteady = 0, recvFit = 0, recvWithin = 0;
            int sentEarly = 0;  // (frames a packet of which went before its slot, by the sender's own clock)
            int exact = 0, received = 0;
            double sentCinst = 0;  // (the mean over frames of the most in the network model's bucket)
            int64_t slips = 0, udpSent = -1;
            bool bypassing = false;
            std::string note, sdp;
        };
        // `dest` the address sent to; `bypass` asks for kernel bypass from the loopback interface with `source`;
        // `heldFrame` a frame whose first packet is held up by a millisecond (-1 none), as a busy machine can.
        auto run = [&](bool narrow, const std::string& dest, bool bypass, const std::string& source, int heldFrame = -1) {
            Run r;
            TimedSocket in;
            int port = 0;
            if (!in.open(&port)) return r;
            st::SenderOptions o;
            o.video = {dest, port};
            o.sendAudio = o.sendAnc = false;
            o.ttl = 1;
            o.narrow = narrow;
            o.kernelBypass = bypass;
            if (bypass) o.interfaceAddress = "127.0.0.1", o.bypassSource = source;
            std::vector<int64_t> sentAt;
            sentAt.reserve(size_t(perFrame) * frames);
            std::vector<int64_t> sentPtp, began;  // (the same by the sender's clock, and when each frame's time began)
            sentPtp.reserve(sentAt.capacity());
            o.drop = [&](int stream, int, uint64_t) {
                if (stream == 0) {
                    if (heldFrame >= 0 && sentAt.size() == size_t(perFrame) * size_t(heldFrame)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    sentAt.push_back(steadyNs());
                    sentPtp.push_back(st::ptpNowNs());
                }
                return false;
            };
            std::atomic<bool> stop{false};
            std::map<uint32_t, std::vector<int64_t>> arrivals;
            std::vector<std::vector<uint8_t>> pictures;
            std::thread rx([&] {
                st::VideoAssembler as(w, h, PixelFormat::V210, false);
                std::vector<uint8_t> d;
                st::RtpPacket p;
                int64_t at = 0;
                while (!stop)
                    if (in.receive(d, at, 50) && st::parseRtp(d.data(), d.size(), p)) {
                        arrivals[p.timestamp].push_back(at);
                        if (as.add(p) && as.lostInFrame() == 0) pictures.push_back(as.frame());
                    }
            });
            st::Sender snd;
            std::string why;
            if (snd.open(o, format, st::AudioFormat{}, &why)) {
                r.bypassing = snd.kernelBypassing();
                r.note = snd.kernelBypassNote();
                r.sdp = snd.sdpVideo();
                const int64_t before = udpDatagramsSent();
                for (int k = 0; k < frames; ++k) {
                    if (!snd.send(pic.data(), rowBytes(PixelFormat::V210, w), PixelFormat::V210, nullptr, 0, nullptr, {})) break;
                    began.push_back(snd.lastFrameNumber() * (1000000000 / format.fps.num));  // (50 a second: a whole number of ns)
                }
                const int64_t after = udpDatagramsSent();
                if (before >= 0 && after >= 0) r.udpSent = after - before;
                r.slips = snd.pacingSlips();
                snd.close();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            stop = true;
            rx.join();
            // Each frame measured where it was sent (the drop hook runs as each packet goes) and where it arrived.
            auto measure = [&](const std::vector<int64_t>& t, int& all, int& steady, int& fit, int& within) {
                const st::PacingMeasure m = st::measurePacing(t, format, true);
                ++all;
                within += m.cinstMax <= m.cmax;
                // (Its slots are where its earliest packet, for its number, puts them: no packet goes before its slot. Not
                // where its first one does, which can be the one held up: the packets after it catch up to their slots,
                // so more than two slots early by the first, and the models, which count from the first to arrive, call
                // them too many at once, though the frame's own slots, a receiver's clock, never see one too many.)
                double early = 0, late = 0;
                for (size_t k = 0; k < t.size(); ++k) {
                    const double by = double(t[k] - t[0]) / 1000 - double(k) * m.trsUs;
                    early = std::min(early, by), late = std::max(late, by);
                }
                if (late - early > 2 * m.trsUs) return m;
                ++steady;
                fit += m.fits();
                return m;
            };
            for (size_t f = 0; f + 1 <= sentAt.size() / size_t(perFrame); ++f) {
                const std::vector<int64_t> t(sentAt.begin() + ptrdiff_t(f * size_t(perFrame)), sentAt.begin() + ptrdiff_t((f + 1) * size_t(perFrame)));
                r.sentCinst += measure(t, r.sentFrames, r.sentSteady, r.sentFit, r.sentWithin).cinstMax;
                if (f < began.size())
                    r.sentEarly += slotsEarly({sentPtp.begin() + ptrdiff_t(f * size_t(perFrame)), sentPtp.begin() + ptrdiff_t((f + 1) * size_t(perFrame))},
                                              began[f], format) > kSlotEarly;
            }
            if (r.sentFrames) r.sentCinst /= r.sentFrames;
            for (const auto& [ts, t] : arrivals)
                if (int(t.size()) == perFrame) measure(t, r.recvFrames, r.recvSteady, r.recvFit, r.recvWithin);
            r.received = int(pictures.size());
            r.exact = int(std::count(pictures.begin(), pictures.end(), pic));
            return r;
        };
        auto summary = [](const Run& r) {
            return QString("sent: %1 frames, %2 steady (%3 of them fit), %4 within CMAX, %9 ahead of their slots; received: %5 frames, %6 steady (%7 fit), %8 within CMAX; ")
                       .arg(r.sentFrames).arg(r.sentSteady).arg(r.sentFit).arg(r.sentWithin).arg(r.recvFrames).arg(r.recvSteady).arg(r.recvFit).arg(r.recvWithin).arg(r.sentEarly) +
                   QString("%1 pictures (%2 exact), %3 packets late, bucket %4, note '%5'")
                       .arg(r.received).arg(r.exact).arg(r.slips).arg(r.sentCinst).arg(QString::fromStdString(r.note));
        };
        // Narrow timing: every frame's bucket within CMAX (a packet held up by the machine, another process or a
        // virtual machine's host, is caught up no faster than that allows), and every frame the machine did not hold
        // up fitting both narrow models; at least one such frame (a machine that holds up every frame cannot show it). And, where
        // they were sent, no packet before its slot, in any frame: one paced too fast is not taken for one held up.
        auto keepsNarrow = [](int all, int steady, int fit, int within) { return all > 0 && within == all && steady > 0 && fit == steady; };

        // (Sent again, up to eight times, while the machine held up every frame, as it was sent or as it arrived: there
        // was nothing to see the timing on. A frame out of its bounds is never sent again.)
        auto runNarrow = [&](const std::string& dest, bool bypass, const std::string& source) {
            Run r = run(true, dest, bypass, source);
            auto unseen = [](int all, int steady, int within) { return all > 0 && steady == 0 && within == all; };
            for (int again = 0; again < 7 && r.sentEarly == 0 && (unseen(r.sentFrames, r.sentSteady, r.sentWithin) ||
                                              (TimedSocket::kernelTimes && r.sentFit == r.sentSteady && unseen(r.recvFrames, r.recvSteady, r.recvWithin)));
                 ++again) {
                qInfo("every frame held up by the machine: sent again");
                r = run(true, dest, bypass, source);
            }
            return r;
        };

        const Run narrow = runNarrow("127.0.0.1", false, {});
        QVERIFY2(narrow.sentEarly == 0, qPrintable(summary(narrow)));
        QVERIFY2(narrow.sdp.find("TP=2110TPN") != std::string::npos, narrow.sdp.c_str());
        QVERIFY2(narrow.sentFrames == frames && keepsNarrow(narrow.sentFrames, narrow.sentSteady, narrow.sentFit, narrow.sentWithin), qPrintable(summary(narrow)));
        if (TimedSocket::kernelTimes)
            QVERIFY2(narrow.recvFrames >= frames - 2 && keepsNarrow(narrow.recvFrames, narrow.recvSteady, narrow.recvFit, narrow.recvWithin), qPrintable(summary(narrow)));
        QVERIFY2(narrow.received >= frames - 2 && narrow.exact == narrow.received, qPrintable(summary(narrow)));
        // A frame whose first packet the machine held up is one it held up, as any other's is: the packets after it catch
        // up to their slots within CMAX, and nothing is lost.
        const Run held = run(true, "127.0.0.1", false, {}, 20);
        QVERIFY2(held.sentEarly == 0, qPrintable(summary(held)));
        QVERIFY2(held.sentWithin == held.sentFrames && held.sentFit == held.sentSteady && held.sentSteady < held.sentFrames, qPrintable(summary(held)));
        QVERIFY2(held.received >= frames - 2 && held.exact == held.received, qPrintable(summary(held)));
        // The wide sender's bursts: more packets at once than a narrow receiver allows.
        const Run wide = run(false, "127.0.0.1", false, {});
        QVERIFY2(wide.sdp.find("TP=2110TPW") != std::string::npos, wide.sdp.c_str());
        QVERIFY2(wide.sentCinst > narrow.sentCinst + 1 && wide.sentWithin * 2 < wide.sentFrames,
                 qPrintable(summary(wide) + " / narrow: " + summary(narrow)));
        QVERIFY2(wide.received >= frames - 2 && wide.exact == wide.received, qPrintable(summary(wide)));

        // Kernel bypass, sent on the loopback interface to this computer's own (non-loopback) address from an address
        // that is not its own (a packet put straight on the loopback interface is taken as arriving from outside: one
        // from and to the loopback addresses would be dropped as from nowhere).
        std::string dest;
        for (const QHostAddress& a : QNetworkInterface::allAddresses())
            if (a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLoopback() && !a.isLinkLocal()) {
                dest = a.toString().toStdString();
                break;
            }
        std::string why;
        const bool allowed = st::bypass::supported(&why);
        if (dest.empty() || !allowed) {
            // Where kernel bypass is not to be had, or there is no address but the loopback's (asked for on an
            // interface there is none of): the sender says why and sends through its sockets, here to the loopback
            // address (Windows sends nothing from a socket on the loopback interface to another of its addresses).
            const Run fallback = runNarrow("127.0.0.1", true, dest.empty() ? "192.0.2.254" : "203.0.113.7");
            QVERIFY2(!fallback.bypassing && !fallback.note.empty() && fallback.sentEarly == 0, qPrintable(summary(fallback)));
            QVERIFY2(fallback.received >= frames - 2 && fallback.exact == fallback.received, qPrintable(summary(fallback)));
            if (!allowed) {
                QVERIFY2(fallback.note == why, qPrintable(summary(fallback)));
                QVERIFY2(keepsNarrow(fallback.sentFrames, fallback.sentSteady, fallback.sentFit, fallback.sentWithin), qPrintable(summary(fallback)));
            }
            return;
        }
        const Run bypass = runNarrow(dest, true, "203.0.113.7");
        QVERIFY2(bypass.bypassing, bypass.note.c_str());
        QVERIFY2(bypass.sentEarly == 0, qPrintable(summary(bypass)));
        QVERIFY2(bypass.note.empty(), bypass.note.c_str());
        // (the SDP's source filter names the address written into the packets)
        QVERIFY2(bypass.sdp.find("203.0.113.7") != std::string::npos, bypass.sdp.c_str());
        QVERIFY2(bypass.received >= frames - 2 && bypass.exact == bypass.received,
                 qPrintable(summary(bypass) + " (a packet from 203.0.113.7 on the loopback interface: is rp_filter strict?)"));
        QVERIFY2(keepsNarrow(bypass.sentFrames, bypass.sentSteady, bypass.sentFit, bypass.sentWithin), qPrintable(summary(bypass)));
        if (TimedSocket::kernelTimes) QVERIFY2(keepsNarrow(bypass.recvFrames, bypass.recvSteady, bypass.recvFit, bypass.recvWithin), qPrintable(summary(bypass)));
        // (the packets did not go through the system's UDP layer: the few it counted are the routes' priming and
        // other programs')
        if (bypass.udpSent >= 0) QVERIFY2(bypass.udpSent < int64_t(perFrame) * frames / 2, qPrintable(QString::number(bypass.udpSent)));
    }

    // On a system out of threads, or of the memory to start one, a sender makes its packets on the thread that sends
    // them. Out of memory for the packets themselves, there or on the thread that makes them, the rest of the frame is
    // lost and counted, and the next goes: nothing is thrown out of the send, which nothing in the program would catch.
    void st2110MakesPacketsWithNoThreadToBeHad_data() {
        QTest::addColumn<int>("refused");  // (0: a thread to be had, 1: none, 2: no memory for one)
        QTest::newRow("a thread") << 0;
        QTest::newRow("no thread") << 1;
        QTest::newRow("no memory for a thread") << 2;
    }
    void st2110MakesPacketsWithNoThreadToBeHad() {
        QFETCH(int, refused);
        for (const bool interlaced : {false, true}) {
            const int w = 320, h = 180, fields = interlaced ? 2 : 1;
            std::vector<uint8_t> pic(frameBytes(PixelFormat::V210, w, h));
            st::VideoFormat format;
            format.width = w, format.height = h, format.fps = {25, 1}, format.interlaced = interlaced;
            std::atomic<int> made{0}, elsewhere{0};
            std::atomic<bool> fail{false};
            const std::thread::id here = std::this_thread::get_id();
            st::SenderOptions o;
            o.video = {"127.0.0.1", 9};
            o.sendAudio = o.sendAnc = false;
            o.ttl = 1;
            if (refused)
                o.makerStarting = [&] {
                    if (refused == 2) throw std::bad_alloc();
                    throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
                };
            o.making = [&] {
                if (std::this_thread::get_id() != here) ++elsewhere;
                if (++made > 5 && fail) throw std::bad_alloc();
            };
            st::Sender snd;
            std::string why;
            QVERIFY2(snd.open(o, format, st::AudioFormat{}, &why), why.c_str());
            auto send = [&] {
                made = 0;
                return snd.send(pic.data(), rowBytes(PixelFormat::V210, w), PixelFormat::V210, nullptr, 0, nullptr, {});
            };
            QVERIFY(send());
            const int packets = made;
            QVERIFY(packets > 20);
            if (!interlaced) QCOMPARE(packets, int(st::videoPacketCount(w, h, 10, false, 1200)));
            fail = true;
            const int64_t skipped = snd.slotsSkipped();
            bool sent = false, thrown = false;
            try {
                sent = send();
            } catch (const std::bad_alloc&) {
                thrown = true;
            }
            QVERIFY(!thrown);
            QVERIFY(sent);
            QCOMPARE(made.load(), 5 + fields);  // (the sixth fails, and the second field's first)
            QVERIFY(snd.slotsSkipped() >= skipped + 1);
            fail = false;
            QVERIFY(send());
            QCOMPARE(made.load(), packets);
            QCOMPARE(snd.framesSent(), int64_t(3));
            QCOMPARE(elsewhere > 0, refused == 0);
            snd.close();
        }
    }

    // An output with no memory for a frame stops and says so; the program goes on.
    void outputOutOfMemoryStops() {
        using namespace output;
        struct Short : VirtualBackend {
            std::atomic<int> sends{0};
            bool send(const VideoFrame& f, const Audio& a) override {
                if (++sends > 3) throw std::bad_alloc();
                return VirtualBackend::send(f, a);
            }
        };
        auto dev = std::make_shared<Short>();
        Device d = dev->devices()[0];
        d.modes = {Mode{"tiny", 64, 36, {25, 1}, false, 0}};
        Sequence s;
        s.width = 64, s.height = 36, s.fps = {25, 1};
        Scheduler sched(dev);
        std::string why;
        QVERIFY2(sched.start(d, d.modes[0], s, Config{}, &why), why.c_str());
        QTRY_VERIFY_WITH_TIMEOUT(!sched.running(), 30000);
        QCOMPARE(sched.stats().error, std::string("Out of memory"));
        QCOMPARE(dev->sends.load(), 4);
        sched.stop();
        // (and starts again once there is some)
        dev->sends = -1000;
        QVERIFY2(sched.start(d, d.modes[0], s, Config{}, &why), why.c_str());
        QTRY_VERIFY_WITH_TIMEOUT(sched.stats().sent >= 5, 30000);
        QVERIFY(sched.running() && sched.stats().error.empty());
        sched.stop();
    }

    // A sender's packets are made on one thread for all its frames, not on a new one for each.
    void st2110MakesEveryFrameOnOneThread() {
        const int w = 320, h = 180, frames = 12;
        std::vector<uint8_t> pic(frameBytes(PixelFormat::V210, w, h));
        st::VideoFormat format;
        format.width = w, format.height = h, format.fps = {50, 1};
        static std::atomic<int> threads;
        threads = 0;
        struct Counted {
            Counted() { ++threads; }
        };
        std::atomic<int> made{0};
        st::SenderOptions o;
        o.video = {"127.0.0.1", 9};
        o.sendAudio = o.sendAnc = false;
        o.ttl = 1;
        o.making = [&] {
            thread_local Counted here;
            (void)here;
            ++made;
        };
        st::Sender snd;
        std::string why;
        QVERIFY2(snd.open(o, format, st::AudioFormat{}, &why), why.c_str());
        for (int k = 0; k < frames; ++k) QVERIFY(snd.send(pic.data(), rowBytes(PixelFormat::V210, w), PixelFormat::V210, nullptr, 0, nullptr, {}));
        QCOMPARE(made.load(), frames * st::videoPacketCount(w, h, 10, false, 1200));
        QCOMPARE(threads.load(), 1);
        // Stopped before a frame's time comes, and closed: nothing is waited for or left behind.
        std::atomic<bool> stop{true};
        QVERIFY(!snd.send(pic.data(), rowBytes(PixelFormat::V210, w), PixelFormat::V210, nullptr, 0, nullptr, {}, &stop));
        snd.close();
        QVERIFY(!snd.isOpen());
    }

#ifdef __linux__
    // What a send the system refused leaves in the transmit ring is taken back; what the system had read and dropped
    // before it refused is not, though some kernels leave the ring's index where it was: its frame has come back.
    void st2110BypassTakesBackOnlyWhatIsStillQueued() {
        using st::bypass::stillQueued;
        const std::vector<uint64_t> free{0, 4096, 8192};
        QVERIFY(stillQueued(10, 9, free, 2048));                    // (not read)
        QVERIFY(stillQueued(0, 0xffffffff, free, 2048));            // (nor across the index's end)
        QVERIFY(!stillQueued(10, 10, free, 2048));                  // (read, and still in flight)
        QVERIFY(!stillQueued(10, 9, free, 4096));                   // (read and dropped, the index not moved on)
        QVERIFY(!stillQueued(10, 10, free, 4096));
        QVERIFY(stillQueued(10, 9, {}, 4096));
    }

    // Kernel bypass, in a network of this test's own (a process of its own, with interfaces nothing else uses):
    //  - packets for an interface that is down fail, and do not go out late when it is up again;
    //  - finding the next hop's address sends the receiver nothing on the stream's port.
    void st2110BypassOnAnInterfaceOfItsOwn() {
        int out[2];
        QCOMPARE(::pipe(out), 0);
        const pid_t child = ::fork();
        QVERIFY(child >= 0);
        if (child == 0) {
            ::close(out[0]);
            const std::string said = bypassAlone();
            (void)!::write(out[1], said.data(), said.size());
            ::_exit(0);
        }
        ::close(out[1]);
        std::string said;
        char buf[512];
        for (ssize_t n; (n = ::read(out[0], buf, sizeof buf)) > 0;) said.append(buf, size_t(n));
        ::close(out[0]);
        int status = 0;
        QCOMPARE(::waitpid(child, &status, 0), child);
        QVERIFY2(WIFEXITED(status) && WEXITSTATUS(status) == 0, qPrintable(QStringLiteral("status %1").arg(status)));
        if (said.rfind("skip: ", 0) == 0) QSKIP(said.c_str() + 6);
        QVERIFY2(said == "ok", said.c_str());
    }
#endif

    void st2110NarrowKeepsTimeWhenMakingIsSlow() {
        // A picture whose packets take 40 % of the frame to make (a large picture on a slow machine, imitated by a wait
        // as each is made): the narrow sender, its packets spread over all but a few percent of the frame, keeps each
        // frame in its own slot, its packets made as the slot's go. (Made in the slot before any went, every frame
        // started some 9 ms later than the last, until it fell a fifth of a second behind and skipped frames.)
        const int w = 640, h = 360, frames = 40;
        std::vector<uint8_t> pic(frameBytes(PixelFormat::V210, w, h), 0x40);
        const int perFrame = st::videoPacketCount(w, h, 10, false, 1200);
        st::VideoFormat format;
        format.width = w, format.height = h, format.fps = {50, 1};
        const int64_t frameNs = 20000000, makeNs = frameNs * 2 / 5 / perFrame;
        st::SenderOptions o;
        o.video = {"127.0.0.1", 9};
        o.sendAudio = o.sendAnc = false;
        o.ttl = 1;
        o.narrow = true;
        std::vector<int64_t> sentAt;
        sentAt.reserve(size_t(perFrame) * frames);
        o.drop = [&](int stream, int, uint64_t) {
            if (stream == 0) sentAt.push_back(steadyNs());
            return true;  // (timed, not sent)
        };
        o.making = [makeNs] {
            for (const int64_t until = steadyNs() + makeNs; steadyNs() < until;) {
            }
        };
        // A machine with more to do than it has processors for keeps no sender's time: such a run is made again, five at
        // most. A sender that falls behind by itself does so in each of them.
        double overMs = 0;
        for (int run = 0; run < 5 && (run == 0 || overMs >= 0.2); ++run) {
            sentAt.clear();
            st::Sender snd;
            std::string why;
            QVERIFY2(snd.open(o, format, st::AudioFormat{}, &why), why.c_str());
            for (int k = 0; k < frames; ++k)
                QVERIFY(snd.send(pic.data(), rowBytes(PixelFormat::V210, w), PixelFormat::V210, nullptr, 0, nullptr, {}));
            const int64_t skipped = snd.slotsSkipped();
            snd.close();
            QCOMPARE(int(sentAt.size()), perFrame * frames);
            // Each frame's first packet a frame after the last's, by the middle step between frames from the tenth on: no
            // more than 0.2 ms over a frame, 4 ms in twenty frames. (A frame held up by a busy machine is one long step,
            // and those after it shorter ones as they come back to their slots; a sender that falls behind has every step
            // too long: 9 ms, made as they were, in every run. The first frame waits for all its packets, the count its slots are
            // reckoned from, and so starts late by its making.)
            std::vector<double> steps;
            for (int f = 10; f < frames; ++f)
                steps.push_back(double(sentAt[size_t(f) * size_t(perFrame)] - sentAt[size_t(f - 1) * size_t(perFrame)] - frameNs) / 1e6);
            std::sort(steps.begin(), steps.end());
            overMs = steps[steps.size() / 2];
            qInfo("%d frames, %d packets each made in %.1f us: %lld slots skipped, a step of %.3f ms over a frame", frames, perFrame,
                  double(makeNs) / 1000, (long long)skipped, overMs);
        }
        QVERIFY2(overMs < 0.2, qPrintable(QString("%1 ms over a frame").arg(overMs)));
    }

    void st2110BypassFailureIsNotADrop() {
        // A kernel-bypass queue that cannot send (not open, no such route, a payload over its largest) says it failed,
        // not that it was full: the sender counts it as the path's error (ST 2022-7's other path going on), not as a
        // packet the queue dropped. (A full queue is the one loss a busy network also has.)
        using Result = st::bypass::Queue::Result;
        st::bypass::Queue q;
        const std::vector<uint8_t> payload(100, 0x5A);
        QVERIFY(q.send(0, payload.data(), payload.size()) == Result::Failed);
        QVERIFY(q.send(-1, payload.data(), payload.size()) == Result::Failed);
        std::string why;
        if (!st::bypass::supported(&why) || !q.open("127.0.0.1", "127.0.0.1", &why)) {
            qInfo("kernel bypass not here (%s): an unopened queue only", why.c_str());
            return;
        }
        QVERIFY(q.send(5, payload.data(), payload.size()) == Result::Failed);
        const int r = q.addRoute("", 5004, "127.0.0.1", 9, 1, 0, [] {}, &why);
        if (r < 0) {
            qInfo("no route on the loopback interface here (%s)", why.c_str());
            return;
        }
        const std::vector<uint8_t> large(q.maxPayload() + 1, 0x5A);
        QVERIFY(q.send(r, large.data(), large.size()) == Result::Failed);
        QVERIFY(q.send(r, payload.data(), payload.size()) == Result::Sent);
    }

    // ST 2110-22 as other makers' senders packetize JPEG XS (RFC 9134): with and without the boxes, the codestream mode
    // in packets of any size, the slice mode in order and out of order (T 0: the header segment and slices in any
    // order, the marker anywhere), RTP headers with contributing sources, extensions and padding. Each frame is read
    // back exact. Their SDPs (encoding names in capitals, TPNL, transmode 0, an older SSN) are read as they mean.
    // Runs without the JPEG XS library: the codestream is made by hand, as far as the receiver reads one.
    void st2110OtherMakersJpegXs() {
        std::vector<uint8_t> cs = {0xFF, 0x10, 0xFF, 0x12, 0x00, 0x1A};
        cs.resize(cs.size() + 24, 0);
        auto be16 = [&](size_t at, int v) { cs[at] = uint8_t(v >> 8), cs[at + 1] = uint8_t(v); };
        be16(6 + 8, 64), be16(6 + 10, 64), be16(6 + 14, 1);  // (64 x 64, a slice one precinct high)
        cs[6 + 16] = 3, cs[6 + 22] = 4;                       // (three components, a precinct 16 lines)
        for (int b : {0xFF, 0x13, 0x00, 0x08, 0x0A, 0x11, 0x0A, 0x21, 0x0A, 0x21}) cs.push_back(uint8_t(b));
        std::vector<size_t> sliceAt;
        for (int slice = 0; slice < 4; ++slice) {
            sliceAt.push_back(cs.size());
            for (int b : {0xFF, 0x20, 0x00, 0x04, 0x00, slice}) cs.push_back(uint8_t(b));
            for (int i = 0; i < 122 + slice * 57; ++i) cs.push_back(uint8_t(1 + (slice * 31 + i) % 200));
        }
        cs.push_back(0xFF), cs.push_back(0x11);
        cs[6] = 0, cs[7] = 0, be16(8, int(cs.size()));
        JxsHeader header;
        QVERIFY(readJxsHeader(cs.data(), cs.size(), header) && header.sliceLines() == 16);
        st::VideoFormat f;
        f.codec = "jxsv", f.width = 64, f.height = 64, f.fps = {50, 1}, f.bpp = 4;
        const std::vector<uint8_t> boxes = st::jxsvBoxes(f, 0x1500, 0x2000, uint32_t(cs.size()));

        struct Packet {
            uint32_t header;
            std::vector<uint8_t> data;
            bool marker = false;
        };
        auto head = [](bool t, int k, bool last, int sep, int p, int frame) {
            return (t ? 0x80000000u : 0) | uint32_t(k) << 30 | (last ? 0x20000000u : 0) | uint32_t(frame & 31) << 22 | uint32_t(sep & 0x7FF) << 11 |
                   uint32_t(p & 0x7FF);
        };
        // The codestream mode: (boxes and) the codestream in packets of the sizes given in turn.
        auto codestreamMode = [&](bool withBoxes, const std::vector<size_t>& sizes, int frame) {
            std::vector<uint8_t> all = withBoxes ? boxes : std::vector<uint8_t>();
            all.insert(all.end(), cs.begin(), cs.end());
            std::vector<Packet> out;
            size_t at = 0;
            for (int i = 0; at < all.size(); ++i) {
                const size_t n = std::min(all.size() - at, sizes[size_t(i) % sizes.size()]);
                const bool last = at + n == all.size();
                out.push_back({head(true, 0, last, i / 2048, i % 2048, frame), {all.begin() + ptrdiff_t(at), all.begin() + ptrdiff_t(at + n)}, last});
                at += n;
            }
            return out;
        };
        // The slice mode: the header segment (boxes and the codestream's header), then each slice, in packets of at
        // most `most` bytes; `t` the T bit.
        auto sliceMode = [&](bool t, size_t most, int frame) {
            std::vector<Packet> out;
            auto unit = [&](int sep, std::vector<uint8_t> bytes, bool end) {
                size_t at = 0;
                for (int p = 0; at < bytes.size(); ++p) {
                    const size_t n = std::min(most, bytes.size() - at);
                    const bool last = at + n == bytes.size();
                    out.push_back({head(t, 1, last, sep, p, frame), {bytes.begin() + ptrdiff_t(at), bytes.begin() + ptrdiff_t(at + n)}, end && last});
                    at += n;
                }
            };
            std::vector<uint8_t> hs = boxes;
            hs.insert(hs.end(), cs.begin(), cs.begin() + ptrdiff_t(sliceAt[0]));
            unit(0x7FF, hs, false);
            for (size_t s = 0; s < sliceAt.size(); ++s) {
                const size_t end = s + 1 < sliceAt.size() ? sliceAt[s + 1] : cs.size();
                unit(int(s), {cs.begin() + ptrdiff_t(sliceAt[s]), cs.begin() + ptrdiff_t(end)}, s + 1 == sliceAt.size());
            }
            return out;
        };
        // Sent as RTP (numbered in the order sent) with the header variation `style`, and each frame rebuilt.
        uint16_t seq = 60000;  // (wrapping its 16 bits on the way)
        std::vector<std::vector<uint8_t>> keep;
        auto deliver = [&](st::JxsvAssembler& as, const std::vector<Packet>& packets, uint32_t ts, int style) {
            int done = 0;
            for (const Packet& q : packets) {
                std::vector<uint8_t> payload;
                put32(payload, q.header);
                payload.insert(payload.end(), q.data.begin(), q.data.end());
                keep.push_back(rtpBytes(112, seq++, ts, q.marker, payload, style == 1 ? 2 : 0, style == 2 ? 3 : style == 3 ? 0 : -1,
                                        style == 3 ? 7 : 0));
                st::RtpPacket p;
                if (!st::parseRtp(keep.back().data(), keep.back().size(), p)) return -1;
                if (as.add(p)) {
                    if (as.codestream() != cs || as.timestamp() != ts || as.lostInFrame() != 0) return -1;
                    ++done;
                }
            }
            return done;
        };
        {
            st::JxsvAssembler as;
            uint32_t ts = 9000;
            // Codestream mode: whole, without boxes, in uneven packets, with each RTP header style.
            for (int style = 0; style < 4; ++style) {
                QCOMPARE(deliver(as, codestreamMode(true, {1200}, style), ts += 1800, style), 1);
                QCOMPARE(deliver(as, codestreamMode(false, {200, 333, 97}, style), ts += 1800, style), 1);
            }
            QCOMPARE(as.packetMode(), 0);
            QCOMPARE(as.passedOver(), int64_t(0));
        }
        {
            st::JxsvAssembler as;
            uint32_t ts = 100;
            // Slice mode, in order, in packets of 64 and of 1,200 bytes.
            QCOMPARE(deliver(as, sliceMode(true, 64, 1), ts += 1800, 0), 1);
            QCOMPARE(deliver(as, sliceMode(true, 1200, 2), ts += 1800, 1), 1);
            QCOMPARE(as.packetMode(), 1);
            // Out of order: shuffled, the header segment last, the marker (on the packet with the end of codestream
            // marker) in the middle; each frame complete once its last unit is whole, not at the marker.
            std::mt19937 rng(9134);
            for (int k = 0; k < 6; ++k) {
                std::vector<Packet> packets = sliceMode(false, 50 + size_t(k) * 37, 3 + k);
                std::shuffle(packets.begin(), packets.end(), rng);
                if (k % 2 == 0) {
                    // (the header segment's packets last of all)
                    std::stable_partition(packets.begin(), packets.end(), [](const Packet& q) { return ((q.header >> 11) & 0x7FF) != 0x7FF; });
                }
                QCOMPARE(deliver(as, packets, ts += 1800, k % 4), 1);
            }
            // (the frame before an out-of-order one ends when its own units are whole: no frame is held back)
            QCOMPARE(as.passedOver(), int64_t(0));
            QCOMPARE(as.lost(), int64_t(0));
            // A frame out of order missing one slice's packet is put together from the one before, as in order.
            std::vector<Packet> lossy = sliceMode(false, 60, 20);
            std::shuffle(lossy.begin(), lossy.end(), rng);
            const auto gone = std::find_if(lossy.begin(), lossy.end(), [](const Packet& q) { return ((q.header >> 11) & 0x7FF) == 2; });
            QVERIFY(gone != lossy.end());
            lossy.erase(gone);
            ++seq;  // (its number skipped, as a lost packet's is)
            const uint32_t lossyTs = ts += 1800;
            int done = 0;
            for (const Packet& q : lossy) {
                std::vector<uint8_t> payload;
                put32(payload, q.header);
                payload.insert(payload.end(), q.data.begin(), q.data.end());
                keep.push_back(rtpBytes(112, seq++, lossyTs, q.marker, payload));
                st::RtpPacket p;
                QVERIFY(st::parseRtp(keep.back().data(), keep.back().size(), p));
                done += as.add(p);
            }
            QCOMPARE(done, 0);  // (not whole: it ends when the next frame begins)
            QCOMPARE(deliver(as, sliceMode(false, 60, 21), ts += 1800, 0), 1);
            QVERIFY2(as.timestamp() == ts && as.codestream() == cs, "the frame after a lossy one");
        }
        // The lossy frame itself: completed when the next began, its missing slice taken from the frame before.
        {
            st::JxsvAssembler as;
            uint32_t ts = 500;
            QCOMPARE(deliver(as, sliceMode(false, 60, 0), ts += 1800, 0), 1);
            std::vector<Packet> lossy = sliceMode(false, 60, 1);
            std::reverse(lossy.begin(), lossy.end());
            lossy.erase(lossy.begin() + 3);
            ++seq;
            const uint32_t lossyTs = ts += 1800;
            int done = 0;
            for (const Packet& q : lossy) {
                std::vector<uint8_t> payload;
                put32(payload, q.header);
                payload.insert(payload.end(), q.data.begin(), q.data.end());
                keep.push_back(rtpBytes(112, seq++, lossyTs, q.marker, payload));
                st::RtpPacket p;
                QVERIFY(st::parseRtp(keep.back().data(), keep.back().size(), p));
                done += as.add(p);
            }
            QCOMPARE(done, 0);
            std::vector<uint8_t> next;
            put32(next, head(false, 1, false, 0x7FF, 0, 2));
            next.insert(next.end(), boxes.begin(), boxes.begin() + 16);
            keep.push_back(rtpBytes(112, seq++, ts + 1800, false, next));
            st::RtpPacket p;
            QVERIFY(st::parseRtp(keep.back().data(), keep.back().size(), p));
            QVERIFY(as.add(p));
            QVERIFY(as.timestamp() == lossyTs && as.lostInFrame() == 1 && as.concealedSlices() >= 1 && as.codestream() == cs);
        }
        // A frame sent out of order past the frame limit, its marker among its packets: passed over at the marker,
        // once; its packets after the marker let go with it, and the next frame rebuilt whole.
        {
            st::JxsvAssembler as;
            as.setFrameLimit(4096);
            uint32_t ts = 7000;
            const std::vector<uint8_t> filler(1400, 0x5A);
            for (int i = 0; i < 6; ++i) {
                std::vector<uint8_t> payload;
                put32(payload, head(false, 1, false, i % 3, i / 3, 0));
                payload.insert(payload.end(), filler.begin(), filler.end());
                keep.push_back(rtpBytes(112, seq++, ts, i == 3, payload));
                st::RtpPacket p;
                QVERIFY(st::parseRtp(keep.back().data(), keep.back().size(), p));
                QVERIFY(!as.add(p));
                QVERIFY(as.heldBytes() <= 4096);
            }
            QCOMPARE(as.passedOver(), int64_t(1));
            QCOMPARE(deliver(as, sliceMode(false, 60, 1), ts += 1800, 0), 1);
            QCOMPARE(as.passedOver(), int64_t(1));
        }
        // Nightly 20 Dec #8: a frame sent out of order whose header unit is whole but does not read (crafted, or
        // damaged), then 300,000 packets of slices. Each packet looked for the header again, through every part held
        // (some 10^10 steps: minutes, stalling the receiver); now the header is looked at once, the packets are taken in
        // well under a second each thousand, and the frame is passed over when the next begins, which is rebuilt whole.
        {
            st::JxsvAssembler as;
            uint32_t ts = 9100;
            auto send = [&](uint32_t header, const std::vector<uint8_t>& data, uint32_t at, bool marker) {
                std::vector<uint8_t> payload;
                put32(payload, header);
                payload.insert(payload.end(), data.begin(), data.end());
                keep.push_back(rtpBytes(112, seq++, at, marker, payload));
                st::RtpPacket p;
                if (!st::parseRtp(keep.back().data(), keep.back().size(), p)) return false;
                const bool done = as.add(p);
                keep.pop_back();
                return done;
            };
            QVERIFY(!send(head(false, 1, true, 0x7FF, 0, 0), std::vector<uint8_t>(40, 0x33), ts, false));
            QElapsedTimer clock;
            clock.start();
            for (int i = 0; i < 300000; ++i) QVERIFY(!send(head(false, 1, false, i % 2000, i / 2000, 0), {uint8_t(i)}, ts, false));
            QVERIFY2(clock.elapsed() < 30000, qPrintable(QString::number(clock.elapsed())));
            const int64_t before = as.passedOver();
            QCOMPARE(deliver(as, sliceMode(false, 60, 1), ts += 1800, 0), 1);
            QCOMPARE(as.passedOver(), before + 1);
        }

        // Their SDPs.
        const std::string sdp =
            "v=0\r\no=- 1 1 IN IP4 192.0.2.10\r\ns=Camera 1\r\nt=0 0\r\n"
            "m=video 50000 RTP/AVP 112\r\nc=IN IP4 239.20.1.1/64\r\nb=AS:116000\r\n"
            "a=source-filter: incl IN IP4 239.20.1.1 192.0.2.10\r\n"
            "a=rtpmap:112 JXSV/90000\r\n"
            "a=fmtp:112 packetmode=1;transmode=0;profile=High444.12;level=2k-1;sublevel=Sublev3bpp;sampling=YCbCr-4:2:2;"
            "width=1920;height=1080;depth=10;exactframerate=60000/1001;colorimetry=BT709;TCS=SDR;RANGE=NARROW;"
            "SSN=ST2110-22:2019;TP=2110TPNL;\r\n"
            "a=ts-refclk:ptp=IEEE1588-2008:08-00-11-FF-FE-21-E1-B0:127\r\na=mediaclk:direct=0\r\n";
        std::string error;
        auto streams = st::parseSdp(sdp, &error);
        QVERIFY2(streams.size() == 1, error.c_str());
        const st::VideoFormat& v = streams[0].video;
        QVERIFY(streams[0].encoding == "jxsv" && v.jpegXs() && v.packetMode == 1 && !v.sequential && v.narrow);
        QVERIFY(v.width == 1920 && v.height == 1080 && v.depth == 10 && v.fps.num == 60000 && v.fps.den == 1001);
        QVERIFY(streams[0].path[0].address == "239.20.1.1" && streams[0].path[0].port == 50000 && streams[0].source[0] == "192.0.2.10");
        // (transmode 0 in the codestream mode is not RFC 9134's: refused, saying so)
        std::string codestreamOutOfOrder = sdp;
        codestreamOutOfOrder.replace(codestreamOutOfOrder.find("packetmode=1"), 12, "packetmode=0");
        QVERIFY(st::parseSdp(codestreamOutOfOrder, &error).empty() && error.find("transmode") != std::string::npos);
        // And as Montage writes them: out of order and narrow, read back so.
        st::VideoFormat mine = v;
        const auto again = st::parseSdp(st::videoSdp(mine, {"239.20.1.1", 50000}, 112, st::SdpOptions{}));
        QVERIFY(again.size() == 1 && !again[0].video.sequential && again[0].video.narrow && again[0].video.packetMode == 1);
        // ST 2110-20 too, its encoding name in capitals.
        const std::string raw =
            "v=0\r\no=- 1 1 IN IP4 192.0.2.11\r\ns=x\r\nt=0 0\r\nm=video 50002 RTP/AVP 96\r\nc=IN IP4 239.20.1.2/32\r\n"
            "a=rtpmap:96 RAW/90000\r\na=fmtp:96 sampling=YCbCr-4:2:2; width=1280; height=720; exactframerate=50; depth=10; "
            "TCS=SDR; colorimetry=BT709; PM=2110GPM; SSN=ST2110-20:2022; TP=2110TPN; \r\n";
        streams = st::parseSdp(raw, &error);
        QVERIFY2(streams.size() == 1 && streams[0].encoding == "raw" && streams[0].video.narrow && streams[0].video.width == 1280, error.c_str());
    }

    // ST 2110-41 fast metadata as other makers send it: the marker set on each frame's last packet (as the first
    // edition's senders do), items in packets of any size, a segmented object across packets, an empty packet, RTP
    // headers with contributing sources, an extension and padding; and an SDP naming the types in lower case, "0x"
    // before each and spaces between. Received through the ST 2110 input over the loopback interface (with a video
    // stream, which the frames are timed by), each frame's items come back exact.
    void st2110OtherMakersFastMetadata() {
        st::Receiver probeV, probeM;
        std::string why;
        QVERIFY(probeV.open({"127.0.0.1", 0}, {}, &why) && probeM.open({"127.0.0.1", 0}, {}, &why));
        const int videoPort = probeV.port(), metaPort = probeM.port();
        probeV.close(), probeM.close();
        const int w = 64, h = 32;
        const std::string sdp =
            "v=0\r\no=- 7 7 IN IP4 127.0.0.1\r\ns=Other maker\r\nt=0 0\r\n"
            "m=video " + std::to_string(videoPort) + " RTP/AVP 96\r\nc=IN IP4 127.0.0.1\r\n"
            "a=rtpmap:96 raw/90000\r\na=fmtp:96 sampling=YCbCr-4:2:2; width=64; height=32; exactframerate=25; depth=10; "
            "TCS=SDR; colorimetry=BT709; PM=2110GPM; SSN=ST2110-20:2017; TP=2110TPN\r\n"
            "a=mediaclk:direct=0\r\n"
            "m=application " + std::to_string(metaPort) + " RTP/AVP 100\r\nc=IN IP4 127.0.0.1\r\n"
            "a=rtpmap:100 st2110-41/90000\r\na=fmtp:100 SSN=ST2110-41:2024;DIT=0x3ff4d0, 0X3FF4D1 ,123ABC\r\n"
            "a=mediaclk:direct=0\r\n";
        std::string error;
        const auto streams = st::parseSdp(sdp, &error);
        QVERIFY2(streams.size() == 2, error.c_str());
        QVERIFY(streams[1].encoding == "ST2110-41");
        QVERIFY(streams[1].metadataTypes == (std::vector<uint32_t>{0x3FF4D0, 0x3FF4D1, 0x123ABC}));
        st::Input input;
        st::InputOptions io;
        io.waitMs = 400;
        QVERIFY2(input.open(streams, io, &error), error.c_str());

        // Each frame's items: its frame item, a small item of another type, and an object of 2,900 bytes in segments
        // of at most 120 words (so the frame's packets come to several, cut where the sender chooses).
        std::mt19937 rng(41);
        std::vector<uint8_t> object(2900);
        for (auto& b : object) b = uint8_t(rng());
        std::vector<std::vector<st::FastMetadata>> sent;
        const int frames = 12;
        for (int k = 0; k < frames; ++k) {
            std::vector<st::FastMetadata> items;
            output::Timecode tc;
            tc.hours = 10, tc.frames = k;
            items.push_back(st::frameItem(1000 + k, tc));
            st::FastMetadata small;
            small.type = 0x123ABC, small.k = true, small.words = {uint32_t(k), 0xCAFEF00Du};
            items.push_back(small);
            object[0] = uint8_t(k);
            for (const st::FastMetadata& m : st::segmentObject(0x3FF4D1, object.data(), object.size(), 120)) items.push_back(m);
            sent.push_back(items);
        }
        // (the picture: Montage's packets; the metadata: by hand, in the other maker's layout)
        std::vector<uint8_t> pic(frameBytes(PixelFormat::V210, w, h), 0);
        video::Ycbcr422 y(w, h);
        for (auto* plane : {&y.y, &y.cb, &y.cr})
            for (size_t i = 0; i < plane->size(); ++i) (*plane)[i] = uint16_t((64 + i % 800) << 6);
        video::packV210(y, pic.data(), rowBytes(PixelFormat::V210, w));
        QUdpSocket udp;
        QVERIFY(udp.bind(QHostAddress::LocalHost, 0));
        struct {
            QUdpSocket& s;
            bool send(int port, const std::vector<uint8_t>& d) {
                return s.writeDatagram(reinterpret_cast<const char*>(d.data()), qint64(d.size()), QHostAddress::LocalHost, quint16(port)) == qint64(d.size());
            }
        } out{udp};
        st::RtpState rtpVideo{96, 0x1111, 100};
        uint16_t metaSeq = 65530;
        const uint32_t base = uint32_t(st::ptpNowNs() / 1000000000 * 90000);  // (90 kHz from PTP time, near now)
        for (int k = 0; k < frames; ++k) {
            const uint32_t ts = base + uint32_t(k) * 3600;
            // The items in packets whose sizes the sender chose: at most 700, 1,000 or 1,400 bytes in turn.
            std::vector<std::vector<uint8_t>> payloads(1);
            const size_t limits[3] = {700, 1000, 1400};
            for (const st::FastMetadata& m : sent[size_t(k)]) {
                const size_t bytes = 4 + m.words.size() * 4;
                if (payloads.back().size() + bytes > limits[payloads.size() % 3]) payloads.emplace_back();
                put32(payloads.back(), m.type << 10 | (m.k ? 1u << 9 : 0) | uint32_t(m.words.size()));
                for (uint32_t word : m.words) put32(payloads.back(), word);
            }
            if (k % 3 == 1) payloads.insert(payloads.begin() + 1, std::vector<uint8_t>());  // (an empty packet among them)
            for (size_t i = 0; i < payloads.size(); ++i) {
                const int style = int(i + size_t(k)) % 4;
                const bool last = i + 1 == payloads.size();
                QVERIFY(out.send(metaPort, rtpBytes(100, metaSeq++, ts, last, payloads[i], style == 1 ? 3 : 0, style == 2 ? 2 : style == 3 ? 0 : -1,
                                                    style == 3 ? 5 : 0)));
            }
            QVERIFY(st::packVideo(pic.data(), rowBytes(PixelFormat::V210, w), PixelFormat::V210, w, h, 0, ts, rtpVideo,
                                  [&](const uint8_t* d, size_t n) { return out.send(videoPort, std::vector<uint8_t>(d, d + n)); }));
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        int got = 0, exact = 0;
        st::InputFrame frame;
        while (got < frames && input.next(frame, 2000)) {
            ++got;
            const int k = int(frame.rtpTimestamp - base) / 3600;
            if (k < 0 || k >= frames) continue;
            exact += frame.metadata == sent[size_t(k)] && frame.picture.width == w;
            std::vector<uint32_t> words;
            QVERIFY(st::joinObject(frame.metadata, 0x3FF4D1, words) && words.size() == (object.size() + 3) / 4 && (words[0] >> 24) == uint32_t(k));
            int64_t number = 0;
            output::Timecode tc;
            QVERIFY(st::parseFrameItem(frame.metadata.front(), number, &tc) && number == 1000 + k && tc.frames == k);
        }
        input.close();
        QVERIFY2(got >= frames - 1 && exact == got, qPrintable(QString("%1 frames, %2 exact").arg(got).arg(exact)));
    }

    // MXL: pictures and sound written as MXL flows (by a writer, and by the MXL reference output as playback drives
    // it) read back exact by a reader of the same domain, as another program on the computer would read them.
    void mxlFlowsReadBackExact() {
        std::string why;
        // (the flow definitions, whatever the build)
        const QJsonObject v = QJsonDocument::fromJson(QByteArray::fromStdString(mxl::videoFlowDefinition("5fbec3b1-1b0f-417d-9059-8b94a47197ed", "Test", 1920, 1080, {30000, 1001}))).object();
        QCOMPARE(v.value("media_type").toString(), QStringLiteral("video/v210"));
        QCOMPARE(v.value("grain_rate").toObject().value("denominator").toInt(), 1001);
        QCOMPARE(v.value("components").toArray().at(1).toObject().value("width").toInt(), 960);
        QCOMPARE(v.value("interlace_mode").toString(), QStringLiteral("progressive"));
        // (interlaced: its field order named, as MXL reads it)
        auto scanOf = [](mxl::Scan s) {
            const std::string def = mxl::videoFlowDefinition(mxl::newFlowId(), "Test", 720, 486, {30000, 1001}, "BT709", s);
            return QJsonDocument::fromJson(QByteArray::fromStdString(def)).object().value("interlace_mode").toString();
        };
        QCOMPARE(scanOf(mxl::Scan::UpperFirst), QStringLiteral("interlaced_tff"));
        QCOMPARE(scanOf(mxl::Scan::LowerFirst), QStringLiteral("interlaced_bff"));
        const QJsonObject a = QJsonDocument::fromJson(QByteArray::fromStdString(mxl::audioFlowDefinition(mxl::newFlowId(), "Test", 8))).object();
        QCOMPARE(a.value("channel_count").toInt(), 8);
        QCOMPARE(QUuid(a.value("id").toString()).isNull(), false);
        if (!mxl::available(&why)) QSKIP(why.c_str());

        // A domain of this test's own (on the memory-backed file system, as MXL wants, where there is one).
        QTemporaryDir dir(QDir("/dev/shm").exists() ? QStringLiteral("/dev/shm/montage-mxl-XXXXXX") : QDir::temp().filePath("montage-mxl-XXXXXX"));
        QVERIFY(dir.isValid());
        const std::string domain = dir.path().toStdString();
        std::mt19937 rng(25);

        // A writer and a reader: grains at their indices, then sound in three stretches.
        {
            const int w = 200, h = 12;  // (a row not a whole number of V210 blocks: its padding is MXL's slice too)
            const Rational fps{25, 1};
            const std::string id = mxl::newFlowId();
            mxl::Writer writer;
            QVERIFY2(writer.open(domain, mxl::videoFlowDefinition(id, "Test video", w, h, fps), &why), why.c_str());
            QVERIFY(writer.isVideo());
            const size_t row = writer.rowBytes();
            QCOMPARE(row, output::rowBytes(output::PixelFormat::V210, w));
            mxl::Reader reader;
            QVERIFY2(reader.open(domain, id, &why), why.c_str());
            QVERIFY(reader.isVideo());
            QCOMPARE(reader.width(), w);
            QCOMPARE(reader.height(), h);
            QCOMPARE(reader.rate().num, 25);
            // (each grain read as soon as it is written, as a reader in step would: the ring keeps only the domain's
            // history, 200 ms unless the domain says otherwise)
            const uint64_t first = mxl::indexAt(mxl::now(), fps);
            for (int k = 0; k < 6; ++k) {
                std::vector<uint8_t> frame(row * size_t(h));
                for (uint8_t& b : frame) b = uint8_t(rng());
                QVERIFY2(writer.writeGrain(first + uint64_t(k), frame.data(), row, &why), why.c_str());
                QCOMPARE(reader.head(), first + uint64_t(k));
                std::vector<uint8_t> got;
                size_t gotRow = 0;
                QVERIFY2(reader.readGrain(first + uint64_t(k), 1000, got, &gotRow, &why), why.c_str());
                QCOMPARE(gotRow, row);
                QVERIFY(got.size() >= frame.size());
                got.resize(frame.size());
                QVERIFY2(got == frame, std::to_string(k).c_str());
            }
            // (a grain older than the ring holds is refused as gone)
            QVERIFY(writer.grainCount() >= 2);
            if (6 > writer.grainCount() - 2) {
                std::vector<uint8_t> old;
                QVERIFY(!reader.readGrain(first, 20, old, nullptr, &why));
                QVERIFY2(QString::fromStdString(why).contains("gone"), why.c_str());
            }
            // (a grain not yet written is waited for, then refused)
            std::vector<uint8_t> none;
            QVERIFY(!reader.readGrain(first + 100, 20, none, nullptr, &why));

            const std::string soundId = mxl::newFlowId();
            mxl::Writer sound;
            QVERIFY2(sound.open(domain, mxl::audioFlowDefinition(soundId, "Test sound", 2), &why), why.c_str());
            QVERIFY(!sound.isVideo() && sound.maxSamples() >= 1920);
            mxl::Reader hear;
            QVERIFY2(hear.open(domain, soundId, &why), why.c_str());
            QCOMPARE(hear.channels(), 2);
            const uint64_t start = mxl::indexAt(mxl::now(), {48000, 1});
            std::vector<float> all;
            uint64_t end = start;
            for (int n : {1920, 480, 1001}) {
                std::vector<float> chunk(size_t(n) * 2);
                for (float& f : chunk) f = float(int(rng() % 2001) - 1000) / 1000.0f;
                end += uint64_t(n);
                QVERIFY2(sound.writeSamples(end, chunk.data(), n, &why), why.c_str());
                all.insert(all.end(), chunk.begin(), chunk.end());
            }
            std::vector<float> back;
            QVERIFY2(hear.readSamples(end, int(end - start), 1000, back, &why), why.c_str());
            QVERIFY(back == all);
        }

        // The reference output: ten frames played out, read back exact by their grain numbers.
        auto backend = output::findBackend("MXL");
        QVERIFY(backend);
        QVERIFY(backend->available(&why));
        output::Device device = backend->devices().at(0);
        device.id = domain;
        const output::Mode mode{"720p50", 1280, 720, {50, 1}, false, 0};
        output::Signal signal;
        QVERIFY2(backend->open(device, mode, signal, 2, 48000, &why), why.c_str());
        auto closeOutput = qScopeGuard([&] { backend->close(); });
        const auto defs = backend->sdp();
        QVERIFY(defs.count("video") && defs.count("audio"));
        auto idOf = [&](const std::string& def) { return QJsonDocument::fromJson(QByteArray::fromStdString(def)).object().value("id").toString().toStdString(); };
        mxl::Reader picture, sound;
        QVERIFY2(picture.open(domain, idOf(defs.at("video")), &why), why.c_str());
        QVERIFY2(sound.open(domain, idOf(defs.at("audio")), &why), why.c_str());
        QCOMPARE(picture.rate().num, 50);
        const size_t stride = output::rowBytes(output::PixelFormat::V210, 1280);
        std::vector<float> played;
        QElapsedTimer clock;
        clock.start();
        uint64_t firstGrain = 0, last = 0;
        for (int k = 0; k < 10; ++k) {
            std::vector<uint8_t> frame(stride * 720);
            for (uint8_t& b : frame) b = uint8_t(rng());
            std::vector<float> pcm(960 * 2);
            for (float& f : pcm) f = float(int(rng() % 2001) - 1000) / 1000.0f;
            output::VideoFrame vf;
            vf.width = 1280, vf.height = 720, vf.stride = stride, vf.data = frame.data(), vf.frame = k, vf.fps = {50, 1};
            output::Audio au;
            au.samples = pcm.data(), au.frames = 960, au.channels = 2;
            QVERIFY(backend->send(vf, au));
            played.insert(played.end(), pcm.begin(), pcm.end());
            // (each picture read back as it is played, by its grain number: one after another)
            last = picture.head();
            if (k == 0) firstGrain = last;
            QCOMPARE(last, firstGrain + uint64_t(k));
            std::vector<uint8_t> got;
            QVERIFY2(picture.readGrain(last, 100, got, nullptr, &why), why.c_str());
            got.resize(frame.size());
            QVERIFY2(got == frame, std::to_string(k).c_str());
        }
        // (paced by the clock: ten frames at 50 a second take about a fifth of a second)
        QVERIFY2(clock.elapsed() >= 150, std::to_string(clock.elapsed()).c_str());
        // (the sound from the first picture's instant on)
        QCOMPARE(mxl::timeOf(last - 9, {50, 1}) / 1000000, mxl::timeOf(sound.head() - 9600, {48000, 1}) / 1000000);
        std::vector<float> heard;
        QVERIFY2(sound.readSamples(sound.head(), 9600, 100, heard, &why), why.c_str());
        QVERIFY(heard == played);

        // An interlaced mode (525 lines, its lower field first in time): a flow that says so, each frame two grains
        // at 59.94 a second, its first the odd rows. Interlaced at a rate MXL does not take refused before a flow is made.
        backend->close();
        output::Mode sd{"720x486i59.94", 720, 486, {30000, 1001}, true, 0};
        sd.lowerFirst = true;
        output::Mode thirty = sd;
        thirty.fps = {30, 1};
        QVERIFY(!backend->open(device, thirty, signal, 0, 48000, &why));
        QVERIFY2(QString::fromStdString(why).contains("29.97"), why.c_str());
        QVERIFY2(backend->open(device, sd, signal, 0, 48000, &why), why.c_str());
        const auto sdDefs = backend->sdp();
        QVERIFY(sdDefs.count("video"));
        QCOMPARE(QJsonDocument::fromJson(QByteArray::fromStdString(sdDefs.at("video"))).object().value("interlace_mode").toString(),
                 QStringLiteral("interlaced_bff"));
        mxl::Reader fields;
        QVERIFY2(fields.open(domain, idOf(sdDefs.at("video")), &why), why.c_str());
        QCOMPARE(fields.rate().num, 60000);
        const size_t sdStride = output::rowBytes(output::PixelFormat::V210, 720);
        std::vector<uint8_t> woven(sdStride * 486);
        for (uint8_t& b : woven) b = uint8_t(rng());
        output::VideoFrame sdFrame;
        sdFrame.width = 720, sdFrame.height = 486, sdFrame.stride = sdStride, sdFrame.data = woven.data(), sdFrame.fps = {30000, 1001};
        QVERIFY(backend->send(sdFrame, output::Audio{}));
        const uint64_t secondField = fields.head();
        QCOMPARE(secondField % 2, uint64_t(1));
        for (int f = 0; f < 2; ++f) {
            std::vector<uint8_t> got;
            size_t gotRow = 0;
            QVERIFY2(fields.readGrain(secondField - 1 + uint64_t(f), 100, got, &gotRow, &why), why.c_str());
            QCOMPARE(gotRow, sdStride);
            QVERIFY(got.size() >= sdStride * 243);
            for (int y = 0; y < 243; ++y)
                QVERIFY2(std::memcmp(got.data() + size_t(y) * gotRow, woven.data() + size_t(2 * y + (f == 0 ? 1 : 0)) * sdStride, sdStride) == 0,
                         qPrintable(QStringLiteral("field %1 row %2").arg(f + 1).arg(y)));
        }
    }

    // WHEP: Montage's own review server plays a sequence (H.264, each picture's frame number burnt in) while Capture
    // plays the server's program as a whep:// source and records it. Every picture read is the frame the server sent,
    // and pictures arrive under half a second (median) and a second (nearly all) behind the playhead. A wrong token
    // and a certificate other than the one named are refused, and stopping ends the session at the server.
    void whepPlayer() {
        using namespace montage::output;
        // The address and its options.
        whip::PlayerSettings ps;
        std::string why;
        QVERIFY(whip::isPlayerSource("whep://example.com:8443/whep") && whip::isPlayerSource("WHEP+http://127.0.0.1:9/"));
        QVERIFY(!whip::isPlayerSource("whip://127.0.0.1:9/whip") && !whip::isPlayerSource("https://example.com/whep"));
        QVERIFY2(whip::playerSettingsFrom("whep://example.com:8443", {{"token", "abc"}, {"fingerprint", std::string(32, 'A') + ":" + std::string(32, 'b')}}, ps, &why), why.c_str());
        QCOMPARE(QString::fromStdString(ps.url), QStringLiteral("https://example.com:8443/whep"));
        QCOMPARE(ps.token, std::string("abc"));
        QCOMPARE(ps.fingerprint, std::string(32, 'a') + std::string(32, 'b'));
        QVERIFY(!whip::playerSettingsFrom("whep+http://example.com:8080/whep", {}, ps, &why));
        QVERIFY(QString::fromStdString(why).contains("this computer"));
        QVERIFY(!whip::playerSettingsFrom("whep://example.com:8443/whep", {{"fingerprint", "12:34"}}, ps, &why));
        QVERIFY(!whip::playerSettingsFrom("whep://example.com:8443/whep", {{"token", "two words"}}, ps, &why));
        QVERIFY2(whip::playerSettingsFrom("whep+http://localhost:8080/live", {}, ps, &why), why.c_str());
        QCOMPARE(QString::fromStdString(ps.url), QStringLiteral("http://localhost:8080/live"));
        // Nightly 20 Dec #9: the session's address (the answer's Location, which the token goes to when the player
        // stops) only at the server's own scheme, host and port. Elsewhere, or plain HTTP from an HTTPS server, the
        // Location is not followed (it used to be, with the token, to any host).
        const std::string server = "https://example.com:8443/whep";
        QCOMPARE(whip::playerSessionAddress(server, "/whep/abc"), std::string("https://example.com:8443/whep/abc"));
        QCOMPARE(whip::playerSessionAddress(server, "abc"), std::string("https://example.com:8443/abc"));
        QCOMPARE(whip::playerSessionAddress(server, "https://EXAMPLE.com:8443/s/1"), std::string("https://example.com:8443/s/1"));
        QCOMPARE(whip::playerSessionAddress("https://example.com/whep", "https://example.com:443/s/1"), std::string("https://example.com:443/s/1"));
        QCOMPARE(whip::playerSessionAddress(server, "https://other.example:8443/s/1"), std::string());
        QCOMPARE(whip::playerSessionAddress(server, "http://example.com:8443/s/1"), std::string());
        QCOMPARE(whip::playerSessionAddress(server, "https://example.com:9443/s/1"), std::string());
        QCOMPARE(whip::playerSessionAddress(server, "//other.example:8443/s/1"), std::string());
        QCOMPARE(whip::playerSessionAddress(server, "https://user@example.com:8443/s/1"), std::string());
        QCOMPARE(whip::playerSessionAddress(server, ""), std::string());
        QCOMPARE(whip::playerSessionAddress("http://localhost:8080/live", "/live/1"), std::string("http://localhost:8080/live/1"));

        if (!whip::available(&why)) QSKIP(why.c_str());
        BrowserReviewBackend probe;
        if (!probe.available(&why)) QSKIP(why.c_str());

        // The server: a certificate of its own (its SHA-256 given to the player), one picture size, H.264.
        QTemporaryDir dir;
        std::string cert, key;
        QVERIFY2(makeReviewCertificate({"localhost", "127.0.0.1"}, cert, key, &why), why.c_str());
        const QString certFile = dir.filePath("review.pem"), keyFile = dir.filePath("review.key");
        for (const auto& [file, text] : {std::pair{certFile, cert}, std::pair{keyFile, key}}) {
            QFile f(file);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray::fromStdString(text));
        }
        const QSslCertificate made(QByteArray::fromStdString(cert), QSsl::Pem);
        const std::string fingerprint = made.digest(QCryptographicHash::Sha256).toHex().toStdString();
        int port = 0;
        {
            QTcpServer t;
            QVERIFY(t.listen(QHostAddress::LocalHost, 0));
            port = t.serverPort();
        }
        Project p = makeDefaultProject();
        Sequence& s = *p.active();
        s.width = 320, s.height = 180, s.fps = {25, 1}, s.sampleRate = 48000, s.colorSpace = "rec709";
        auto review = std::make_shared<BrowserReviewBackend>();
        StreamSettings web;
        web.address = "https://127.0.0.1:" + std::to_string(port);
        web.passphrase = generatePassphrase();
        web.codec = "h264";
        web.hardware = false;
        web.bitrateKbps = 3000;
        web.frameCode = true;
        web.rungs = 1;
        web.certificateFile = certFile.toStdString();
        web.keyFile = keyFile.toStdString();
        review->setSettings(web);
        review->setSequence(s.id);
        const Mode mode{"browser", 320, 180, {25, 1}, false, 0};
        Config cfg;
        cfg.depth = 10;
        cfg.audioChannels = 2;
        Scheduler sched(review);
        QVERIFY2(sched.start(review->devices()[0], mode, s, cfg, &why), why.c_str());
        sched.setAudioSource([](int64_t start, int frames, int channels, float* out) {
            for (int i = 0; i < frames; ++i)
                for (int c = 0; c < channels; ++c) out[size_t(i) * size_t(channels) + size_t(c)] = 0.25f * float(std::sin(2 * M_PI * 1000 * double(start + i) / 48000));
        });
        auto ramp = [] {
            auto img = std::make_shared<Image>(320, 180);
            for (int y = 0; y < 180; ++y)
                for (int x = 0; x < 320; ++x) {
                    float* px = img->at(x, y);
                    px[0] = px[1] = px[2] = 0.2f + 0.6f * float(x) / 319.0f;
                    px[3] = 1;
                }
            return std::shared_ptr<const Image>(img);
        }();
        // (played in real time from frame 100 by a player of its own, as playback does: the playhead where that clock
        // has it, which the player gives the scheduler each time it wakes, with the frames a third of a second ahead)
        std::atomic<bool> stopPlayer{false};
        QElapsedTimer playing;
        playing.start();
        auto playhead = [&] { return FrameTime(100 + playing.elapsed() * 25 / 1000); };
        std::thread player([&] {
            while (!stopPlayer) {
                const FrameTime t = playhead();
                sched.setPosition(t, 1);
                for (FrameTime f = t; f < t + 8; ++f)
                    if (sched.wants(f)) sched.submit(f, ramp);
                QThread::msleep(5);
            }
        });
        auto stopAll = qScopeGuard([&] {
            stopPlayer = true;
            player.join();
            sched.stop();
        });
        const std::string url = "whep://127.0.0.1:" + std::to_string(port) + "/whep";

        // A wrong token, and a certificate other than the one named, are refused.
        {
            whip::PlayerSettings bad;
            QVERIFY(whip::playerSettingsFrom(url, {{"token", "not-the-passphrase"}, {"fingerprint", fingerprint}}, bad, &why));
            whip::Player refused;
            QVERIFY(!refused.start(bad, &why));
            QVERIFY2(QString::fromStdString(why).contains("401"), why.c_str());
            QVERIFY(whip::playerSettingsFrom(url, {{"token", web.passphrase}, {"fingerprint", std::string(64, '0')}}, bad, &why));
            QVERIFY(!refused.start(bad, &why));
            QVERIFY2(QString::fromStdString(why).contains("fingerprint"), why.c_str());
            QCOMPARE(review->receivers(), 0);
        }

        // Capture plays it: each picture's frame number read from it, against the playhead when it came.
        CaptureSettings cs;
        cs.video.url = url;
        cs.video.options = {{"token", web.passphrase}, {"fingerprint", fingerprint}, {"wait", "20"}};
        cs.path = dir.filePath("whep.mov").toStdString();
        cs.codec = "prores_proxy";
        std::mutex m;
        std::vector<std::pair<int64_t, int64_t>> seen;  // (frame code, playhead)
        int unread = 0, width = 0;
        cs.onPicture = [&](const AVFrame* f, int, int) {
            const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(f->format));
            if (!d || (d->flags & AV_PIX_FMT_FLAG_RGB)) return;
            const int depth = d->comp[0].depth;
            const int64_t at = playhead();
            const int64_t code = frameCodeValue(f->width, f->height, [&](int x, int y) {
                const double v = depth > 8 ? reinterpret_cast<const uint16_t*>(f->data[0] + y * f->linesize[0])[x] / double(1 << (depth - 8)) : f->data[0][y * f->linesize[0] + x];
                return (v - 16) / 219;
            });
            std::lock_guard lock(m);
            width = f->width;
            if (code < 0) ++unread;
            else seen.emplace_back(code, at);
        };
        Recorder rec;
        QVERIFY2(rec.start(cs, &why), why.c_str());
        auto stopRecording = qScopeGuard([&] { rec.stop(); });
        QElapsedTimer waited;
        waited.start();
        auto count = [&] {
            std::lock_guard lock(m);
            return seen.size();
        };
        while (count() < 25 && waited.elapsed() < 30000) QThread::msleep(50);
        QVERIFY2(count() >= 25, rec.status().error.c_str());
        QCOMPARE(review->receivers(), 1);
        // Four seconds of it.
        {
            std::lock_guard lock(m);
            seen.clear();
            unread = 0;
        }
        QThread::msleep(4000);
        std::vector<std::pair<int64_t, int64_t>> got;
        int notRead = 0;
        {
            std::lock_guard lock(m);
            got = seen;
            notRead = unread;
        }
        rec.stop();
        QVERIFY(rec.wait(20));
        stopRecording.dismiss();
        QCOMPARE(width, 320);
        QVERIFY2(got.size() >= 90, std::to_string(got.size()).c_str());
        QVERIFY2(notRead <= int(got.size()) / 50, std::to_string(notRead).c_str());
        // (each picture a frame the server sent: numbers rising, none from before the playhead began or after it)
        std::vector<int64_t> lags;
        int64_t last = 0;
        int backwards = 0;
        std::set<int64_t> distinct;
        for (const auto& [code, at] : got) {
            QVERIFY2(code >= 100 && code <= at, qPrintable(QString("frame %1 at playhead %2").arg(code).arg(at)));
            backwards += code < last;
            last = std::max(last, code);
            lags.push_back(at - code);
            distinct.insert(code);
        }
        QCOMPARE(backwards, 0);
        // (nearly every frame of those four seconds came: at most one in twenty-five missed)
        const int64_t span = *distinct.rbegin() - *distinct.begin() + 1;
        // (with where frames went missing, should they: a picture repeated or dropped where it was recorded, a
        // tick the server skipped, a frame the scheduler repeated because it was not packed in time)
        const CaptureStatus cst = rec.status();
        const ReviewStats rst = review->stats();
        const Scheduler::Stats sst = sched.stats();
        QVERIFY2(int64_t(distinct.size()) * 25 >= span * 24,
                 qPrintable(QString("%1 of %2 frames (%3 pictures not read); recorded %4 (%5 repeated, %6 dropped); server sent %7 (%8 skipped); ")
                                .arg(distinct.size()).arg(span).arg(notRead).arg(cst.frames).arg(cst.repeated).arg(cst.dropped).arg(rst.encoded).arg(rst.skipped) +
                            QString("scheduler sent %1 (%2 late, %3 passed over, %4 jumps)").arg(sst.sent).arg(sst.late).arg(sst.passed).arg(sst.jumped)));
        std::sort(lags.begin(), lags.end());
        const int64_t median = lags[lags.size() / 2], most = lags[lags.size() * 95 / 100];
        qInfo("WHEP: %zu pictures (%d not read), %zu frames of %lld; behind the playhead by %lld frames (median), %lld (95%%), %lld (worst); "
              "in all, recorded %lld repeated, %lld dropped; the scheduler %lld late, %lld passed over, %lld jumps",
              got.size(), notRead, distinct.size(), (long long)span, (long long)median, (long long)most, (long long)lags.back(), (long long)cst.repeated,
              (long long)cst.dropped, (long long)sst.late, (long long)sst.passed, (long long)sst.jumped);
        QVERIFY2(median < 12, std::to_string(median).c_str());  // (half a second at 25 fps)
        QVERIFY2(most < 25, std::to_string(most).c_str());      // (a second)
        // Stopping ended the session at the server.
        waited.restart();
        while (review->receivers() > 0 && waited.elapsed() < 5000) QThread::msleep(20);
        QCOMPARE(review->receivers(), 0);
        MediaItem item;
        QVERIFY2(probeMedia(cs.path, item, &why), why.c_str());
        QVERIFY(item.hasVideo);
    }

    // A graphic's folder on a slow drive, looked through again for changes: other graphics' frames, and its own by what was
    // last seen, do not wait for it.
    void aSlowGraphicsFolderHoldsUpNoOther() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        qputenv("MONTAGE_OGRAF_CACHE", dir.filePath("cache").toUtf8());
        const auto put = qScopeGuard([] {
            ografFolderLook() = nullptr;
            qunsetenv("MONTAGE_OGRAF_CACHE");
        });
        // Two graphics of one frame, each rendered before (so no browser is needed): one red, one blue.
        Effect slow, other;
        auto shown = [](const Effect& g) { return ografFrame(g, 0, 64, 36, 64, 36, 1, 25); };
        auto isAll = [](const Image& i, float r, float b) {
            const float* p = i.row(20) + 30 * 4;
            return p[0] == r && p[2] == b && p[3] == 1.0f;
        };
        for (auto [g, name, colour] : {std::tuple{&slow, "slow", Qt::red}, std::tuple{&other, "other", Qt::blue}}) {
            QVERIFY(QDir(dir.path()).mkpath(name));
            QFile f(dir.filePath(QString::fromLatin1(name) + "/graphic.ograf.json"));
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("{}") == 2);
            f.close();
            g->type = "ograf";
            g->strings["manifest"] = f.fileName().toStdString();
            const QString folder = QString::fromStdString(ografCacheFolder(ografClipJob(*g, 64, 36, 25, 1)));
            QVERIFY(!folder.isEmpty() && QDir().mkpath(folder));
            QImage picture(64, 36, QImage::Format_RGBA8888);
            picture.fill(colour);
            QFile done(folder + "/done");
            QVERIFY(picture.save(folder + "/frame_00000.png") && done.open(QIODevice::WriteOnly));
        }
        const OGrafJob slowJob = ografClipJob(slow, 64, 36, 25, 1);
        const std::string seen = ografCacheFolder(slowJob);
        QVERIFY(isAll(shown(slow), 1, 0) && isAll(shown(other), 0, 1));
        const uint64_t jobs = ografClipJobsMade();
        QTest::qWait(2100);  // (a look is good for two seconds)
        std::mutex m;
        std::condition_variable cv;
        bool looking = false, let = false;
        ografFolderLook() = [&](const std::string& manifest) {
            if (manifest.find("/slow/") == std::string::npos) return;
            std::unique_lock l(m);
            looking = true;
            cv.notify_all();
            cv.wait_for(l, std::chrono::seconds(30), [&] { return let; });
        };
        Image again, meanwhile, another;
        std::thread looker([&] { again = shown(slow); });
        {
            std::unique_lock l(m);
            cv.wait_for(l, std::chrono::seconds(30), [&] { return looking; });
        }
        // (on a thread of its own, so a wait that never ends fails the test rather than holds it)
        std::atomic<int> done{0};
        std::string folder;
        std::thread frames([&] {
            another = shown(other);
            ++done;
            meanwhile = shown(slow);
            ++done;
            folder = ografCacheFolder(slowJob);
            ++done;
        });
        QElapsedTimer t;
        t.start();
        while (done < 3 && t.elapsed() < 15000) QThread::msleep(5);
        const int before = done;
        {
            std::lock_guard l(m);
            let = true;
        }
        cv.notify_all();
        looker.join();
        frames.join();
        QVERIFY(looking);
        QCOMPARE(before, 3);
        QVERIFY(isAll(another, 0, 1) && isAll(meanwhile, 1, 0) && isAll(again, 1, 0) && folder == seen);
        QCOMPARE(ografClipJobsMade(), jobs);  // (nothing had changed: none made again)
        // A file of the graphic's changed: seen at the next look, however many threads ask at once, and made again.
        ografFolderLook() = nullptr;
        QFile more(dir.filePath("slow/style.css"));
        QVERIFY(more.open(QIODevice::WriteOnly) && more.write("a{}") == 3);
        more.close();
        QTest::qWait(2100);
        const QString changed = QString::fromStdString(ografCacheFolder(slowJob));
        QVERIFY(changed.toStdString() != seen && QDir().mkpath(changed));
        QImage recoloured(64, 36, QImage::Format_RGBA8888);
        recoloured.fill(Qt::blue);
        QFile ready(changed + "/done");
        QVERIFY(recoloured.save(changed + "/frame_00000.png") && ready.open(QIODevice::WriteOnly));
        std::vector<Image> all(6);
        std::vector<std::thread> threads;
        for (Image& i : all) threads.emplace_back([&i, &shown, &slow] { i = shown(slow); });
        for (std::thread& each : threads) each.join();
        for (const Image& i : all) QVERIFY(isAll(i, 0, 1));
    }

    // H-3: LiveOrigin rejects non-media extensions and symlink escapes outside its canonical root,
    // and MCP streaming.live serve refuses non-empty folders or unconfigured 0.0.0.0 binds.
    void liveOriginSecurityHardening() {
        QTemporaryDir root, outside;
        QVERIFY(root.isValid() && outside.isValid());
        auto writeFile = [](const QString& p, const QByteArray& data) {
            QFile f(p);
            return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
        };
        QVERIFY(writeFile(root.filePath("index.m3u8"), "#EXTM3U\n#EXT-X-VERSION:7\n"));
        QVERIFY(writeFile(root.filePath("secret.txt"), "top-secret"));
        QVERIFY(writeFile(root.filePath("config.json"), "{\"key\":\"secret\"}"));
        QVERIFY(writeFile(outside.filePath("escape.m3u8"), "#EXTM3U\noutside\n"));
#ifndef _WIN32
        QCOMPARE(::symlink(QFile::encodeName(outside.filePath("escape.m3u8")).constData(),
                           QFile::encodeName(root.filePath("link.m3u8")).constData()), 0);
        QCOMPARE(::symlink(QFile::encodeName(outside.path()).constData(),
                           QFile::encodeName(root.filePath("sub")).constData()), 0);
#endif
        LiveOrigin origin;
        std::string err;
        QVERIFY2(origin.start(root.path().toStdString(), 0, nullptr, &err, "127.0.0.1", 0.5), err.c_str());
        auto statusOf = [&](const QByteArray& reqPath) {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, quint16(origin.port()));
            if (!s.waitForConnected(5000)) return 0;
            s.write("GET " + reqPath + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
            s.flush();
            QByteArray in;
            QElapsedTimer t;
            t.start();
            while (!in.contains("\r\n") && t.elapsed() < 5000 && (s.waitForReadyRead(200) || s.bytesAvailable() > 0)) in += s.readAll();
            return in.left(in.indexOf("\r\n")).split(' ').value(1).toInt();
        };
        QCOMPARE(statusOf("/index.m3u8"), 200);
        QCOMPARE(statusOf("/secret.txt"), 404);
        QCOMPARE(statusOf("/config.json"), 404);
        QCOMPARE(statusOf("/../escape.m3u8"), 404);
#ifndef _WIN32
        QCOMPARE(statusOf("/link.m3u8"), 404);
        QCOMPARE(statusOf("/sub/escape.m3u8"), 404);
#endif
        origin.stop();

        McpServer mcp;
        auto callRender = [&](const QString& outDir, const QJsonObject& liveObj) {
            const QJsonObject req{
                {"jsonrpc", "2.0"},
                {"id", 1},
                {"method", "tools/call"},
                {"params", QJsonObject{{"name", "montage_render"},
                                       {"arguments", QJsonObject{{"output", outDir},
                                                                 {"streaming", QJsonObject{{"live", liveObj}}}}}}}};
            const auto lines = mcp.handle(QJsonDocument(req).toJson(QJsonDocument::Compact).toStdString());
            return QJsonDocument::fromJson(QByteArray::fromStdString(lines.back())).object().value("result").toObject();
        };
        // Non-empty directory refused when serve=true.
        QVERIFY(callRender(root.path(), QJsonObject{{"url", "testsrc2=size=160x90:rate=25"}, {"device", "lavfi"}, {"seconds", 2}, {"serve", true}})
                    .value("isError")
                    .toBool());
        // A folder an earlier package was made in may be used again; one with anything else in it may not (all of it would
        // be served).
        {
            const QDir used(root.filePath("used"));
            QVERIFY(used.mkpath("video_0"));
            auto put = [&](const char* name) {
                QFile f(used.filePath(QString::fromLatin1(name)));
                return f.open(QIODevice::WriteOnly) && f.write("x") == 1;
            };
            QVERIFY(streamingPackageFolder(root.filePath("not-there").toStdString()));
            for (const char* name : {"master.m3u8", "manifest.mpd", "video_0/init.mp4", "video_0/seg1.m4s", "video_0/playlist.m3u8"}) QVERIFY(put(name));
            QVERIFY(streamingPackageFolder(used.path().toStdString()));
            QVERIFY(put(".montage-package"));  // (the record an exported package keeps beside its files)
            QVERIFY(streamingPackageFolder(used.path().toStdString()));
            QVERIFY(put("video_0/notes.txt"));
            QVERIFY(!streamingPackageFolder(used.path().toStdString()));
            QVERIFY(QFile::remove(used.filePath("video_0/notes.txt")) && put("secret.txt"));
            QVERIFY(!streamingPackageFolder(used.path().toStdString()));
        }
        // 0.0.0.0 refused over MCP unless MONTAGE_MCP_LIVE_ALLOW_LAN=1.
        qunsetenv("MONTAGE_MCP_LIVE_ALLOW_LAN");
        QVERIFY(callRender(root.filePath("brand-new"),
                           QJsonObject{{"url", "testsrc2=size=160x90:rate=25"}, {"device", "lavfi"}, {"seconds", 2}, {"serve", true}, {"address", "0.0.0.0"}})
                    .value("isError")
                    .toBool());
    }

    // Each rendition's playlist asked for by a blocking reload (or as a delta update) is that rendition's, and as it is now:
    // the answer is read once to see whether it has the segment asked for, and again to send it.
    void liveOriginBlockingReloadsAreEachPlaylistsOwn() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        auto playlist = [](const QByteArray& of, int segments) {
            QByteArray text = "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXT-X-SERVER-CONTROL:CAN-BLOCK-RELOAD=YES,CAN-SKIP-UNTIL=6.0\n#EXT-X-MEDIA-SEQUENCE:1\n## " + of + "\n";
            for (int k = 1; k <= segments; ++k) text += "#EXTINF:1.00000,\nseg" + QByteArray::number(k) + ".m4s\n";
            return text;
        };
        auto put = [&](const QByteArray& of, int segments) {
            QFile f(root.filePath(QString::fromLatin1(of) + "/playlist.m3u8"));
            const QByteArray text = playlist(of, segments);
            return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
        };
        for (const char* of : {"video", "audio", "text"}) QVERIFY(QDir(root.path()).mkpath(QString::fromLatin1(of)) && put(of, 2));
        LiveOrigin origin;
        std::string err;
        QVERIFY2(origin.start(root.path().toStdString(), 0, nullptr, &err, "127.0.0.1", 0.5), err.c_str());
        auto body = [&](const QByteArray& path) {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, quint16(origin.port()));
            if (!s.waitForConnected(5000)) return QByteArray("not connected");
            s.write("GET /" + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
            QByteArray in;
            while (s.state() == QAbstractSocket::ConnectedState && s.waitForReadyRead(5000)) in += s.readAll();
            in += s.readAll();
            return in.mid(in.indexOf("\r\n\r\n") + 4);
        };
        for (int segments = 2; segments <= 4; ++segments) {
            for (const QByteArray of : {"video", "audio", "text"}) QVERIFY(put(of, segments));
            for (const QByteArray of : {"video", "audio", "text"})
                QCOMPARE(body(of + "/playlist.m3u8?_HLS_msn=" + QByteArray::number(segments)), playlist(of, segments));
        }
        for (const QByteArray of : {"video", "audio", "text"}) {
            QVERIFY(put(of, 12));
            const QByteArray delta = body(of + "/playlist.m3u8?_HLS_msn=12&_HLS_skip=YES");
            QVERIFY2(delta.contains("#EXT-X-SKIP:SKIPPED-SEGMENTS=") && delta.contains("seg12.m4s"), delta.constData());
        }
    }

    // A file of the package changed for a link to another file between being looked at and being read (by anything that
    // can write in the folder, a shared one's other users say): what the link leads to is never sent. On Windows, where
    // links to files take a right of their own, the folder is changed for a link to another, which any user may make.
    void liveOriginFollowsNoLinkPutThereSince() {
        QTemporaryDir root, outside;
        QVERIFY(root.isValid() && outside.isValid());
        auto writeFile = [](const QString& p, const QByteArray& data) {
            QFile f(p);
            return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
        };
        const QByteArray own = "#EXTM3U\n" + QByteArray(2000, 'o');
        const QString secret = outside.filePath("seg1.m4s"), served = root.filePath("video/seg1.m4s");
        QVERIFY(QDir(root.path()).mkpath("video") && writeFile(secret, "top-secret"));
        QVERIFY(writeFile(served, own));
        LiveOrigin origin;
        std::string err;
        QVERIFY2(origin.start(root.path().toStdString(), 0, nullptr, &err, "127.0.0.1", 0.05), err.c_str());
        // The file and a link in turn under one name, as fast as they can be.
        std::atomic<bool> stop{false}, swapped{true};
#ifdef _WIN32
        QProcess make;
        make.setProgram("cmd.exe");
        make.setNativeArguments(QStringLiteral("/c mklink /J \"%1\" \"%2\"")
                                    .arg(QDir::toNativeSeparators(root.filePath(".link")), QDir::toNativeSeparators(outside.path())));
        make.start();
        QVERIFY(make.waitForFinished(30000) && make.exitStatus() == QProcess::NormalExit);
        QVERIFY2(make.exitCode() == 0, make.readAllStandardError().constData());
        std::thread swapper([&, name = std::filesystem::path(root.filePath("video").toStdWString()), link = std::filesystem::path(root.filePath(".link").toStdWString()),
                             away = std::filesystem::path(root.filePath(".video").toStdWString())] {
            // (a folder keeps its name while a file in it is open: tried until it goes, and left as it was at the end)
            auto rename = [](const std::filesystem::path& from, const std::filesystem::path& to) {
                std::error_code failed;
                for (int i = 0; i < 20000; ++i) {
                    std::filesystem::rename(from, to, failed);
                    if (!failed) return true;
                    std::this_thread::yield();
                    if (i > 100) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                return false;
            };
            while (!stop && swapped) swapped = rename(name, away) && rename(link, name) && rename(name, link) && rename(away, name);
        });
#else
        std::thread swapper([&, name = QFile::encodeName(served), to = QFile::encodeName(secret), next = QFile::encodeName(root.filePath("video/.next"))] {
            while (!stop && swapped) {
                swapped = ::symlink(to.constData(), next.constData()) == 0 && ::rename(next.constData(), name.constData()) == 0 &&
                          writeFile(QString::fromLocal8Bit(next), own) && ::rename(next.constData(), name.constData()) == 0;
                std::this_thread::yield();
            }
        });
#endif
        int got = 0, leaked = 0, asked = 0;
        QElapsedTimer t;
        t.start();
        while ((t.elapsed() < 4000 || got == 0) && t.elapsed() < 30000 && !leaked) {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, quint16(origin.port()));
            if (!s.waitForConnected(5000)) break;
            s.write("GET /video/seg1.m4s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
            ++asked;
            QByteArray in;
            while (s.state() == QAbstractSocket::ConnectedState && s.waitForReadyRead(5000)) in += s.readAll();
            in += s.readAll();
            got += in.startsWith("HTTP/1.1 200") && in.endsWith(own);
            leaked += in.contains("top-secret");
        }
        stop = true;
        swapper.join();
        origin.stop();
        QVERIFY(swapped);
        QVERIFY2(leaked == 0 && got > 0, qPrintable(QStringLiteral("%1 of %2 answers held the other file, %3 the package's").arg(leaked).arg(asked).arg(got)));
    }

    // H-4: NMOS omits wildcard CORS on mutating endpoints/preflights, blocks cross-origin writes,
    // and rejects Transfer-Encoding and duplicate Content-Length request smuggling.
    void nmosCorsAndSmugglingHardening() {
        montage::nmos::Node node;
        montage::nmos::NodeOptions no;
        no.address = QStringLiteral("127.0.0.1");
        no.discover = false;
        no.announce = false;
        QString why;
        QVERIFY2(node.start(no, &why), qPrintable(why));
        auto sendRaw = [&](const QByteArray& raw) {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, quint16(node.port()));
            if (!s.waitForConnected(5000)) return QByteArray();
            s.write(raw);
            s.flush();
            QByteArray out;
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < 5000 && s.state() != QAbstractSocket::UnconnectedState) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                out += s.readAll();
                if (s.state() != QAbstractSocket::UnconnectedState) QThread::msleep(5);
            }
            out += s.readAll();
            return out;
        };
        // Read-only GET exposes read-only CORS only (no PATCH/PUT/POST/DELETE).
        const QByteArray getResp = sendRaw("GET /x-nmos/ HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
        QVERIFY2(getResp.startsWith("HTTP/1.1 200 OK"), getResp.constData());
        QVERIFY(getResp.contains("Access-Control-Allow-Methods: GET, HEAD, OPTIONS"));
        QVERIFY(!getResp.contains("PATCH") && !getResp.contains("DELETE"));
        // Preflight requesting PATCH must not return Access-Control-Allow-Origin: *.
        const QByteArray id = node.senderId(0).toString(QUuid::WithoutBraces).toLatin1();
        const QByteArray preflight = sendRaw("OPTIONS /x-nmos/connection/v1.1/single/senders/" + id +
                                             "/staged HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: https://attacker.example\r\n"
                                             "Access-Control-Request-Method: PATCH\r\nConnection: close\r\n\r\n");
        QVERIFY2(!preflight.contains("Access-Control-Allow-Origin"), preflight.constData());
        // Cross-origin PATCH is rejected with 403 and no CORS wildcard.
        const QByteArray body = R"({"master_enable":false,"activation":{"mode":"activate_immediate"}})";
        const QByteArray xPatch = sendRaw("PATCH /x-nmos/connection/v1.1/single/senders/" + id +
                                          "/staged HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: https://attacker.example\r\n"
                                          "Content-Type: application/json\r\nContent-Length: " +
                                          QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        QVERIFY2(xPatch.startsWith("HTTP/1.1 403 Forbidden"), xPatch.constData());
        QVERIFY(!xPatch.contains("Access-Control-Allow-Origin"));
        // AMWA nmos-testing sends Origin: null: preflight advertises NMOS methods/Content-Type while pinning
        // Access-Control-Allow-Origin to the node's own origin (never '*' or 'null'), and JSON writes succeed
        // while simple non-JSON POSTs from sandboxed iframes are still refused with 403.
        const QByteArray selfOrigin = "http://127.0.0.1:" + QByteArray::number(node.port());
        const QByteArray nullPreflight = sendRaw("OPTIONS /x-nmos/connection/v1.1/single/senders/" + id +
                                                 "/staged HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: null\r\n"
                                                 "Access-Control-Request-Method: PATCH\r\n"
                                                 "Access-Control-Request-Headers: Content-Type\r\nConnection: close\r\n\r\n");
        QVERIFY2(nullPreflight.startsWith("HTTP/1.1 200 OK"), nullPreflight.constData());
        QVERIFY2(nullPreflight.contains("Access-Control-Allow-Origin: " + selfOrigin + "\r\n"), nullPreflight.constData());
        QVERIFY(!nullPreflight.contains("Access-Control-Allow-Origin: *"));
        QVERIFY(!nullPreflight.contains("Access-Control-Allow-Origin: null"));
        QVERIFY(nullPreflight.contains("Access-Control-Allow-Headers: Content-Type, Accept"));
        QVERIFY(nullPreflight.contains("PATCH") && nullPreflight.contains("POST") && nullPreflight.contains("PUT"));
        const QByteArray nullJsonPatch = sendRaw("PATCH /x-nmos/connection/v1.1/single/senders/" + id +
                                                 "/staged HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: null\r\n"
                                                 "Content-Type: application/json\r\nContent-Length: " +
                                                 QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        QVERIFY2(nullJsonPatch.startsWith("HTTP/1.1 200 OK"), nullJsonPatch.constData());
        QVERIFY2(nullJsonPatch.contains("Access-Control-Allow-Origin: " + selfOrigin + "\r\n"), nullJsonPatch.constData());
        const QByteArray nullTextPost = sendRaw("POST /x-nmos/connection/v1.1/bulk/senders HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                                "Origin: null\r\nContent-Type: text/plain\r\nContent-Length: 2\r\n"
                                                "Connection: close\r\n\r\n[]");
        QVERIFY2(nullTextPost.startsWith("HTTP/1.1 403 Forbidden"), nullTextPost.constData());
        QVERIFY(!nullTextPost.contains("Access-Control-Allow-Origin"));
        // A routing controller's page elsewhere on the local network may change connections (its browser asks first, and is
        // told so for that page alone): by address, by a name in .local, or by one its addresses show to be local (below).
        const QByteArray controller = "http://192.168.7.20:8010";
        const QByteArray lanPreflight = sendRaw("OPTIONS /x-nmos/connection/v1.1/single/senders/" + id +
                                                "/staged HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: " + controller +
                                                "\r\nAccess-Control-Request-Method: PATCH\r\n"
                                                "Access-Control-Request-Headers: Content-Type\r\nConnection: close\r\n\r\n");
        QVERIFY2(lanPreflight.contains("Access-Control-Allow-Origin: " + controller + "\r\n") && lanPreflight.contains("Vary: Origin") &&
                     lanPreflight.contains("PATCH"),
                 lanPreflight.constData());
        const QByteArray lanPatch = sendRaw("PATCH /x-nmos/connection/v1.1/single/senders/" + id +
                                            "/staged HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: " + controller +
                                            "\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) +
                                            "\r\nConnection: close\r\n\r\n" + body);
        QVERIFY2(lanPatch.startsWith("HTTP/1.1 200 OK") && lanPatch.contains("Access-Control-Allow-Origin: " + controller + "\r\n"),
                 lanPatch.constData());
        using montage::nmos::localNetworkOrigin;
        for (const char* yes : {"http://10.1.2.3", "https://172.31.0.9:8443", "http://169.254.3.4", "http://127.0.0.1:9000", "http://localhost:3000",
                                "http://[fd12::7]:80", "http://[fe80::1]", "http://panel.local:8080"})
            QVERIFY2(localNetworkOrigin(yes, "studio.example"), yes);
        for (const char* no2 : {"http://172.32.0.9", "http://8.8.8.8", "http://192.169.0.1", "http://[2001:db8::1]", "https://attacker.example",
                                "https://studio.example.attacker.example", "https://notstudio.example", "https://local.attacker.example", "null", "",
                                "file://", "http://user@10.1.2.3", "http://10.1.2.3/page"})
            QVERIFY2(!localNetworkOrigin(no2, "studio.example", {QHostAddress("10.0.0.9")}), no2);
        QVERIFY(!localNetworkOrigin("https://attacker.example", "example", {QHostAddress("10.0.0.9")}));  // (a domain that is no one's own)
        // Announced at the network's address, the APIs are also found on 127.0.0.1 by a controller on this computer.
        for (const QHostAddress& a : QNetworkInterface::allAddresses()) {
            if (a.protocol() != QAbstractSocket::IPv4Protocol || a.isLoopback()) continue;
            montage::nmos::Node other;
            no.address = a.toString();
            QVERIFY2(other.start(no, &why), qPrintable(why));
            for (const QHostAddress& at : {a, QHostAddress(QHostAddress::LocalHost)}) {
                QTcpSocket s;
                s.connectToHost(at, quint16(other.port()));
                QVERIFY2(s.waitForConnected(5000), qPrintable(at.toString() + ": " + s.errorString()));
                s.write("GET /x-nmos/ HTTP/1.1\r\nHost: here\r\nConnection: close\r\n\r\n");
                QByteArray got;
                QTRY_VERIFY_WITH_TIMEOUT((got += s.readAll()).contains("\r\n\r\n"), 5000);
                QVERIFY2(got.startsWith("HTTP/1.1 200 OK"), got.constData());
            }
            other.stop();
            break;
        }
        // Transfer-Encoding and duplicate Content-Length are rejected with 400 Bad Request.
        const QByteArray teResp = sendRaw("GET /x-nmos/ HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n");
        QVERIFY2(teResp.startsWith("HTTP/1.1 400 Bad Request"), teResp.constData());
        const QByteArray dupCl = sendRaw("POST /x-nmos/connection/v1.1/bulk/senders HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                         "Content-Length: 2\r\nContent-Length: 2\r\n\r\n[]");
        QVERIFY2(dupCl.startsWith("HTTP/1.1 400 Bad Request"), dupCl.constData());
        node.stop();
    }

    // A search domain is often an organisation's public one (a university's), its web servers holding pages by many
    // hands: a page from a name in it, or from a name without dots, which the same servers answer to, may change the
    // Node's connections only when every address of that name is on the local network. The browser is told the same.
    void nmosPagesByNameOnlyWhenLocal() {
        using montage::nmos::localNetworkOrigin;
        const QHostAddress near("10.20.30.40"), far("203.0.113.80");
        for (const char* page : {"http://router", "https://nmos.studio.example", "http://studio.example:8080"}) {
            QVERIFY2(!localNetworkOrigin(page, "studio.example"), page);  // (its addresses not known: not shown to be local)
            QVERIFY2(localNetworkOrigin(page, "studio.example", {near}), page);
            QVERIFY2(!localNetworkOrigin(page, "studio.example", {far}), page);
            QVERIFY2(!localNetworkOrigin(page, "studio.example", {near, far}), page);
        }
        // (a facility whose machines have public addresses: those on a subnet this computer is on are near)
        for (const QNetworkInterface& i : QNetworkInterface::allInterfaces())
            for (const QNetworkAddressEntry& e : i.addressEntries())
                if ((i.flags() & QNetworkInterface::IsUp) && e.ip().protocol() == QAbstractSocket::IPv4Protocol && e.prefixLength() >= 16)
                    QVERIFY2(montage::nmos::onLocalNetwork(e.ip()), qPrintable(e.ip().toString()));
        QVERIFY(!montage::nmos::onLocalNetwork(far) && montage::nmos::onLocalNetwork(QHostAddress("::ffff:10.1.2.3")));

        montage::nmos::Node node;
        QStringList asked;
        node.lookUp = [&](const QString& name, std::function<void(const QList<QHostAddress>&)> found) {
            asked << name;
            const QList<QHostAddress> at = name == QLatin1String("www.campus.example") ? QList<QHostAddress>{far}
                                           : name == QLatin1String("nowhere")          ? QList<QHostAddress>{}
                                                                                       : QList<QHostAddress>{near};
            QTimer::singleShot(150, &node, [found, at] { found(at); });
        };
        montage::nmos::NodeOptions no;
        no.address = QStringLiteral("127.0.0.1");
        no.domain = QStringLiteral("campus.example");
        no.discover = no.announce = false;
        QString why;
        QVERIFY2(node.start(no, &why), qPrintable(why));
        const QByteArray staged = "/x-nmos/connection/v1.1/single/senders/" + node.senderId(0).toString(QUuid::WithoutBraces).toLatin1() + "/staged";
        const QByteArray body = R"({"master_enable":false})";
        auto request = [&](const QByteArray& method, const QByteArray& origin, const QByteArray& connection) {
            return method + " " + staged + " HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: " + origin +
                   (method == "OPTIONS" ? QByteArray("\r\nAccess-Control-Request-Method: PATCH")
                                        : "\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size())) +
                   "\r\nConnection: " + connection + "\r\n\r\n" + (method == "OPTIONS" ? QByteArray() : body);
        };
        // What one connection answers to `raw`, until the Node closes it.
        auto ask = [&](const QByteArray& raw) {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, quint16(node.port()));
            if (!s.waitForConnected(5000)) return QByteArray();
            s.write(raw);
            QByteArray out;
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < 10000 && s.state() != QAbstractSocket::UnconnectedState) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                out += s.readAll();
                QThread::msleep(2);
            }
            return out + s.readAll();
        };
        for (const char* page : {"https://www.campus.example", "http://nowhere"}) {
            const QByteArray refused = ask(request("PATCH", page, "close")), preflight = ask(request("OPTIONS", page, "close"));
            QVERIFY2(refused.startsWith("HTTP/1.1 403 Forbidden") && !refused.contains("Access-Control-Allow-Origin"), refused.constData());
            QVERIFY2(!preflight.contains("Access-Control-Allow-Origin") && !preflight.contains("PATCH"), preflight.constData());
        }
        for (const QByteArray page : {"https://nmos.campus.example", "http://router:8010"}) {
            const QByteArray preflight = ask(request("OPTIONS", page, "close")), done = ask(request("PATCH", page, "close"));
            QVERIFY2(preflight.contains("Access-Control-Allow-Origin: " + page + "\r\n") && preflight.contains("PATCH"), preflight.constData());
            QVERIFY2(done.startsWith("HTTP/1.1 200 OK") && done.contains("Access-Control-Allow-Origin: " + page + "\r\n"), done.constData());
        }
        // Each name asked for once, however many requests came from it; none for an address or a page from elsewhere.
        QCOMPARE(asked, QStringList({"www.campus.example", "nowhere", "nmos.campus.example", "router"}));
        QVERIFY(ask(request("PATCH", "https://attacker.example", "close")).startsWith("HTTP/1.1 403"));
        QVERIFY(ask(request("PATCH", "http://192.168.7.20", "close")).startsWith("HTTP/1.1 200"));
        QCOMPARE(asked.size(), 4);
        // Requests sent one behind another while the name is being looked up are answered in turn, none lost; a connection
        // that goes meanwhile takes nothing with it.
        {
            QTcpSocket gone;
            gone.connectToHost(QHostAddress::LocalHost, quint16(node.port()));
            QVERIFY(gone.waitForConnected(5000));
            gone.write(request("PATCH", "http://desk", "keep-alive"));
            QTRY_VERIFY_WITH_TIMEOUT(asked.contains("desk"), 5000);
            gone.abort();
        }
        const QByteArray three = ask(request("PATCH", "http://desk", "keep-alive") + request("OPTIONS", "http://desk", "keep-alive") +
                                     request("PATCH", "https://www.campus.example", "close"));
        QVERIFY2(three.count("HTTP/1.1 200 OK") == 2 && three.count("HTTP/1.1 403 Forbidden") == 1 &&
                     three.indexOf("200 OK") < three.indexOf("403 Forbidden"),
                 three.constData());
        // Stopped with a name still being looked up: its answer comes to nothing.
        QTcpSocket held;
        held.connectToHost(QHostAddress::LocalHost, quint16(node.port()));
        QVERIFY(held.waitForConnected(5000));
        held.write(request("PATCH", "http://late", "close"));
        QTRY_VERIFY_WITH_TIMEOUT(asked.contains("late"), 5000);
        node.stop();
        QTest::qWait(250);
    }

    // A controller shown in a browser over a VPN, or from another subnet with public addresses, is not on the local
    // network as far as anyone can tell: its page's address, given by the user, lets it change connections, that address
    // whole and no other. A private network laid over others, which numbers its machines from 100.64.0.0/10, is near
    // where this computer is on it.
    void nmosAllowedControllers() {
        using montage::nmos::controllerOrigin;
        using montage::nmos::onLocalNetwork;
        const std::pair<const char*, const char*> typed[] = {
            {"https://controller.example:8443", "https://controller.example:8443"}, {" HTTP://Controller.Example/ ", "http://controller.example"},
            {"https://controller.example:443/routing?x=1", "https://controller.example"}, {"http://controller.example:443", "http://controller.example:443"},
            {"http://203.0.113.80:8010", "http://203.0.113.80:8010"}, {"http://[2001:DB8:0:2::5]:80", "http://[2001:db8:0:2::5]"},
            {"null", ""}, {"*", ""}, {"https://*.example", ""}, {"https://*", ""}, {"controller.example", ""}, {"controller.example:8443", ""},
            {"ftp://controller.example", ""}, {"https://me@controller.example", ""}, {"https://", ""}, {"", ""}};
        for (const auto& [page, origin] : typed) QCOMPARE(controllerOrigin(QString::fromLatin1(page)), QString::fromLatin1(origin));

        const QHostAddress peer("100.101.1.2");
        const montage::nmos::OwnSubnet vpn{QHostAddress("100.64.0.5"), 32}, lan{QHostAddress("192.0.2.7"), 24};
        QVERIFY(onLocalNetwork(peer, {lan, vpn}));
        QVERIFY(!onLocalNetwork(peer, {lan}));  // (a provider's customer, somewhere)
        QVERIFY(!onLocalNetwork(peer, {{QHostAddress("100.64.0.5"), 32, true}}));   // (this computer's own line to such a provider)
        QVERIFY(!onLocalNetwork(peer, {{QHostAddress("100.64.0.5"), 24}}));          // (and a subnet of its, but for that subnet)
        QVERIFY(onLocalNetwork(QHostAddress("100.64.0.9"), {{QHostAddress("100.64.0.5"), 24}}));
        QVERIFY(!onLocalNetwork(QHostAddress("203.0.113.80"), {lan, vpn}) && !onLocalNetwork(QHostAddress("100.128.0.1"), {vpn}));
        QVERIFY(!montage::nmos::localNetworkOrigin("http://100.101.1.2", "studio.example", {peer}));  // (by number: only when allowed)

        montage::nmos::Node node;
        QStringList asked;
        const QList<QHostAddress> routed{QHostAddress("10.0.2.5"), QHostAddress("2001:db8:0:2::5")};
        node.lookUp = [&](const QString& name, std::function<void(const QList<QHostAddress>&)> found) {
            asked << name;
            found(routed);
        };
        montage::nmos::NodeOptions no;
        no.address = QStringLiteral("127.0.0.1");
        no.domain = QStringLiteral("studio.example");
        no.discover = no.announce = false;
        const QByteArray body = R"({"master_enable":false})";
        auto ask = [&](const QByteArray& method, const QByteArray& origin) {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, quint16(node.port()));
            if (!s.waitForConnected(5000)) return QByteArray();
            s.write(method + " /x-nmos/connection/v1.1/single/senders/" + node.senderId(0).toString(QUuid::WithoutBraces).toLatin1() +
                    "/staged HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: " + origin +
                    (method == "OPTIONS" ? QByteArray("\r\nAccess-Control-Request-Method: PATCH\r\n")
                                         : "\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n") +
                    "Connection: close\r\n\r\n" + (method == "OPTIONS" ? QByteArray() : body));
            QByteArray out;
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < 10000 && s.state() != QAbstractSocket::UnconnectedState) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                out += s.readAll();
                QThread::msleep(2);
            }
            return out + s.readAll();
        };
        // Not allowed: refused, and the answer and the log say which page, why, and what to do for a controller's.
        QString why;
        QVERIFY2(node.start(no, &why), qPrintable(why));
        static QStringList logged;
        logged.clear();
        const auto before = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& m) { logged << m; });
        const QByteArray preflight = ask("OPTIONS", "http://nmos.studio.example"), refused = ask("PATCH", "http://nmos.studio.example"),
                         number = ask("PATCH", "http://203.0.113.80:8010"), other = ask("PATCH", "https://elsewhere.example");
        qInstallMessageHandler(before);
        QVERIFY2(!preflight.contains("Access-Control-Allow-Origin: http://nmos.studio.example"), preflight.constData());
        for (const auto& [answer, page] : {std::pair{refused, "http://nmos.studio.example"}, std::pair{number, "http://203.0.113.80:8010"},
                                           std::pair{other, "https://elsewhere.example"}}) {
            QVERIFY2(answer.startsWith("HTTP/1.1 403") && answer.contains(page) && answer.contains("allowed controller") && answer.contains("--allow-controller"),
                     answer.constData());
            QCOMPARE(logged.filter(QString::fromLatin1(page)).size(), 1);  // (once, for the preflight and the request)
        }
        node.stop();
        // Allowed: let in, without its name being looked up; another port, scheme or name is not.
        asked.clear();
        no.allowedControllers = {"http://nmos.studio.example/", "http://203.0.113.80:8010", "https://elsewhere.example:8443/routing"};
        QVERIFY2(node.start(no, &why), qPrintable(why));
        for (const QByteArray page : {"http://nmos.studio.example", "http://203.0.113.80:8010", "https://elsewhere.example:8443"}) {
            const QByteArray may = ask("OPTIONS", page), done = ask("PATCH", page);
            QVERIFY2(may.contains("Access-Control-Allow-Origin: " + page + "\r\n") && may.contains("PATCH"), may.constData());
            QVERIFY2(done.startsWith("HTTP/1.1 200 OK") && done.contains("Access-Control-Allow-Origin: " + page + "\r\n"), done.constData());
        }
        QVERIFY2(asked.isEmpty(), qPrintable(asked.join(' ')));
        for (const char* page : {"https://nmos.studio.example", "http://nmos.studio.example:8080", "http://www.studio.example", "http://203.0.113.80",
                                 "https://elsewhere.example", "https://a.elsewhere.example:8443", "https://elsewhere.example:8443/routing", "https://*"}) {
            const QByteArray answer = ask("PATCH", page);
            QVERIFY2(answer.startsWith("HTTP/1.1 403"), page);
        }
        node.stop();
        // What is not a page's address is said, not passed over.
        for (const char* wrong : {"*", "null", "controller.example", "https://*.example"}) {
            no.allowedControllers = {"http://nmos.studio.example", wrong};
            why.clear();
            QVERIFY2(!node.start(no, &why) && !node.running() && why.contains(wrong), wrong);
        }
    }

    // H-5: FarmWire delimits proof inputs, enforces pre-auth frame size caps, FarmServer rate-limits
    // auth failures per IP, and farmServerKey writes owner-only keys.
    void farmServerWireAndAuthHardening() {
        // Delimiter prevents nonce/client boundary collision.
        QVERIFY(farmwire::proof("secret", "ab", "cd") != farmwire::proof("secret", "a", "bcd"));
        // Pre-auth takeFrame rejects oversized header and any non-zero payload.
        {
            QByteArray buf;
            char len[4];
            qToBigEndian<quint32>(quint32(farmwire::kMaxPreAuthHeader + 1), len);
            buf.append(len, 4);
            QJsonObject h;
            QByteArray p;
            bool bad = false;
            QVERIFY(!farmwire::takeFrame(buf, &h, &p, &bad, farmwire::kMaxPreAuthHeader, farmwire::kMaxPreAuthPayload));
            QVERIFY(bad);
        }
        {
            QByteArray buf = farmwire::frame({{"op", "auth"}}, QByteArray(16, 'x'));
            QJsonObject h;
            QByteArray p;
            bool bad = false;
            QVERIFY(!farmwire::takeFrame(buf, &h, &p, &bad, farmwire::kMaxPreAuthHeader, farmwire::kMaxPreAuthPayload));
            QVERIFY(bad);
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        FarmServerOptions so;
        so.database = dir.filePath("farm.db").toStdString();
        so.address = "127.0.0.1";
        so.port = 0;
        so.watch = false;
        FarmServerThread server;
        std::string err;
        QVERIFY2(server.start(so, &err), err.c_str());
#ifndef _WIN32
        const QFileDevice::Permissions perms = QFileInfo(dir.filePath("farm.db.key")).permissions();
        QVERIFY(!(perms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther)));
#endif
        auto readFrame = [](QTcpSocket& s, QByteArray& buf, QJsonObject* hdr) {
            QByteArray payload;
            bool bad = false;
            QElapsedTimer t;
            t.start();
            while (!farmwire::takeFrame(buf, hdr, &payload, &bad)) {
                if (bad || t.elapsed() > 5000) return false;
                if (!s.waitForReadyRead(200) && s.state() != QAbstractSocket::ConnectedState && s.bytesAvailable() == 0) return false;
                buf += s.readAll();
            }
            return true;
        };
        // Pre-auth oversized header length prefix is immediately rejected.
        {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, quint16(server.port()));
            QVERIFY(s.waitForConnected(5000));
            QByteArray buf;
            QJsonObject hello, resp;
            QVERIFY(readFrame(s, buf, &hello));
            char huge[4];
            qToBigEndian<quint32>(quint32(65536), huge);
            s.write(huge, 4);
            s.flush();
            QVERIFY(readFrame(s, buf, &resp));
            QVERIFY(!resp.value("ok").toBool());
        }
        // Per-IP auth failure rate limiting blocks repeated wrong proofs.
        bool rateLimited = false;
        for (int attempt = 0; attempt < 12; ++attempt) {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, quint16(server.port()));
            QVERIFY(s.waitForConnected(5000));
            QByteArray buf;
            QJsonObject hello, resp;
            QVERIFY(readFrame(s, buf, &hello));
            s.write(farmwire::frame({{"op", "auth"}, {"version", farmwire::kVersion}, {"client", "brute"}, {"proof", QString(64, '0')}}));
            s.flush();
            QVERIFY(readFrame(s, buf, &resp));
            QVERIFY(!resp.value("ok").toBool());
            if (resp.value("error").toString().contains(QStringLiteral("too many"))) {
                rateLimited = true;
                break;
            }
        }
        QVERIFY(rateLimited);
        server.stop();
    }

    // H-7: FarmService rejects path traversal in service names and CR/LF directive injection.
    void farmServiceValidationHardening() {
        FarmService valid;
        valid.name = "montage-node";
        valid.description = "Montage render node";
        valid.program = "/usr/bin/montage-cli";
        valid.arguments = {"node", "montage-farm://secretkey@127.0.0.1:7451"};
        const FarmServiceFiles okFiles = farmServiceFiles(valid);
        QVERIFY(!okFiles.where.empty() && !okFiles.definition.empty());
#if defined(Q_OS_LINUX)
        // Review of d332fdf: a key chosen by hand reached a systemd service changed (a backslash dropped, quotes round it
        // taken away), and the farm refused the node for ever. It is written as systemd reads it back.
        QCOMPARE(okFiles.environment, std::string("MONTAGE_FARM_KEY=\"secretkey\"\n"));
        FarmService chosen = valid;
        QUrl at(QStringLiteral("montage-farm://127.0.0.1:7451"));
        at.setUserName(QStringLiteral("\"pa\\ss $w`rd%h\""), QUrl::DecodedMode);
        chosen.arguments = {"node", at.toString(QUrl::FullyEncoded).toStdString()};
        const std::string written = "MONTAGE_FARM_KEY=\"\\\"pa\\\\ss \\$w\\`rd%h\\\"\"\n";
        QCOMPARE(farmServiceFiles(chosen).environment, written);
#endif

        for (const char* badName : {"", "../evil", "a/b", "a\\b", "..", ".hidden", "-flag", "bad name", "line\nbreak"}) {
            FarmService s = valid;
            s.name = badName;
            QVERIFY2(farmServiceFiles(s).definition.empty(), badName);
            std::string err;
            QVERIFY2(!installFarmService(s, &err) && !err.empty(), badName);
            err.clear();
            QVERIFY2(!removeFarmService(badName, false, &err) && !err.empty(), badName);
        }
        {
            FarmService s = valid;
            s.description = "Node\nExecStartPre=/bin/sh -c id";
            QVERIFY(farmServiceFiles(s).definition.empty());
            std::string err;
            QVERIFY(!installFarmService(s, &err));
        }
        {
            FarmService s = valid;
            s.arguments.push_back("--name\r\nExecStartPre=/bin/evil");
            QVERIFY(farmServiceFiles(s).definition.empty());
            std::string err;
            QVERIFY(!installFarmService(s, &err));
        }
    }
};

QTEST_MAIN(TestLive)
#include "test_live.moc"
