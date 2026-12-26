// Montage — ST 2110's packets put straight on an interface's transmit queue, past the kernel's IP and UDP layers
// (render/St2110's kernel bypass). On Linux through an AF_XDP socket: its packet memory (UMEM) shared with the kernel,
// each packet written there whole (Ethernet, IPv4 and UDP headers made here) and handed to the interface's queue
// through a ring, the interface's driver sending it with no copy where it supports that and with one otherwise. Only
// sending: no XDP program is loaded, so nothing the computer receives changes. Needs CAP_NET_RAW (and the packet
// memory within RLIMIT_MEMLOCK); elsewhere, or without it, `open` says why and the sender keeps to its sockets.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace montage::st2110::bypass {

// Whether this build and system can bypass the kernel at all (else why not).
bool supported(std::string* why = nullptr);

class Queue {
public:
    Queue();
    ~Queue();
    Queue(const Queue&) = delete;
    Queue& operator=(const Queue&) = delete;

    // On the interface whose IPv4 address is `interfaceAddress` (else the one routing picks to reach `probeTo`, an
    // IPv4 address in text); false with why.
    bool open(const std::string& interfaceAddress, const std::string& probeTo, std::string* why);
    // A destination (IPv4 and port) sent to from `source` (its address in text, "" the interface's own) and `sourcePort`:
    // its headers made once, the next hop's hardware address found (a multicast group's from its address, a unicast
    // one's from the neighbour table, asked for by `prime`, which sends one datagram the system's way, where it is not
    // there yet). Its number for `send`, or -1 with why.
    int addRoute(const std::string& source, int sourcePort, const std::string& to, int port, int ttl, int dscp,
                 const std::function<void()>& prime, std::string* why);
    // A UDP payload to route `route`, queued and the interface told (Sent); Full when the queue stayed full for a few
    // milliseconds (the packet is lost, as a network would lose it); Failed when it cannot go (the interface down, the
    // queue not open, no such route, or a payload larger than maxPayload): a path failing, not a busy one.
    enum class Result { Sent, Full, Failed };
    Result send(int route, const uint8_t* payload, size_t size);
    std::string interfaceName() const;
    bool zeroCopy() const;  // the driver sends from the packet memory itself
    int64_t sent() const;
    // The packet memory's frames not in flight, those just come back among them (for the tests: each once, and every
    // one of them when nothing is in flight).
    std::vector<uint64_t> freeFrames() const;
    // The largest UDP payload a packet may carry here.
    size_t maxPayload() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

// Whether the packet last put in the transmit ring, in the packet memory's `frame`, is still in it after the system would
// not send: `producer` and `consumer` the ring's indices, `free` the frames that have come back. One come back has been
// read (and dropped), whatever `consumer` says: some kernels do not move it on when the call ends in an error.
bool stillQueued(uint32_t producer, uint32_t consumer, const std::vector<uint64_t>& free, uint64_t frame);

}  // namespace montage::st2110::bypass
