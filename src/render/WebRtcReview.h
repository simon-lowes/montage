// Montage — live review in any web browser: the Program monitor streamed over WebRTC to a page Montage serves itself,
// which a client opens from a link with nothing to install. Montage listens on one port for HTTPS (a certificate the
// user gives, or one it makes for this computer) and for the WebRTC media (UDP, the same port number). The page asks
// for the passphrase, then offers to receive (WHEP: POST /whep with the passphrase as a bearer token); each viewer gets
// the picture as H.264 (or AV1 or HEVC, whichever the browser decodes; one encoder for each in use, shared by the
// viewers on it) with stereo Opus, encrypted by DTLS-SRTP. A data channel carries each picture's sequence frame and
// timecode (by its RTP timestamp, so the page knows which frame it shows), and brings back the reviewer's notes and
// drawings, which land as markers at the frame they saw (render/RemoteReview.h's RemoteMarker), and their pointer,
// shown to the other viewers and over the Program monitor. Several viewers at once; NAT traversal through STUN and TURN
// servers the user names (none by default). Other WHEP players can pull the same stream with the passphrase.
#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "render/RemoteReview.h"

namespace montage::output {

// A certificate and private key (PEM) for these host names and addresses: an ECDSA P-256 key (RSA 2048 where Qt's TLS
// is the system's own), self-signed, valid two years. Browsers warn about it until the reviewer accepts it. False and
// why when it cannot be made.
bool makeReviewCertificate(const std::vector<std::string>& hosts, std::string& certificatePem, std::string& keyPem,
                           std::string* error = nullptr);
// This computer's names and addresses, for such a certificate.
std::vector<std::string> reviewCertificateHosts();

// How one viewer is steered on the simulcast ladder (rung 0 the largest) from their receiver reports and, where their
// browser reports when packets arrive, from the queue on the way to them (render/ReviewCongestion.h). More than a tenth
// of the packets lost, or a queue that stands and does not drain, moves them down (to the rung that fits what got
// through, at least one down); after a while without much loss they try the rung above. With arrival reports a try is
// first a probe: a short burst of padding at the rung above's rate, and the move is made only when that arrived
// without queueing. A try fails when heavy loss or a standing queue comes within 20 s of it, however late the reports
// bring it, and a probe when it is delayed; either is then not made again for twice as long (8 s at first, at most
// 32 s). Some loss (2-10%) puts the next try off once, not for good: a link that always loses a little still climbs
// back.
struct RungSteering {
    using Clock = std::chrono::steady_clock;
    Clock::time_point movedAt = Clock::now(), nextTry = Clock::now() + std::chrono::seconds(3);
    Clock::time_point triedAt;  // when the last try began
    std::chrono::milliseconds hold{8000};
    bool trying = false;         // moved up a rung lately, to see whether it fits
    bool postponed = false;      // the next try already put off by some loss
    bool probes = false;         // arrival reports are coming: a try begins as a probe
    bool probing = false;        // a probe is being sent and judged
    // A receiver report (made at `at`, read at `now`) with this share lost: the rung to go to (`rung` to stay; with
    // `probes`, a try due sets `probing` instead of moving).
    // tooBig(i): rung i's rate is more than what got through; usable(i): rung i has a working encoder.
    int report(int rung, int last, double loss, Clock::time_point at, Clock::time_point now,
               const std::function<bool(int)>& tooBig, const std::function<bool(int)>& usable);
    // The queue to the viewer stands (seen at `now`): the rung to go to, as for heavy loss.
    int delayed(int rung, int last, Clock::time_point now, const std::function<bool(int)>& tooBig,
                const std::function<bool(int)>& usable);
    // The probe's verdict: the rung to go to (the one above when it arrived without queueing).
    int probed(int rung, bool arrived, Clock::time_point now, const std::function<bool(int)>& usable);
    // The viewer is on the new rung now (reports and tries count from here, not from when it was asked for).
    void switched(Clock::time_point now);

private:
    int down(int rung, int last, Clock::time_point now, const std::function<bool(int)>& tooBig, const std::function<bool(int)>& usable);
};

class BrowserReviewBackend : public ReviewBackend {
public:
    BrowserReviewBackend();
    ~BrowserReviewBackend() override;
    std::string name() const override { return "Browser"; }
    bool available(std::string* why = nullptr) override;
    std::vector<Device> devices() override;
    void setSettings(const StreamSettings& s) override;
    StreamSettings settings() const override;
    void setSequence(Id id) override;
    bool open(const Device& device, const Mode& mode, const Signal& signal, int audioChannels, int audioRate,
              std::string* error) override;
    bool send(const VideoFrame& frame, const Audio& audio) override;
    void close() override;
    void wake() override;
    // Viewers watching.
    int receivers() override;
    ReviewStats stats() const override;
    std::vector<RemoteMarker> takeMarkers() override;
    std::vector<ReviewPointer> pointers() const override;
    int bringBack(const std::string& viewer = {}) override;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

// The review page and its script as served (the script reads its settings from the server once the passphrase is
// given).
const char* browserReviewPage();
const char* browserReviewScript();

}  // namespace montage::output
