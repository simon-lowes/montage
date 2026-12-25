#include "St2110Bypass.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#if defined(__linux__) && __has_include(<linux/if_xdp.h>)
#define MONTAGE_AF_XDP 1
#include <arpa/inet.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <ifaddrs.h>
#include <linux/if_xdp.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sstream>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#ifndef AF_XDP
#define AF_XDP 44
#endif
#ifndef SOL_XDP
#define SOL_XDP 283
#endif
#endif

namespace montage::st2110::bypass {

bool stillQueued(uint32_t producer, uint32_t consumer, const std::vector<uint64_t>& free, uint64_t frame) {
    return consumer != producer && std::find(free.begin(), free.end(), frame) == free.end();
}

#ifndef MONTAGE_AF_XDP

bool supported(std::string* why) {
    if (why) *why = "Kernel bypass (AF_XDP) is only on Linux";
    return false;
}
struct Queue::Impl {};
Queue::Queue() = default;
Queue::~Queue() = default;
bool Queue::open(const std::string&, const std::string&, std::string* why) { return supported(why); }
int Queue::addRoute(const std::string&, int, const std::string&, int, int, int, const std::function<void()>&, std::string* why) {
    supported(why);
    return -1;
}
Queue::Result Queue::send(int, const uint8_t*, size_t) { return Result::Failed; }
std::string Queue::interfaceName() const { return {}; }
bool Queue::zeroCopy() const { return false; }
int64_t Queue::sent() const { return 0; }
std::vector<uint64_t> Queue::freeFrames() const { return {}; }
size_t Queue::maxPayload() const { return 0; }

#else

namespace {

constexpr uint32_t kFrameSize = 2048;  // (a packet's room in the packet memory: aligned chunks of 2 KB)
constexpr uint32_t kFrames = 2048;     // (4 MB in all: within the memory a user may lock by default on most systems)
constexpr uint32_t kRing = 1024;       // (the transmit and completion rings' entries)
constexpr size_t kHeaders = 14 + 20 + 8;

uint16_t checksum(const uint8_t* p, size_t n) {
    uint32_t s = 0;
    for (size_t i = 0; i + 1 < n; i += 2) s += uint32_t(p[i]) << 8 | p[i + 1];
    if (n & 1) s += uint32_t(p[n - 1]) << 8;
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return uint16_t(~s);
}

std::string readLine(const std::string& path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

bool parseMac(const std::string& text, uint8_t out[6]) {
    unsigned v[6];
    if (std::sscanf(text.c_str(), "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; ++i) out[i] = uint8_t(v[i]);
    return true;
}

// The interface that has this IPv4 address (network order), and whether it is the loopback.
std::string interfaceWith(in_addr a, bool* loopback) {
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return {};
    std::string name;
    for (ifaddrs* i = list; i; i = i->ifa_next)
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr == a.s_addr) {
            name = i->ifa_name;
            if (loopback) *loopback = (i->ifa_flags & IFF_LOOPBACK) != 0;
            break;
        }
    freeifaddrs(list);
    return name;
}

// The address routing picks to reach `to` from this computer.
bool routedFrom(in_addr to, in_addr& out) {
    const int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(9);
    a.sin_addr = to;
    sockaddr_in local{};
    socklen_t len = sizeof local;
    const bool ok = ::connect(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0 && ::getsockname(s, reinterpret_cast<sockaddr*>(&local), &len) == 0;
    ::close(s);
    if (ok) out = local.sin_addr;
    return ok && local.sin_addr.s_addr != 0;
}

// The next hop towards `to` on interface `name`: its gateway where the routing table gives one, else `to` itself.
in_addr nextHop(const std::string& name, in_addr to) {
    std::ifstream f("/proc/net/route");
    std::string line;
    std::getline(f, line);
    uint32_t bestMask = 0;
    bool found = false;
    in_addr hop = to;
    while (std::getline(f, line)) {
        std::istringstream in(line);
        std::string iface;
        unsigned dest = 0, gateway = 0, flags = 0, refs = 0, use = 0, metric = 0, mask = 0;
        in >> iface >> std::hex >> dest >> gateway >> flags >> std::dec >> refs >> use >> metric >> std::hex >> mask;
        if (!in || iface != name || !(flags & 1)) continue;  // (RTF_UP)
        // (the table's words are as the kernel holds them: network order read as a host number)
        if ((to.s_addr & mask) != dest) continue;
        const uint32_t bits = __builtin_popcount(mask);
        if (found && bits < __builtin_popcount(bestMask)) continue;
        found = true;
        bestMask = mask;
        hop = (flags & 2) && gateway ? in_addr{gateway} : to;  // (RTF_GATEWAY)
    }
    return hop;
}

// A neighbour's hardware address on `name` from the kernel's table (complete entries only).
bool neighbour(const std::string& name, in_addr hop, uint8_t mac[6]) {
    std::ifstream f("/proc/net/arp");
    std::string line;
    std::getline(f, line);
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &hop, text, sizeof text);
    while (std::getline(f, line)) {
        std::istringstream in(line);
        std::string ip, type, flags, hw, mask, dev;
        in >> ip >> type >> flags >> hw >> mask >> dev;
        if (ip == text && dev == name && (std::strtoul(flags.c_str(), nullptr, 16) & 2) && parseMac(hw, mac)) return true;
    }
    return false;
}

struct Ring {
    uint32_t* producer = nullptr;
    uint32_t* consumer = nullptr;
    uint32_t* flags = nullptr;
    void* descs = nullptr;
    void* map = nullptr;
    size_t mapSize = 0;
};

}  // namespace

bool supported(std::string* why) {
    const int fd = ::socket(AF_XDP, SOCK_RAW | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (why)
            *why = errno == EPERM || errno == EACCES ? "Kernel bypass (AF_XDP) needs CAP_NET_RAW: sending through the system's sockets"
                                                     : std::string("This system has no AF_XDP: ") + std::strerror(errno);
        return false;
    }
    ::close(fd);
    return true;
}

struct Queue::Impl {
    int fd = -1;
    void* umem = nullptr;
    size_t umemSize = size_t(kFrames) * kFrameSize;
    Ring tx, cq, fq;
    std::vector<uint64_t> free;  // packet memory frames not in flight
    uint32_t txCached = 0, cqCached = 0;
    std::string name;
    bool loopback = false, zc = false;
    size_t mtu = 1500;
    uint8_t mac[6] = {};
    in_addr address{};
    struct Route {
        uint8_t headers[kHeaders];
        uint16_t id = 0;
    };
    std::vector<Route> routes;
    int64_t sentCount = 0;

    ~Impl() {
        for (Ring* r : {&tx, &cq, &fq})
            if (r->map) munmap(r->map, r->mapSize);
        if (fd >= 0) ::close(fd);
        if (umem) munmap(umem, umemSize);
    }

    // Frames whose packets the interface has sent, back to the free list.
    void reclaim() {
        const uint32_t produced = __atomic_load_n(cq.producer, __ATOMIC_ACQUIRE);
        const auto* addrs = static_cast<const uint64_t*>(cq.descs);
        while (cqCached != produced) {
            free.push_back(addrs[cqCached & (kRing - 1)] & ~uint64_t(kFrameSize - 1));
            ++cqCached;
        }
        __atomic_store_n(cq.consumer, cqCached, __ATOMIC_RELEASE);
    }
    bool kick() {
        // (the copy mode sends from within this call; with no copy the driver is woken only when the ring asks)
        if (zc && !(__atomic_load_n(tx.flags, __ATOMIC_ACQUIRE) & XDP_RING_NEED_WAKEUP)) return true;
        for (int tries = 0; tries < 50; ++tries) {
            if (::sendto(fd, nullptr, 0, MSG_DONTWAIT, nullptr, 0) >= 0) return true;
            if (errno != EAGAIN && errno != EBUSY && errno != ENOBUFS && errno != EINTR) return false;
            std::this_thread::sleep_for(std::chrono::microseconds(20));
            reclaim();
        }
        return true;  // (still busy: the packets queued go with the next kick)
    }
};

Queue::Queue() = default;
Queue::~Queue() = default;

bool Queue::open(const std::string& interfaceAddress, const std::string& probeTo, std::string* why) {
    auto fail = [&](const std::string& w) {
        if (why) *why = w;
        d_.reset();
        return false;
    };
    if (!supported(why)) return false;
    auto d = std::make_unique<Impl>();
    if (!interfaceAddress.empty()) {
        if (inet_pton(AF_INET, interfaceAddress.c_str(), &d->address) != 1) return fail("Not an IPv4 address: " + interfaceAddress);
    } else {
        in_addr to{};
        if (inet_pton(AF_INET, probeTo.c_str(), &to) != 1 || !routedFrom(to, d->address)) return fail("No route to " + probeTo + " for kernel bypass");
    }
    d->name = interfaceWith(d->address, &d->loopback);
    if (d->name.empty()) return fail("No interface has the address " + interfaceAddress);
    const unsigned index = if_nametoindex(d->name.c_str());
    if (const long mtu = std::atol(readLine("/sys/class/net/" + d->name + "/mtu").c_str()); mtu >= 576) d->mtu = size_t(mtu);
    if (!d->loopback && !parseMac(readLine("/sys/class/net/" + d->name + "/address"), d->mac)) return fail("No hardware address for " + d->name);
    d->fd = ::socket(AF_XDP, SOCK_RAW | SOCK_CLOEXEC, 0);
    if (d->fd < 0) return fail(std::string("Could not make an AF_XDP socket: ") + std::strerror(errno));
    d->umem = mmap(nullptr, d->umemSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (d->umem == MAP_FAILED) {
        d->umem = nullptr;
        return fail("No memory for kernel bypass");
    }
    xdp_umem_reg reg{};
    reg.addr = reinterpret_cast<uint64_t>(d->umem);
    reg.len = d->umemSize;
    reg.chunk_size = kFrameSize;
    reg.headroom = 0;
    if (setsockopt(d->fd, SOL_XDP, XDP_UMEM_REG, &reg, sizeof reg) != 0)
        return fail(errno == ENOMEM || errno == EPERM ? "Kernel bypass's packet memory is more than this user may lock (RLIMIT_MEMLOCK)"
                                                      : std::string("Could not register kernel bypass's packet memory: ") + std::strerror(errno));
    // (a fill ring is needed to bind, though nothing is received: the smallest)
    const int fill = 64, ring = int(kRing);
    if (setsockopt(d->fd, SOL_XDP, XDP_UMEM_FILL_RING, &fill, sizeof fill) != 0 || setsockopt(d->fd, SOL_XDP, XDP_UMEM_COMPLETION_RING, &ring, sizeof ring) != 0 ||
        setsockopt(d->fd, SOL_XDP, XDP_TX_RING, &ring, sizeof ring) != 0)
        return fail(std::string("Could not make kernel bypass's rings: ") + std::strerror(errno));
    xdp_mmap_offsets off{};
    socklen_t ol = sizeof off;
    if (getsockopt(d->fd, SOL_XDP, XDP_MMAP_OFFSETS, &off, &ol) != 0) return fail("Could not find kernel bypass's rings");
    auto mapRing = [&](Ring& r, const xdp_ring_offset& o, size_t entry, uint32_t entries, off_t pgoff) {
        r.mapSize = size_t(o.desc) + entry * entries;
        r.map = mmap(nullptr, r.mapSize, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, d->fd, pgoff);
        if (r.map == MAP_FAILED) {
            r.map = nullptr;
            return false;
        }
        auto* base = static_cast<uint8_t*>(r.map);
        r.producer = reinterpret_cast<uint32_t*>(base + o.producer);
        r.consumer = reinterpret_cast<uint32_t*>(base + o.consumer);
        r.flags = reinterpret_cast<uint32_t*>(base + o.flags);
        r.descs = base + o.desc;
        return true;
    };
    if (!mapRing(d->tx, off.tx, sizeof(xdp_desc), kRing, XDP_PGOFF_TX_RING) || !mapRing(d->cq, off.cr, sizeof(uint64_t), kRing, XDP_UMEM_PGOFF_COMPLETION_RING) ||
        !mapRing(d->fq, off.fr, sizeof(uint64_t), uint32_t(fill), XDP_UMEM_PGOFF_FILL_RING))
        return fail("Could not map kernel bypass's rings");
    // Bound to the interface's first queue: with no copy where the driver can, else with one (any interface).
    sockaddr_xdp sx{};
    sx.sxdp_family = AF_XDP;
    sx.sxdp_ifindex = index;
    sx.sxdp_queue_id = 0;
    sx.sxdp_flags = XDP_ZEROCOPY | XDP_USE_NEED_WAKEUP;
    if (::bind(d->fd, reinterpret_cast<const sockaddr*>(&sx), sizeof sx) == 0) {
        d->zc = true;
    } else {
        sx.sxdp_flags = XDP_COPY | XDP_USE_NEED_WAKEUP;
        if (::bind(d->fd, reinterpret_cast<const sockaddr*>(&sx), sizeof sx) != 0)
            return fail("Could not bind kernel bypass to " + d->name + ": " + std::strerror(errno));
    }
    d->txCached = __atomic_load_n(d->tx.producer, __ATOMIC_ACQUIRE);
    d->cqCached = __atomic_load_n(d->cq.consumer, __ATOMIC_ACQUIRE);
    d->free.reserve(kFrames);
    for (uint32_t i = 0; i < kFrames; ++i) d->free.push_back(uint64_t(kFrames - 1 - i) * kFrameSize);
    d_ = std::move(d);
    return true;
}

int Queue::addRoute(const std::string& source, int sourcePort, const std::string& to, int port, int ttl, int dscp, const std::function<void()>& prime,
                    std::string* why) {
    if (!d_) return -1;
    in_addr dst{}, src = d_->address;
    if (inet_pton(AF_INET, to.c_str(), &dst) != 1) {
        if (why) *why = "Not an IPv4 address: " + to;
        return -1;
    }
    if (!source.empty() && inet_pton(AF_INET, source.c_str(), &src) != 1) {
        if (why) *why = "Not an IPv4 address: " + source;
        return -1;
    }
    Impl::Route r{};
    uint8_t* e = r.headers;
    const uint32_t h = ntohl(dst.s_addr);
    if (d_->loopback) {
        // (the loopback takes any: its own address is all zeros. But a packet put on it from one of its own addresses
        // to another is dropped as impossible by the system's IP layer: such a stream stays on the sockets.)
        if ((ntohl(src.s_addr) >> 24) == 127 && (h >> 24) == 127) {
            if (why) *why = "Kernel bypass does not carry packets from this computer's loopback to itself: sending through the system's sockets";
            return -1;
        }
    } else if ((h >> 28) == 0xE) {
        // A multicast group's address: 01:00:5e and its low 23 bits.
        const uint8_t m[6] = {0x01, 0x00, 0x5e, uint8_t((h >> 16) & 0x7F), uint8_t(h >> 8), uint8_t(h)};
        std::memcpy(e, m, 6);
    } else {
        const in_addr hop = nextHop(d_->name, dst);
        bool found = neighbour(d_->name, hop, e);
        for (int tries = 0; !found && tries < 50; ++tries) {
            if (prime && tries % 10 == 0) prime();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            found = neighbour(d_->name, hop, e);
        }
        if (!found) {
            if (why) *why = "The next hop to " + to + " did not answer (no hardware address for it on " + d_->name + ")";
            return -1;
        }
    }
    std::memcpy(e + 6, d_->mac, 6);
    e[12] = 0x08, e[13] = 0x00;
    uint8_t* ip = e + 14;
    ip[0] = 0x45;
    ip[1] = uint8_t(dscp << 2);
    ip[6] = 0x40;  // (don't fragment; its identification then needs no care)
    ip[8] = uint8_t(std::clamp(ttl, 1, 255));
    ip[9] = 17;
    std::memcpy(ip + 12, &src.s_addr, 4);
    std::memcpy(ip + 16, &dst.s_addr, 4);
    uint8_t* udp = ip + 20;
    udp[0] = uint8_t(sourcePort >> 8), udp[1] = uint8_t(sourcePort);
    udp[2] = uint8_t(port >> 8), udp[3] = uint8_t(port);
    d_->routes.push_back(r);
    return int(d_->routes.size() - 1);
}

Queue::Result Queue::send(int route, const uint8_t* payload, size_t size) {
    if (!d_ || route < 0 || route >= int(d_->routes.size()) || size > maxPayload()) return Result::Failed;
    Impl& d = *d_;
    d.reclaim();
    // (no frame free, or the ring full: the interface is told again and given a moment, as a system queue would be)
    for (int tries = 0; d.free.empty() || d.txCached - __atomic_load_n(d.tx.consumer, __ATOMIC_ACQUIRE) >= kRing; ++tries) {
        if (tries >= 100) return Result::Full;
        if (!d.kick()) return Result::Failed;
        std::this_thread::sleep_for(std::chrono::microseconds(50));
        d.reclaim();
    }
    const uint64_t at = d.free.back();
    d.free.pop_back();
    auto* frame = static_cast<uint8_t*>(d.umem) + at;
    Impl::Route& r = d.routes[size_t(route)];
    std::memcpy(frame, r.headers, kHeaders);
    uint8_t* ip = frame + 14;
    const size_t total = 20 + 8 + size;
    ip[2] = uint8_t(total >> 8), ip[3] = uint8_t(total);
    ip[4] = uint8_t(r.id >> 8), ip[5] = uint8_t(r.id);
    ++r.id;
    const uint16_t sum = checksum(ip, 20);
    ip[10] = uint8_t(sum >> 8), ip[11] = uint8_t(sum);
    uint8_t* udp = ip + 20;
    udp[4] = uint8_t((8 + size) >> 8), udp[5] = uint8_t(8 + size);
    udp[6] = udp[7] = 0;  // (no UDP checksum: IPv4 allows it, and ST 2110 receivers take it)
    std::memcpy(udp + 8, payload, size);
    auto* descs = static_cast<xdp_desc*>(d.tx.descs);
    xdp_desc& desc = descs[d.txCached & (kRing - 1)];
    desc.addr = at;
    desc.len = uint32_t(kHeaders + size);
    desc.options = 0;
    ++d.txCached;
    __atomic_store_n(d.tx.producer, d.txCached, __ATOMIC_RELEASE);
    if (!d.kick()) {
        // (the interface cannot send. A packet left in the ring would go when it can again, late and after being counted
        // lost: taken back when the copy mode, which reads the ring only within the calls that failed, has not read it.
        // With no copy the driver reads it when it likes, so there it stays.)
        if (d.zc) return Result::Failed;
        d.reclaim();
        if (stillQueued(d.txCached, __atomic_load_n(d.tx.consumer, __ATOMIC_ACQUIRE), d.free, at)) {
            --d.txCached;
            __atomic_store_n(d.tx.producer, d.txCached, __ATOMIC_RELEASE);
            d.free.push_back(at);
        }
        return Result::Failed;
    }
    ++d.sentCount;
    return Result::Sent;
}

std::string Queue::interfaceName() const { return d_ ? d_->name : std::string(); }
bool Queue::zeroCopy() const { return d_ && d_->zc; }
int64_t Queue::sent() const { return d_ ? d_->sentCount : 0; }
std::vector<uint64_t> Queue::freeFrames() const {
    if (!d_) return {};
    d_->reclaim();
    return d_->free;
}
size_t Queue::maxPayload() const { return d_ ? std::min<size_t>(kFrameSize - kHeaders, d_->mtu - 28) : 0; }

#endif

}  // namespace montage::st2110::bypass
