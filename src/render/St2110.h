// Montage — SMPTE ST 2110 over IP: the program as a facility's IP plant takes it, as DeckLink IP and AJA's IP cards
// send it.
//  - ST 2110-20 video: RFC 4175 pixel groups, YCbCr 4:2:2 or 4:4:4 or RGB at 8, 10 or 12 bits, progressive or
//    interlaced (each field on its own), one sample row range per packet (the general packing mode), sent spread over
//    each frame's time: wide pacing (ST 2110-21's TPW), or narrow (TPN: each packet at its own time, the receiver's
//    buffer kept within the narrow sender's bounds; measurePacing() checks a run of send times against them).
//  - ST 2110-30 audio: AES67's L24 or L16, 1 ms or 125 µs packets, up to 8 channels at 48 kHz.
//  - ST 2110-31 AES3 transparent audio: each AES3 subframe whole (its 24 bits, validity, user and channel status bits)
//    in an AM824 word, so a payload that is not PCM (an ST 337 data burst) goes through bit for bit.
//  - ST 2110-22 constant bit-rate compressed video: JPEG XS (media/JpegXs.h, through SVT-JPEG-XS) as RFC 9134
//    carries it, in its codestream or slice packetisation mode, each frame the same number of bytes in the same number
//    of packets, paced evenly over the frame as ST 2110-21's wide senders send (or narrow ones). Received in either
//    mode and in either order (sequential, or slices out of order: transmode 0).
//  - ST 2110-41 fast metadata (as its 2026 edition has it): data items (a 22-bit type, its K bit and contents in 32-bit
//    words) with each frame, and objects too big for a packet in segments (its Annex A).
//  - ST 2022-7: each stream sent on two paths at once (and merged again by RTP sequence number where received).
//  - ST 2110-40 ancillary data (RFC 8331): ancillary time code (ST 12-2), CEA-608/708 captions in a CDP (ST 334) and
//    HDR static metadata (ST 2108-1), a packet each frame or field even with none.
//  - An SDP file for each stream, with the parameters ST 2110-20, -30 and -40 require.
// Timing: RTP timestamps are taken from PTP time (ST 2059-1's epoch, TAI), read from the system clock as linuxptp
// (ptp4l and phc2sys) or the operating system keeps it in step with the grandmaster: Linux's TAI clock, else UTC plus
// the leap seconds. Packets go through the operating system's UDP sockets, unicast or multicast, or on Linux where
// the system allows it (CAP_NET_RAW) straight to the network card's queue (AF_XDP: render/St2110Bypass.h), the
// sockets taking over where it does not.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <utility>
#include <memory>
#include <string>
#include <vector>

#include "core/Model.h"
#include "render/ReferenceOutput.h"

namespace montage {
struct JxsPicture;
}

namespace montage::st2110 {

struct Endpoint {
    std::string address;  // IPv4, unicast or multicast
    int port = 0;
};
// "239.100.0.1:5004" (or an address alone, taking `port`); false when it is not one.
bool parseEndpoint(const std::string& text, Endpoint& out, int port = 5004);
std::string endpointText(const Endpoint& e);
bool isMulticast(const std::string& address);

// PTP time: nanoseconds since 1970-01-01 TAI, and where it came from ("TAI clock", or "system clock + 37 s" when
// nothing sets the TAI offset, so no PTP daemon keeps the clock).
int64_t ptpNowNs(std::string* source = nullptr);

// ---- What the streams carry.
// ST 2110-20's samplings: YCbCr 4:2:2 (Cb Y Cr Y for each pair of pixels), 4:4:4 (Cb Y Cr for each) and RGB (R G B).
enum class Sampling { Ycc422, Ycc444, Rgb };
std::string samplingName(Sampling s);  // as the SDP names it ("YCbCr-4:2:2", "YCbCr-4:4:4", "RGB")
bool parseSampling(const std::string& name, Sampling& out);
struct VideoFormat {
    int width = 1920, height = 1080;
    Rational fps{25, 1};  // frames a second (an interlaced format's frames are its field pairs)
    bool interlaced = false;
    Sampling sampling = Sampling::Ycc422;
    int depth = 10;       // 8, 10 or 12
    std::string colorimetry = "BT709";  // BT709, BT2020 or BT2100
    std::string tcs = "SDR";            // SDR, PQ or HLG
    // ST 2110-22: "jxsv", JPEG XS (RFC 9134), in place of ST 2110-20's "raw" pixel groups.
    std::string codec = "raw";
    double bpp = 5;          // (jxsv) bits a pixel, so each frame's bytes: width x height x bpp / 8
    int packetMode = 0;      // (jxsv) RFC 9134's packetization mode: 0 codestream, 1 slice
    bool sequential = true;  // (jxsv) RFC 9134's transmode: 1 sent in order, 0 in any order (slice mode only)
    // (jxsv) the codestream's profile, level and sublevel as RFC 9134's SDP names them, and the stream's bandwidth
    // (ST 2110-22's b=AS: its IP packets' kilobits a second); a sender finds them when it opens, a receiver from the SDP
    std::string profile, level, sublevel;
    int64_t bandwidthKbps = 0;
    // ST 2110-21's sender type: narrow (2110TPN, each packet in its own slot through the frame's active time, the
    // packets of the vertical blanking's lines left out: the gapped model) or wide (2110TPW, the default)
    bool narrow = false;
    bool jpegXs() const { return codec == "jxsv"; }
};
struct AudioFormat {
    int channels = 2;
    int rate = 48000;
    int bits = 24;          // L24, or L16
    int packetUs = 1000;    // 1 ms packets (ST 2110-30 level A), or 125 µs (level C)
    bool aes3 = false;      // ST 2110-31: AES3 subframes as AM824 words (`bits` not used)
    int packetSamples() const { return int(int64_t(rate) * packetUs / 1000000); }
};
struct SdpOptions {
    std::string source;          // the sender's address ("" = 0.0.0.0)
    std::string name = "Montage";
    std::string refclk = "ptp=IEEE1588-2008:traceable";  // ts-refclk (a grandmaster's "ptp=IEEE1588-2008:<id>:<domain>")
    uint64_t session = 1;
    int ttl = 16;
    std::string source2;  // the second path's sender address (ST 2022-7)
};
// A stream's SDP; with a second destination `to2` (ST 2022-7), both as one session's two media descriptions grouped as
// duplicates (RFC 7104's "a=group:DUP"), the second from `o.source2`.
std::string videoSdp(const VideoFormat& f, const Endpoint& to, int payloadType, const SdpOptions& o, const Endpoint* to2 = nullptr);
std::string audioSdp(const AudioFormat& f, const Endpoint& to, int payloadType, const SdpOptions& o, const Endpoint* to2 = nullptr);
// (`ids`: the DID/SDID pairs it carries)
std::string ancSdp(const VideoFormat& f, const Endpoint& to, int payloadType, const SdpOptions& o,
                   const std::vector<std::pair<int, int>>& ids = {{0x60, 0x60}, {0x61, 0x01}}, const Endpoint* to2 = nullptr);
// ST 2110-41 fast metadata's stream (`types`: the data item types it carries, its fmtp's DIT, in hexadecimal).
std::string metadataSdp(const Endpoint& to, int payloadType, const SdpOptions& o, const std::vector<uint32_t>& types, const Endpoint* to2 = nullptr);
// An SDP's media format parameters (its a=fmtp line's "name=value;" pairs) and rtpmap encoding ("raw/90000").
std::map<std::string, std::string> sdpParameters(const std::string& sdp, std::string* encoding = nullptr);

// ---- RTP.
struct RtpState {
    uint8_t payloadType = 96;
    uint32_t ssrc = 0;
    uint32_t sequence = 0;  // RFC 4175's extended sequence number above the RTP header's 16 bits
};
// An RTP packet as received: header fields and payload.
struct RtpPacket {
    bool marker = false;
    uint8_t payloadType = 0;
    uint16_t sequence = 0;
    uint32_t timestamp = 0, ssrc = 0;
    const uint8_t* payload = nullptr;
    size_t size = 0;
};
bool parseRtp(const uint8_t* data, size_t size, RtpPacket& out);

// A picture's samples as ST 2110-20's pixel groups order them (see Sampling), each its code at `depth` bits, rows in
// turn.
struct Raster {
    int width = 0, height = 0;
    Sampling sampling = Sampling::Ycc422;
    int depth = 10;
    std::vector<uint16_t> samples;
    Raster() = default;
    Raster(int w, int h, Sampling s, int d) : width(w), height(h), sampling(s), depth(d), samples(size_t(rowSamples()) * size_t(std::max(h, 0))) {}
    int rowSamples() const { return sampling == Sampling::Ycc422 ? width * 2 : width * 3; }
    uint16_t* row(int r) { return samples.data() + size_t(r) * size_t(rowSamples()); }
    const uint16_t* row(int r) const { return samples.data() + size_t(r) * size_t(rowSamples()); }
    bool operator==(const Raster& o) const = default;
};
// An interlaced frame's field (1: the rows 0, 2, 4...; 2: the rows 1, 3, 5...) as a raster of half its height, and a
// field woven back into its frame's rows.
Raster fieldOf(const Raster& frame, int field);
// Which rows of an interlaced frame `height` rows tall its field `field` holds (1: the first sent, the earlier in time,
// ST 2110-20's F 0; 2: the second): 1 the rows 0, 2, 4..., 2 the rows 1, 3, 5.... A 525-line frame (486 active lines)
// has its first field on its odd rows (lower field first), as the reference output weaves it; every other frame its
// first on its even rows.
int fieldRows(int height, int field);
void weaveField(Raster& frame, const Raster& field, int which);
// A pixel group: the fewest pixels whose samples fill whole bytes (RFC 4175 and ST 2110-20's table).
struct Pgroup {
    int pixels = 2, bytes = 5;
};
Pgroup pgroup(Sampling s, int depth);
// Whether ST 2110-20 carries a picture of this width in whole pixel groups at this sampling and depth.
bool videoFormatOk(const VideoFormat& f, std::string* why = nullptr);

// Where packets go as they are made (false: sending failed).
using PacketSink = std::function<bool(const uint8_t* data, size_t size)>;

// ---- ST 2110-22's JPEG XS (RFC 9134).
// A raster as JPEG XS's planes (Y, Cb, Cr or R, G, B) and back.
JxsPicture jxsPictureOf(const Raster& r);
Raster rasterOf(const JxsPicture& p);
// The boxes RFC 9134 puts before each codestream (ISO/IEC 21122-3's): the video support box (the stream's maximum bit
// rate, frame rate, sampling, profile and level) and the colour specification box (the format's CICP code points).
std::vector<uint8_t> jxsvBoxes(const VideoFormat& f, uint16_t ppih, uint16_t plev, uint32_t codestreamBytes);
// One frame as RFC 9134's packets (or with `field` 1 or 2 an interlaced frame's field, each field a codestream of its
// own, sent under the frame's timestamp and F count, its last packet marked): `boxes`, then the codestream (as
// JxsEncoder makes it; `units` its header's and each slice's bytes, for the slice packetization mode), each packet a
// 4-byte payload header and at most `maxPayload` bytes, every packet of a packetization unit as long but its last;
// `frameCount` the F counter's frame.
bool packJxsv(const std::vector<uint8_t>& boxes, const uint8_t* codestream, size_t size, const std::vector<uint32_t>& units, int packetMode,
              int64_t frameCount, uint32_t timestamp, RtpState& rtp, const PacketSink& send, int maxPayload = 1200, int field = 0);
// The most bytes a frame of a JPEG XS format's packets may come to (JxsvAssembler::setFrameLimit): its picture at the
// bits a pixel its SDP names, at the bits of the picture uncompressed (a sender may code that many: 36 for 4:4:4 at 12
// bits), or at 24, whichever is most, and the boxes before it.
size_t jxsvFrameLimit(const VideoFormat& f);
// Packets a frame of `size` bytes makes (`units` its slices', in the slice mode).
int jxsvPacketCount(size_t boxBytes, size_t size, const std::vector<uint32_t>& units, int packetMode, int maxPayload = 1200);
// Rebuilds codestreams from RFC 9134 packets. A frame missing packets keeps what came: the slices they carried are
// taken from the frame before (the same bytes each frame, at a constant bit rate), so a lost packet damages only the
// lines of its slices; without a frame before to take them from, the frame is passed over. A frame is held to
// `frameLimit` bytes of packets (by default the largest picture taken here, uncompressed at 4:4:4 and 12 bits): what
// a sender puts under one timestamp past that is dropped as it comes, and the frame passed over.
class JxsvAssembler {
public:
    JxsvAssembler() = default;
    static constexpr size_t kLargestFrame = size_t(8192) * 4320 * 9 / 2 + 65536;
    static constexpr size_t kMostParts = 400000;  // (packets a frame: the largest in packets of 512 bytes, and more)
    void setFrameLimit(size_t bytes) { limit_ = std::clamp<size_t>(bytes, 4096, kLargestFrame); }
    size_t frameLimit() const { return limit_; }
    size_t heldBytes() const { return bytes_; }  // of the frame being built
    // A packet; true when it completed a frame (`codestream()` then holds it, `timestamp()` its timestamp).
    bool add(const RtpPacket& p);
    const std::vector<uint8_t>& codestream() const { return done_; }
    uint32_t timestamp() const { return doneTimestamp_; }
    // Which picture it was: 0 a frame, 1 or 2 an interlaced frame's first or second field (each its own codestream,
    // under the frame's timestamp; a field's missing slices are taken from the field before, the other one).
    int field() const { return doneField_; }
    int64_t lost() const { return lost_; }            // packets missing by their sequence numbers
    int64_t lostInFrame() const { return doneLost_; } // packets missing from the frame last completed (0: whole)
    int concealedSlices() const { return doneConcealed_; }  // its slices taken from the frame before
    int64_t passedOver() const { return passedOver_; }      // frames too damaged to rebuild
    int packetMode() const { return mode_; }
    // The bytes held: the frame being built and the last one completed (which a later frame's missing slices are
    // taken from), each once.
    size_t keptBytes() const { return bytes_ + done_.capacity(); }

private:
    struct Part {
        int sep = 0, p = 0;
        bool last = false;
        std::vector<uint8_t> data;
    };
    std::vector<Part> parts_;
    size_t limit_ = kLargestFrame, bytes_ = 0;  // (the frame being built: its packets' bytes, and the most it may hold)
    bool over_ = false;                         // (it went past that: nothing more of it is kept)
    uint32_t timestamp_ = 0, doneTimestamp_ = 0;
    int field_ = 0, doneField_ = 0;
    bool started_ = false;
    int mode_ = 0;
    int64_t lastSeq_ = -1, lost_ = 0, frameLost_ = 0, doneLost_ = 0, passedOver_ = 0;
    int doneConcealed_ = 0;
    // The frame before (done_, the last frame completed): where its slices start (and its end), its boxes' bytes,
    // and a full packet's payload.
    std::vector<size_t> prevSlices_;
    size_t prevBoxes_ = 0, unit_ = 0;
    std::vector<uint8_t> done_;
    // RFC 9134's out-of-order transmission (T 0, slice mode only): the frame's packets put in order by their units
    // (the header segment's, then each slice's, by SEP) and their P counters, and the frame ended once every unit has
    // come whole (each counted to its last packet), not by the marker, which may come before others.
    bool ordered_ = true;
    std::map<int, std::pair<int, int>> unitCounts_;  // (by SEP: packets come, and the last's P plus one; 0 not yet)
    int unitsWhole_ = 0, slicesExpected_ = -1;
    bool letGo_ = false;  // (a frame past the limit, out of order, ended at its marker: its timestamp and field)
    uint32_t letGoTimestamp_ = 0;
    int letGoField_ = 0;
    bool outOfOrderWhole();
    bool finish();
};

// One picture (a frame, or with `field` 1 or 2 an interlaced frame's first or second field: the rows fieldRows names) as ST 2110-20
// packets: `format` V210 or UYVY rows (the reference output's), `stride` bytes apart, cut into packets of at most
// `maxPayload` bytes of pixels (whole pixel groups, a row range each), the last marked.
bool packVideo(const uint8_t* data, size_t stride, output::PixelFormat format, int width, int height, int field, uint32_t timestamp,
               RtpState& rtp, const PacketSink& send, int maxPayload = 1200);
// The same from a raster, at its sampling and depth.
bool packVideo(const Raster& picture, int field, uint32_t timestamp, RtpState& rtp, const PacketSink& send, int maxPayload = 1200);
// Packets a picture makes (for pacing).
int videoPacketCount(int width, int height, int depth, bool interlaced, int maxPayload = 1200, Sampling sampling = Sampling::Ycc422);
// Rebuilds pictures from ST 2110-20 packets (fields woven into their frame): into rows of V210 or UYVY, or a raster.
class VideoAssembler {
public:
    VideoAssembler(int width, int height, output::PixelFormat format, bool interlaced);
    VideoAssembler(int width, int height, Sampling sampling, int depth, bool interlaced);
    // A packet; true when it completed a frame (`frame()` or `raster()` then holds it, and `timestamp()` its first
    // field's).
    bool add(const RtpPacket& p);
    const std::vector<uint8_t>& frame() const { return done_; }
    const Raster& raster() const { return doneRaster_; }
    uint32_t timestamp() const { return doneTimestamp_; }
    int64_t lost() const { return lost_; }  // packets missing by their sequence numbers
    // Packets missing from the frame last completed (0: whole).
    int64_t lostInFrame() const { return doneLost_; }

private:
    int width_, height_;
    output::PixelFormat format_ = output::PixelFormat::V210;
    bool bytes_ = true;  // (rows of `format_`, else a raster)
    bool interlaced_;
    size_t stride_ = 0;
    Pgroup pg_;
    std::vector<uint8_t> done_;
    Raster building_, doneRaster_;
    uint32_t timestamp_ = 0, doneTimestamp_ = 0;
    bool started_ = false;
    int fieldsDone_ = 0;
    int64_t lost_ = 0, frameLost_ = 0, doneLost_ = 0;
    int64_t lastSeq_ = -1;
    void finish();
};

// Audio as L24 (24-bit big-endian, interleaved) or with `bits` 16 L16, one packet of `frames` samples.
bool packAudio(const float* samples, int frames, int channels, uint32_t timestamp, RtpState& rtp, const PacketSink& send, int bits = 24);
// The samples of an L24 (or L16) payload, as floats (exactly what was sent, to its bits).
std::vector<float> unpackAudio(const uint8_t* payload, size_t size, int channels, int bits = 24);

// ---- ST 2110-31: AES3 subframes as IEC 61883-6's AM824 words: a label byte above the subframe's 24 bits. The label
// (an IEC 60958 conformant subframe's): bit 5 the start of a channel status block (AES3's Z preamble), bit 4 the first
// subframe of a frame, bit 3 the subframe's parity, bits 2 to 0 its channel status (C), user (U) and validity (V) bits.
uint32_t am824Word(int32_t data24, bool blockStart, bool frameStart, bool c, bool u = false, bool v = false);
inline int32_t am824Data(uint32_t word) { return int32_t(word << 8) >> 8; }  // (the 24 bits, signed)
inline bool am824BlockStart(uint32_t word) { return (word >> 29) & 1; }
inline bool am824C(uint32_t word) { return (word >> 26) & 1; }
// Whether a word's parity bit gives even parity over its 24 bits and V, U, C and P (AES3's rule).
bool am824ParityOk(uint32_t word);
// Professional channel status: byte 0's bit 0 set, its bit 1 when the subframes carry something other than linear PCM
// (an ST 337 data burst, say), byte 23 the CRC (CRC-8/AES over bytes 0 to 22).
std::array<uint8_t, 24> aes3ChannelStatus(bool nonAudio);
uint8_t aes3Crc(const uint8_t* bytes, size_t n);
// A channel's status as its C bits carry it, from the first block start in `frames` frames of `channels` interleaved
// words; false when no whole block is there.
bool aes3ReadChannelStatus(const uint32_t* words, size_t frames, int channels, int channel, std::array<uint8_t, 24>& out);
// Linear PCM as AM824 words: 24 bits each, the channel status `status` sent block by block (`blockFrame`: the frame
// within the 192-frame block the next is, kept from one call to the next).
std::vector<uint32_t> aes3FromPcm(const float* samples, int frames, int channels, int& blockFrame, const std::array<uint8_t, 24>& status);
// One packet of `frames` frames of `channels` AM824 words, big-endian; and back.
bool packAm824(const uint32_t* words, int frames, int channels, uint32_t timestamp, RtpState& rtp, const PacketSink& send);
std::vector<uint32_t> unpackAm824(const uint8_t* payload, size_t size, int channels);

// ---- ST 2110-41 fast metadata: data items, each a 32-bit header (its type, 22 bits; the K bit; its length in 32-bit
// words, 9 bits, never 0) and its contents, as many as fit in a packet, no packet marked; every packet within
// ST 2110-10's standard UDP size limit, so an item is at most kMaxMetadataWords words.
struct FastMetadata {
    uint32_t type = 0;  // (22 bits)
    bool k = false;
    std::vector<uint32_t> words;  // (1 to kMaxMetadataWords)
    bool operator==(const FastMetadata& o) const = default;
};
// (1,460 bytes a UDP datagram: its 8-byte header, RTP's 12 and an item's 4 leave 359 words)
constexpr size_t kMaxMetadataPayload = 1460 - 8 - 12;
constexpr size_t kMaxMetadataWords = (kMaxMetadataPayload - 4) / 4;
// (false when an item is empty, too long or of a type past 22 bits: nothing is sent then)
bool packFastMetadata(const std::vector<FastMetadata>& items, uint32_t timestamp, RtpState& rtp, const PacketSink& send, int maxPayload = 1200);
// (false when an item runs past the payload)
bool unpackFastMetadata(const uint8_t* payload, size_t size, std::vector<FastMetadata>& out);
// Annex A's simple object segmentation: an object of `size` bytes (zeros after it to a whole word) as items of `type`,
// each its segment's offset in words and then at most `maxWords` - 1 of its words, the last with K set.
std::vector<FastMetadata> segmentObject(uint32_t type, const uint8_t* data, size_t size, size_t maxWords = kMaxMetadataWords);
// The item Montage's own senders put with each frame (an experimental type, from ST 2110-41's 3FF000h to 3FFFFFh,
// which need no registration): the sequence's frame number (64 bits, two words) and the frame's time code (hours,
// minutes, seconds and frames a byte each, drop frame in the top bit).
constexpr uint32_t kFrameItemType = 0x3FF4D0;
FastMetadata frameItem(int64_t frame, const output::Timecode& tc);
bool parseFrameItem(const FastMetadata& m, int64_t& frame, output::Timecode* tc = nullptr);
// And the item they put with each frame of a PQ signal whose HDR metadata is stated (an experimental type too): the
// user data words of its ST 2108-1 packet (hdrMetadataPacket), four bytes a word, big-endian, zeros after the last.
// A receiver that takes the frames' fast metadata but not their ancillary data has the mastering peak from it.
constexpr uint32_t kHdrItemType = 0x3FF4D1;
// And back: the object's words from a stream's items of `type` in the order they came (the segments from offset 0 to
// the one with K set, each where the one before ended); false while it is not whole.
bool joinObject(const std::vector<FastMetadata>& items, uint32_t type, std::vector<uint32_t>& out);

// ---- Ancillary data (ST 291 packets), as RFC 8331 carries them.
struct AncPacket {
    uint8_t did = 0, sdid = 0;
    std::vector<uint8_t> data;  // its user data words' 8 bits (parity added when sent)
    // Where SDI would carry it: RFC 8331's "any line of the vertical blanking" (7FEh) and "in VANC" (FFDh) unless
    // said (exact lines would need the SDP's VPID_Code).
    int line = 0x7FE;
    int horizontalOffset = 0xFFD;
    bool chroma = false;
};
// The packets of one picture (or field) as one RTP packet (marked); empty `packets` sends an empty one, as
// ST 2110-40 wants every frame to have one.
bool packAnc(const std::vector<AncPacket>& packets, int field, uint32_t timestamp, RtpState& rtp, const PacketSink& send);
// Back from a payload (checksums and parity checked: false when one is wrong).
bool unpackAnc(const uint8_t* payload, size_t size, std::vector<AncPacket>& out, int* field = nullptr);
// ST 12-2 ancillary time code (DID 60h, SDID 60h): a time address as LTC (type 0) or VITC1 / VITC2 (1, 2), with its
// drop frame flag and (VITC) field mark, which a 25-frame count keeps in its bit 75 and a 30 or 24-frame count in bit 35.
enum class AtcType { Ltc = 0, Vitc1 = 1, Vitc2 = 2 };
AncPacket atcPacket(const output::Timecode& tc, AtcType type = AtcType::Ltc, bool fieldMark = false, int frameCount = 30);
bool parseAtc(const AncPacket& p, output::Timecode& out, AtcType* type = nullptr, bool* fieldMark = nullptr, int frameCount = 30);
// The time code packets of a frame (`field` 0) or an interlaced frame's field (1, 2) of time code `tc` at `fps`: LTC once a
// frame, and VITC1 in the first field and VITC2 in the second; above 30 frames a second, the count of frame pairs (one
// time address for two frames, LTC and VITC1 with the first, VITC2 with its field mark on the second, ST 12-1's 50p and
// 60p).
std::vector<AncPacket> timecodePackets(const output::Timecode& tc, Rational fps, int field);
// ST 2108-1 static HDR metadata (DID 41h, SDID 0Ch): the mastering display (ST 2086: its primaries, D65 white, peak and
// minimum) and the content light levels, as HEVC's SEI messages carry them; and back (primaries R, G, B: x, y). Read
// back into `out`, a packet changes only what it states (one with the light levels alone keeps the mastering display
// an earlier one gave); one cut short, or stating neither, changes nothing and gives false.
AncPacket hdrMetadataPacket(const output::Signal& s);
struct HdrMetadata {
    double primaries[3][2] = {}, white[2] = {};
    double maxLuminance = 0, minLuminance = 0;
    int maxCll = 0, maxFall = 0;
    bool display = false, lightLevel = false;
};
bool parseHdrMetadata(const AncPacket& p, HdrMetadata& out);
// (kHdrItemType's item, and back)
FastMetadata hdrItem(const output::Signal& s);
bool parseHdrItem(const FastMetadata& m, HdrMetadata& out);
// CEA-608/708 captions: a CDP (core/Cea708.h's captionCdp) in DID 61h, SDID 01h.
AncPacket captionPacket(const std::vector<uint8_t>& cdp);

// ---- A sender of the three streams.
struct SenderOptions {
    Endpoint video{"239.100.0.1", 5004}, audio{"239.100.0.2", 5004}, anc{"239.100.0.3", 5004};
    std::string interfaceAddress;  // the address to send from ("" = as routing chooses)
    int sourcePort = 0;            // the port to send from (0: any free)
    int ttl = 16;
    bool sendVideo = true, sendAudio = true, sendAnc = true;
    int videoPayload = 96, audioPayload = 97, ancPayload = 100;
    // ST 2110-41 fast metadata (Sender::setNextMetadata), a packet each frame when on; the item types it names.
    bool sendMetadata = false;
    Endpoint metadata{"239.100.0.4", 5004}, metadata2{"239.101.0.4", 5004};
    int metadataPayload = 101;
    std::vector<uint32_t> metadataTypes;
    int maxPayload = 1200;  // bytes of pixels a packet (ST 2110-22: of codestream, after RFC 9134's payload header)
    // ST 2110-22's JPEG XS in place of ST 2110-20 (the reference output's: its VideoFormat's codec, bits a pixel and
    // packetization mode when it opens).
    bool jpegXs = false;
    double jpegXsBpp = 5;
    int jpegXsPacketMode = 0;
    // ST 2110-31 in place of ST 2110-30 (the reference output's: its sound as AES3 subframes, AudioFormat::aes3, in
    // 125 µs packets above 6 channels).
    bool aes3 = false;
    std::string refclk = "ptp=IEEE1588-2008:traceable";
    // ST 2022-7: every packet also sent to these (from `interfaceAddress2`), when `redundant`.
    bool redundant = false;
    Endpoint video2{"239.101.0.1", 5004}, audio2{"239.101.0.2", 5004}, anc2{"239.101.0.3", 5004};
    std::string interfaceAddress2;
    // Each stream's (video, audio, ancillary data, fast metadata) paths sending: an NMOS controller may turn either of
    // a stream's two legs off.
    bool pathOn[4][2] = {{true, true}, {true, true}, {true, true}, {true, true}};
    // (for tests: a packet of stream 0 video, 1 audio, 2 ancillary data or 3 fast metadata, numbered from 0 as sent, left unsent on
    // path 0 or 1 when this says so)
    std::function<bool(int stream, int path, uint64_t index)> drop;
    // (for tests: called as each video packet is made, on the thread that makes them: a slow machine's making imitated)
    std::function<void()> making;
    // (for tests: called before the thread that makes them is started; throwing as that does, there is none)
    std::function<void()> makerStarting;
    // ST 2110-21's narrow sender (VideoFormat::narrow): each video packet sent at its own time, one every TRS through
    // the frame's active lines, rather than in bursts spread over the frame (wide).
    bool narrow = false;
    // Kernel bypass: packets written straight onto the interface's transmit queue (AF_XDP, Linux), past the system's
    // IP and UDP layers, where the system allows it (CAP_NET_RAW); otherwise, and elsewhere, through the system's
    // sockets as before (Sender::kernelBypassNote says why).
    bool kernelBypass = false;
    // The address written as the packets' source when they bypass the kernel ("" the interface's own; it is also the
    // SDP's source filter).
    std::string bypassSource;
};

// ST 2110-21's timing models, measured from when each of a frame's (or field's) video packets arrived: the network
// compatibility model (a bucket drained every TFRAME / NPACKETS / 1.1, at most CMAX packets in it) and the virtual
// receiver buffer (drained every TRS from the first packet's slot, at most VRX_FULL in it and never empty when a
// packet is due). CMAX and VRX_FULL are the type's: narrow max(4, NPACKETS / (43200 RACTIVE TFRAME)) and
// max(8, NPACKETS / (27000 TFRAME)); wide max(16, NPACKETS / (21600 RACTIVE TFRAME)) and
// max(720, NPACKETS / (300 TFRAME)).
struct PacingMeasure {
    int packets = 0;
    int cinstMax = 0, cmax = 0;  // the most in the network model's bucket, and its limit
    int vrxMax = 0, vrxFull = 0; // the most in the receiver's buffer, and its limit
    double meanGapUs = 0, worstGapUs = 0, trsUs = 0;  // between packets, and the type's TRS
    bool fits() const { return packets > 0 && cinstMax <= cmax && vrxMax <= vrxFull; }
};
// RACTIVE: the share of a frame's lines that are active (1080 of 1125, 720 of 750, 576 of 625, 486 or 480 of 525).
double activeShare(const VideoFormat& f);
// A frame's (or a field's) packets' arrival times in nanoseconds, in order, against type `narrow` or wide.
PacingMeasure measurePacing(const std::vector<int64_t>& arrivalsNs, const VideoFormat& f, bool narrow);
// Options the reference output's ST 2110 backend uses when it opens (the app's settings or MCP set them).
void setOutputOptions(const SenderOptions& o);
SenderOptions outputOptions();

class Sender {
public:
    Sender();
    ~Sender();
    Sender(const Sender&) = delete;
    Sender& operator=(const Sender&) = delete;

    bool open(const SenderOptions& o, const VideoFormat& video, const AudioFormat& audio, std::string* error = nullptr);
    // A frame (V210 or UYVY rows), its audio (interleaved, any number of samples: sent in 1 ms packets as they fill),
    // its time code (as timecodePackets makes it) and other ancillary packets (with the frame, or an interlaced frame's
    // first field), sent over the frame's time from the next frame boundary of PTP time; returns when it has gone. False
    // when sending failed (or `stop`).
    bool send(const uint8_t* data, size_t stride, output::PixelFormat format, const float* audio, int audioFrames,
              const output::Timecode* timecode, const std::vector<AncPacket>& anc, const std::atomic<bool>* stop = nullptr);
    // The same with the picture as a raster, at the video format's sampling and depth (4:4:4, RGB and 12 bits).
    bool send(const Raster& picture, const float* audio, int audioFrames, const output::Timecode* timecode,
              const std::vector<AncPacket>& anc, const std::atomic<bool>* stop = nullptr);
    // Ancillary packets sent with every frame from now (ST 2108-1's HDR metadata), and named in the SDP.
    void setFrameAnc(const std::vector<AncPacket>& anc) { frameAnc_ = anc; }
    // ST 2110-31: AES3 subframes as they are (AM824 words, interleaved), sent in place of `send`'s PCM (which an AES3
    // stream otherwise carries as linear PCM with professional channel status).
    void queueAes3(const uint32_t* words, int frames);
    // ST 2110-41: data items sent with the next frame.
    void setNextMetadata(std::vector<FastMetadata> items) { nextMetadata_ = std::move(items); }
    // ST 2110-22: the codestream of the frame last sent (as packed, its boxes aside).
    const std::vector<uint8_t>& lastCodestream() const { return codestream_; }
    void close();
    bool isOpen() const;
    std::string sdpVideo() const, sdpAudio() const, sdpAnc() const, sdpMetadata() const;
    std::string clockSource() const { return clock_; }
    const SenderOptions& options() const { return o_; }
    const VideoFormat& videoFormat() const { return video_; }
    const AudioFormat& audioFormat() const { return audio_; }
    int64_t framesSent() const { return frames_; }
    // The number (PTP time over the frame period) of the frame last sent: its time began at that many periods.
    int64_t lastFrameNumber() const { return nextFrame_ - 1; }
    // Frame slots passed over because `send` was called too late (over a fifth of a second behind): the frames after
    // go out from now, so their timestamps run that many frames ahead of their count. Counted here too: a frame whose
    // picture was cut short as there was no memory to make its packets.
    int64_t slotsSkipped() const { return skipped_; }
    int64_t packetsDropped() const;  // packets lost because the system's send queue stayed full
    // Packets path 0 or 1 could not send (its network down, say); with ST 2022-7 the other path goes on, and `send`
    // fails only when both do.
    int64_t sendErrors(int path) const;
    // Kernel bypass (SenderOptions::kernelBypass): whether the packets go round the kernel, and if not, why not
    // ("" when not asked for).
    bool kernelBypassing() const;
    std::string kernelBypassNote() const { return bypassNote_; }
    // Narrow pacing: packets that went out more than two slots late (held up: those after them caught up).
    int64_t pacingSlips() const { return slips_; }

private:
    void openBypass(const SenderOptions& o);
    bool sendFrame(const std::function<bool(int field, uint32_t ts, const PacketSink& keep)>& pack, const float* audio, int audioFrames,
                   const output::Timecode* timecode, const std::vector<AncPacket>& anc, const std::atomic<bool>* stop);
    struct Sockets;
    std::unique_ptr<Sockets> s_;
    SenderOptions o_;
    VideoFormat video_;
    AudioFormat audio_;
    RtpState rtpVideo_, rtpAudio_, rtpAnc_, rtpMeta_;
    int64_t nextFrame_ = 0;       // the frame number (PTP time / frame period) sent next
    int64_t audioSample_ = 0;     // the next audio packet's first sample (PTP time at the audio rate)
    std::vector<float> audioFifo_;
    std::vector<uint32_t> aesFifo_;  // (AM824 words: an AES3 stream's)
    int aesBlockFrame_ = 0;
    bool aesQueued_ = false;  // (queueAes3 used: send's PCM not sent)
    std::vector<AncPacket> frameAnc_;
    std::vector<FastMetadata> nextMetadata_;
    struct Jxs;  // (ST 2110-22's encoder)
    std::unique_ptr<Jxs> jxs_;
    std::vector<uint8_t> codestream_, boxes_;
    std::vector<uint32_t> units_;
    std::vector<uint8_t> codestream2_;  // (an interlaced frame's second field's, and its slices)
    std::vector<uint32_t> units2_;
    bool sendJxs(const Raster& picture, const float* audio, int audioFrames, const output::Timecode* timecode,
                 const std::vector<AncPacket>& anc, const std::atomic<bool>* stop);
    std::string clock_, source_, source2_;
    std::string bypassNote_;
    int64_t slips_ = 0;
    int64_t sleepMargin_ = 200000;  // (narrow pacing: how far ahead of a slot a sleep may end, in ns)
    int64_t fieldPackets_[2] = {0, 0};  // (the last frame's packets in each field: the next one's expected)
    int64_t frames_ = 0;
    std::atomic<int64_t> skipped_{0};
};

// What an ST 2110 output (output::backends()'s "ST 2110") sends now: its streams' formats and where they go; false when
// `b` is another interface or is not open.
bool openStreams(output::Backend& b, VideoFormat& video, AudioFormat& audio, SenderOptions& options);

// Receives UDP datagrams on an endpoint (joining it when multicast), for tests and checking a stream.
class Receiver {
public:
    Receiver();
    ~Receiver();
    // (multicast from `source` alone when one is given and the network takes source-specific joins)
    bool open(const Endpoint& e, const std::string& interfaceAddress = {}, std::string* error = nullptr, const std::string& source = {});
    // The next datagram within `ms`; false when none came.
    bool receive(std::vector<uint8_t>& out, int ms);
    void close();
    int port() const;  // the port it is bound to (an endpoint's port 0 binds a free one)

private:
    struct Socket;
    std::unique_ptr<Socket> s_;
};

}  // namespace montage::st2110
