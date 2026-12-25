// Montage — Media over QUIC Transport: see Moq.h.
#include "render/Moq.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

#ifdef MONTAGE_WITH_MOQ
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <picoquic.h>
#include <picoquic_internal.h>  // (for two counts of it that need putting right: Subscriber::Impl::creditCut)
#include <picoquic_packet_loop.h>
#include <picotls.h>
#include <picotls/openssl.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif
#endif

namespace montage::moq {

void putVarint(std::vector<uint8_t>& out, uint64_t v) {
    // 1 to 7 bytes: n - 1 leading 1 bits, a 0, then 7n bits of the value; 8 bytes: 0xFE and 56 bits; 9: 0xFF and 64.
    for (int n = 1; n <= 7; ++n)
        if (v < (uint64_t(1) << (7 * n))) {
            out.push_back(uint8_t((0xFF00u >> (n - 1)) & 0xFF) | uint8_t(v >> (8 * (n - 1))));
            for (int i = n - 2; i >= 0; --i) out.push_back(uint8_t(v >> (8 * i)));
            return;
        }
    const int rest = v < (uint64_t(1) << 56) ? 7 : 8;
    out.push_back(rest == 7 ? 0xFE : 0xFF);
    for (int i = rest - 1; i >= 0; --i) out.push_back(uint8_t(v >> (8 * i)));
}

bool getVarint(const uint8_t* p, size_t size, uint64_t& v, size_t& used) {
    if (size == 0) return false;
    int ones = 0;
    while (ones < 8 && (p[0] & (0x80 >> ones))) ++ones;
    const size_t n = ones <= 6 ? size_t(ones) + 1 : ones == 7 ? 8 : 9;
    if (size < n) return false;
    uint64_t x = ones <= 6 ? uint64_t(p[0] & (0x7F >> ones)) : 0;
    for (size_t i = 1; i < n; ++i) x = (x << 8) | p[i];
    v = x;
    used = n;
    return true;
}

namespace {

constexpr size_t kMaxNamespaceParts = 32;  // (the draft's own limit)

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

bool percentDecode(const std::string& in, std::string& out) {
    out.clear();
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] != '%') {
            out += in[i];
            continue;
        }
        if (i + 2 >= in.size() || !std::isxdigit(static_cast<unsigned char>(in[i + 1])) || !std::isxdigit(static_cast<unsigned char>(in[i + 2]))) return false;
        out += char(std::stoi(in.substr(i + 1, 2), nullptr, 16));
        i += 2;
    }
    return true;
}

}  // namespace

bool isAddress(const std::string& url) { return lower(url.substr(0, 7)) == "moqt://"; }

bool parseAddress(const std::string& url, Address& out, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (!isAddress(url)) return fail("A Media over QUIC address starts moqt://");
    std::string rest = url.substr(7), query;
    if (const size_t q = rest.find_first_of("?#"); q != std::string::npos) {
        if (rest[q] == '?') query = rest.substr(q + 1, rest.find('#', q) == std::string::npos ? std::string::npos : rest.find('#', q) - q - 1);
        rest.resize(q);
    }
    const size_t slash = rest.find('/');
    const std::string authority = rest.substr(0, slash);
    Address a;
    a.path = slash == std::string::npos ? std::string() : rest.substr(slash);
    std::string port;
    if (!authority.empty() && authority[0] == '[') {
        const size_t close = authority.find(']');
        if (close == std::string::npos) return fail("The address's IPv6 host has no closing ]");
        a.host = authority.substr(1, close - 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') return fail("The address's port is not a number");
            port = authority.substr(close + 2);
        }
    } else if (const size_t colon = authority.rfind(':'); colon != std::string::npos) {
        a.host = authority.substr(0, colon);
        port = authority.substr(colon + 1);
    } else {
        a.host = authority;
    }
    if (a.host.empty()) return fail("The address names no host: moqt://host:port/namespace/track");
    if (!port.empty()) {
        if (port.size() > 5 || !std::all_of(port.begin(), port.end(), [](unsigned char c) { return std::isdigit(c); }))
            return fail("The address's port is not a number");
        a.port = std::stoi(port);
        if (a.port < 1 || a.port > 65535) return fail("The address's port is out of range");
    }
    std::vector<std::string> parts;
    size_t at = 0;
    while (at < a.path.size()) {
        const size_t next = a.path.find('/', at);
        const std::string piece = a.path.substr(at, next == std::string::npos ? std::string::npos : next - at);
        if (!piece.empty()) {
            std::string decoded;
            if (!percentDecode(piece, decoded) || decoded.empty()) return fail("The address's path is not well formed");
            parts.push_back(decoded);
        }
        if (next == std::string::npos) break;
        at = next + 1;
    }
    if (parts.size() < 2) return fail("The address names a namespace and a track: moqt://host:port/namespace/track");
    if (parts.size() > kMaxNamespaceParts + 1) return fail("The address's namespace has more than 32 parts");
    a.track = parts.back();
    parts.pop_back();
    a.trackNamespace = parts;
    for (size_t from = 0; from < query.size();) {
        const size_t amp = query.find('&', from);
        const std::string pair = query.substr(from, amp == std::string::npos ? std::string::npos : amp - from);
        if (pair.rfind("fingerprint=", 0) == 0 && !percentDecode(pair.substr(12), a.fingerprint)) return fail("The address's fingerprint is not well formed");
        if (amp == std::string::npos) break;
        from = amp + 1;
    }
    out = a;
    return true;
}

#ifndef MONTAGE_WITH_MOQ

bool available(std::string* why) {
    if (why) *why = "This build has no Media over QUIC (it was built without picoquic)";
    return false;
}

struct Publisher::Impl {};
Publisher::Publisher() : d_(std::make_unique<Impl>()) {}
Publisher::~Publisher() = default;
bool Publisher::start(const PublisherSettings&, std::string* error) { return available(error); }
void Publisher::stop() {}
bool Publisher::running() const { return false; }
int Publisher::port() const { return 0; }
void Publisher::startGroup() {}
void Publisher::publish(const uint8_t*, size_t) {}
Publisher::Stats Publisher::stats() const { return {}; }

struct Subscriber::Impl {};
Subscriber::Subscriber() : d_(std::make_unique<Impl>()) {}
Subscriber::~Subscriber() = default;
bool Subscriber::start(const SubscriberSettings&, std::string* error) { return available(error); }
void Subscriber::stop() {}
int Subscriber::read(uint8_t*, int, int) { return -1; }
Subscriber::Status Subscriber::status() const { return {}; }

#else

bool available(std::string*) { return true; }

namespace {

using Clock = std::chrono::steady_clock;
constexpr char kAlpn[] = "moqt-23";
constexpr uint64_t kNone = ~uint64_t(0);
// Message types
constexpr uint64_t kSetup = 0x2F00, kSubscribe = 0x3, kSubscribeOk = 0x4, kRequestError = 0x5, kPublishDone = 0xB;
// Setup options and message parameters
constexpr uint64_t kOptPath = 0x01, kOptAuthority = 0x05, kOptImplementation = 0x07;
constexpr uint64_t kParamAuthorization = 0x03, kParamLargestObject = 0x09, kParamLocationFilter = 0x21;
// An AUTHORIZATION TOKEN's alias type for a token given by its value, and its token type for one agreed between the
// two ends (here the review's passphrase)
constexpr uint64_t kTokenUseValue = 0x3, kTokenAgreed = 0x0;
// Request errors, publish-done status, session errors
constexpr uint64_t kErrUnauthorized = 0x1, kErrNotSupported = 0x3, kErrDoesNotExist = 0x10, kDoneTrackEnded = 0x2, kProtocolViolation = 0x3;
// Subgroup header flags: bit 4 always, END_OF_GROUP (one subgroup a group), FIRST_OBJECT; Subgroup ID 0 (absent);
// the priority byte present.
constexpr uint8_t kSubgroupType = 0x10 | 0x08, kFirstObject = 0x40;
constexpr uint8_t kPriority = 128;
constexpr char kImplementation[] = "Montage";

// What one end lets the other make it hold. Whoever reaches the port can connect, before any passphrase is asked for,
// and a link can lead to any publisher, so nothing a peer sends is kept without a limit.
//
// A control message: the longest honest one is a SUBSCRIBE (a track's full name, 4096 bytes at most by the draft, and
// a passphrase). The same for all of a session's messages not yet read or answered: one at a time is usual.
constexpr size_t kMaxMessage = 65535;
constexpr size_t kMaxSessionHeld = 65536;
// Viewers at once (as many as ever), and connections that are not viewers yet: shaking hands, setting up or giving the
// passphrase, which an honest one does in a few round trips. From one address (one IPv6 /64) as many of those as an
// office behind one router opens at the same moment. Viewers themselves are not counted by address.
constexpr int kMaxViewers = 64, kMaxJoining = 64, kMaxJoiningPerHost = 32;
// More handshakes unfinished than this and a new connection first has to show that its address is its own (QUIC's
// Retry, smaller than what asked for it), so made-up addresses take no place.
constexpr uint32_t kUnprovenHandshakes = 8;
// How long a handshake and the session's SETUP may take (a client waits 5 to 10 s itself), and how long a session may
// stay without a subscription (a player may set its session up before its user presses play).
constexpr auto kSetupTime = std::chrono::seconds(10), kUnsubscribedTime = std::chrono::seconds(30);
// A viewer that took nothing at all for this long, with data waiting for it, is let go (a computer asleep goes after
// QUIC's own 30 s already).
constexpr auto kTakesNothingTime = std::chrono::seconds(60);
// Subscriptions in one session: a viewer has one, and another while it changes over.
constexpr size_t kMaxSubscriptions = 4;
// Wrong passphrases: a few cost nothing (a typing error, tried again every half second by a viewer left open). After
// those, that address's answers come one each kGuessEvery, right or wrong, so a guesser gets 4 a second however many
// connections it opens, and somebody else behind the same address waits a moment and is still let in. Past kMaxWaiting
// answers waiting (3 s of them: less than a viewer's own patience) the next are told to come back. Forgotten after a
// while without a wrong one.
constexpr int kFreeGuesses = 10, kMaxGuessesPerSession = 3, kMaxWaiting = 12;
constexpr auto kGuessEvery = std::chrono::milliseconds(250);
constexpr auto kGuessesForgotten = std::chrono::minutes(10);
constexpr size_t kMaxGuessers = 4096;  // addresses remembered
// QUIC's own windows. A publisher is sent only control messages; a viewer up to 200 Mb/s, the most Montage streams,
// which at a round trip of 300 ms is 7.5 MB on its way, twice that with losses sent again.
constexpr uint64_t kPublisherWindow = 65536, kSubscriberWindow = uint64_t(16) << 20, kMaxInFlight = uint64_t(16) << 20;
constexpr uint64_t kPublisherRequests = 16, kPublisherStreams = 8, kSubscriberStreams = 128;
// What a subscriber holds: an object (a second of the highest bit rate, 25 MB, even if it came as one), and everything
// not yet read (the group being read, two after it, and what its reader has not taken): for one track, and for all of
// this program's. Past that, groups are skipped until its reader has caught up, as for any that come too late.
constexpr uint64_t kMaxObject = uint64_t(32) << 20, kMaxExtensions = 65536;
constexpr size_t kMaxHeld = size_t(96) << 20, kMaxHeldTogether = size_t(256) << 20;
std::atomic<size_t> heldTogether{0};

void putBytes(std::vector<uint8_t>& o, const std::string& s) {
    putVarint(o, s.size());
    o.insert(o.end(), s.begin(), s.end());
}

std::vector<uint8_t> message(uint64_t type, const std::vector<uint8_t>& body) {
    std::vector<uint8_t> m;
    putVarint(m, type);
    putVarint(m, body.size());
    m.insert(m.end(), body.begin(), body.end());
    return m;
}

// Reads fields off a message body; ok turns false on the first that runs past its end.
struct Reader {
    const uint8_t* p;
    size_t n;
    size_t at = 0;
    bool ok = true;
    uint64_t v() {
        uint64_t x = 0;
        size_t used = 0;
        if (!ok || !getVarint(p + at, n - at, x, used)) {
            ok = false;
            return 0;
        }
        at += used;
        return x;
    }
    std::string bytes(uint64_t len) {
        if (!ok || len > n - at) {
            ok = false;
            return {};
        }
        std::string s(reinterpret_cast<const char*>(p + at), size_t(len));
        at += size_t(len);
        return s;
    }
    void skip(uint64_t len) {
        if (!ok || len > n - at) ok = false;
        else at += size_t(len);
    }
    uint8_t u8() {
        if (!ok || at >= n) {
            ok = false;
            return 0;
        }
        return p[at++];
    }
};

enum class Next { Message, Wait, Bad };

// The first whole control message off a stream's bytes.
Next nextMessage(std::vector<uint8_t>& buf, uint64_t& type, std::vector<uint8_t>& body) {
    uint64_t t = 0, len = 0;
    size_t u1 = 0, u2 = 0;
    if (!getVarint(buf.data(), buf.size(), t, u1) || !getVarint(buf.data() + u1, buf.size() - u1, len, u2)) return Next::Wait;
    if (len > kMaxMessage) return Next::Bad;
    if (buf.size() - u1 - u2 < len) return Next::Wait;
    type = t;
    body.assign(buf.begin() + std::ptrdiff_t(u1 + u2), buf.begin() + std::ptrdiff_t(u1 + u2 + len));
    buf.erase(buf.begin(), buf.begin() + std::ptrdiff_t(u1 + u2 + len));
    return Next::Message;
}

// Setup options (key-value pairs: even types a number, odd ones bytes): the implementation's name, when given.
bool readSetup(const std::vector<uint8_t>& body, std::string& implementation) {
    Reader r{body.data(), body.size()};
    uint64_t type = 0;
    while (r.ok && r.at < r.n) {
        type += r.v();
        if (type & 1) {
            const std::string value = r.bytes(r.v());
            if (type == kOptImplementation) implementation = value.substr(0, 200);
        } else {
            r.v();
        }
    }
    return r.ok;
}

void addOption(std::vector<uint8_t>& body, uint64_t& last, uint64_t type, const std::string& value) {
    putVarint(body, type - last);
    putBytes(body, value);
    last = type;
}

bool resolve(const std::string& host, int port, sockaddr_storage& out, std::string* error) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) != 0 || !found) {
        if (error) *error = "Cannot find " + host;
        return false;
    }
    std::memset(&out, 0, sizeof out);
    std::memcpy(&out, found->ai_addr, std::min(sizeof out, size_t(found->ai_addrlen)));
    freeaddrinfo(found);
    return true;
}

// The port in the address picoquic's loop gives when its socket is open: that address is made with the port as a
// number in this computer's own byte order (picoquic_store_loopback_addr), not the network's as a sockaddr's.
int portOf(const sockaddr* a) {
    if (a->sa_family == AF_INET) return reinterpret_cast<const sockaddr_in*>(a)->sin_port;
    if (a->sa_family == AF_INET6) return reinterpret_cast<const sockaddr_in6*>(a)->sin6_port;
    return 0;
}

std::string hexOf(const unsigned char* p, size_t n) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        s += digits[p[i] >> 4];
        s += digits[p[i] & 15];
    }
    return s;
}

// Whom an address stands for when connections and guesses are counted: an IPv4 address, or the /64 of an IPv6 one (one
// computer has all of that to choose from).
std::string hostOf(const sockaddr* a) {
    if (a && a->sa_family == AF_INET) return std::string(reinterpret_cast<const char*>(&reinterpret_cast<const sockaddr_in*>(a)->sin_addr), 4);
    if (a && a->sa_family == AF_INET6) {
        const char* p = reinterpret_cast<const char*>(&reinterpret_cast<const sockaddr_in6*>(a)->sin6_addr);
        static const char mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, char(0xff), char(0xff)};
        return std::memcmp(p, mapped, 12) == 0 ? std::string(p + 12, 4) : std::string(p, 8);
    }
    return {};
}

std::string hostOf(picoquic_cnx_t* cnx) {
    sockaddr* a = nullptr;
    picoquic_get_peer_addr(cnx, &a);
    return hostOf(a);
}

// A stream whose bytes picoquic asks for as it can send them (so how far a subscriber is behind is known): the objects
// themselves are shared by all the subscribers' streams and the group kept for those who join, so a published byte is
// in memory once however many are behind.
struct Outgoing {
    struct Piece {
        std::string head;  // the stream's or object's header
        std::shared_ptr<const std::vector<uint8_t>> body;
        size_t size() const { return head.size() + (body ? body->size() : 0); }
    };
    std::deque<Piece> pieces;
    size_t at = 0;    // sent of the first
    size_t left = 0;  // of all
    bool fin = false;
    size_t unsent() const { return left; }
    void add(const std::vector<uint8_t>& head, std::shared_ptr<const std::vector<uint8_t>> body) {
        pieces.push_back({std::string(head.begin(), head.end()), std::move(body)});
        left += pieces.back().size();
    }
    void take(uint8_t* to, size_t n) {
        left -= n;
        while (n > 0) {
            const Piece& p = pieces.front();
            const bool inHead = at < p.head.size();
            const uint8_t* from = inHead ? reinterpret_cast<const uint8_t*>(p.head.data()) + at : p.body->data() + (at - p.head.size());
            const size_t k = std::min(n, inHead ? p.head.size() - at : p.size() - at);
            if (to) std::memcpy(to, from, k), to += k;
            n -= k;
            at += k;
            if (at == p.size()) {
                pieces.pop_front();
                at = 0;
            }
        }
    }
};

// Hands picoquic what it asked for of a stream; true when the stream is done with (its end sent).
bool provide(Outgoing& o, void* context, size_t room) {
    const size_t n = std::min(room, o.unsent());
    const bool fin = o.fin && n == o.unsent();
    o.take(picoquic_provide_stream_data_buffer(context, n, fin ? 1 : 0, !fin && n < o.unsent() ? 1 : 0), n);
    return fin;
}

int ignoreEvents(picoquic_cnx_t*, uint64_t, uint8_t*, size_t, picoquic_call_back_event_t, void*, void*) { return 0; }

}  // namespace

// ---------------------------------------------------------------------------
// Publisher

struct Publisher::Impl {
    struct Session;
    struct Sub {
        uint64_t requestStream = kNone, requestId = 0, alias = 0;
        int64_t startGroup = 0;   // the first group sent (when its stream has not been opened yet)
        uint64_t startObject = 0;  // and the object in it
        uint64_t dataStream = kNone;
        int64_t lastObject = -1;  // on the data stream
        uint64_t streams = 0;
        bool done = false;
    };
    struct Waiting {  // a SUBSCRIBE whose passphrase is looked at later (see kGuessEvery)
        uint64_t stream = 0;
        std::vector<uint8_t> body;
        Clock::time_point when;
    };
    struct Guesser {  // an address wrong passphrases came from
        int wrong = 0, waiting = 0;
        Clock::time_point last, next;
    };
    struct Session {
        Impl* d = nullptr;
        picoquic_cnx_t* cnx = nullptr;
        bool setupOut = false, setupIn = false, closing = false;
        uint64_t controlOut = kNone, controlIn = kNone;
        std::map<uint64_t, std::vector<uint8_t>> in;  // control and request streams' bytes not yet read
        std::map<uint64_t, bool> requests;            // request streams answered, until the client ends them
        std::deque<Waiting> waiting;
        std::string host;
        int wrong = 0;  // passphrases
        Clock::time_point began = Clock::now(), unsubscribedSince = began, tookAt = began;
        std::map<uint64_t, Outgoing> out;             // data streams
        std::vector<Sub> subs;
    };

    PublisherSettings settings;
    picoquic_quic_t* quic = nullptr;
    picoquic_network_thread_ctx_t* thread = nullptr;
    picoquic_packet_loop_param_t param{};

    mutable std::mutex m;
    std::condition_variable cv;
    struct Item {
        bool group = false;
        std::vector<uint8_t> data;
    };
    std::deque<Item> queue;
    int phase = 0;  // stopping: 1 subscriptions ended, 2 connections closed
    bool ended = false, closed = false;
    int boundPort = 0;
    Stats st;

    // The network thread's
    std::vector<std::unique_ptr<Session>> sessions;
    int64_t group = -1;
    uint64_t objects = 0;  // in the group
    std::vector<std::shared_ptr<const std::vector<uint8_t>>> cached;  // the group's objects, for subscribers that join it
    size_t groupBytes = 0;  // of the group, and then of the last whole one
    std::map<std::string, Guesser> guessers;
    uint64_t nextAlias = 0;
    int handled = 0;
    Clock::time_point tendedAt;
    bool tendAgain = false;

    void countUp() {
        int subs = 0;
        for (const auto& s : sessions)
            for (const Sub& sub : s->subs) subs += sub.done ? 0 : 1;
        std::lock_guard lock(m);
        st.sessions = int(sessions.size());
        st.subscribers = subs;
    }

    static size_t held(const Session& s) {
        size_t n = 0;
        for (const auto& [_, b] : s.in) n += b.size();
        for (const Waiting& w : s.waiting) n += w.body.size();
        return n;
    }

    void countHeld() {
        size_t n = 0;
        for (const auto& s : sessions) n += held(*s);
        std::lock_guard lock(m);
        st.heldBytes = int64_t(n);
    }

    void sendSetup(Session& s) {
        if (s.setupOut) return;
        s.setupOut = true;
        std::vector<uint8_t> body;
        uint64_t last = 0;
        addOption(body, last, kOptImplementation, kImplementation);
        s.controlOut = picoquic_get_next_local_stream_id(s.cnx, 1);
        const std::vector<uint8_t> msg = message(kSetup, body);
        picoquic_add_to_stream(s.cnx, s.controlOut, msg.data(), msg.size(), 0);
    }

    void markActive(Session& s, uint64_t stream) { picoquic_mark_active_stream(s.cnx, stream, 1, nullptr); }

    void appendObject(Session& s, Sub& sub, uint64_t id, const std::shared_ptr<const std::vector<uint8_t>>& payload) {
        std::vector<uint8_t> head;
        putVarint(head, sub.lastObject < 0 ? id : id - uint64_t(sub.lastObject) - 1);
        putVarint(head, payload->size());
        if (payload->empty()) putVarint(head, 0);  // (status: normal)
        s.out[sub.dataStream].add(head, payload);
        sub.lastObject = int64_t(id);
    }

    // The subscriber's stream of the group being published, from object `from` (those already published sent).
    void openGroupStream(Session& s, Sub& sub, uint64_t from) {
        sub.dataStream = picoquic_get_next_local_stream_id(s.cnx, 1);
        sub.lastObject = -1;
        ++sub.streams;
        std::vector<uint8_t> head{uint8_t(kSubgroupType | (from == 0 ? kFirstObject : 0))};
        putVarint(head, sub.alias);
        putVarint(head, uint64_t(group));
        head.push_back(kPriority);
        s.out[sub.dataStream].add(head, nullptr);
        for (uint64_t i = from; i < cached.size(); ++i) appendObject(s, sub, i, cached[size_t(i)]);
        markActive(s, sub.dataStream);
    }

    // Ends the subscriber's stream of its group: finished, or (keep off) reset.
    void finishGroupStream(Session& s, Sub& sub, bool keep) {
        if (sub.dataStream == kNone) return;
        const auto it = s.out.find(sub.dataStream);
        if (it != s.out.end()) {
            if (!keep) {
                picoquic_reset_stream(s.cnx, sub.dataStream, 0);
                s.out.erase(it);
                std::lock_guard lock(m);
                ++st.groupsDropped;
            } else {
                it->second.fin = true;
                markActive(s, sub.dataStream);
            }
        }
        sub.dataStream = kNone;
    }

    // As a group starts: a subscriber too far behind has everything it was not sent yet dropped, so it goes on from
    // the group that starts now (which begins with all a decoder needs). All the groups waiting for it count, not only
    // the last: one a little slower than the stream falls behind by a little more each second. Returns what still
    // waits for it.
    size_t dropIfBehind(Session& s) {
        size_t behind = 0;
        for (const auto& [_, o] : s.out) behind += o.unsent();
        // (the setting, and at least two groups, so a high bit rate leaves a viewer as many seconds to recover in)
        if (behind <= std::max(settings.maxBehindBytes, 2 * groupBytes)) return behind;
        if (Clock::now() - s.tookAt > kTakesNothingTime) {
            closeSession(s, 0);
            return 0;
        }
        int dropped = 0;
        for (const auto& [stream, _] : s.out) picoquic_reset_stream(s.cnx, stream, 0), ++dropped;
        s.out.clear();
        for (Sub& sub : s.subs) sub.dataStream = kNone;
        std::lock_guard lock(m);
        st.groupsDropped += dropped;
        return 0;
    }

    void beginGroup() {
        size_t behind = 0;
        for (auto& s : sessions) behind = std::max(behind, dropIfBehind(*s));
        ++group;
        objects = 0;
        groupBytes = 0;
        cached.clear();
        for (auto& s : sessions)
            for (Sub& sub : s->subs) {
                if (sub.done || s->closing) continue;
                finishGroupStream(*s, sub, true);
                if (group >= sub.startGroup) openGroupStream(*s, sub, 0);
            }
        std::lock_guard lock(m);
        ++st.groups;
        st.behindBytes = int64_t(behind);
    }

    void addObject(std::vector<uint8_t> data) {
        if (group < 0) beginGroup();
        const uint64_t id = objects++;
        groupBytes += data.size();
        cached.push_back(std::make_shared<const std::vector<uint8_t>>(std::move(data)));
        const auto payload = cached.back();
        for (auto& s : sessions)
            for (Sub& sub : s->subs) {
                if (sub.done || s->closing) continue;
                if (sub.dataStream == kNone && sub.startGroup == group && id >= sub.startObject) openGroupStream(*s, sub, sub.startObject);
                else if (sub.dataStream != kNone) {
                    appendObject(*s, sub, id, payload);
                    markActive(*s, sub.dataStream);
                }
            }
        std::lock_guard lock(m);
        ++st.objects;
        st.bytes += int64_t(payload->size());
    }

    void requestError(Session& s, uint64_t stream, uint64_t code, const std::string& reason) {
        std::vector<uint8_t> body;
        putVarint(body, code);
        putVarint(body, 0);  // (not to be retried)
        putBytes(body, reason);
        const std::vector<uint8_t> msg = message(kRequestError, body);
        picoquic_add_to_stream(s.cnx, stream, msg.data(), msg.size(), 1);
    }

    void closeSession(Session& s, uint64_t code) {
        if (s.closing) return;
        s.closing = true;
        picoquic_close(s.cnx, code);
        // (nothing more is read from it or sent to it)
        dropWaiting(s, kNone);
        s.in.clear();
        s.out.clear();
        for (Sub& sub : s.subs) sub.dataStream = kNone;
        countHeld();
    }

    // The passphrases of a session (or of one of its streams) that were still to be looked at: not any more.
    void dropWaiting(Session& s, uint64_t stream) {
        for (auto it = s.waiting.begin(); it != s.waiting.end();) {
            if (stream != kNone && it->stream != stream) {
                ++it;
                continue;
            }
            if (const auto g = guessers.find(s.host); g != guessers.end()) --g->second.waiting;
            it = s.waiting.erase(it);
        }
    }

    // Whether a passphrase from this session can be looked at now. When too many wrong ones came from its address, it
    // waits its turn (or is told to come back).
    bool mayGuess(Session& s, uint64_t stream, const std::vector<uint8_t>& body) {
        const auto it = guessers.find(s.host);
        if (it == guessers.end() || it->second.wrong < kFreeGuesses) return true;
        Guesser& g = it->second;
        if (g.waiting >= kMaxWaiting) {
            requestError(s, stream, kErrUnauthorized, "Too many wrong passphrases came from this address. Try again in a few seconds");
            return false;
        }
        const auto when = std::max(Clock::now(), g.next);
        g.next = when + kGuessEvery;
        ++g.waiting;
        s.waiting.push_back({stream, body, when});
        tendAgain = true;
        countHeld();
        return false;
    }

    void wrongGuess(Session& s) {
        ++s.wrong;
        const auto now = Clock::now();
        if (guessers.size() >= kMaxGuessers && !guessers.count(s.host)) {
            auto oldest = guessers.begin();
            for (auto it = guessers.begin(); it != guessers.end(); ++it)
                if (it->second.waiting == 0 && (oldest->second.waiting > 0 || it->second.last < oldest->second.last)) oldest = it;
            guessers.erase(oldest);
        }
        Guesser& g = guessers[s.host];
        g.wrong = std::min(g.wrong + 1, kFreeGuesses);
        g.last = now;
        std::lock_guard lock(m);
        ++st.wrongPassphrases;
    }

    void subscribe(Session& s, uint64_t stream, const std::vector<uint8_t>& body, bool waited = false) {
        Reader r{body.data(), body.size()};
        const uint64_t requestId = r.v();
        const uint64_t parts = r.v();
        if (parts > kMaxNamespaceParts) return closeSession(s, kProtocolViolation);
        std::vector<std::string> ns{size_t(parts)};
        for (std::string& f : ns) f = r.bytes(r.v());
        const std::string track = r.bytes(r.v());
        const uint64_t params = r.v();
        uint64_t type = 0, filter = 0, startGroup = 0, startObject = 0;
        std::string token;
        bool tokenGiven = false;
        for (uint64_t i = 0; r.ok && i < params; ++i) {
            type += r.v();
            if (type == kParamAuthorization) {
                token = r.bytes(r.v());
                tokenGiven = true;
            } else if (type == kParamLocationFilter) {
                filter = r.v();
                if (filter >= 1 && filter <= 4) startGroup = r.v();
                if (filter >= 2 && filter <= 4) startObject = r.v();
                if (filter >= 3 && filter <= 4) r.v();
                if (filter == 4) r.v();
                if (filter > 5) return closeSession(s, kProtocolViolation);
            } else if (type == 0x02 || type == 0x04 || type == 0x06 || type == 0x08 || type == 0x0A || type == 0x32 || type == 0x36) {
                r.v();
            } else if (type >= 0x25 && type <= 0x29) {
                r.bytes(r.v());
            } else if (type == kParamLargestObject) {
                r.v(), r.v();
            } else if (type == 0x11 || type == 0x20 || type == 0x22 || type == 0x35) {
                r.u8();
            } else {
                break;  // (one whose form is not known here: those after it are not read)
            }
        }
        if (!r.ok || (requestId & 1)) return closeSession(s, kProtocolViolation);
        // With a passphrase, a subscription gives it as its token (by value, of the type agreed between the two ends).
        if (!settings.passphrase.empty()) {
            if (!tokenGiven) return requestError(s, stream, kErrUnauthorized, "This stream needs its passphrase");
            if (!waited && !mayGuess(s, stream, body)) return;
            Reader t{reinterpret_cast<const uint8_t*>(token.data()), token.size()};
            const uint64_t aliasType = t.v(), tokenType = t.v();
            const std::string value = t.ok ? token.substr(t.at) : std::string();
            unsigned diff = value.size() == settings.passphrase.size() ? 0u : 1u;
            for (size_t i = 0; i < value.size(); ++i)
                diff |= unsigned(uint8_t(value[i]) ^ uint8_t(settings.passphrase[i % settings.passphrase.size()]));
            if (!t.ok || aliasType != kTokenUseValue || tokenType != kTokenAgreed || diff != 0) {
                wrongGuess(s);
                if (s.wrong >= kMaxGuessesPerSession) return closeSession(s, 0);
                return requestError(s, stream, kErrUnauthorized, "Not this stream's passphrase");
            }
        }
        if (ns != settings.trackNamespace || track != settings.track) {
            std::string named;
            for (const std::string& f : ns) named += f + "/";
            return requestError(s, stream, kErrDoesNotExist, "No track " + named + track + " here");
        }
        if (filter == 3 || filter == 4) return requestError(s, stream, kErrNotSupported, "Only subscriptions without an end are taken");
        int viewers = 0;
        for (const auto& other : sessions) viewers += other.get() != &s && !other->subs.empty() ? 1 : 0;
        if (viewers >= kMaxViewers) return requestError(s, stream, kErrNotSupported, "This stream has as many viewers as it can take");
        if (s.subs.size() >= kMaxSubscriptions) return requestError(s, stream, kErrNotSupported, "This viewer has subscribed already");
        Sub sub;
        sub.requestStream = stream;
        sub.requestId = requestId;
        sub.alias = nextAlias++;
        // Where it starts: the next object (no filter); the group the relative start names (one group back at most:
        // only the one being published is kept); or the absolute start, from the group being published when it is
        // before it.
        const int64_t now = std::max<int64_t>(group, 0);
        if (filter == 1) {
            sub.startGroup = std::max<int64_t>(now + 1 - int64_t(std::min<uint64_t>(startGroup, uint64_t(now) + 1)), now);
            sub.startObject = 0;
        } else if (filter == 2) {
            sub.startGroup = std::max<int64_t>(int64_t(startGroup), now);
            sub.startObject = int64_t(startGroup) < now ? 0 : startObject;
        } else {
            sub.startGroup = now;
            sub.startObject = group < 0 ? 0 : objects;
        }
        std::vector<uint8_t> ok;
        putVarint(ok, sub.alias);
        if (group >= 0 && objects > 0) {
            putVarint(ok, 1);
            putVarint(ok, kParamLargestObject);
            putVarint(ok, uint64_t(group));
            putVarint(ok, objects - 1);
        } else {
            putVarint(ok, 0);
        }
        const std::vector<uint8_t> msg = message(kSubscribeOk, ok);
        picoquic_add_to_stream(s.cnx, stream, msg.data(), msg.size(), 0);
        s.subs.push_back(sub);
        Sub& added = s.subs.back();
        if (group >= 0 && added.startGroup == group && added.startObject <= objects) openGroupStream(s, added, added.startObject);
        countUp();
    }

    void readRequests(Session& s, uint64_t stream) {
        std::vector<uint8_t>& buf = s.in[stream];
        uint64_t type = 0;
        std::vector<uint8_t> body;
        for (;;) {
            const Next n = nextMessage(buf, type, body);
            if (n == Next::Wait) return;
            if (n == Next::Bad) return closeSession(s, kProtocolViolation);
            const bool first = !s.requests[stream];
            s.requests[stream] = true;
            if (!first) continue;  // (updates to a subscription are not taken: it stays as it was)
            if (type == kSubscribe) subscribe(s, stream, body);
            else requestError(s, stream, kErrNotSupported, "Only SUBSCRIBE is taken here");
            if (s.closing) return;
        }
    }

    void readControl(Session& s, uint64_t stream) {
        std::vector<uint8_t>& buf = s.in[stream];
        uint64_t type = 0;
        std::vector<uint8_t> body;
        for (;;) {
            const Next n = nextMessage(buf, type, body);
            if (n == Next::Wait) return;
            if (n == Next::Bad || (!s.setupIn && type != kSetup)) return closeSession(s, kProtocolViolation);
            if (type == kSetup) {
                std::string implementation;
                if (s.setupIn || !readSetup(body, implementation)) return closeSession(s, kProtocolViolation);
                s.setupIn = true;
                sendSetup(s);
            }
            // (GOAWAY and anything else on the control stream: nothing to do for a server of one track)
        }
    }

    void cancel(Session& s, uint64_t stream) {
        dropWaiting(s, stream);
        for (size_t i = 0; i < s.subs.size();) {
            if (s.subs[i].requestStream != stream) {
                ++i;
                continue;
            }
            finishGroupStream(s, s.subs[i], false);
            s.subs.erase(s.subs.begin() + std::ptrdiff_t(i));
            if (!s.subs.empty()) continue;
            for (const auto& [left, _] : s.out) picoquic_reset_stream(s.cnx, left, 0);  // (the ends of groups before)
            s.out.clear();
            s.unsubscribedSince = Clock::now();
            tendAgain = true;
        }
        picoquic_reset_stream(s.cnx, stream, 0);  // (this end of it too, so the client may open another)
        countUp();
    }

    // The client ended one of its streams: what was left of it is not kept (a message cut short is no message).
    void streamEnded(Session& s, uint64_t stream, bool whole) {
        const auto it = s.in.find(stream);
        const bool cut = it != s.in.end() && !it->second.empty();
        if (it != s.in.end()) s.in.erase(it);
        s.requests.erase(stream);
        if ((whole && cut) || stream == s.controlIn) closeSession(s, kProtocolViolation);
    }

    // What came on one of the client's streams.
    void received(Session& s, uint64_t stream, const uint8_t* bytes, size_t length, bool fin) {
        const bool request = (stream & 3) == 0;
        if (!request && s.controlIn != kNone && stream != s.controlIn) {
            picoquic_stop_sending(s.cnx, stream, 0);  // (a client has one control stream, and sends no track here)
            return;
        }
        if (held(s) + length > kMaxSessionHeld) return closeSession(s, kProtocolViolation);
        std::vector<uint8_t>& buf = s.in[stream];
        buf.insert(buf.end(), bytes, bytes + length);
        if (request) {
            readRequests(s, stream);
        } else {
            // The control stream is the one that starts with SETUP; another kind (padding) is not read.
            if (s.controlIn == kNone) {
                uint64_t type = 0;
                size_t used = 0;
                if (getVarint(buf.data(), buf.size(), type, used)) {
                    if (type != kSetup) {
                        s.in.erase(stream);
                        picoquic_stop_sending(s.cnx, stream, 0);
                        return;
                    }
                    s.controlIn = stream;
                }
            }
            if (s.controlIn == stream) readControl(s, stream);
        }
        if (fin && !s.closing) streamEnded(s, stream, true);
        countHeld();
    }

    // Now and then, while somebody is joining: what has a time limit. True when it is to be called again soon.
    bool tend() {
        const auto now = Clock::now();
        for (size_t i = 0; i < sessions.size(); ++i) {
            Session& s = *sessions[i];
            if (s.closing) continue;
            while (!s.waiting.empty() && s.waiting.front().when <= now) {
                const Waiting w = std::move(s.waiting.front());
                s.waiting.pop_front();
                if (const auto g = guessers.find(s.host); g != guessers.end()) --g->second.waiting;
                subscribe(s, w.stream, w.body, true);
                countHeld();
            }
            if (s.closing) continue;
            if ((!s.setupIn && now - s.began > kSetupTime) || (s.subs.empty() && s.waiting.empty() && now - s.unsubscribedSince > kUnsubscribedTime))
                closeSession(s, 0);
        }
        for (auto it = guessers.begin(); it != guessers.end();)
            it = it->second.waiting == 0 && now - it->second.last > kGuessesForgotten ? guessers.erase(it) : std::next(it);
        // Those not viewers yet: too many from one address, or altogether, and the oldest of the address with most go
        // (an honest one is done in a few round trips; one kept open on purpose is what is oldest).
        struct Joining {
            picoquic_cnx_t* cnx;
            Session* session;
            uint64_t start;
        };
        std::map<std::string, std::vector<Joining>> joining;
        int count = 0;
        for (picoquic_cnx_t* c = picoquic_get_first_cnx(quic); c; c = picoquic_get_next_cnx(c)) {
            if (picoquic_get_cnx_state(c) >= picoquic_state_disconnecting) continue;
            Session* own = nullptr;
            for (const auto& s : sessions)
                if (s->cnx == c) own = s.get();
            if (own && (own->closing || !own->subs.empty())) continue;
            joining[own ? own->host : hostOf(c)].push_back({c, own, picoquic_get_cnx_start_time(c)});
            ++count;
        }
        for (;;) {
            auto most = joining.end();
            for (auto it = joining.begin(); it != joining.end(); ++it)
                if (most == joining.end() || it->second.size() > most->second.size()) most = it;
            if (most == joining.end() || (count <= kMaxJoining && int(most->second.size()) <= kMaxJoiningPerHost)) break;
            const auto oldest = std::min_element(most->second.begin(), most->second.end(), [](const Joining& a, const Joining& b) { return a.start < b.start; });
            if (oldest->session) closeSession(*oldest->session, 0);
            else picoquic_close_immediate(oldest->cnx);
            most->second.erase(oldest);
            --count;
        }
        return count > 0;
    }

    void forget(picoquic_cnx_t* cnx) {
        picoquic_set_callback(cnx, ignoreEvents, nullptr);
        for (auto& s : sessions)
            if (s->cnx == cnx) dropWaiting(*s, kNone);
        sessions.erase(std::remove_if(sessions.begin(), sessions.end(), [&](const auto& s) { return s->cnx == cnx; }), sessions.end());
        countUp();
        countHeld();
        cv.notify_all();
    }

    static int sessionEvent(picoquic_cnx_t* cnx, uint64_t stream, uint8_t* bytes, size_t length, picoquic_call_back_event_t ev, void* ctx, void*) {
        auto* s = static_cast<Session*>(ctx);
        Impl* d = s->d;
        if (s->closing && ev != picoquic_callback_close && ev != picoquic_callback_application_close && ev != picoquic_callback_stateless_reset) {
            if (ev == picoquic_callback_prepare_to_send) picoquic_provide_stream_data_buffer(bytes, 0, 0, 0);
            return 0;
        }
        switch (ev) {
            case picoquic_callback_stream_data:
            case picoquic_callback_stream_fin:
                if ((stream & 1) == 0) d->received(*s, stream, bytes, length, ev == picoquic_callback_stream_fin);  // (the client's)
                break;
            case picoquic_callback_prepare_to_send: {
                const auto it = s->out.find(stream);
                if (it == s->out.end()) {
                    picoquic_provide_stream_data_buffer(bytes, 0, 0, 0);
                    break;
                }
                if (length > 0 && it->second.unsent() > 0) s->tookAt = Clock::now();
                if (provide(it->second, bytes, length)) s->out.erase(it);
                break;
            }
            case picoquic_callback_stream_reset:
                if ((stream & 3) == 0) d->cancel(*s, stream);
                if ((stream & 1) == 0) d->streamEnded(*s, stream, false);
                d->countHeld();
                break;
            case picoquic_callback_stop_sending:
                if ((stream & 3) == 0) {
                    d->cancel(*s, stream);
                } else if (s->out.count(stream)) {
                    picoquic_reset_stream(cnx, stream, 0);
                    s->out.erase(stream);
                    for (Sub& sub : s->subs)
                        if (sub.dataStream == stream) {  // (the rest of the group not sent: the next one is)
                            sub.dataStream = kNone;
                            sub.startGroup = d->group + 1;
                        }
                }
                break;
            case picoquic_callback_almost_ready:
            case picoquic_callback_ready:
                d->sendSetup(*s);
                break;
            case picoquic_callback_close:
            case picoquic_callback_application_close:
            case picoquic_callback_stateless_reset:
                d->forget(cnx);
                break;
            default:
                break;
        }
        return 0;
    }

    static int newSession(picoquic_cnx_t* cnx, uint64_t stream, uint8_t* bytes, size_t length, picoquic_call_back_event_t ev, void* ctx, void* streamCtx) {
        auto* d = static_cast<Impl*>(ctx);
        if (ev == picoquic_callback_close || ev == picoquic_callback_application_close || ev == picoquic_callback_stateless_reset) return 0;
        auto s = std::make_unique<Session>();
        s->d = d;
        s->cnx = cnx;
        s->host = hostOf(cnx);
        Session* raw = s.get();
        d->sessions.push_back(std::move(s));
        d->tendAgain = true;
        picoquic_set_callback(cnx, sessionEvent, raw);
        d->countUp();
        if (d->phase > 0) d->closeSession(*raw, 0);  // (stopping: nobody new)
        return sessionEvent(cnx, stream, bytes, length, ev, raw, streamCtx);
    }

    // On the network thread when woken: what the application published, and the steps of stopping.
    void pump() {
        std::deque<Item> items;
        int want = 0;
        {
            std::lock_guard lock(m);
            items.swap(queue);
            want = phase;
        }
        for (Item& it : items) {
            if (it.group) beginGroup();
            else addObject(std::move(it.data));
        }
        if (want >= 1 && handled < 1) {
            handled = 1;
            for (auto& s : sessions)
                for (Sub& sub : s->subs) {
                    if (sub.done) continue;
                    finishGroupStream(*s, sub, true);
                    std::vector<uint8_t> body;
                    putVarint(body, kDoneTrackEnded);
                    putVarint(body, sub.streams);
                    putBytes(body, "The stream stopped");
                    const std::vector<uint8_t> msg = message(kPublishDone, body);
                    picoquic_add_to_stream(s->cnx, sub.requestStream, msg.data(), msg.size(), 1);
                    sub.done = true;
                }
            countUp();
            std::lock_guard lock(m);
            ended = true;
            cv.notify_all();
        }
        if (want >= 2 && handled < 2) {
            handled = 2;
            for (auto& s : sessions) closeSession(*s, 0);
        }
        if (want >= 2 && sessions.empty()) {
            std::lock_guard lock(m);
            closed = true;
            cv.notify_all();
        }
    }

    static int loopEvent(picoquic_quic_t*, picoquic_packet_loop_cb_enum mode, void* ctx, void* arg) {
        auto* d = static_cast<Impl*>(ctx);
        switch (mode) {
            case picoquic_packet_loop_port_update: {
                std::lock_guard lock(d->m);
                d->boundPort = portOf(static_cast<const sockaddr*>(arg));
                d->cv.notify_all();
                break;
            }
            case picoquic_packet_loop_ready:
                static_cast<picoquic_packet_loop_options_t*>(arg)->do_time_check = 1;
                break;
            case picoquic_packet_loop_time_check: {
                // (each 100 ms while anybody is joining: only then is there something with a time limit)
                auto* check = static_cast<packet_loop_time_check_arg_t*>(arg);
                const auto now = Clock::now();
                if (now - d->tendedAt >= std::chrono::milliseconds(100)) {
                    d->tendAgain = false;
                    d->tendAgain = d->tend() || d->tendAgain;
                    d->tendedAt = now;
                }
                if (d->tendAgain || int(picoquic_current_number_connections(d->quic)) > int(d->sessions.size()))
                    check->delta_t = std::min<int64_t>(check->delta_t, 100000);
                break;
            }
            case picoquic_packet_loop_wake_up:
                d->pump();
                break;
            case picoquic_packet_loop_after_receive:
            case picoquic_packet_loop_after_send:
                if (d->handled >= 2 && d->sessions.empty()) {
                    std::lock_guard lock(d->m);
                    d->closed = true;
                    d->cv.notify_all();
                }
                break;
            default:
                break;
        }
        return 0;
    }

    void wake() {
        if (thread) picoquic_wake_up_network_thread(thread);
    }
};

Publisher::Publisher() : d_(std::make_unique<Impl>()) {}
Publisher::~Publisher() { stop(); }

bool Publisher::start(const PublisherSettings& s, std::string* error) {
    stop();
    Impl& d = *d_;
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        stop();
        return false;
    };
    if (s.trackNamespace.empty() || s.track.empty()) return fail("A track needs a namespace and a name");
    if (s.certificateFile.empty() || s.keyFile.empty() || !std::ifstream(s.certificateFile) || !std::ifstream(s.keyFile))
        return fail("A Media over QUIC server needs a certificate and its key (PEM files)");
    if (s.port < 0 || s.port > 65535) return fail("The port is out of range");
    d.settings = s;
    {
        std::lock_guard lock(d.m);
        d.queue.clear();
        d.phase = 0;
        d.ended = d.closed = false;
        d.boundPort = 0;
        d.st = {};
    }
    d.group = -1;
    d.objects = 0;
    d.cached.clear();
    d.groupBytes = 0;
    d.nextAlias = 0;
    d.handled = 0;
    d.guessers.clear();
    d.tendedAt = {};
    d.tendAgain = false;
    // (a few more than are let stay, for those that have just closed or are about to be closed)
    d.quic = picoquic_create(uint32_t(kMaxViewers + kMaxJoining + 32), s.certificateFile.c_str(), s.keyFile.c_str(), nullptr, kAlpn, Impl::newSession, &d, nullptr, nullptr, nullptr,
                             picoquic_current_time(), nullptr, nullptr, nullptr, 0);
    if (!d.quic) return fail("Cannot start the QUIC server: its certificate or key could not be read");
    picoquic_set_default_tp_value(d.quic, picoquic_tp_max_datagram_frame_size, 1500);
    picoquic_set_default_tp_value(d.quic, picoquic_tp_initial_max_streams_bidi, kPublisherRequests);
    picoquic_set_default_tp_value(d.quic, picoquic_tp_initial_max_streams_uni, kPublisherStreams);
    picoquic_set_max_data_control(d.quic, kPublisherWindow);
    picoquic_set_cwin_max(d.quic, kMaxInFlight);
    picoquic_set_max_half_open_retry_threshold(d.quic, kUnprovenHandshakes);
    picoquic_set_default_handshake_timeout(d.quic, uint64_t(std::chrono::microseconds(kSetupTime).count()));
    d.param = {};
    d.param.local_port = uint16_t(s.port);
    if (s.host == "0.0.0.0") {
        d.param.local_af = AF_INET;
    } else if (s.host == "::") {
        d.param.local_af = AF_INET6;
    } else if (!s.host.empty()) {
        sockaddr_storage at{};
        if (!resolve(s.host, s.port, at, error)) return fail(error ? *error : "Cannot find " + s.host);
        d.param.local_af = at.ss_family;
        d.param.local_addr[0] = at;
    }
    int ret = 0;
    d.thread = picoquic_start_network_thread(d.quic, &d.param, Impl::loopEvent, &d, &ret);
    if (!d.thread) return fail("Cannot start the QUIC server's thread");
    // (the port it listens on, once its socket is open)
    const auto until = Clock::now() + std::chrono::seconds(3);
    std::unique_lock lock(d.m);
    while (d.boundPort == 0 && !d.thread->thread_is_closed && Clock::now() < until) d.cv.wait_for(lock, std::chrono::milliseconds(10));
    if (d.boundPort == 0) {
        lock.unlock();
        return fail("Cannot listen on UDP port " + std::to_string(s.port) + " (in use, or not allowed)");
    }
    return true;
}

void Publisher::stop() {
    Impl& d = *d_;
    if (d.thread) {
        // The subscriptions end (their streams finished, PUBLISH_DONE sent), a moment for that to go, then the
        // connections close.
        for (int phase = 1; phase <= 2; ++phase) {
            std::unique_lock lock(d.m);
            d.phase = phase;
            lock.unlock();
            d.wake();
            lock.lock();
            const auto until = Clock::now() + std::chrono::milliseconds(phase == 1 ? 300 : 500);
            if (phase == 1) {
                d.cv.wait_until(lock, until, [&] { return d.ended || d.thread->thread_is_closed; });
                // (the last of the streams and their ends out, unless nobody is there)
                d.cv.wait_until(lock, until, [&] { return d.st.sessions == 0 || d.thread->thread_is_closed; });
            } else {
                d.cv.wait_until(lock, until, [&] { return d.closed || d.thread->thread_is_closed; });
            }
        }
        picoquic_delete_network_thread(d.thread);
        d.thread = nullptr;
    }
    if (d.quic) {
        picoquic_free(d.quic);
        d.quic = nullptr;
    }
    d.sessions.clear();
    std::lock_guard lock(d.m);
    d.st.sessions = d.st.subscribers = 0;
    d.queue.clear();
}

bool Publisher::running() const { return d_->thread != nullptr; }

int Publisher::port() const {
    std::lock_guard lock(d_->m);
    return d_->boundPort;
}

void Publisher::startGroup() {
    if (!d_->thread) return;
    {
        std::lock_guard lock(d_->m);
        d_->queue.push_back({true, {}});
    }
    d_->wake();
}

void Publisher::publish(const uint8_t* data, size_t size) {
    if (!d_->thread) return;
    {
        std::lock_guard lock(d_->m);
        d_->queue.push_back({false, std::vector<uint8_t>(data, data + size)});
    }
    d_->wake();
}

Publisher::Stats Publisher::stats() const {
    std::lock_guard lock(d_->m);
    return d_->st;
}

// ---------------------------------------------------------------------------
// Subscriber

struct Subscriber::Impl {
    SubscriberSettings settings;
    Address address;
    std::string fingerprint;  // lower-case hex, no colons
    picoquic_quic_t* quic = nullptr;
    picoquic_cnx_t* cnx = nullptr;
    picoquic_network_thread_ctx_t* thread = nullptr;
    picoquic_packet_loop_param_t param{};
    ptls_openssl_verify_certificate_t verifier{};
    bool verifierMade = false;
    struct Override {
        ptls_openssl_override_verify_certificate_t super;
        Impl* d;
    } overrider{};

    mutable std::mutex m;
    std::condition_variable cv;
    Status st;
    bool closed = false, stopping = false;
    std::string certError;
    std::vector<uint8_t> out;  // for read()
    size_t outAt = 0;
    size_t accounted = 0;  // of heldTogether

    // The network thread's
    bool setupSent = false, setupIn = false, subscribed = false;
    bool refused = false;  // the publisher broke the protocol: nothing more of it is read
    uint64_t controlOut = kNone, requestStream = kNone, serverControl = kNone;
    std::map<uint64_t, std::vector<uint8_t>> in;  // the control stream's, and those not known to be one or a group's yet
    struct Data {
        std::vector<uint8_t> buf;
        bool header = false;
        uint64_t flags = 0, group = 0;
    };
    std::map<uint64_t, Data> data;
    struct Group {
        std::vector<uint8_t> bytes;
        bool done = false;
    };
    std::map<uint64_t, Group> groups;  // received, not yet given out
    uint64_t current = 0;
    bool began = false, currentDone = true;  // (began: there is a current group, being given out or the last that was)

    static int verify(ptls_openssl_override_verify_certificate_t* self, ptls_t*, int ret, int osslRet, X509* cert, STACK_OF(X509)*) {
        Impl* d = reinterpret_cast<Override*>(self)->d;
        std::string why;
        if (d->fingerprint.empty()) {
            if (ret != 0)
                why = "No authority this computer trusts vouches for the server's certificate as " + d->address.host +
                      (osslRet ? std::string(" (") + X509_verify_cert_error_string(osslRet) + ")" : std::string());
        } else {
            unsigned char md[EVP_MAX_MD_SIZE];
            unsigned len = 0;
            if (cert && X509_digest(cert, EVP_sha256(), md, &len) == 1 && hexOf(md, len) == d->fingerprint) ret = 0;
            else {
                ret = PTLS_ALERT_BAD_CERTIFICATE;
                why = "The server's certificate is not the one named (its SHA-256 fingerprint differs)";
            }
        }
        if (!why.empty()) {
            std::lock_guard lock(d->m);
            d->certError = why;
        }
        return ret;
    }

    void fail(const std::string& why) {
        std::lock_guard lock(m);
        if (st.error.empty()) st.error = why;
        closed = true;
        cv.notify_all();
    }

    // The publisher sent what no MOQT publisher does: the session ends there, saying what was wrong.
    void refuse(const std::string& why) {
        refused = true;
        picoquic_close(cnx, kProtocolViolation);
        in.clear();
        data.clear();
        groups.clear();
        fail(why);
    }

    // The bytes given out and not read yet. (Locked.)
    size_t unread() const { return out.size() - outAt; }

    void giveOut(std::vector<uint8_t>& bytes) {
        if (bytes.empty()) return;
        std::lock_guard lock(m);
        if (outAt > (size_t(1) << 20) && outAt * 2 > out.size()) {  // (what was read, not kept)
            out.erase(out.begin(), out.begin() + std::ptrdiff_t(outAt));
            outAt = 0;
        }
        out.insert(out.end(), bytes.begin(), bytes.end());
        st.bytes += int64_t(bytes.size());
        bytes.clear();
        cv.notify_all();
    }

    // Not to be sent any more of the groups up to this one: they are over here, or are passed over.
    void stopGroups(uint64_t upTo) {
        for (auto it = data.begin(); it != data.end();) {
            if (it->second.header && it->second.group <= upTo) {
                picoquic_stop_sending(cnx, it->first, 0);
                it = data.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Gives out the groups' bytes in order: the group being given out, then the next to come; one left unfinished
    // when two later ones have come is skipped.
    void flush() {
        for (;;) {
            if (currentDone) {
                if (groups.empty()) return;
                current = groups.begin()->first;
                began = true;
                currentDone = false;
            }
            const auto it = groups.find(current);
            if (it != groups.end()) {
                giveOut(it->second.bytes);
                if (it->second.done) {
                    groups.erase(it);
                    currentDone = true;
                    std::lock_guard lock(m);
                    ++st.groups;
                    continue;
                }
            }
            size_t later = 0;
            for (const auto& [g, _] : groups) later += g > current ? 1 : 0;
            if (later < 2) return;
            if (it != groups.end()) groups.erase(it);
            stopGroups(current);
            currentDone = true;
            std::lock_guard lock(m);
            ++st.groupsSkipped;
        }
    }

    bool late(uint64_t group) const { return began && (group < current || (group == current && currentDone)); }

    // What is held is within its limits: else every group that is coming in is passed over (what was given out stays
    // for its reader), and the next to start is where it goes on.
    void keepWithin() {
        const auto holding = [&] {
            size_t n = 0;
            for (const auto& [_, b] : in) n += b.size();
            for (const auto& [_, ds] : data) n += ds.buf.size();
            for (const auto& [_, g] : groups) n += g.bytes.size();
            return n;
        };
        if (account(holding()) || (data.empty() && groups.empty())) return;
        uint64_t last = current;
        for (const auto& [_, ds] : data)
            if (ds.header) last = std::max(last, ds.group);
        if (!groups.empty()) last = std::max(last, groups.rbegin()->first);
        stopGroups(last);
        groups.clear();
        current = last;
        began = currentDone = true;
        account(holding());
        std::lock_guard lock(m);
        ++st.groupsSkipped;
    }

    // Counts what is held beside the bytes given out: whether it is within the limits.
    bool account(size_t held) {
        std::lock_guard lock(m);
        const size_t all = held + unread();
        const size_t together = heldTogether += all - accounted;
        accounted = all;
        st.heldBytes = int64_t(all);
        return all <= kMaxHeld && together <= kMaxHeldTogether;
    }

    void readData(uint64_t stream, bool fin) {
        Data& ds = data[stream];
        if (!ds.header) {
            Reader r{ds.buf.data(), ds.buf.size()};
            const uint64_t type = r.v();
            if (r.ok && (!(type & 0x10) || type >= 128 || (type & 0x06) == 0x06)) {
                // (a fetch's stream or one of a kind not known here: not ours, not read)
                picoquic_stop_sending(cnx, stream, 0);
                data.erase(stream);
                return;
            }
            r.v();  // (the track alias: there is one subscription)
            const uint64_t group = r.v();
            if ((type & 0x06) == 0x04) r.v();
            if (!(type & 0x20)) r.u8();
            if (!r.ok) {
                if (fin) data.erase(stream);  // (over before it said what it was)
                return;
            }
            ds.header = true;
            ds.flags = type;
            ds.group = group;
            ds.buf.erase(ds.buf.begin(), ds.buf.begin() + std::ptrdiff_t(r.at));
        }
        const uint64_t g = ds.group;
        if (late(g)) {
            picoquic_stop_sending(cnx, stream, 0);
            data.erase(stream);
            return;
        }
        size_t used = 0;
        for (;;) {
            Reader r{ds.buf.data() + used, ds.buf.size() - used};
            r.v();  // (the object's id: each comes in order on its stream)
            if (ds.flags & 0x01) {
                const uint64_t extensions = r.v();
                if (r.ok && extensions > kMaxExtensions) return refuse("The publisher sent an object that is not well formed");
                r.skip(extensions);
            }
            const uint64_t len = r.v();
            if (r.ok && len > kMaxObject) return refuse("The publisher sent an object larger than Montage takes (32 MB)");
            if (len == 0) r.v();
            if (!r.ok || len > r.n - r.at) break;
            Group& grp = groups[g];
            grp.bytes.insert(grp.bytes.end(), r.p + r.at, r.p + r.at + len);
            {
                std::lock_guard lock(m);
                ++st.objects;
            }
            used += r.at + size_t(len);
        }
        ds.buf.erase(ds.buf.begin(), ds.buf.begin() + std::ptrdiff_t(used));
        if (fin) {
            groups[g].done = true;
            data.erase(stream);
        }
        flush();
    }

    // A group cut short can have bytes on the way that never come. The room given to the publisher, in bytes and in
    // streams, moves with what came whole, so without this each such group would narrow both, until after enough of
    // them (a slow line on a long stream; 128 of them were enough) nothing more could be sent to here at all.
    // (picoquic v2026.11.30 leaves them out of both counts.)
    void creditCut(uint64_t stream) {
        picoquic_stream_head_t* s = picoquic_find_stream(cnx, stream);
        if (!s || s->fin_offset <= s->consumed_offset) return;
        const uint64_t came = s->consumed_offset;
        cnx->data_received += s->fin_offset - came;
        s->consumed_offset = s->fin_offset;  // (as over, for the count of streams)
        picoquic_update_max_stream_ID_local(cnx, s);
        s->consumed_offset = came;
    }

    void groupCut(uint64_t stream) {
        in.erase(stream);
        const auto it = data.find(stream);
        if (it == data.end()) return;
        const bool header = it->second.header;
        const uint64_t g = it->second.group;
        data.erase(it);
        if (header && !late(g)) groups[g].done = true;
        flush();
    }

    // What came on one of the publisher's own streams: its control stream (the first of them to start with SETUP), or
    // a group's.
    void received(uint64_t stream, const uint8_t* bytes, size_t length, bool fin) {
        if (stream == serverControl) {
            std::vector<uint8_t>& ctl = in[stream];
            ctl.insert(ctl.end(), bytes, bytes + length);
            return readControl(stream);
        }
        if (serverControl == kNone && !data.count(stream)) {
            std::vector<uint8_t>& start = in[stream];
            start.insert(start.end(), bytes, bytes + length);
            uint64_t type = 0;
            size_t used = 0;
            if (!getVarint(start.data(), start.size(), type, used)) {
                if (fin) in.erase(stream);
                return;
            }
            if (type == kSetup) {
                serverControl = stream;
                return readControl(stream);
            }
            data[stream].buf = std::move(start);
            in.erase(stream);
        } else {
            Data& ds = data[stream];
            const auto it = in.find(stream);  // (its first byte or two, from before the control stream was known)
            if (it != in.end()) {
                ds.buf = std::move(it->second);
                in.erase(it);
            }
            ds.buf.insert(ds.buf.end(), bytes, bytes + length);
        }
        readData(stream, fin);
    }

    void sendSetupAndSubscribe() {
        if (!setupSent) {
            setupSent = true;
            std::vector<uint8_t> body;
            uint64_t last = 0;
            addOption(body, last, kOptPath, address.path);
            addOption(body, last, kOptAuthority, address.host + ":" + std::to_string(address.port));
            addOption(body, last, kOptImplementation, kImplementation);
            controlOut = picoquic_get_next_local_stream_id(cnx, 1);
            const std::vector<uint8_t> msg = message(kSetup, body);
            picoquic_add_to_stream(cnx, controlOut, msg.data(), msg.size(), 0);
        }
        if (setupIn && requestStream == kNone) {
            // From the start of the group being published (a relative start one group back).
            std::vector<uint8_t> body;
            putVarint(body, 0);  // (the request id: the client's first)
            putVarint(body, address.trackNamespace.size());
            for (const std::string& f : address.trackNamespace) putBytes(body, f);
            putBytes(body, address.track);
            // (parameters in order of their types, each type the difference from the one before)
            putVarint(body, settings.passphrase.empty() ? 1 : 2);
            uint64_t last = 0;
            if (!settings.passphrase.empty()) {
                std::vector<uint8_t> token;
                putVarint(token, kTokenUseValue);
                putVarint(token, kTokenAgreed);
                token.insert(token.end(), settings.passphrase.begin(), settings.passphrase.end());
                putVarint(body, kParamAuthorization - last);
                last = kParamAuthorization;
                putVarint(body, token.size());
                body.insert(body.end(), token.begin(), token.end());
            }
            putVarint(body, kParamLocationFilter - last);
            putVarint(body, 0x01);
            putVarint(body, 1);
            requestStream = picoquic_get_next_local_stream_id(cnx, 0);
            const std::vector<uint8_t> msg = message(kSubscribe, body);
            picoquic_add_to_stream(cnx, requestStream, msg.data(), msg.size(), 0);
        }
    }

    void readControl(uint64_t stream) {
        std::vector<uint8_t>& buf = in[stream];
        uint64_t type = 0;
        std::vector<uint8_t> body;
        for (;;) {
            const Next n = nextMessage(buf, type, body);
            if (n == Next::Wait) return;
            if (n == Next::Bad || (!setupIn && type != kSetup)) return refuse("The publisher did not set the session up as MOQT does");
            if (type == kSetup && !setupIn) {
                std::string implementation;
                readSetup(body, implementation);
                setupIn = true;
                {
                    std::lock_guard lock(m);
                    st.server = implementation;
                }
                sendSetupAndSubscribe();
            }
        }
    }

    void readAnswers() {
        std::vector<uint8_t>& buf = in[requestStream];
        uint64_t type = 0;
        std::vector<uint8_t> body;
        for (;;) {
            const Next n = nextMessage(buf, type, body);
            if (n == Next::Wait) return;
            if (n == Next::Bad) return refuse("The publisher's answer is not well formed");
            Reader r{body.data(), body.size()};
            if (type == kSubscribeOk && !subscribed) {
                const uint64_t alias = r.v();
                subscribed = true;
                std::lock_guard lock(m);
                st.subscribed = true;
                st.trackAlias = alias;
                cv.notify_all();
            } else if (type == kRequestError) {
                const uint64_t code = r.v();
                r.v();
                const std::string reason = r.bytes(r.v()).substr(0, 1000);
                std::string why = code == kErrDoesNotExist   ? "The publisher has no such track"
                                  : code == kErrUnauthorized ? "The publisher refused the passphrase"
                                                             : "The publisher refused the subscription";
                if (code == kErrUnauthorized && !reason.empty()) why = reason;  // (its own words say it)
                else if (!reason.empty()) why += ": " + reason;
                picoquic_close(cnx, 0);
                return fail(why);
            } else if (type == kPublishDone) {
                std::lock_guard lock(m);
                st.ended = true;
                cv.notify_all();
            }
        }
    }

    static int event(picoquic_cnx_t*, uint64_t stream, uint8_t* bytes, size_t length, picoquic_call_back_event_t ev, void* ctx, void*) {
        auto* d = static_cast<Impl*>(ctx);
        if (d->refused && ev != picoquic_callback_close && ev != picoquic_callback_application_close && ev != picoquic_callback_stateless_reset) return 0;
        switch (ev) {
            case picoquic_callback_stream_data:
            case picoquic_callback_stream_fin: {
                const bool fin = ev == picoquic_callback_stream_fin;
                if (stream == d->requestStream) {
                    std::vector<uint8_t>& answers = d->in[stream];
                    answers.insert(answers.end(), bytes, bytes + length);
                    d->readAnswers();
                    if (fin && !d->subscribed && !d->refused) d->fail("The publisher ended the request unanswered");
                } else if ((stream & 3) == 3) {
                    d->received(stream, bytes, length, fin);
                }
                d->keepWithin();
                break;
            }
            case picoquic_callback_stream_reset:
                d->creditCut(stream);
                if (stream == d->requestStream) d->fail("The publisher ended the subscription");
                else d->groupCut(stream);
                d->keepWithin();
                break;
            case picoquic_callback_almost_ready:
            case picoquic_callback_ready:
                d->sendSetupAndSubscribe();
                break;
            case picoquic_callback_close:
            case picoquic_callback_application_close:
            case picoquic_callback_stateless_reset: {
                std::string why;
                bool ended = false;
                {
                    std::lock_guard lock(d->m);
                    why = d->certError;
                    ended = d->st.ended || d->stopping;
                }
                if (ended) {
                    // (the track over, or this end leaving: no error)
                    std::lock_guard lock(d->m);
                    d->closed = true;
                    d->cv.notify_all();
                } else {
                    d->fail(why.empty() ? (d->subscribed ? "The publisher closed the session" : "Cannot set a session up with " + d->address.host + ":" + std::to_string(d->address.port)) : why);
                }
                if (d->cnx) picoquic_set_callback(d->cnx, ignoreEvents, nullptr);
                break;
            }
            default:
                break;
        }
        return 0;
    }

    static int loopEvent(picoquic_quic_t*, picoquic_packet_loop_cb_enum mode, void* ctx, void*) {
        auto* d = static_cast<Impl*>(ctx);
        if (mode == picoquic_packet_loop_wake_up) {
            bool stop = false;
            {
                std::lock_guard lock(d->m);
                stop = d->stopping && !d->closed;
            }
            if (stop) picoquic_close(d->cnx, 0);
        }
        return 0;
    }
};

Subscriber::Subscriber() : d_(std::make_unique<Impl>()) {}
Subscriber::~Subscriber() { stop(); }

bool Subscriber::start(const SubscriberSettings& s, std::string* error) {
    stop();
    Impl& d = *d_;
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        stop();
        return false;
    };
    d.settings = s;
    if (!parseAddress(s.url, d.address, error)) return false;
    d.fingerprint.clear();
    for (char c : s.fingerprint.empty() ? d.address.fingerprint : s.fingerprint)
        if (c != ':') d.fingerprint += char(std::tolower(static_cast<unsigned char>(c)));
    if (!d.fingerprint.empty() && (d.fingerprint.size() != 64 || !std::all_of(d.fingerprint.begin(), d.fingerprint.end(), [](unsigned char c) { return std::isxdigit(c); })))
        return fail("A fingerprint is a SHA-256: 64 hex digits");
    sockaddr_storage to{};
    std::string why;
    if (!resolve(d.address.host, d.address.port, to, &why)) return fail(why);
    {
        std::lock_guard lock(d.m);
        d.st = {};
        d.closed = d.stopping = false;
        d.certError.clear();
        d.out.clear();
        d.outAt = 0;
    }
    d.setupSent = d.setupIn = d.subscribed = d.refused = false;
    d.controlOut = d.requestStream = d.serverControl = kNone;
    d.in.clear();
    d.data.clear();
    d.groups.clear();
    d.current = 0;
    d.began = false;
    d.currentDone = true;
    d.quic = picoquic_create(1, nullptr, nullptr, nullptr, kAlpn, nullptr, nullptr, nullptr, nullptr, nullptr, picoquic_current_time(), nullptr,
                             nullptr, nullptr, 0);
    if (!d.quic) return fail("Cannot start QUIC");
    picoquic_set_default_tp_value(d.quic, picoquic_tp_max_datagram_frame_size, 1500);
    picoquic_set_default_tp_value(d.quic, picoquic_tp_initial_max_streams_uni, kSubscriberStreams);
    picoquic_set_default_tp_value(d.quic, picoquic_tp_initial_max_streams_bidi, kPublisherRequests);
    picoquic_set_max_data_control(d.quic, kSubscriberWindow);
    if (ptls_openssl_init_verify_certificate(&d.verifier, nullptr) != 0) return fail("Cannot check certificates");
    d.verifierMade = true;
    d.overrider.super.cb = Impl::verify;
    d.overrider.d = &d;
    d.verifier.override_callback = &d.overrider.super;
    picoquic_set_verify_certificate_callback(d.quic, &d.verifier.super, nullptr);
    d.cnx = picoquic_create_client_cnx(d.quic, reinterpret_cast<sockaddr*>(&to), picoquic_current_time(), 0, d.address.host.c_str(), kAlpn, Impl::event, &d);
    if (!d.cnx) return fail("Cannot start a QUIC connection to " + d.address.host);
    d.param = {};
    d.param.local_af = to.ss_family;
    int ret = 0;
    d.thread = picoquic_start_network_thread(d.quic, &d.param, Impl::loopEvent, &d, &ret);
    if (!d.thread) return fail("Cannot start the QUIC thread");
    std::unique_lock lock(d.m);
    const bool answered = d.cv.wait_for(lock, std::chrono::milliseconds(std::max(100, s.timeoutMs)), [&] { return d.st.subscribed || d.closed; });
    if (d.st.subscribed) return true;
    why = !d.st.error.empty() ? d.st.error : !d.certError.empty() ? d.certError
        : answered ? "The publisher refused the subscription"
                   : "No answer from " + d.address.host + ":" + std::to_string(d.address.port) + " (is a Media over QUIC publisher there?)";
    lock.unlock();
    return fail(why);
}

void Subscriber::stop() {
    Impl& d = *d_;
    if (d.thread) {
        {
            std::lock_guard lock(d.m);
            d.stopping = true;
        }
        picoquic_wake_up_network_thread(d.thread);
        std::unique_lock lock(d.m);
        d.cv.wait_for(lock, std::chrono::milliseconds(300), [&] { return d.closed || d.thread->thread_is_closed; });
        lock.unlock();
        picoquic_delete_network_thread(d.thread);
        d.thread = nullptr;
    }
    if (d.quic) {
        picoquic_free(d.quic);
        d.quic = nullptr;
    }
    d.cnx = nullptr;
    if (d.verifierMade) {
        ptls_openssl_dispose_verify_certificate(&d.verifier);
        d.verifierMade = false;
    }
    std::lock_guard lock(d.m);
    d.closed = true;
    heldTogether -= d.accounted;
    d.accounted = 0;
    d.cv.notify_all();
}

int Subscriber::read(uint8_t* buf, int size, int timeoutMs) {
    Impl& d = *d_;
    std::unique_lock lock(d.m);
    d.cv.wait_for(lock, std::chrono::milliseconds(std::max(0, timeoutMs)), [&] { return d.outAt < d.out.size() || d.closed || d.st.ended; });
    if (d.outAt < d.out.size()) {
        const size_t n = std::min(size_t(std::max(0, size)), d.out.size() - d.outAt);
        std::memcpy(buf, d.out.data() + d.outAt, n);
        d.outAt += n;
        const size_t freed = std::min(n, d.accounted);
        heldTogether -= freed;
        d.accounted -= freed;
        d.st.heldBytes = int64_t(d.accounted);
        if (d.outAt == d.out.size()) {
            d.out.clear();
            d.outAt = 0;
        }
        return int(n);
    }
    return d.closed || d.st.ended ? -1 : 0;
}

Subscriber::Status Subscriber::status() const {
    std::lock_guard lock(d_->m);
    return d_->st;
}

#endif

}  // namespace montage::moq
