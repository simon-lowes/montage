// Montage — Media over QUIC Transport (MOQT, the IETF's draft-ietf-moq-transport-23, ALPN "moqt-23") straight over
// QUIC, Montage's own QUIC being picoquic with picotls (both MIT, fetched at configure time: OpenSSL 3.0 has no QUIC).
//
// A Publisher is a QUIC server offering one track (a namespace and a name) to subscribers that connect to it: each
// group of the track is a stream of its own (one subgroup), made of objects in order, and a subscriber that falls too
// far behind (PublisherSettings::maxBehindBytes) has what it was not sent dropped rather than waiting for it. Each
// subscriber starts at the start of the group being published (or a later one, as its location filter asks), so a
// track whose groups each start with what a decoder needs to begin (an MPEG transport stream's tables and a key frame,
// as the review stream's do) can be joined at any time. A Subscriber connects to such a server (or any MOQT publisher that offers the track over
// QUIC), subscribes and gives the objects as one byte stream, groups in order, a group that came too late skipped.
//
// What either end makes the other hold is limited (Moq.cpp says how much, and why that much): anybody who reaches a
// publisher's port can connect before giving a passphrase, and a link can lead to any publisher.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace montage::moq {

// Whether this build has Media over QUIC (and why not).
bool available(std::string* why = nullptr);

// The draft's variable-length integers (the count of leading 1 bits in the first byte gives the length: 1 to 9
// bytes, up to 64 bits), written in their shortest form.
void putVarint(std::vector<uint8_t>& out, uint64_t v);
// One read from `size` bytes: false when they end before it does.
bool getVarint(const uint8_t* p, size_t size, uint64_t& v, size_t& used);

// A moqt:// address: "moqt://host:port/namespace/…/track" (the port 443 when left out), the path's last part the
// track's name and the parts before it its namespace's (at least one). Each part is percent-decoded. A query's
// "fingerprint=" names the server's certificate (as SubscriberSettings' does), so one link says where and whose.
struct Address {
    std::string host;
    int port = 443;
    std::string path;  // as written, sent to the server
    std::vector<std::string> trackNamespace;
    std::string track;
    std::string fingerprint;  // from the query, as given
};
bool parseAddress(const std::string& url, Address& out, std::string* error = nullptr);
bool isAddress(const std::string& url);

struct PublisherSettings {
    std::string host = "0.0.0.0";  // the address listened on ("0.0.0.0" or "::": all of this computer's)
    int port = 4443;               // UDP; 0 any free one (port() then says which)
    std::vector<std::string> trackNamespace{"montage"};
    std::string track = "program";
    std::string certificateFile, keyFile;  // PEM: the server's certificate and its key
    // Given: each subscription must give it (as its AUTHORIZATION TOKEN, by value), or is refused as unauthorized.
    std::string passphrase;
    // A subscriber with more than this of the groups before still unsent when a group starts (and more than two
    // groups' worth, so a high bit rate has seconds to recover in too) has all of that dropped, and goes on from the
    // group that starts.
    size_t maxBehindBytes = size_t(4) << 20;
};

class Publisher {
public:
    Publisher();
    ~Publisher();
    Publisher(const Publisher&) = delete;
    Publisher& operator=(const Publisher&) = delete;

    bool start(const PublisherSettings& s, std::string* error = nullptr);
    // Each subscription ends (PUBLISH_DONE, the track ended) and the server stops.
    void stop();
    bool running() const;
    int port() const;

    // A new group starts: the objects published after it go in it.
    void startGroup();
    // One object, appended to the group (a group is started first if there is none).
    void publish(const uint8_t* data, size_t size);

    struct Stats {
        int sessions = 0, subscribers = 0;
        int64_t groups = 0, objects = 0, bytes = 0;
        int64_t groupsDropped = 0;  // group streams reset for subscribers that fell behind
        int64_t behindBytes = 0;    // unsent to the subscriber furthest behind, as the last group started
        int64_t heldBytes = 0;      // what clients sent that is not read yet (messages cut short, waiting requests)
        int64_t wrongPassphrases = 0;
        std::string error;
    };
    Stats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

struct SubscriberSettings {
    std::string url;  // moqt://host:port/namespace/track
    // The SHA-256 of the server's certificate (64 hex digits, colons allowed) for a certificate of its own making
    // (else the address's own, ?fingerprint=…); empty: the system's authorities must sign it, for the host named.
    std::string fingerprint;
    int timeoutMs = 10000;  // for the connection and the subscription's answer
    std::string passphrase;  // the publisher's, when it asks for one (sent only once its certificate is the one wanted)
};

class Subscriber {
public:
    Subscriber();
    ~Subscriber();
    Subscriber(const Subscriber&) = delete;
    Subscriber& operator=(const Subscriber&) = delete;

    // Connects, sets the session up and subscribes; true once the publisher took the subscription (SUBSCRIBE_OK),
    // false and why when it could not connect, the certificate was not the one wanted or the publisher refused it.
    bool start(const SubscriberSettings& s, std::string* error = nullptr);
    void stop();

    // The track's bytes as they come: up to `size`, waiting up to timeoutMs for some. 0 when none came in that time;
    // -1 once the track has ended (or the session closed) and everything before was read.
    int read(uint8_t* buf, int size, int timeoutMs);

    struct Status {
        bool subscribed = false, ended = false;
        std::string error;
        uint64_t trackAlias = 0;
        int64_t groups = 0, objects = 0, bytes = 0;
        int64_t groupsSkipped = 0;  // groups left unfinished because later ones came, or its reader was too far behind
        int64_t heldBytes = 0;      // received and not yet read
        std::string server;         // the publisher's MOQT_IMPLEMENTATION, when it gives one
    };
    Status status() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace montage::moq
