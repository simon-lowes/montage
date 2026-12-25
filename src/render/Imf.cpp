#include "Imf.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>
#include <limits>
#include <condition_variable>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <set>
#include <string_view>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}

#include "Adm.h"
#include "Amf.h"
#include "ColorSpace.h"
#include "Compositor.h"
#include "DcpMxf.h"
#include "Iab.h"
#include "ImageSubtitles.h"
#include "ImfEvents.h"
#include "ImmersiveTrackFile.h"
#include "Jpeg2000.h"
#include "ProRes.h"
#include "PackageFiles.h"
#include "RateConversion.h"
#include "SegmentedExport.h"
#include "core/AudioDescription.h"
#include "core/Captions.h"
#include "core/EditOps.h"
#include "core/GradeVersions.h"
#include "core/ImportBuilder.h"
#include "core/Automation.h"
#include "core/Surround.h"
#include "core/TimelineCompare.h"
#include "media/Exr.h"
#include "media/SuperScale.h"

namespace montage {

namespace {

// A code of `bits` bits widened to 16, its top bits repeated below it.
uint16_t widened(uint16_t v, int bits) { return uint16_t(v << (16 - bits) | v >> (2 * bits - 16)); }

QString urn(const dcp::Uuid& u) { return QStringLiteral("urn:uuid:") + QString::fromStdString(dcp::uuidString(u)); }

// "060e2b34040101..." as "urn:smpte:ul:060e2b34.04010101....".
QString ulUrn(const std::string& hex) {
    QString s = QStringLiteral("urn:smpte:ul:");
    for (int i = 0; i < 32; i += 8) s += QString::fromStdString(hex.substr(size_t(i), 8)) + (i < 24 ? "." : "");
    return s;
}
QString ulUrn(const uint8_t* ul) {
    std::string hex;
    static const char* digits = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) hex += digits[ul[i] >> 4], hex += digits[ul[i] & 15];
    return ulUrn(hex);
}
QString hex(const std::vector<uint8_t>& b) {
    QString s;
    for (uint8_t v : b) s += QStringLiteral("%1").arg(uint(v), 2, 16, QLatin1Char('0'));
    return s;
}

// The colour each master is delivered in: the space frames are converted to, and how the descriptor states it.
struct ImfColourSpec {
    const char* id;
    const char* space;  // ColorSpace.h id
    const char* primaries;
    const char* transfer;
    const char* codingEquations;  // "" for none
    bool hdr;                     // PQ, with mastering display metadata
};
const ImfColourSpec kColours[] = {
    {"rec709", "rec709", "060e2b34040101060401010103030000", "060e2b34040101010401010101020000", "060e2b34040101010401010102020000", false},
    {"p3d65-pq", "p3d65pq", "060e2b340401010d0401010103060000", "060e2b340401010d04010101010a0000", "", true},
    {"rec2020-pq", "rec2100pq", "060e2b340401010d0401010103040000", "060e2b340401010d04010101010a0000", "060e2b340401010d0401010102060000", true},
    {"rec2020-hlg", "rec2100hlg", "060e2b340401010d0401010103040000", "060e2b340401010d04010101010b0000", "060e2b340401010d0401010102060000",
     false},
};
const ImfColourSpec* colourSpec(const std::string& id) {
    for (const auto& c : kColours)
        if (id == c.id) return &c;
    return nullptr;
}

// The content kinds ST 2067-3 lists.
bool validKind(const std::string& k) {
    static const char* kinds[] = {"feature", "short", "trailer", "teaser", "advertisement", "episode", "promotion", "psa", "test",
                                  "transitional", "rating", "policy", "clip"};
    return std::any_of(std::begin(kinds), std::end(kinds), [&](const char* x) { return k == x; });
}

// Application DPP's content kinds (RDD 59-1 Table 5), written in its own scope.
bool dppKind(const std::string& k) {
    static const char* kinds[] = {"programme", "commercial", "sponsorship", "infomercial", "presentation_event", "promotion", "music_video"};
    return std::any_of(std::begin(kinds), std::end(kinds), [&](const char* x) { return k == x; });
}
constexpr const char* kDppKindScope = "http://schema.thedpp.com/imf/RDD59-1/2021#content-kind";
constexpr const char* kKindScope = "http://www.smpte-ra.org/schemas/2067-3/2013#content-kind";

// Frames encoded several at a time, taken back in order (as the DCP's pool: the earliest not taken back is always
// being encoded or next in line, so waiting for it ends).
class ImfEncoderPool {
public:
    ImfEncoderPool(int w, int h, int bits, uint16_t rsiz, size_t maxBytes, int threads) {
        // (an HTJ2K Rsiz codes through OpenJPH, the rest through OpenJPEG)
        for (int i = 0; i < threads; ++i)
            workers_.emplace_back([this, w, h, bits, rsiz, maxBytes] {
                float qstep = 0;  // (lossy HTJ2K: the step the worker's last frame took, where the next one's search starts)
                for (;;) {
                    std::pair<int64_t, std::vector<uint16_t>> job;
                    {
                        std::unique_lock<std::mutex> lock(m_);
                        work_.wait(lock, [&] { return stop_ || !todo_.empty(); });
                        if (todo_.empty()) return;
                        job = std::move(todo_.front());
                        todo_.pop_front();
                        ++busy_;
                    }
                    std::vector<uint8_t> cs;
                    std::string err;
                    bool ok = false;
                    try {
                        ok = rsiz == kHtj2kRsiz ? encodeHtj2k(job.second.data(), w, h, bits, cs, &err, maxBytes, &qstep)
                                                : encodeJpeg2000(job.second.data(), w, h, bits, rsiz, maxBytes, cs, &err);
                    } catch (const std::bad_alloc&) {
                        err = "Out of memory coding the pictures: try fewer encoders at once";
                    } catch (const std::exception& e) {
                        err = e.what();
                    }
                    job.second = {};
                    std::lock_guard<std::mutex> lock(m_);
                    --busy_;
                    if (!ok) {
                        if (error_.empty()) error_ = err;
                        stop_ = true;
                        work_.notify_all();
                    } else {
                        done_[job.first] = std::move(cs);
                    }
                    ready_.notify_all();
                }
            });
    }
    ~ImfEncoderPool() { finish(); }
    void finish() {
        {
            std::lock_guard<std::mutex> lock(m_);
            stop_ = true;
        }
        work_.notify_all();
        for (std::thread& t : workers_)
            if (t.joinable()) t.join();
    }
    void push(int64_t index, std::vector<uint16_t>&& rgb) {
        std::lock_guard<std::mutex> lock(m_);
        todo_.emplace_back(index, std::move(rgb));
        work_.notify_one();
    }
    size_t pending() {
        std::lock_guard<std::mutex> lock(m_);
        return todo_.size() + size_t(busy_) + done_.size();
    }
    bool take(int64_t index, std::vector<uint8_t>& out, bool wait) {
        std::unique_lock<std::mutex> lock(m_);
        if (wait) ready_.wait(lock, [&] { return !error_.empty() || done_.count(index); });
        auto it = done_.find(index);
        if (it == done_.end()) return false;
        out = std::move(it->second);
        done_.erase(it);
        return true;
    }
    std::string error() {
        std::lock_guard<std::mutex> lock(m_);
        return error_;
    }

private:
    std::mutex m_;
    std::condition_variable work_, ready_;
    std::deque<std::pair<int64_t, std::vector<uint16_t>>> todo_;
    std::map<int64_t, std::vector<uint8_t>> done_;
    std::vector<std::thread> workers_;
    std::string error_;
    int busy_ = 0;
    bool stop_ = false;
};

// A file name's worth of a title: letters, digits and underscores.
QString safeTitle(const std::string& title) {
    QString out;
    for (QChar c : QString::fromStdString(title)) out += c.isLetterOrNumber() ? c : QChar('_');
    while (out.contains("__")) out.replace("__", "_");
    out = out.left(40);
    while (out.startsWith('_')) out.remove(0, 1);
    while (out.endsWith('_')) out.chop(1);
    return out.isEmpty() ? QStringLiteral("Untitled") : out;
}

// RegXML (SMPTE ST 2001-1) of the descriptors, as the composition playlist repeats them.
const QString kGroups = QStringLiteral("http://www.smpte-ra.org/reg/395/2014/13/1/aaf");
const QString kElements = QStringLiteral("http://www.smpte-ra.org/reg/335/2012");
const QString kTypes = QStringLiteral("http://www.smpte-ra.org/reg/2003/2012");
// ST 2067-201's namespace, the IABSequence's; ST 2067-203's (MGASADMSignalSequence) and ST 2067-204's (ADMAudioSequence),
// and their operational modes.
constexpr const char* kIabNs = "http://www.smpte-ra.org/ns/2067-201/2019";
constexpr const char* kSadmNs = "http://www.smpte-ra.org/ns/2067-203/2022";
constexpr const char* kAdmNs = "http://www.smpte-ra.org/ns/2067-204/2022";

void rgbaComponents(QXmlStreamWriter& x, const QString& element, int bits, int alphaBits = 0) {
    x.writeStartElement("r1:" + element);
    const char* codes[] = {"CompRed", "CompGreen", "CompBlue", "CompAlpha"};
    const int count = alphaBits ? 4 : 3;
    for (int i = 0; i < 8; ++i) {
        x.writeStartElement("r2:RGBAComponent");
        x.writeTextElement("r2:Code", i < count ? codes[i] : "CompNull");
        x.writeTextElement("r2:ComponentSize", QString::number(i < 3 ? bits : i < count ? alphaBits : 0));
        x.writeEndElement();
    }
    x.writeEndElement();
}

void pictureDescriptor(QXmlStreamWriter& x, const dcp::ImfPictureWriter& w, int64_t duration) {
    const dcp::J2kHeader& j = w.j2k();
    x.writeStartElement("r0:RGBADescriptor");
    x.writeNamespace(kGroups, "r0");
    x.writeNamespace(kElements, "r1");
    x.writeNamespace(kTypes, "r2");
    x.writeTextElement("r1:InstanceID", urn(w.descriptorId()));
    x.writeStartElement("r1:SubDescriptors");
    x.writeStartElement("r0:JPEG2000SubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.subDescriptorId()));
    x.writeTextElement("r1:Rsiz", QString::number(j.rsiz));
    x.writeTextElement("r1:Xsiz", QString::number(j.xsiz));
    x.writeTextElement("r1:Ysiz", QString::number(j.ysiz));
    x.writeTextElement("r1:XOsiz", QString::number(j.xosiz));
    x.writeTextElement("r1:YOsiz", QString::number(j.yosiz));
    x.writeTextElement("r1:XTsiz", QString::number(j.xtsiz));
    x.writeTextElement("r1:YTsiz", QString::number(j.ytsiz));
    x.writeTextElement("r1:XTOsiz", QString::number(j.xtosiz));
    x.writeTextElement("r1:YTOsiz", QString::number(j.ytosiz));
    x.writeTextElement("r1:Csiz", QString::number(j.csiz));
    x.writeStartElement("r1:PictureComponentSizing");
    for (const auto& c : j.components) {
        x.writeStartElement("r2:J2KComponentSizing");
        x.writeTextElement("r2:Ssiz", QString::number(c[0]));
        x.writeTextElement("r2:XRSiz", QString::number(c[1]));
        x.writeTextElement("r2:YRSiz", QString::number(c[2]));
        x.writeEndElement();
    }
    x.writeEndElement();
    x.writeTextElement("r1:CodingStyleDefault", hex(j.cod));
    x.writeTextElement("r1:QuantizationDefault", hex(j.qcd));
    if (j.pcap) {
        // (HTJ2K) its CAP marker: the parts it needs and their capabilities.
        x.writeStartElement("r1:J2KExtendedCapabilities");
        x.writeTextElement("r2:Pcap", QString::number(j.pcap));
        x.writeStartElement("r2:Ccapi");
        for (uint16_t c : j.ccap) x.writeTextElement("r2:UInt16", QString::number(c));
        x.writeEndElement();
        x.writeEndElement();
    }
    rgbaComponents(x, "J2CLayout", w.bits());
    x.writeEndElement();  // JPEG2000SubDescriptor
    x.writeEndElement();  // SubDescriptors
    const dcp::EditRate r = w.rate();
    x.writeTextElement("r1:LinkedTrackID", "1");
    x.writeTextElement("r1:SampleRate", QStringLiteral("%1/%2").arg(r.num).arg(r.den));
    x.writeTextElement("r1:EssenceLength", QString::number(duration));
    x.writeTextElement("r1:ContainerFormat", ulUrn(std::string("060e2b340401010d0d010301020c0600")));
    x.writeTextElement("r1:FrameLayout", "FullFrame");
    x.writeTextElement("r1:StoredWidth", QString::number(j.xsiz - j.xosiz));
    x.writeTextElement("r1:StoredHeight", QString::number(j.ysiz - j.yosiz));
    x.writeTextElement("r1:ImageAspectRatio", QStringLiteral("%1/%2").arg(w.aspectNum()).arg(w.aspectDen()));
    const dcp::ImfColour& c = w.colour();
    x.writeTextElement("r1:TransferCharacteristic", ulUrn(c.transfer));
    uint8_t coding[16];
    imfPictureCoding(j.rsiz, coding);
    x.writeTextElement("r1:PictureCompression", ulUrn(coding));
    if (!c.codingEquations.empty()) x.writeTextElement("r1:CodingEquations", ulUrn(c.codingEquations));
    x.writeTextElement("r1:ColorPrimaries", ulUrn(c.primaries));
    x.writeStartElement("r1:VideoLineMap");
    x.writeTextElement("r2:Int32", "0");
    x.writeTextElement("r2:Int32", "0");
    x.writeEndElement();
    if (c.hdr) {
        auto xy = [](double v) { return QString::number(std::clamp(std::lround(v / 0.00002), 0L, 50000L)); };
        x.writeStartElement("r1:MasteringDisplayPrimaries");
        for (int i = 0; i < 3; ++i) {
            x.writeStartElement("r2:ColorPrimary");
            x.writeTextElement("r2:X", xy(c.display[2 * i]));
            x.writeTextElement("r2:Y", xy(c.display[2 * i + 1]));
            x.writeEndElement();
        }
        x.writeEndElement();
        x.writeStartElement("r1:MasteringDisplayWhitePointChromaticity");
        x.writeTextElement("r2:X", xy(c.display[6]));
        x.writeTextElement("r2:Y", xy(c.display[7]));
        x.writeEndElement();
        x.writeTextElement("r1:MasteringDisplayMaximumLuminance", QString::number(std::llround(c.maxLuminance * 10000)));
        x.writeTextElement("r1:MasteringDisplayMinimumLuminance", QString::number(std::llround(c.minLuminance * 10000)));
    }
    x.writeTextElement("r1:ComponentMaxRef", QString::number((1 << w.bits()) - 1));
    x.writeTextElement("r1:ComponentMinRef", "0");
    x.writeTextElement("r1:ScanningDirection", "ScanningDirection_LeftToRightTopToBottom");
    rgbaComponents(x, "PixelLayout", w.bits());
    x.writeEndElement();  // RGBADescriptor
}

// Application ProRes's: a CDCI descriptor for Y'CbCr (4:2:2, or 4:4:4) or an RGBA one for R'G'B' (4:4:4), narrow range
// or full (QE.2), progressive or separate fields, with coding equations always and a container constraints
// sub-descriptor (as the track file's, render/DcpMxf).
void proresDescriptor(QXmlStreamWriter& x, const dcp::ImfProResWriter& w, int64_t duration) {
    const dcp::ProResFormat& f = w.format();
    const dcp::ImfColour& c = f.colour;
    const int low = f.low(), high = f.high();
    x.writeStartElement(f.rgb ? "r0:RGBADescriptor" : "r0:CDCIDescriptor");
    x.writeNamespace(kGroups, "r0");
    x.writeNamespace(kElements, "r1");
    x.writeNamespace(kTypes, "r2");
    x.writeTextElement("r1:InstanceID", urn(w.descriptorId()));
    x.writeStartElement("r1:SubDescriptors");
    x.writeStartElement("r0:ContainerConstraintsSubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.constraintsId()));
    x.writeEndElement();
    x.writeEndElement();  // SubDescriptors
    const dcp::EditRate r = w.rate();
    x.writeTextElement("r1:LinkedTrackID", "1");
    x.writeTextElement("r1:SampleRate", QStringLiteral("%1/%2").arg(r.num).arg(r.den));
    x.writeTextElement("r1:EssenceLength", QString::number(duration));
    x.writeTextElement("r1:ContainerFormat", ulUrn(std::string(dcp::ImfProResWriter::kContainer)));
    x.writeTextElement("r1:FrameLayout", f.fields ? "SeparateFields" : "FullFrame");
    x.writeTextElement("r1:StoredWidth", QString::number(f.width));
    x.writeTextElement("r1:StoredHeight", QString::number(f.storedHeight()));
    if (f.fields) x.writeTextElement("r1:DisplayF2Offset", f.fields == 2 ? "-1" : "0");
    x.writeTextElement("r1:ImageAspectRatio", QStringLiteral("%1/%2").arg(f.aspectNum).arg(f.aspectDen));
    x.writeTextElement("r1:TransferCharacteristic", ulUrn(c.transfer));
    x.writeTextElement("r1:PictureCompression", ulUrn(w.coding()));
    x.writeTextElement("r1:CodingEquations", ulUrn(c.codingEquations));
    x.writeTextElement("r1:ColorPrimaries", ulUrn(c.primaries));
    x.writeStartElement("r1:VideoLineMap");
    x.writeTextElement("r2:Int32", "0");
    x.writeTextElement("r2:Int32", "0");
    x.writeEndElement();
    if (c.hdr) {
        auto xy = [](double v) { return QString::number(std::clamp(std::lround(v / 0.00002), 0L, 50000L)); };
        x.writeStartElement("r1:MasteringDisplayPrimaries");
        for (int i = 0; i < 3; ++i) {
            x.writeStartElement("r2:ColorPrimary");
            x.writeTextElement("r2:X", xy(c.display[2 * i]));
            x.writeTextElement("r2:Y", xy(c.display[2 * i + 1]));
            x.writeEndElement();
        }
        x.writeEndElement();
        x.writeStartElement("r1:MasteringDisplayWhitePointChromaticity");
        x.writeTextElement("r2:X", xy(c.display[6]));
        x.writeTextElement("r2:Y", xy(c.display[7]));
        x.writeEndElement();
        x.writeTextElement("r1:MasteringDisplayMaximumLuminance", QString::number(std::llround(c.maxLuminance * 10000)));
        x.writeTextElement("r1:MasteringDisplayMinimumLuminance", QString::number(std::llround(c.minLuminance * 10000)));
    }
    if (f.rgb) {
        x.writeTextElement("r1:ComponentMaxRef", QString::number(high));
        x.writeTextElement("r1:ComponentMinRef", QString::number(low));
        x.writeTextElement("r1:ScanningDirection", "ScanningDirection_LeftToRightTopToBottom");
        rgbaComponents(x, "PixelLayout", f.bits, f.alphaBits);
    } else {
        x.writeTextElement("r1:ComponentDepth", QString::number(f.bits));
        x.writeTextElement("r1:HorizontalSubsampling", QString::number(f.horizontalSubsampling()));
        x.writeTextElement("r1:VerticalSubsampling", "1");
        if (f.alphaBits) x.writeTextElement("r1:AlphaSampleDepth", QString::number(f.alphaBits));
        x.writeTextElement("r1:BlackRefLevel", QString::number(low));
        x.writeTextElement("r1:WhiteRefLevel", QString::number(high));
        x.writeTextElement("r1:ColorRange", QString::number(f.colorRange()));
    }
    x.writeEndElement();
}

// Application #5's: the RGBA descriptor ST 2065-5 has (no coding equations, ranges or scanning direction), with its
// container constraints, ACES picture and target frame sub-descriptors.
void acesDescriptor(QXmlStreamWriter& x, const dcp::ImfAcesWriter& w, int64_t duration) {
    auto display = [&](const QString& prefix, const double* d, double peak, double floor) {
        auto xy = [](double v) { return QString::number(std::clamp(std::lround(v / 0.00002), 0L, 50000L)); };
        x.writeStartElement("r1:" + prefix + "Primaries");
        for (int i = 0; i < 3; ++i) {
            x.writeStartElement("r2:ColorPrimary");
            x.writeTextElement("r2:X", xy(d[2 * i]));
            x.writeTextElement("r2:Y", xy(d[2 * i + 1]));
            x.writeEndElement();
        }
        x.writeEndElement();
        x.writeStartElement("r1:" + prefix + "WhitePointChromaticity");
        x.writeTextElement("r2:X", xy(d[6]));
        x.writeTextElement("r2:Y", xy(d[7]));
        x.writeEndElement();
        x.writeTextElement("r1:" + prefix + "MaximumLuminance", QString::number(std::llround(peak * 10000)));
        x.writeTextElement("r1:" + prefix + "MinimumLuminance", QString::number(std::llround(floor * 10000)));
    };
    x.writeStartElement("r0:RGBADescriptor");
    x.writeNamespace(kGroups, "r0");
    x.writeNamespace(kElements, "r1");
    x.writeNamespace(kTypes, "r2");
    x.writeTextElement("r1:InstanceID", urn(w.descriptorId()));
    x.writeStartElement("r1:SubDescriptors");
    x.writeStartElement("r0:ContainerConstraintsSubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.constraintsId()));
    x.writeEndElement();
    const dcp::AcesPicture& pic = w.picture();
    x.writeStartElement("r0:ACESPictureSubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.pictureId()));
    if (!pic.authoring.empty()) x.writeTextElement("r1:ACESAuthoringInformation", QString::fromStdString(pic.authoring));
    if (pic.mastering) display("ACESMasteringDisplay", pic.display, pic.maxLuminance, pic.minLuminance);
    x.writeEndElement();
    for (const dcp::AcesTargetFrame& t : w.targetFrames()) {
        x.writeStartElement("r0:TargetFrameSubDescriptor");
        x.writeTextElement("r1:InstanceID", urn(t.set));
        x.writeTextElement("r1:TargetFrameAncillaryResourceID", urn(t.resource));
        x.writeTextElement("r1:MediaType", QString::fromStdString(t.mediaType));
        x.writeTextElement("r1:TargetFrameIndex", QString::number(t.index));
        x.writeTextElement("r1:TargetFrameTransferCharacteristic", ulUrn(t.transfer));
        x.writeTextElement("r1:TargetFrameColorPrimaries", ulUrn(t.primaries));
        x.writeTextElement("r1:TargetFrameComponentMaxRef", QString::number(t.maxRef));
        x.writeTextElement("r1:TargetFrameComponentMinRef", QString::number(t.minRef));
        x.writeTextElement("r1:TargetFrameEssenceStreamID", QString::number(t.stream));
        x.writeTextElement("r1:ACESPictureSubDescriptorInstanceID", urn(w.pictureId()));
        x.writeEndElement();
    }
    x.writeEndElement();  // SubDescriptors
    const dcp::EditRate r = w.rate();
    x.writeTextElement("r1:LinkedTrackID", "1");
    x.writeTextElement("r1:SampleRate", QStringLiteral("%1/%2").arg(r.num).arg(r.den));
    x.writeTextElement("r1:EssenceLength", QString::number(duration));
    x.writeTextElement("r1:ContainerFormat", ulUrn(std::string(dcp::ImfAcesWriter::kContainer)));
    x.writeTextElement("r1:FrameLayout", "FullFrame");
    x.writeTextElement("r1:StoredWidth", QString::number(w.width()));
    x.writeTextElement("r1:StoredHeight", QString::number(w.height()));
    x.writeTextElement("r1:DisplayHeight", QString::number(w.height()));
    x.writeTextElement("r1:DisplayWidth", QString::number(w.width()));
    x.writeTextElement("r1:DisplayXOffset", "0");
    x.writeTextElement("r1:DisplayYOffset", "0");
    x.writeTextElement("r1:ImageAspectRatio", QStringLiteral("%1/%2").arg(w.aspectNum()).arg(w.aspectDen()));
    x.writeTextElement("r1:TransferCharacteristic", ulUrn(std::string(dcp::ImfAcesWriter::kTransfer)));
    x.writeTextElement("r1:PictureCompression", ulUrn(std::string(w.coding())));
    x.writeTextElement("r1:ColorPrimaries", ulUrn(std::string(dcp::ImfAcesWriter::kPrimaries)));
    x.writeStartElement("r1:VideoLineMap");
    x.writeTextElement("r2:Int32", "0");
    x.writeTextElement("r2:Int32", "0");
    x.writeEndElement();
    x.writeStartElement("r1:PixelLayout");
    const char* codes[] = {"CompAlpha", "CompBlue", "CompGreen", "CompRed"};
    for (int i = 0, first = w.alpha() ? 0 : 1; i < 8; ++i) {
        const bool used = first + i < 4;
        x.writeStartElement("r2:RGBAComponent");
        x.writeTextElement("r2:Code", used ? codes[first + i] : "CompNull");
        x.writeTextElement("r2:ComponentSize", used ? "253" : "0");
        x.writeEndElement();
    }
    x.writeEndElement();
    x.writeEndElement();  // RGBADescriptor
}

// The grade taken off every clip (its colour effects and grade nodes), colour groups and shared nodes: an ungraded
// archival master's pictures, each clip only as its input transform brings it in.
void withoutGrades(Project& p) {
    auto off = [](std::vector<Effect>& effects, bool all) {
        for (Effect& e : effects)
            if (all || isGradeEffect(e)) e.enabled = false;
    };
    for (Sequence& seq : p.sequences) {
        for (Track& t : seq.videoTracks)
            for (Clip& c : t.clips) off(c.effects, false);
        for (ColorGroup& g : seq.colorGroups) off(g.pre, true), off(g.post, true);
        for (SharedNode& n : seq.sharedNodes) off(n.effects, true);
    }
}

// One picture of 16-bit RGB as an uncompressed TIFF file in memory (FFmpeg's encoder), and back.
bool encodeTiff16(const std::vector<uint16_t>& rgb, int w, int h, std::vector<uint8_t>& out, std::string* error) {
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_TIFF);
    AVCodecContext* ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
    AVFrame* frame = av_frame_alloc();
    AVPacket* pkt = av_packet_alloc();
    bool ok = false;
    if (ctx && frame && pkt) {
        ctx->width = w;
        ctx->height = h;
        ctx->pix_fmt = AV_PIX_FMT_RGB48LE;
        ctx->time_base = {1, 25};
        av_opt_set(ctx->priv_data, "compression_algo", "raw", 0);
        frame->format = ctx->pix_fmt;
        frame->width = w;
        frame->height = h;
        if (avcodec_open2(ctx, codec, nullptr) >= 0 && av_frame_get_buffer(frame, 0) >= 0) {
            for (int y = 0; y < h; ++y) {
                auto* d = reinterpret_cast<uint8_t*>(frame->data[0] + size_t(y) * size_t(frame->linesize[0]));
                const uint16_t* q = rgb.data() + size_t(y) * size_t(w) * 3;
                for (int i = 0; i < w * 3; ++i) d[2 * i] = uint8_t(q[i]), d[2 * i + 1] = uint8_t(q[i] >> 8);
            }
            if (avcodec_send_frame(ctx, frame) >= 0 && avcodec_send_frame(ctx, nullptr) >= 0 && avcodec_receive_packet(ctx, pkt) >= 0) {
                out.assign(pkt->data, pkt->data + pkt->size);
                ok = true;
            }
        }
    }
    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);
    if (!ok && error) *error = "Cannot make a target frame (FFmpeg's TIFF encoder)";
    return ok;
}

bool decodeTiff16(const std::vector<uint8_t>& tiff, std::vector<uint16_t>& rgb, int& w, int& h, std::string* error) {
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_TIFF);
    AVCodecContext* ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
    AVFrame* frame = av_frame_alloc();
    AVPacket* pkt = av_packet_alloc();
    bool ok = false;
    if (ctx && frame && pkt && avcodec_open2(ctx, codec, nullptr) >= 0 && av_new_packet(pkt, int(tiff.size())) >= 0) {
        std::memcpy(pkt->data, tiff.data(), tiff.size());
        if (avcodec_send_packet(ctx, pkt) >= 0 && avcodec_receive_frame(ctx, frame) >= 0 &&
            (frame->format == AV_PIX_FMT_RGB48LE || frame->format == AV_PIX_FMT_RGB48BE)) {
            w = frame->width, h = frame->height;
            rgb.resize(size_t(w) * size_t(h) * 3);
            const bool le = frame->format == AV_PIX_FMT_RGB48LE;
            for (int y = 0; y < h; ++y) {
                const uint8_t* q = frame->data[0] + size_t(y) * size_t(frame->linesize[0]);
                for (int i = 0; i < w * 3; ++i)
                    rgb[size_t(y) * size_t(w) * 3 + size_t(i)] = le ? uint16_t(q[2 * i] | q[2 * i + 1] << 8) : uint16_t(q[2 * i] << 8 | q[2 * i + 1]);
            }
            ok = true;
        }
    }
    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);
    if (!ok && error) *error = "Not a 16-bit RGB TIFF";
    return ok;
}

constexpr const char* kApp5 = "http://www.smpte-ra.org/ns/2067-50/2017";
// Application #2E: ST 2067-21:2026's identification (8.1), and the one the 2020 amendment and the 2023 edition share.
constexpr const char* kApp2E2026 = "http://www.smpte-ra.org/ns/2067-21/5ED";
constexpr const char* kApp2E2021 = "http://www.smpte-ra.org/ns/2067-21/2021";
// ST 2067-206: the Simple Scheme's sequences (Annex B), the virtual track parameter set's namespace (9.2.3), and the
// relationship Montage names between its markers' track and the picture.
constexpr const char* kEventsSequenceNs = "http://www.smpte-ra.org/ns/2067-206/2023/simple-scheme/cpl";
constexpr const char* kEventsCplNs = "http://www.smpte-ra.org/ns/2067-206/2023/cpl";
constexpr const char* kEventsSequence = "SimpleSchemeMediaTimedEventsSequence";
constexpr const char* kMarksRelationship = "urn:montage:imf:markers#marks-picture";
constexpr const char* kAppProRes = "tag:apple.com,2017:imf:rdd45:2022";  // (RDD 45 Table 6)
// RDD 59-1 Table 4: writers use the second; readers take either (the first is TSP 2121-1's, which RDD 59-1 replaced).
constexpr const char* kAppDpp = "http://schema.thedpp.com/imf/RDD59-1/2021";
constexpr const char* kAppDppBefore = "http://www.digitalproductionpartnership.co.uk/schema/imf/TSP2121-1/2018";

// The display an Application #5 master is made for: the sequence's delivery colour (its frames are taken back to
// ACES through it), the space alone when it is tone mapped; Rec.709 for one that is not a display's.
const ColorSpace& acesDisplay(const Sequence& s) {
    const ColorSpace& delivery = sequenceColorSpace(s);
    if (delivery.sceneReferred) return *findColorSpace("rec709");
    if (const size_t plus = delivery.id.find('+'); plus != std::string::npos)
        if (const ColorSpace* base = findColorSpace(delivery.id.substr(0, plus))) return *base;
    return delivery;
}

// What an output transform name says: the display Montage has for it and its peak (from ACES's ids, or Montage's own).
bool parseImfOutputTransform(const std::string& name, std::string& display, double& peak, bool& aces2) {
    static const QRegularExpression own(QStringLiteral("^urn:montage:transformId:Output\\.Montage\\.Filmic\\.([a-z0-9-]+)_(\\d+)nit$"));
    const auto m = own.match(QString::fromStdString(name));
    if (m.hasMatch()) {
        display = m.captured(1).toStdString();
        peak = m.captured(2).toDouble();
        aces2 = false;
        return findColorSpace(display) != nullptr;
    }
    peak = 0;
    display = acesOutputSpace(name, &peak);
    aces2 = !display.empty();
    return aces2;
}

void soundDescriptor(QXmlStreamWriter& x, const dcp::ImfSoundWriter& w) {
    x.writeStartElement("r0:WAVEPCMDescriptor");
    x.writeNamespace(kGroups, "r0");
    x.writeNamespace(kElements, "r1");
    x.writeTextElement("r1:InstanceID", urn(w.descriptorId()));
    x.writeStartElement("r1:SubDescriptors");
    const dcp::McaLabel field = dcp::imfSoundfield(w.channels());
    const QString language = QString::fromStdString(w.language());
    x.writeStartElement("r0:SoundfieldGroupLabelSubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.soundfieldId()));
    x.writeTextElement("r1:MCALabelDictionaryID", ulUrn(std::string(field.dictionary)));
    x.writeTextElement("r1:MCALinkID", urn(w.soundfieldLink()));
    x.writeTextElement("r1:MCATagSymbol", field.symbol);
    x.writeTextElement("r1:MCATagName", field.name);
    x.writeTextElement("r1:RFC5646SpokenLanguage", language);
    x.writeTextElement("r1:MCATitle", QString::fromStdString(w.title()));
    x.writeTextElement("r1:MCATitleVersion", QString::fromStdString(w.titleVersion()));
    x.writeTextElement("r1:MCAAudioContentKind", QString::fromStdString(w.contentKind()));
    x.writeTextElement("r1:MCAAudioElementKind", "FCMP");
    x.writeEndElement();
    const std::vector<dcp::McaLabel> labels = dcp::imfChannels(w.channels());
    for (int c = 0; c < w.channels(); ++c) {
        x.writeStartElement("r0:AudioChannelLabelSubDescriptor");
        x.writeTextElement("r1:InstanceID", urn(w.channelId(c)));
        x.writeTextElement("r1:MCALabelDictionaryID", ulUrn(std::string(labels[size_t(c)].dictionary)));
        x.writeTextElement("r1:MCALinkID", urn(w.channelLink(c)));
        x.writeTextElement("r1:MCATagSymbol", labels[size_t(c)].symbol);
        x.writeTextElement("r1:MCATagName", labels[size_t(c)].name);
        x.writeTextElement("r1:MCAChannelID", QString::number(c + 1));
        x.writeTextElement("r1:RFC5646SpokenLanguage", language);
        x.writeTextElement("r1:SoundfieldGroupLinkID", urn(w.soundfieldLink()));
        x.writeEndElement();
    }
    x.writeEndElement();  // SubDescriptors
    x.writeTextElement("r1:LinkedTrackID", "1");
    x.writeTextElement("r1:SampleRate", "48000/1");
    x.writeTextElement("r1:EssenceLength", QString::number(w.duration()));
    x.writeTextElement("r1:ContainerFormat", ulUrn(std::string("060e2b34040101010d01030102060200")));
    x.writeTextElement("r1:AudioSampleRate", "48000/1");
    x.writeTextElement("r1:Locked", "False");
    x.writeTextElement("r1:ChannelCount", QString::number(w.channels()));
    x.writeTextElement("r1:QuantizationBits", "24");
    x.writeTextElement("r1:BlockAlign", QString::number(3 * w.channels()));
    x.writeTextElement("r1:AverageBytesPerSecond", QString::number(48000 * 3 * w.channels()));
    x.writeTextElement("r1:ChannelAssignment", ulUrn(std::string("060e2b340401010d0402021004010000")));
    x.writeEndElement();
}

void iabDescriptor(QXmlStreamWriter& x, const dcp::ImfIabWriter& w) {
    x.writeStartElement("r0:IABEssenceDescriptor");
    x.writeNamespace(kGroups, "r0");
    x.writeNamespace(kElements, "r1");
    x.writeTextElement("r1:InstanceID", urn(w.descriptorId()));
    x.writeStartElement("r1:SubDescriptors");
    x.writeStartElement("r0:IABSoundfieldLabelSubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.soundfieldId()));
    x.writeTextElement("r1:MCALabelDictionaryID", ulUrn(std::string(dcp::ImfIabWriter::kSoundfield)));
    x.writeTextElement("r1:MCALinkID", urn(w.soundfieldLink()));
    x.writeTextElement("r1:MCATagSymbol", "IAB");
    x.writeTextElement("r1:MCATagName", "IAB");
    x.writeTextElement("r1:RFC5646SpokenLanguage", QString::fromStdString(w.language()));
    x.writeTextElement("r1:MCATitle", QString::fromStdString(w.title()));
    x.writeTextElement("r1:MCATitleVersion", QString::fromStdString(w.titleVersion()));
    x.writeTextElement("r1:MCAAudioContentKind", "PRM");
    x.writeTextElement("r1:MCAAudioElementKind", "FCMP");
    x.writeEndElement();
    x.writeEndElement();  // SubDescriptors
    const QString rate = QStringLiteral("%1/%2").arg(w.rate().num).arg(w.rate().den);
    x.writeTextElement("r1:LinkedTrackID", "1");
    x.writeTextElement("r1:SampleRate", rate);
    x.writeTextElement("r1:EssenceLength", QString::number(w.duration()));
    x.writeTextElement("r1:ContainerFormat", ulUrn(std::string(dcp::ImfIabWriter::kContainer)));
    x.writeTextElement("r1:AudioSampleRate", "48000/1");
    x.writeTextElement("r1:Locked", "False");
    x.writeTextElement("r1:ChannelCount", "0");
    x.writeTextElement("r1:QuantizationBits", "24");
    x.writeTextElement("r1:SoundCompression", ulUrn(std::string(dcp::ImfIabWriter::kCoding)));
    x.writeTextElement("r1:ReferenceImageEditRate", rate);
    x.writeTextElement("r1:ReferenceAudioAlignmentLevel", QString::number(dcp::ImfIabWriter::kReferenceLevel));
    x.writeEndElement();
}

// An ADM audio track file's channel mapping (its chna chunk) as render/Adm.h has it.
std::vector<AdmTrack> admTracksOf(const dcp::ImfTrackReader& r) {
    std::vector<AdmTrack> out;
    for (const dcp::AdmChannelMapping& m : r.admChannels())
        if (m.channel >= 1 && m.channel <= 4096) out.push_back({int(m.channel) - 1, m.uid, m.trackFormat, m.pack});
    return out;
}

void auidList(QXmlStreamWriter& x, const QString& element, const char* ul) {
    x.writeStartElement(element);
    x.writeNamespace(kTypes, "r2");
    x.writeTextElement("r2:AUID", ulUrn(std::string(ul)));
    x.writeEndElement();
}

// The MCA items an MGA or ADM soundfield group label carries (ST 377-4:2021's names).
void soundfieldItems(QXmlStreamWriter& x, const dcp::Uuid& id, const char* dictionary, const dcp::Uuid& link, const char* symbol,
                     const char* name, const std::string& language, const std::string& title, const std::string& version) {
    x.writeTextElement("r1:InstanceID", urn(id));
    x.writeTextElement("r1:MCALabelDictionaryID", ulUrn(std::string(dictionary)));
    x.writeTextElement("r1:MCALinkID", urn(link));
    x.writeTextElement("r1:MCATagSymbol", symbol);
    x.writeTextElement("r1:MCATagName", name);
    x.writeTextElement("r1:RFC5646SpokenLanguage", QString::fromStdString(language));
    x.writeTextElement("r1:MCATitle", QString::fromStdString(title));
    x.writeTextElement("r1:MCATitleVersion", QString::fromStdString(version));
    x.writeTextElement("r1:MCAContent", "PRM");
    x.writeTextElement("r1:MCAUseClass", "FCMP");
}

void mgaDescriptor(QXmlStreamWriter& x, const dcp::ImfMgaSadmWriter& w) {
    using W = dcp::ImfMgaSadmWriter;
    x.writeStartElement("r0:MGASoundEssenceDescriptor");
    x.writeNamespace(kGroups, "r0");
    x.writeNamespace(kElements, "r1");
    x.writeTextElement("r1:InstanceID", urn(w.descriptorId()));
    x.writeStartElement("r1:SubDescriptors");
    x.writeStartElement("r0:ContainerConstraintsSubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.constraintsId()));
    x.writeEndElement();
    x.writeStartElement("r0:MGAAudioMetadataSubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.metadataId()));
    x.writeTextElement("r1:MGALinkID", urn(w.metadataLink()));
    x.writeTextElement("r1:MGAAudioMetadataIndex", "1");
    x.writeTextElement("r1:MGAAudioMetadataIdentifier", "2");
    auidList(x, "r1:MGAAudioMetadataPayloadULArray", W::kSadmPayload);
    x.writeEndElement();
    x.writeStartElement("r0:SADMAudioMetadataSubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.sadmId()));
    x.writeTextElement("r1:SADMMetadataSectionLinkID", urn(w.metadataLink()));
    auidList(x, "r1:SADMProfileLevelULBatch", W::kProfile);
    x.writeEndElement();
    x.writeStartElement("r0:MGASoundfieldGroupLabelSubDescriptor");
    soundfieldItems(x, w.soundfieldId(), W::kSoundfield, w.soundfieldLink(), "MGASf", "MGA Soundfield", w.language(), w.title(), w.titleVersion());
    x.writeTextElement("r1:MGAMetadataSectionLinkID", urn(w.metadataLink()));
    x.writeTextElement("r1:ADMAudioProgrammeID", QString::fromStdString(w.programmeId()));
    x.writeEndElement();
    x.writeEndElement();  // SubDescriptors
    const QString rate = QStringLiteral("%1/%2").arg(w.rate().num).arg(w.rate().den);
    x.writeTextElement("r1:LinkedTrackID", "1");
    x.writeTextElement("r1:SampleRate", rate);
    x.writeTextElement("r1:EssenceLength", QString::number(w.duration()));
    x.writeTextElement("r1:ContainerFormat", ulUrn(std::string(W::kContainer)));
    x.writeTextElement("r1:AudioSampleRate", "48000/1");
    x.writeTextElement("r1:Locked", "False");
    x.writeTextElement("r1:ChannelCount", QString::number(w.channels()));
    x.writeTextElement("r1:QuantizationBits", "24");
    x.writeTextElement("r1:SoundCompression", ulUrn(std::string(W::kCoding)));
    x.writeTextElement("r1:MGASoundEssenceBlockAlign", QString::number(3 * w.channels()));
    x.writeTextElement("r1:MGASoundEssenceAverageBytesPerSecond", QString::number(48000 * 3 * w.channels()));
    x.writeTextElement("r1:ReferenceImageEditRate", rate);
    x.writeTextElement("r1:ReferenceAudioAlignmentLevel", QString::number(W::kReferenceLevel));
    x.writeEndElement();
}

void admDescriptor(QXmlStreamWriter& x, const dcp::ImfAdmWriter& w) {
    using W = dcp::ImfAdmWriter;
    x.writeStartElement("r0:WAVEPCMDescriptor");
    x.writeNamespace(kGroups, "r0");
    x.writeNamespace(kElements, "r1");
    x.writeTextElement("r1:InstanceID", urn(w.descriptorId()));
    x.writeStartElement("r1:SubDescriptors");
    x.writeStartElement("r0:ADM_CHNASubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.chnaId()));
    std::set<uint32_t> local;
    for (const dcp::AdmChannelMapping& m : w.chna()) local.insert(m.channel);
    x.writeTextElement("r1:NumLocalChannels", QString::number(local.size()));
    x.writeTextElement("r1:NumADMAudioTrackUIDs", QString::number(w.chna().size()));
    x.writeStartElement("r1:ADMChannelMappingsArray");
    for (size_t i = 0; i < w.chna().size(); ++i) {
        const dcp::AdmChannelMapping& m = w.chna()[i];
        x.writeStartElement("r0:ADMChannelMapping");
        x.writeTextElement("r1:InstanceID", urn(w.mappingIds()[i]));
        x.writeTextElement("r1:LocalChannelID", QString::number(m.channel));
        x.writeTextElement("r1:ADMAudioTrackUID", QString::fromStdString(m.uid));
        x.writeTextElement("r1:ADMAudioTrackChannelFormatID", QString::fromStdString(m.trackFormat));
        if (!m.pack.empty()) x.writeTextElement("r1:ADMAudioPackFormatID", QString::fromStdString(m.pack));
        x.writeEndElement();
    }
    x.writeEndElement();  // ADMChannelMappingsArray
    x.writeEndElement();
    x.writeStartElement("r0:RIFFChunkReferencesSubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.referencesId()));
    x.writeStartElement("r1:RIFFChunkStreamIDsArray");
    x.writeNamespace(kTypes, "r2");
    x.writeTextElement("r2:UInt32", QString::number(W::kAxmlStream));
    x.writeEndElement();
    x.writeEndElement();
    x.writeStartElement("r0:RIFFChunkDefinitionSubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.chunkId()));
    x.writeTextElement("r1:RIFFChunkStreamID", QString::number(W::kAxmlStream));
    x.writeTextElement("r1:RIFFChunkID", "axml");
    x.writeEndElement();
    x.writeStartElement("r0:ADMAudioMetadataSubDescriptor");
    x.writeTextElement("r1:InstanceID", urn(w.metadataId()));
    x.writeTextElement("r1:RIFFChunkStreamID_link1", QString::number(W::kAxmlStream));
    auidList(x, "r1:ADMProfileLevelULBatch", W::kProfile);
    x.writeEndElement();
    x.writeStartElement("r0:ADMSoundfieldGroupLabelSubDescriptor");
    soundfieldItems(x, w.soundfieldId(), W::kSoundfield, w.soundfieldLink(), "ADM", "ADM", w.language(), w.title(), w.titleVersion());
    x.writeTextElement("r1:RIFFChunkStreamID_link2", QString::number(W::kAxmlStream));
    x.writeTextElement("r1:ADMAudioProgrammeID_ST2131", QString::fromStdString(w.programmeId()));
    x.writeEndElement();
    x.writeEndElement();  // SubDescriptors
    x.writeTextElement("r1:LinkedTrackID", "1");
    x.writeTextElement("r1:SampleRate", "48000/1");
    x.writeTextElement("r1:EssenceLength", QString::number(w.duration()));
    x.writeTextElement("r1:ContainerFormat", ulUrn(std::string("060e2b34040101010d01030102060200")));
    x.writeTextElement("r1:AudioSampleRate", "48000/1");
    x.writeTextElement("r1:Locked", "False");
    x.writeTextElement("r1:ChannelCount", QString::number(w.channels()));
    x.writeTextElement("r1:QuantizationBits", "24");
    x.writeTextElement("r1:BlockAlign", QString::number(3 * w.channels()));
    x.writeTextElement("r1:AverageBytesPerSecond", QString::number(48000 * 3 * w.channels()));
    x.writeTextElement("r1:ChannelAssignment", ulUrn(std::string(W::kAssignment)));
    x.writeEndElement();
}

}  // namespace

std::string imfOutputTransform(const Sequence& s, std::string* display, double* peakNits) {
    const ColorSpace* shown = &acesDisplay(s);
    const double peak = displayPeakNits(*shown, std::clamp(s.hdrPeakNits, 100.0, 10000.0));
    if (display) *display = shown->id;
    if (peakNits) *peakNits = peak;
    // ACES 2.0's own id where the sequence is graded through it (and it renders here), else Montage's filmic one.
    if (sceneReferredWorking(s) && outputTransformKind(s) == OutputTransformKind::Aces2 && aces2Renders(*shown)) {
        const std::string id = acesOutputTransformId(shown->id, peak);
        if (!id.empty()) return id;
    }
    return "urn:montage:transformId:Output.Montage.Filmic." + shown->id + "_" + std::to_string(std::lround(peak)) + "nit";
}

std::string defaultImfColour(const Sequence& s) {
    const ColorSpace& cs = sequenceColorSpace(s);
    if (cs.transfer == Transfer::Hlg) return "rec2020-hlg";
    if (cs.transfer == Transfer::Pq) return cs.primaries == Primaries::P3D65 ? "p3d65-pq" : "rec2020-pq";
    return "rec709";
}

bool imfFrameRateAllowed(Rational fps, int width, int height, Rational* canonical) {
    static const Rational rates[] = {{24, 1}, {24000, 1001}, {25, 1}, {30, 1}, {30000, 1001}, {50, 1}, {60, 1}, {60000, 1001}, {120, 1}};
    for (const Rational& r : rates)
        if (int64_t(fps.num) * r.den == int64_t(r.num) * fps.den) {
            if (canonical) *canonical = r;
            return r.num != 120 || width > 1920 || height > 1080;
        }
    return false;
}

bool imfFrameRateAllowed(const Sequence& s) { return imfFrameRateAllowed(s.fps, s.width, s.height); }

bool imfPictureSize(const Sequence& s, const std::string& size, int& width, int& height, std::string* error, int edition) {
    if (size == "hd") width = 1920, height = 1080;
    else if (size == "uhd") width = 3840, height = 2160;
    else if (size == "4k") width = 4096, height = 2160;
    else if (size == "8k") width = 7680, height = 4320;
    else if (size.empty() || size == "sequence") width = s.width, height = s.height;
    else {
        if (error) *error = "The size is sequence, hd, uhd, 4k or 8k";
        return false;
    }
    if (width <= 0 || height <= 0) {
        if (error) *error = "The sequence has no picture size";
        return false;
    }
    // (ST 2067-21:2026 Table 2: R'G'B' 4:4:4 to 8192 x 6224; its earlier editions' to 4096 x 3112)
    if (edition >= 2026 && (width > 8192 || height > 6224)) {
        if (error) *error = "IMF Application #2E goes up to 8192 x 6224: choose 8K or smaller";
        return false;
    }
    if (edition < 2026 && (width > 4096 || height > 3112)) {
        if (error) *error = edition ? "IMF Application #2E to the 2021 edition goes up to 4096 x 3112: choose UHD or 4K (the 2026 edition takes 8K)"
                                    : "These IMF masters go up to 4096 x 3112: choose UHD or 4K";
        return false;
    }
    return true;
}

namespace {

bool validLanguage(const std::string& l) {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z]{2,3}(-[A-Za-z0-9]{1,8})*$"));
    return re.match(QString::fromStdString(l)).hasMatch();
}

// The virtual track a caption track becomes.
QString textSequence(const std::string& kind) {
    if (kind == "subtitles") return QStringLiteral("SubtitlesSequence");
    if (kind == "captions") return QStringLiteral("HearingImpairedCaptionsSequence");
    if (kind == "forced") return QStringLiteral("ForcedNarrativeSequence");
    return {};
}

// Whether a virtual track kind is timed text (the three Montage writes and the others ST 2067-2 has).
bool isTextSequence(const QString& kind) {
    return kind == "SubtitlesSequence" || kind == "HearingImpairedCaptionsSequence" || kind == "ForcedNarrativeSequence" ||
           kind == "VisuallyImpairedTextSequence" || kind == "CommentarySequence" || kind == "KaraokeSequence";
}

// The first sample of frame `frame` at 48 kHz.
int64_t sampleAt(int64_t frame, dcp::EditRate r) { return frame * 48000 * int64_t(r.den) / int64_t(r.num); }

// A stretch of a virtual track: from the earlier packages (`at` an edit unit of the earlier composition's track), or
// from this package's own track file (`at` an edit unit in it).
struct Run {
    bool old = false;
    int64_t at = 0, length = 0;
};
void addRun(std::vector<Run>& runs, bool old, int64_t at, int64_t n) {
    if (!runs.empty() && runs.back().old == old && runs.back().at + runs.back().length == at) runs.back().length += n;
    else runs.push_back({old, at, n});
}

// The resources of `t` that play its edit units [at, at + n), each cut to that stretch.
std::vector<ImfResource> slice(const ImfVirtualTrack& t, int64_t at, int64_t n) {
    std::vector<ImfResource> out;
    int64_t pos = 0;
    for (const ImfResource& r : t.resources) {
        const int64_t repeat = std::max<int64_t>(1, r.repeat);
        if (r.duration <= 0) continue;
        // (only the repeats that fall in the stretch)
        int64_t k = at > pos ? (at - pos) / r.duration : 0;
        for (int64_t start = pos + k * r.duration; k < repeat && start < at + n; ++k, start += r.duration) {
            const int64_t a = std::max(at, start), b = std::min(at + n, start + r.duration);
            if (a >= b) continue;
            ImfResource c = r;
            c.entry = r.entry + (a - start);
            c.duration = b - a;
            c.repeat = 1;
            out.push_back(c);
        }
        pos += r.duration * repeat;
        if (pos >= at + n) break;
    }
    return out;
}

// Track files by id, each opened once.
class TrackFiles {
public:
    explicit TrackFiles(std::map<std::string, std::string> paths) : paths_(std::move(paths)) {}
    const dcp::ImfTrackReader* get(const std::string& id, std::string* error = nullptr) {
        if (auto it = open_.find(id); it != open_.end()) return &it->second;
        const auto path = paths_.find(id);
        if (path == paths_.end()) {
            if (error) *error = "Track file " + id + " is neither in the earlier package nor in those beside it";
            return nullptr;
        }
        dcp::ImfTrackReader r;
        if (!r.open(path->second, error)) return nullptr;
        return &open_.emplace(id, std::move(r)).first->second;
    }

private:
    std::map<std::string, std::string> paths_;
    std::map<std::string, dcp::ImfTrackReader> open_;
};

// A timed events virtual track (ST 2067-206), of a Simple Scheme sequence.
bool isEventsSequence(const std::string& kind) {
    return kind == kEventsSequence || kind == "SimpleSchemeGenericTimedEventsSequence";
}

// Edit units at rate `from` as edit units at rate `to` (rounded to the nearest).
int64_t unitsAt(int64_t n, uint64_t fromNum, uint64_t fromDen, uint64_t toNum, uint64_t toDen) {
    const long double v = (long double)n * (long double)toNum * (long double)fromDen / ((long double)toDen * (long double)fromNum);
    return int64_t(std::llround(double(v)));
}

// The events a timed events virtual track plays, in composition edit units: each resource's document's events within
// the stretch it plays (cut to it), moved to where it plays it; the pieces of an event a resource's end cut joined
// again. Simple Scheme documents, XML or JSON.
bool playedEvents(const ImfVirtualTrack& t, TrackFiles& files, dcp::EditRate comp, std::vector<ImfEvent>& out, std::string* error = nullptr) {
    out.clear();
    std::map<std::string, std::pair<std::vector<ImfEvent>, dcp::EditRate>> docs;
    int64_t at = 0;  // where the resource plays, in composition edit units
    for (const ImfResource& r : t.resources) {
        auto doc = docs.find(r.trackFile);
        if (doc == docs.end()) {
            const dcp::ImfTrackReader* f = files.get(r.trackFile, error);
            if (!f) return false;
            std::string xml;
            std::vector<ImfEvent> events;
            uint32_t num = 0, den = 0;
            if (f->kind() != dcp::ImfTrackReader::Kind::TimedEvents || !f->text(xml, error)) {
                if (error) *error = "Track file " + r.trackFile + " is not timed events";
                return false;
            }
            if (!parseImfEventsDocument(xml, events, num, den, error)) return false;
            doc = docs.emplace(r.trackFile, std::make_pair(std::move(events), dcp::EditRate{num, den})).first;
        }
        const dcp::EditRate docRate = doc->second.second;
        const int64_t played = unitsAt(r.duration, r.rateNum, r.rateDen, comp.num, comp.den);
        for (int64_t k = 0; k < std::max<int64_t>(1, r.repeat); ++k, at += played) {
            const int64_t from = r.entry, to = r.entry + r.duration;  // the stretch, in the resource's edit units
            if (out.size() + doc->second.first.size() > 1000000) {
                if (error) *error = "The timed events track plays more than a million events";
                return false;
            }
            for (ImfEvent e : doc->second.first) {
                // (the document's counts in the resource's edit units; no start: from the timeline's start, no end: on)
                int64_t a = e.start == std::numeric_limits<int64_t>::min() ? from : unitsAt(e.start, docRate.num, docRate.den, r.rateNum, r.rateDen);
                int64_t b = e.end == std::numeric_limits<int64_t>::max() ? to : unitsAt(e.end, docRate.num, docRate.den, r.rateNum, r.rateDen);
                b = std::max(a, b);
                if (!(a < to && std::max(b, a + 1) > from)) continue;  // (an instant: its frame in the stretch)
                a = std::max(a, from), b = std::min(b, to);
                e.start = at + unitsAt(a - from, r.rateNum, r.rateDen, comp.num, comp.den);
                e.end = at + unitsAt(std::max(b, a) - from, r.rateNum, r.rateDen, comp.num, comp.den);
                out.push_back(std::move(e));
            }
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const ImfEvent& a, const ImfEvent& b) { return a.start < b.start; });
    std::vector<ImfEvent> joined;
    for (ImfEvent& e : out) {
        auto piece = std::find_if(joined.rbegin(), joined.rend(), [&](const ImfEvent& j) {
            return j.end == e.start && j.start < j.end && j.id == e.id && j.name == e.name && j.comment == e.comment && j.colour == e.colour &&
                   j.chapter == e.chapter && j.adBreak == e.adBreak;
        });
        if (piece != joined.rend() && e.end > e.start) piece->end = e.end;
        else joined.push_back(std::move(e));
    }
    out = std::move(joined);
    return true;
}

// The earlier composition's sound, through its resources, read a window at a time.
class ComposedPcm {
public:
    ComposedPcm(const ImfVirtualTrack& t, TrackFiles& files) : t_(t), files_(files), length_(t.length()) {}
    // `n` sample frames from the composition's sample `at` (interleaved), or nullptr past the end or when a file
    // cannot be read.
    // Two windows, so that trying two offsets in turn (the one used last and the one the picture moved by) does not
    // read the same stretch again and again.
    const int32_t* read(int64_t at, int64_t n) {
        if (at < 0 || n < 0 || at > length_ - n || t_.channels <= 0) return nullptr;
        ++clock_;
        for (Window& w : windows_)
            if (at >= w.from && at + n <= w.from + w.have) {
                w.used = clock_;
                return w.samples.data() + (at - w.from) * t_.channels;
            }
        Window& w = windows_[0].used <= windows_[1].used ? windows_[0] : windows_[1];
        w.used = clock_;
        w.from = at;
        w.have = std::min<int64_t>(std::max<int64_t>(n, 480000), length_ - at);
        w.samples.resize(size_t(w.have * t_.channels));
        int64_t put = 0;
        for (const ImfResource& r : slice(t_, w.from, w.have)) {
            const dcp::ImfTrackReader* f = files_.get(r.trackFile);
            if (!f || f->channels() != t_.channels || !f->pcm(r.entry, r.duration, part_)) {
                w.have = 0;
                return nullptr;
            }
            std::copy(part_.begin(), part_.end(), w.samples.begin() + ptrdiff_t(put * t_.channels));
            put += r.duration;
        }
        return w.samples.data();
    }

private:
    struct Window {
        int64_t from = 0, have = 0, used = 0;
        std::vector<int32_t> samples;
    };
    const ImfVirtualTrack& t_;
    TrackFiles& files_;
    int64_t length_ = 0, clock_ = 0;
    Window windows_[2];
    std::vector<int32_t> part_;
};

// The sequence a sound version is mixed from: the roles it hears.
Sequence soundVersion(const Sequence& s, const ImfSound& v) {
    Sequence out = s;
    if (!v.roles.empty()) {
        out.mutedRoles.clear();
        for (const std::string& r : edit::sequenceRoles(s))
            if (std::find(v.roles.begin(), v.roles.end(), r) == v.roles.end()) out.mutedRoles.push_back(r);
        return out;
    }
    edit::setRoleMuted(out, kDescriptionRole, v.kind != "DV");
    if (v.kind == "ME") edit::setRoleMuted(out, "Dialogue", true);
    return out;
}

// A descriptor's RegXML as text, to go into the composition playlist as it is.
QString descriptorXml(const std::function<void(QXmlStreamWriter&)>& write) {
    QString out;
    QXmlStreamWriter x(&out);
    x.setAutoFormatting(true);
    x.setAutoFormattingIndent(2);
    write(x);
    return out.trimmed();
}

// An IMSC Image document's images ("urn:uuid:..." resources) from its track file.
std::function<QByteArray(const std::string&)> imscResource(const dcp::ImfTrackReader& reader) {
    return [&reader](const std::string& name) {
        dcp::Uuid id;
        std::vector<uint8_t> data;
        if (name.rfind("urn:uuid:", 0) != 0 || !dcp::parseUuid(name.substr(9), id) || !reader.resource(id, data)) return QByteArray();
        return QByteArray(reinterpret_cast<const char*>(data.data()), qsizetype(data.size()));
    };
}

// A Timed Events Track File's TimedEventsTextDescriptor (ST 2067-206 8.6.2) as RegXML.
void timedEventsDescriptor(QXmlStreamWriter& x, const dcp::ImfTimedEventsWriter& w) {
    x.writeStartElement("r0:TimedEventsTextDescriptor");
    x.writeNamespace(kGroups, "r0");
    x.writeNamespace(kElements, "r1");
    x.writeTextElement("r1:InstanceID", urn(w.descriptorId()));
    x.writeTextElement("r1:LinkedTrackID", "1");
    x.writeTextElement("r1:SampleRate", QStringLiteral("%1/%2").arg(w.rate().num).arg(w.rate().den));
    x.writeTextElement("r1:EssenceLength", QString::number(w.duration()));
    x.writeTextElement("r1:ContainerFormat", ulUrn(std::string(dcp::ImfTimedEventsWriter::kContainer)));
    x.writeTextElement("r1:TextCharacterEncoding", "UTF-8");
    x.writeTextElement("r1:TextMIMEType", QString::fromStdString(w.mime()));
    x.writeTextElement("r1:EventSchemeURIs", QString::fromStdString(w.schemes()));
    x.writeEndElement();
}

void timedTextDescriptor(QXmlStreamWriter& x, const dcp::ImfTimedTextWriter& w) {
    x.writeStartElement("r0:DCTimedTextDescriptor");
    x.writeNamespace(kGroups, "r0");
    x.writeNamespace(kElements, "r1");
    x.writeTextElement("r1:InstanceID", urn(w.descriptorId()));
    if (!w.resources().empty()) {
        // An Image document's pictures.
        x.writeStartElement("r1:SubDescriptors");
        for (size_t i = 0; i < w.resources().size(); ++i) {
            x.writeStartElement("r0:DCTimedTextResourceSubDescriptor");
            x.writeTextElement("r1:InstanceID", urn(w.resourceSets()[i]));
            x.writeTextElement("r1:AncillaryResourceID", urn(w.resources()[i].first));
            x.writeTextElement("r1:MIMEType", QString::fromStdString(w.resources()[i].second));
            x.writeTextElement("r1:EssenceStreamID", QString::number(10 + i));
            x.writeEndElement();
        }
        x.writeEndElement();  // SubDescriptors
    }
    x.writeTextElement("r1:LinkedTrackID", "1");
    x.writeTextElement("r1:SampleRate", QStringLiteral("%1/%2").arg(w.rate().num).arg(w.rate().den));
    x.writeTextElement("r1:EssenceLength", QString::number(w.duration()));
    x.writeTextElement("r1:ContainerFormat", ulUrn(std::string("060e2b340401010a0d01030102130101")));
    x.writeTextElement("r1:DataEssenceCoding", ulUrn(std::string(32, '0')));
    x.writeTextElement("r1:ResourceID", urn(w.resourceId()));
    x.writeTextElement("r1:UCSEncoding", "UTF-8");
    x.writeTextElement("r1:NamespaceURI", w.profile());
    x.writeTextElement("r1:RFC5646LanguageTagList", QString::fromStdString(w.language()));
    x.writeEndElement();
}

}  // namespace

int64_t imfCompositionFrames(const Sequence& s, const ImfSettings& settings, std::string* error) {
    int W = 0, H = 0;
    if (!imfPictureSize(s, settings.size, W, H, error, settings.application == 2 ? settings.edition : 0)) return 0;
    Rational canonical;
    if (!imfFrameRateAllowed(s.fps, W, H, &canonical)) {
        if (error) *error = "IMF masters here are 23.976, 24, 25, 29.97, 30, 50, 59.94 or 60 fps (120 above HD)";
        return 0;
    }
    FrameTime first = 0, end = s.duration();
    if (settings.inOut && s.inPoint >= 0 && s.outPoint >= s.inPoint) first = s.inPoint, end = s.outPoint + 1;
    if (end <= first) {
        if (error) *error = "The sequence is empty";
        return 0;
    }
    int64_t n = end - first;
    while ((n * 48000 * int64_t(canonical.den)) % int64_t(canonical.num) != 0) ++n;
    return n;
}

std::string imfFolderName(const ImfSettings& settings) {
    const std::string title = settings.title.empty() ? "Untitled" : settings.title;
    return (safeTitle(title) + (!settings.supplementOf.empty() ? "_IMF_SUPP_" : "_IMF_") + QDate::currentDate().toString(QStringLiteral("yyyyMMdd")))
        .toStdString();
}

bool exportImf(const Project& p, const Sequence& s, const ImfSettings& settings, const std::string& parent, ImfResult* result,
               const std::function<bool(double)>& progress, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (settings.application != 2 && settings.application != 5 && settings.application != 45 && settings.application != 59)
        return fail("The IMF application is 2 (#2E), 5 (#5), 45 (Application ProRes) or 59 (Application DPP)");
    const bool aces = settings.application == 5;
    // (Application DPP is Application ProRes constrained: RDD 59-1 4)
    const bool dpp = settings.application == 59;
    const bool proresApp = settings.application == 45 || dpp;
    if (settings.application == 2 && !openJpegAvailable()) return fail("This build of Montage has no OpenJPEG, which IMF masters are coded with");
    if (aces && !exrAvailable()) return fail("This build of Montage has no OpenEXR library, which archival masters are written with");
    if (!validKind(settings.kind) && !(dpp && dppKind(settings.kind))) return fail("Unknown content kind " + settings.kind);
    std::string err;
    // A supplemental package keeps the earlier composition's picture: its size, colour, depth and coding.
    const bool supplemental = !settings.supplementOf.empty();
    ImfComposition old;
    const ImfVirtualTrack* oldPicture = nullptr;
    std::map<std::string, std::string> oldPaths;
    if (supplemental) {
        const std::string cpl = imfCompositionIn(settings.supplementOf);
        if (cpl.empty()) return fail("There is no IMF package in " + settings.supplementOf);
        if (!readImfComposition(cpl, old, &err)) return fail(err);
        oldPicture = old.picture();
        auto appName = [](int a) {
            return a == 5    ? std::string("IMF Application #5")
                   : a == 45 ? std::string("IMF Application ProRes")
                   : a == 59 ? std::string("IMF Application DPP (ProRes)")
                   : a == 2  ? std::string("IMF Application #2E")
                             : std::string("another IMF application");
        };
        // (an earlier package of another edition of ST 2067-21 reads as application 0: #2E's family)
        if ((old.application ? old.application : 2) != settings.application)
            return fail("The earlier package is " + appName(old.application) + "; a supplemental keeps its application");
        if (!oldPicture || old.width <= 0 || old.height <= 0 ||
            (aces        ? old.colour != "aces2065-1"
             : proresApp ? (old.bits != 10 && !(old.bits == 12 && prores::fourFourFour(prores::profileOf(old.prores)))) ||
                               prores::profileOf(old.prores) < 2 || old.colour.empty()
                         : (old.bits != 10 && old.bits != 12) || !old.rsiz || old.colour.empty()))
            return fail("The earlier package's picture is not one Montage makes supplementals of");
        oldPaths = imfTrackFiles(settings.supplementOf);
        // (its composition plays the earlier package's files from the folder beside it)
        const QString earlierParent = QFileInfo(QDir(QString::fromStdString(settings.supplementOf)).absolutePath()).absolutePath();
        if (QFileInfo(earlierParent).canonicalFilePath() != QFileInfo(QString::fromStdString(parent)).canonicalFilePath())
            return fail("A supplemental package goes beside the earlier one: make it in " + earlierParent.toStdString());
    }
    TrackFiles oldFiles(oldPaths);
    // Application #2E's edition (ST 2067-21:2026, or the 2021 identification as before): a supplemental keeps the
    // earlier package's.
    const int edition = settings.application != 2 ? 0 : supplemental ? (old.edition ? old.edition : 2021) : settings.edition;
    if (settings.application == 2 && edition != 2026 && edition != 2021) return fail("Application #2E is made to the 2026 or the 2021 edition of ST 2067-21");
    int W = 0, H = 0;
    if (supplemental) W = old.width, H = old.height;
    else if (!imfPictureSize(s, settings.size, W, H, &err, edition)) return fail(err);
    Rational canonical;
    if (!imfFrameRateAllowed(s.fps, W, H, &canonical))
        return fail("IMF masters here are 23.976, 24, 25, 29.97, 30, 50, 59.94 or 60 fps (120 above HD)");
    if (supplemental && (uint32_t(canonical.num) != old.rateNum || uint32_t(canonical.den) != old.rateDen))
        return fail("The earlier package runs at another frame rate");
    // (Application #5: ACES 2065-1 half floats, none of the colour, depth and coding choices)
    std::string colourId = "aces2065-1";
    const ImfColourSpec* spec = nullptr;
    const ColorSpace* target = nullptr;
    int bits = 16;
    bool htj2k = false, lossless = true;
    if (!aces) {
        colourId = supplemental ? old.colour : settings.colour.empty() ? defaultImfColour(s) : settings.colour;
        spec = colourSpec(colourId);
        if (!spec) return fail("The colour is rec709, p3d65-pq, rec2020-pq or rec2020-hlg");
        target = findColorSpace(spec->space);
        if (!target) return fail("Missing colour space " + std::string(spec->space));
        const bool hdrOut = target->hdr();
        // (Application DPP's 4:4:4 is 12 bits, its 4:2:2 10; Application ProRes is 10 unless 12 are asked for)
        const bool dpp444 = dpp && prores::fourFourFour(prores::profileOf(settings.prores));
        bits = supplemental ? old.bits : settings.bits ? settings.bits : dpp444 ? 12 : (hdrOut && !proresApp ? 12 : 10);
        if (bits != 10 && bits != 12) return fail("IMF pictures here are 10 or 12 bits");
        htj2k = !proresApp && (supplemental ? old.rsiz == kHtj2kRsiz : settings.htj2k);
        // (an earlier HTJ2K package: lossless when its pictures are coded with the reversible wavelet)
        // (its first picture unread, whether it is lossless is unknown: refused rather than guessed lossy)
        int oldReversible = -1;  // 1 lossless, 0 lossy, -1 unread
        if (supplemental && htj2k) {
            std::vector<uint8_t> cs;
            const dcp::ImfTrackReader* f = oldPicture->resources.empty() ? nullptr : oldFiles.get(oldPicture->resources.front().trackFile);
            if (f && f->frame(oldPicture->resources.front().entry, cs)) oldReversible = j2kWavelet(cs.data(), cs.size());
            if (oldReversible < 0)
                return fail("The earlier package's first picture cannot be read (not in it or the packages beside it, or not a codestream), so "
                            "whether it is lossless is unknown: give the package with its picture track files");
        }
        lossless = !proresApp && (supplemental ? (htj2k ? oldReversible == 1 : (old.rsiz & 0xff00) >= 0x0700) : settings.lossless);
        if (!proresApp && !lossless && !supplemental && !(settings.megabitsPerSecond >= 20)) return fail("A lossy master needs at least 20 Mbit/s");
        if (htj2k && !htj2kAvailable()) return fail("This build of Montage has no HTJ2K encoder");
    }
    // Application ProRes (RDD 45 Table 1): 4:2:2 Y'CbCr to 3840 x 2160 (no P3-D65, no 120 fps; interlaced to 1920 x 1080
    // at 25, 29.97 or 30 in Rec.709), 4:4:4 R'G'B' to 4096 x 3112 (QE.1 or QE.2), 4:4:4 Y'CbCr to 1920 x 1080 (progressive,
    // Rec.709, QE.1). Application DPP (RDD 59-1:2022 Tables 1 and 3): 422 HQ or 4444 / 4444 XQ at 1920 x 1080 or
    // 3840 x 2160, progressive, at up to 60 fps; 4:2:2 at 10 bits in Rec.709, Rec.2020 PQ or HLG, 4:4:4 at 12 in Rec.2020
    // PQ or HLG (the published edition has no COLOR.3 for 4:4:4).
    int proresProfile = 0, fields = 0;
    bool ycbcr444 = false, fullRange = false;
    if (proresApp) {
        const std::string fieldName = supplemental ? old.fields : settings.fields;
        if (fieldName != "" && fieldName != "tff" && fieldName != "bff") return fail("Fields are \"\" (progressive), \"tff\" or \"bff\"");
        fields = fieldName == "tff" ? 1 : fieldName == "bff" ? 2 : 0;
        ycbcr444 = supplemental ? old.ycbcr444 : settings.ycbcr444;
        fullRange = supplemental ? old.fullRange : settings.fullRange;
        proresProfile = prores::profileOf(supplemental ? old.prores : settings.prores);
        const bool full = prores::fourFourFour(proresProfile);
        const double rateValue = double(canonical.num) / double(canonical.den);
        if (dpp) {
            if (proresProfile != 4 && !full) return fail("Application DPP takes ProRes 422 HQ, 4444 or 4444 XQ (RDD 59-1 Table 3)");
            if (full && bits != 12) return fail("Application DPP's 4:4:4 pictures are 12 bits (RDD 59-1 Table 1)");
            if (!full && bits != 10) return fail("Application DPP's 422 HQ pictures are 10 bits (RDD 59-1 Table 1)");
            if (!((W == 1920 && H == 1080) || (W == 3840 && H == 2160)))
                return fail("Application DPP pictures are 1920 x 1080 or 3840 x 2160 (choose HD or UHD)");
            if (colourId == "p3d65-pq") return fail("Application DPP has Rec.709, Rec.2020 PQ and HLG, not P3-D65 PQ");
            if (fields) return fail("Application DPP pictures are progressive");
            if (!full && (ycbcr444 || fullRange)) return fail("Application DPP's 422 HQ is Y'CbCr 4:2:2 in narrow range (QE.1)");
            if (full && ycbcr444) return fail("Application DPP's 4:4:4 is R'G'B' (RDD 59-1 Table 1), not Y'CbCr");
            if (full && colourId == "rec709" && !supplemental) return fail("Application DPP's 4:4:4 is Rec.2020 PQ or HLG (RDD 59-1 Table 1 has no Rec.709 for it)");
            if (fullRange && colourId == "rec2020-hlg") return fail("Application DPP's HLG is in narrow range only (QE.1, RDD 59-1 5.2.2)");
            if (rateValue > 61) return fail("Application DPP masters run at up to 60 fps");
        }
        if (proresProfile < 2) return fail("Application ProRes takes ProRes 422 LT, 422, 422 HQ, 4444 or 4444 XQ (lt, 422, hq, 4444 or 4444xq)");
        // (12 bits: 4444 and 4444 XQ, by Montage's own encoder; 10 by FFmpeg's)
        if (bits == 12 && !full) return fail("12-bit ProRes masters are 4444 or 4444 XQ (4:2:2 ProRes is 10 bits)");
        if (bits == 10 && !prores::encoderAvailable()) return fail("This build of FFmpeg has no ProRes encoder");
        if (W % 2) return fail("ProRes masters here have an even width");
        if (!full && (W > 3840 || H > 2160)) return fail("ProRes 4:2:2 masters are at most 3840 x 2160 (4444 goes to 4096 x 3112)");
        if (full && (W > 4096 || H > 3112)) return fail("ProRes masters are at most 4096 x 3112");
        if (!full && colourId == "p3d65-pq") return fail("Application ProRes has P3-D65 PQ only in 4:4:4 (4444 or 4444 XQ)");
        if (!full && rateValue > 61) return fail("ProRes 4:2:2 masters run at up to 60 fps (4444 at 120)");
        if (fields) {
            if (full) return fail("Interlaced ProRes masters are 4:2:2 (422 LT, 422 or 422 HQ)");
            if (W > 1920 || H > 1080) return fail("Interlaced ProRes masters are at most 1920 x 1080");
            if (H % 2) return fail("Interlaced ProRes masters have an even height");
            if (canonical != Rational{25, 1} && canonical != Rational{30, 1} && canonical != Rational{30000, 1001})
                return fail("Interlaced ProRes masters run at 25, 29.97 or 30 fps");
            if (colourId != "rec709") return fail("Interlaced ProRes masters are Rec.709");
        }
        if (ycbcr444) {
            if (!full) return fail("Y'CbCr 4:4:4 is ProRes 4444 or 4444 XQ");
            if (W > 1920 || H > 1080) return fail("ProRes Y'CbCr 4:4:4 masters are at most 1920 x 1080 (R'G'B' goes to 4096 x 3112)");
            if (colourId != "rec709") return fail("ProRes Y'CbCr 4:4:4 masters are Rec.709");
            if (rateValue > 61) return fail("ProRes Y'CbCr 4:4:4 masters run at up to 60 fps");
        }
        if (fullRange && (!full || ycbcr444)) return fail("Full range (QE.2) is for 4:4:4 R'G'B' (4444 or 4444 XQ)");
    } else if (!settings.fields.empty() || settings.ycbcr444 || settings.fullRange) {
        return fail("Fields, Y'CbCr 4:4:4 and full range are for ProRes masters");
    }
    const dcp::EditRate rate{uint32_t(canonical.num), uint32_t(canonical.den)};  // as written, not as the sequence stores it
    const double fps = rate.value();
    FrameTime first = 0, end = s.duration();
    if (settings.inOut && s.inPoint >= 0 && s.outPoint >= s.inPoint) first = s.inPoint, end = s.outPoint + 1;
    if (end <= first) return fail("The sequence is empty");
    // The sound must be a whole number of samples at every frame boundary of the composition: at 29.97 and 59.94 that
    // takes a multiple of 5 frames, so the programme is padded with black and silence to one.
    auto padded = [&](int64_t n) {
        while ((n * 48000 * int64_t(rate.den)) % int64_t(rate.num) != 0) ++n;
        return n;
    };
    const int64_t programme = end - first;
    const int64_t frames = padded(programme);
    // (a frame of the composition the sound can be cut at: a whole number of samples from the first)
    auto wholeSamples = [&](int64_t k) { return (k * 48000 * int64_t(rate.den)) % int64_t(rate.num) == 0; };
    const bool replacing = settings.replaceSegment != 0;
    const bool segmentsAsked = !settings.segments.empty() || settings.segmentsAtChapters;
    if (replacing) {
        if (!supplemental) return fail("A segment is replaced by a supplemental package: give the earlier package");
        if (settings.replaceSegment < 1 || size_t(settings.replaceSegment) > old.segments.size())
            return fail("The earlier composition has " + std::to_string(old.segments.size()) + " segment(s), so no segment " +
                        std::to_string(settings.replaceSegment));
        if (settings.originalSequence)
            return fail("A replaced segment is found by its place in the earlier composition, not by the sequence it was mastered from: give one or the other");
        if (segmentsAsked) return fail("A supplemental that replaces a segment keeps the earlier composition's segments");
        int64_t sum = 0;
        for (const ImfSegment& seg : old.segments) sum += seg.duration;
        if (sum != oldPicture->length()) return fail("The earlier composition's segments do not add up to its picture");
    }
    uint16_t rsiz = 0;
    if (!aces && !proresApp) {
        // (HTJ2K: the codestream declares no Part 1 profile, but is held to the size and rate one would take)
        const uint16_t profile = supplemental ? old.rsiz : imfRsiz(W, H, 3, fps, lossless, settings.megabitsPerSecond);
        if (!profile) return fail("No JPEG 2000 IMF profile takes that picture at that rate");
        rsiz = htj2k ? kHtj2kRsiz : profile;
        uint8_t coding[16];
        imfPictureCoding(rsiz, coding);
        if (std::all_of(std::begin(coding), std::end(coding), [](uint8_t b) { return b == 0; }))
            return fail("No JPEG 2000 IMF profile takes that picture at that bit rate");
    }
    size_t maxBytes = lossless ? 0 : size_t(settings.megabitsPerSecond * 1e6 / 8 / fps);
    // A lossy supplemental's new pictures at the earlier ones' rate: no larger than its largest (within its level).
    if (supplemental && !lossless && !proresApp) {
        size_t most = 0;
        for (const ImfResource& r : oldPicture->resources)
            if (const dcp::ImfTrackReader* f = oldFiles.get(r.trackFile)) most = std::max(most, size_t(f->largestFrame()));
        if (!most) return fail("The earlier package's pictures are neither in it nor in the packages beside it");
        maxBytes = most;
    }
    // Immersive mixes fold their heights down; an ambisonic field is heard through two virtual cardioids (stereo).
    const int seqChannels = ambisonicLayout(s.audioLayout) ? 2 : layoutChannels(earLevelLayout(s.audioLayout));
    const int channels = seqChannels == 8 ? 8 : seqChannels == 6 ? 6 : 2;

    // The sound versions and the caption tracks, checked before anything is written.
    std::vector<ImfSound> sounds = settings.sounds;
    if (sounds.empty()) sounds.push_back({settings.language.empty() ? "en" : settings.language, "PRM", {}});
    for (size_t i = 0; i < sounds.size(); ++i) {
        const ImfSound& v = sounds[i];
        if (!validLanguage(v.language)) return fail("\"" + v.language + "\" is not a language tag (RFC 5646, such as en or de-DE)");
        if (v.kind != "PRM" && v.kind != "ME" && v.kind != "DV") return fail("A sound version is PRM, ME or DV, not " + v.kind);
        for (size_t j = 0; j < i; ++j)
            if (sounds[j].language == v.language && sounds[j].kind == v.kind) return fail("Two sound versions are " + v.kind + " in " + v.language);
        // (a role mistyped would leave the version silent but for the clips without one)
        const std::vector<std::string> roles = edit::sequenceRoles(s);
        for (const std::string& r : v.roles)
            if (std::find(roles.begin(), roles.end(), r) == roles.end()) return fail("No clip in the sequence has the role \"" + r + "\"");
    }
    struct TextPlan {
        const CaptionTrack* track = nullptr;
        std::string kind;
        bool image = false;
    };
    std::vector<TextPlan> textPlans;
    if (settings.captions) {
        if (settings.texts.empty()) {
            for (const CaptionTrack& t : s.captionTracks)
                if (t.name != kDescriptionTrackName && !t.captions.empty()) textPlans.push_back({&t, "subtitles"});
        } else {
            for (const ImfText& x : settings.texts) {
                const auto it = std::find_if(s.captionTracks.begin(), s.captionTracks.end(), [&](const CaptionTrack& t) { return t.id == x.track; });
                if (it == s.captionTracks.end()) return fail("The sequence has no caption track " + std::to_string(x.track));
                if (textSequence(x.kind).isEmpty()) return fail("A caption track goes in as subtitles, captions or forced, not " + x.kind);
                textPlans.push_back({&*it, x.kind, x.image});
            }
        }
        for (const TextPlan& t : textPlans)
            if (!validLanguage(t.track->language)) return fail("The caption track " + t.track->name + " has no language tag");
    }

    // A supplemental: which pictures the earlier composition already has. Its frame m showing the same as frame k of
    // this one where the old cut (or, with none, this one) shows it; each stretch reused is checked against the old
    // frames, and coded afresh if they differ.
    std::vector<int64_t> same(size_t(frames), -1);
    const ColorSpace& seqSpace = sequenceColorSpace(s);
    const double peakNits = std::clamp(s.hdrPeakNits, 100.0, 10000.0);
    const double scale = std::min(double(W) / s.width, double(H) / s.height);
    const int fw = std::min(W, int(std::lround(s.width * scale / 2)) * 2), fh = std::min(H, int(std::lround(s.height * scale / 2)) * 2);
    const int ox = (W - fw) / 2, oy = (H - fh) / 2;
    RenderOptions o;
    o.scale = scale;
    o.highQuality = true;
    const double maxCode = double((1 << bits) - 1);
    // Interlaced: each frame's second field at its own moment, half a frame after the first, from the sequence at twice
    // its rate (render/RateConversion.h); segmented, both fields are the halves of one picture.
    const bool fieldsApart = fields && !settings.segmentedFields;
    const Sequence fieldSeq = fieldsApart ? fieldRateSequence(s) : Sequence{};
    const Project fieldProject = fieldsApart ? fieldRateProject(p) : Project{};
    // The picture of composition frame k (or, with `second`, of its second field): fitted inside the frame on black
    // (black after the programme).
    auto pictureAt = [&](int64_t k, bool second = false) {
        std::vector<uint16_t> rgb(size_t(W) * size_t(H) * 3, 0);
        Image frame;
        if (k < programme) {
            frame = second ? renderProgramFrame(fieldProject, fieldSeq, 2 * (first + k) + 1, o) : renderProgramFrame(p, s, first + k, o);
            if (frame.width != fw || frame.height != fh) frame = resizeImage(frame, fw, fh);
            if (target != &seqSpace) convertColor(frame, seqSpace, *target, peakNits);
        }
        for (int y = 0; y < fh && !frame.empty(); ++y) {
            const float* src = frame.row(y);
            uint16_t* d = rgb.data() + (size_t(y + oy) * size_t(W) + size_t(ox)) * 3;
            for (int x = 0; x < fw; ++x, src += 4, d += 3)
                for (int c = 0; c < 3; ++c) d[c] = uint16_t(std::lround(std::clamp(double(src[c]), 0.0, 1.0) * maxCode));
        }
        return rgb;
    };
    // Application #5: the output transform the pictures are made for (an earlier package's kept), the project they come
    // from (without its grade when ungraded), and each composition frame in ACES 2065-1: the working space's light
    // converted exactly, or a display-referred sequence's frame through the inverse of the output transform named. An
    // ungraded master of a display-referred sequence is rendered scene-referred (in ACEScct, through that same transform),
    // so its sources come in as they were shot: camera RAW and other scene-referred footage with all its light, above
    // the display's white too, and pictures made for a display back through the transform as before.
    std::string outputName, displayId;
    // (an ungraded master of a display-referred sequence: the sequence rendered, and its own working space and output
    // transform, as masters made before it was rendered scene-referred had it)
    struct {
        Sequence* seq = nullptr;
        std::string workingSpace, outputTransform;
    } displayReferred;
    double displayPeak = 100;
    OutputTransformKind outputKind = OutputTransformKind::Filmic;
    Project ungraded;
    const Project* source = &p;
    const Sequence* sourceSeq = &s;
    const bool scene = sceneReferredWorking(s);
    const ColorSpace* acesSpace = findColorSpace("aces2065-1");
    std::vector<int64_t> targets;  // composition frames
    if (aces) {
        if (!acesSpace) return fail("Missing colour space aces2065-1");
        outputName = imfOutputTransform(s, &displayId, &displayPeak);
        if (supplemental && !old.acesAuthoring.empty() && old.acesAuthoring != outputName)
            return fail("The earlier package was made for the output transform " + old.acesAuthoring + "; this sequence is graded for " + outputName);
        bool aces2 = false;
        if (supplemental && !old.acesAuthoring.empty() && !parseImfOutputTransform(old.acesAuthoring, displayId, displayPeak, aces2))
            return fail("The earlier package's output transform " + old.acesAuthoring + " is not one Montage renders");
        outputKind = outputName.rfind("urn:montage:", 0) == 0 ? OutputTransformKind::Filmic : OutputTransformKind::Aces2;
        if (!settings.graded) {
            ungraded = p;
            withoutGrades(ungraded);
            source = &ungraded;
            Sequence* plain = ungraded.findSequence(s.id);
            if (!plain) return fail("The sequence is not in the project");
            if (!scene) {
                displayReferred = {plain, plain->workingSpace, plain->outputTransform};
                // (the transform the master names: Montage's filmic one for the sequence's display)
                plain->workingSpace = "acescct";
                plain->outputTransform.clear();
            }
            sourceSeq = plain;
        }
        for (FrameTime t : settings.targetFrames) {
            if (t < first || t >= end) return fail("Target frame " + std::to_string(t) + " is outside what is exported");
            if (std::find(targets.begin(), targets.end(), t - first) == targets.end()) targets.push_back(t - first);
        }
        std::sort(targets.begin(), targets.end());
        if (targets.size() > size_t(dcp::ImfAcesWriter::kMaxTargetFrames))
            return fail("An IMF master holds at most " + std::to_string(dcp::ImfAcesWriter::kMaxTargetFrames) + " target frames");
    } else if (!settings.targetFrames.empty()) {
        return fail("Target frames are for IMF Application #5 masters");
    }
    bool sceneRender = scene || (aces && !settings.graded);
    auto acesAt = [&](int64_t k) {
        Image frame;
        if (k < programme) {
            RenderOptions ao = o;
            if (sceneRender) ao.outputSpace = "aces2065-1";
            frame = renderProgramFrame(*source, *sourceSeq, first + k, ao);
            if (frame.width != fw || frame.height != fh) frame = resizeImage(frame, fw, fh);
            if (!sceneRender) inverseOutputTransform(frame, seqSpace, *acesSpace, peakNits, OutputTransformKind::Filmic);
        }
        std::vector<float> rgba(size_t(W) * size_t(H) * 4, 0.0f);
        for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 1.0f;
        for (int y = 0; y < fh && !frame.empty(); ++y)
            std::copy(frame.row(y), frame.row(y) + size_t(fw) * 4, rgba.data() + (size_t(y + oy) * size_t(W) + size_t(ox)) * 4);
        for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 1.0f;  // (opaque: flattened over black)
        return rgba;
    };
    // Where the composition's segments start (composition frames, the first 0) and their names.
    std::vector<int64_t> segStarts{0};
    std::vector<std::string> segNames{std::string()};
    if (segmentsAsked) {
        // (those asked for by frame, then the chapter markers; one at the first frame names the first segment)
        std::vector<std::pair<ImfSegmentStart, bool>> asked;
        for (const ImfSegmentStart& a : settings.segments) asked.push_back({a, false});
        if (settings.segmentsAtChapters)
            for (const Marker& m : s.markers)
                if (m.chapter) asked.push_back({{m.t, m.name}, true});
        std::stable_sort(asked.begin(), asked.end(), [](const auto& a, const auto& b) { return a.first.at < b.first.at; });
        for (const auto& [a, chapter] : asked) {
            if (a.at < first || a.at >= end) {
                if (chapter) continue;
                return fail("A segment starts at frame " + std::to_string(a.at) + ", outside what is exported");
            }
            const int64_t k = a.at - first;
            if (k == 0 || k == segStarts.back()) {
                if (segNames.back().empty()) segNames.back() = a.name;
                continue;
            }
            if (!wholeSamples(k))
                return fail("A segment starts at frame " + std::to_string(a.at) + (a.name.empty() ? std::string() : " (" + a.name + ")") +
                            ", inside a sound sample: at 29.97 and 59.94 fps a segment starts a multiple of five frames from the first");
            segStarts.push_back(k);
            segNames.push_back(a.name);
        }
    }
    // A segment replaced before others: where those start in the earlier composition, and in this one (as counted with
    // this programme's padding taken to be the earlier one's: checked below).
    int64_t oldAfterStart = -1, newAfterStart = -1, replacedLength = 0;
    if (supplemental && replacing) {
        // One segment of the earlier composition replaced: the segments before it are this programme's first frames, as
        // they were; those after it its last ones (with the padding), moved by what the new version adds or takes away.
        const ImfSegment& was = old.segments[size_t(settings.replaceSegment - 1)];
        const int64_t oldFrames = oldPicture->length(), after = oldFrames - (was.start + was.duration);
        const int64_t length = frames - was.start - after;
        if (length <= 0)
            return fail("With segment " + std::to_string(settings.replaceSegment) + " replaced, the programme is " + std::to_string(programme) +
                        " frames: the other segments alone are " + std::to_string(oldFrames - was.duration));
        const int64_t moved = length - was.duration;
        if (settings.replaceSegment < int64_t(old.segments.size()))
            oldAfterStart = was.start + was.duration, newAfterStart = was.start + length, replacedLength = length;
        for (int64_t k = 0; k < frames; ++k) {
            if (k < was.start) same[size_t(k)] = k;
            else if (k >= was.start + length) same[size_t(k)] = k - moved;
        }
        segStarts.clear(), segNames.clear();
        for (size_t i = 0; i < old.segments.size(); ++i) {
            segStarts.push_back(old.segments[i].start + (int64_t(i) > settings.replaceSegment - 1 ? moved : 0));
            segNames.push_back(old.segments[i].annotation);
        }
    } else if (supplemental) {
        const Sequence* before = settings.originalSequence ? p.findSequence(settings.originalSequence) : &s;
        if (!before) return fail("The project has no sequence " + std::to_string(settings.originalSequence));
        // Where the earlier composition started in that sequence: its start, or its In (as it was exported).
        const int64_t oldFrames = oldPicture->length();
        FrameTime oldFirst = -1, oldEnd = 0;
        if (padded(before->duration()) == oldFrames) oldFirst = 0, oldEnd = before->duration();
        else if (before->inPoint >= 0 && before->outPoint >= before->inPoint && padded(before->outPoint + 1 - before->inPoint) == oldFrames)
            oldFirst = before->inPoint, oldEnd = before->outPoint + 1;
        if (oldFirst < 0)
            return fail("The earlier package is " + std::to_string(oldFrames) + " frames long and " + before->name + " is " +
                        std::to_string(before->duration()) + ": choose the sequence it was mastered from");
        std::vector<FrameTime> was;
        if (*before == s) {
            for (FrameTime k = 0; k < programme; ++k) was.push_back(first + k);
        } else {
            was = samePictureFrames(p, *before, s, first, programme);
        }
        for (int64_t k = 0; k < programme; ++k)
            if (was[size_t(k)] >= oldFirst && was[size_t(k)] < oldEnd) same[size_t(k)] = was[size_t(k)] - oldFirst;
        // The black after the programme (at 29.97 and 59.94): the earlier package's own, where it has as much.
        for (int64_t k = programme; k < frames; ++k)
            if (oldEnd - oldFirst + (k - programme) < oldFrames) same[size_t(k)] = oldEnd - oldFirst + (k - programme);
        // The earlier composition's segments, where no others are asked for: each starting where the first of its
        // pictures still shown is (at the next whole sample), the segments whose pictures are all gone left out.
        if (!segmentsAsked && old.segments.size() > 1)
            for (size_t i = 1; i < old.segments.size(); ++i) {
                const ImfSegment& seg = old.segments[i];
                int64_t k = 0;
                while (k < frames && !(same[size_t(k)] >= seg.start && same[size_t(k)] < seg.start + seg.duration)) ++k;
                while (k < frames && !wholeSamples(k)) ++k;
                if (k <= segStarts.back() || k >= frames) continue;
                segStarts.push_back(k);
                segNames.push_back(seg.annotation);
            }
        if (!segmentsAsked && old.segments.size() == 1) segNames.front() = old.segments.front().annotation;
    }
    if (supplemental) {
        // Every frame taken from the earlier package is checked against it: what the sequence says is the same can still
        // differ (a relinked or re-rendered shot, Interpret Footage, a colour override, a file changed on disk). A stretch
        // taken in one piece, up to an edit, is kept or made again whole (frame by frame, a lossy check could keep the
        // faint start of a change and make its end again). Rendered here, the earlier frames decoded and compared on other threads.
        std::vector<int64_t> stretchOf(size_t(frames), -1);
        int64_t stretches = 0, toCheck = 0, checked = 0;
        for (int64_t k = 0; k < frames; ++k) {
            if (same[size_t(k)] < 0) continue;
            ++toCheck;
            const bool runsOn = k > 0 && same[size_t(k - 1)] >= 0 && same[size_t(k)] == same[size_t(k - 1)] + 1 &&
                                (k >= programme || !editBetween(s, first + k));
            stretchOf[size_t(k)] = runsOn ? stretchOf[size_t(k - 1)] : stretches++;
        }
        std::vector<char> differs(size_t(stretches), 0);
        // Whether two pictures are the same, within the coding's noise.
        auto alikeTo = [W, H, lossless, maxCode](const std::vector<uint16_t>& mine, const std::vector<uint16_t>& theirs) {
            if (theirs.size() != mine.size()) return false;
            if (lossless) {
                for (size_t i = 0; i < mine.size(); ++i)
                    if (std::abs(int(mine[i]) - int(theirs[i])) > 1) return false;
                return true;
            }
            // Lossy: coding noise is small everywhere and averages out; a change (a grade, a word of a title) moves the
            // average or stands out in a block of the picture.
            double mean[3] = {0, 0, 0}, worst = 0;
            const int B = 32;
            for (int by = 0; by < H; by += B)
                for (int bx = 0; bx < W; bx += B) {
                    double sum = 0;
                    size_t n = 0;
                    for (int y = by; y < std::min(H, by + B); ++y)
                        for (int x = bx; x < std::min(W, bx + B); ++x)
                            for (int c = 0; c < 3; ++c, ++n) {
                                const size_t i = (size_t(y) * size_t(W) + size_t(x)) * 3 + size_t(c);
                                const double d = double(int(mine[i]) - int(theirs[i]));
                                sum += d * d;
                                mean[c] += d;
                            }
                    worst = std::max(worst, sum / double(std::max<size_t>(1, n)));
                }
            const double pixels = double(W) * double(H);
            for (double m : mean)
                if (std::fabs(m / pixels) > maxCode / 1000) return false;
            return worst <= 0 || 10 * std::log10(maxCode * maxCode / worst) >= 30;
        };
        // (each check holds a rendered and a decoded frame, 12 bytes a pixel, and the decoder's own: within about 2 GiB)
        const int memoryCap = std::max(1, int(2147483648.0 / (double(W) * double(H) * 40.0)));
        const size_t inHand = size_t(std::min(memoryCap, settings.threads > 0 ? settings.threads : std::max(1, int(std::thread::hardware_concurrency()))));
        std::deque<std::pair<int64_t, std::future<bool>>> checks;
        bool stopped = false;
        auto collect = [&](size_t keep) {
            while (checks.size() > keep) {
                const int64_t k = checks.front().first;
                if (!checks.front().second.get()) differs[size_t(stretchOf[size_t(k)])] = 1;
                checks.pop_front();
                stopped = stopped || (progress && !progress(0.05 * double(++checked) / double(std::max<int64_t>(1, toCheck))));
            }
        };
        // Starts checking composition frame k against the earlier package's frame j.
        auto startCheck = [&](int64_t k, int64_t j) -> std::future<bool> {
            // (the earlier frame's codestream read here: the files are not shared between threads)
            std::vector<uint8_t> cs;
            const std::vector<ImfResource> r = slice(*oldPicture, j, 1);
            const dcp::ImfTrackReader* f = r.size() == 1 ? oldFiles.get(r[0].trackFile) : nullptr;
            if (!f || !f->frame(r[0].entry, cs)) cs.clear();
            if (aces) {
                // ACES frames: the same within half float's precision.
                return std::async(std::launch::async, [W, H, mine = acesAt(k), cs = std::move(cs)] {
                    try {
                        std::vector<float> theirs;
                        AcesContainerInfo info;
                        if (cs.empty() || !readAcesContainer(cs.data(), cs.size(), info, &theirs) || info.width != W || info.height != H) return false;
                        for (size_t i = 0; i < mine.size(); ++i) {
                            // (as half floats keep it: past their largest, infinite)
                            const float m = std::fabs(mine[i]) >= 65520.0f ? std::copysign(std::numeric_limits<float>::infinity(), mine[i]) : mine[i];
                            if (m == theirs[i] || (std::isnan(m) && std::isnan(theirs[i]))) continue;
                            if (!(std::fabs(m - theirs[i]) <= 1e-3f * std::max(1.0f, std::fabs(m)))) return false;
                        }
                        return true;
                    } catch (...) {
                        return false;
                    }
                });
            }
            std::vector<uint16_t> mine = pictureAt(k);
            if (proresApp) {
                std::vector<uint16_t> mine2 = fieldsApart ? pictureAt(k, true) : std::vector<uint16_t>{};
                // (decoded to 16-bit R'G'B', compared at the master's 10 bits)
                return std::async(std::launch::async, [&alikeTo, W, H, bits, fullRange, fields, proresProfile, colourId, fps,
                                                                   mine = std::move(mine), mine2 = std::move(mine2), cs = std::move(cs)] {
                    try {
                        if (cs.empty()) return false;
                        {
                            // Coded again as the writer codes it: the same bytes are the same picture, with no decoder in
                            // the comparison (its rounding differs between FFmpeg builds, by more than the check allows on
                            // macOS's). A master coded by another encoder build falls through to the decoded comparison.
                            prores::Encoder encoder;
                            prores::Coding coding;
                            coding.fields = fields;
                            coding.fullRange = fullRange;
                            coding.bits = bits;
                            coding.fps = fps;
                            coding.threads = 1;  // (one of several checks at once)
                            std::vector<uint16_t> rgb = mine, rgb2 = mine2;
                            for (uint16_t& v : rgb) v = widened(v, bits);
                            for (uint16_t& v : rgb2) v = widened(v, bits);
                            std::vector<uint8_t> again;
                            if (encoder.open(W, H, proresProfile, colourId, coding) &&
                                (rgb2.empty() ? encoder.encode(rgb.data(), again) : encoder.encodeFields(rgb.data(), nullptr, rgb2.data(), nullptr, again)) &&
                                again == cs)
                                return true;
                        }
                        std::vector<uint16_t> theirs;
                        int w = 0, h = 0;
                        if (!prores::decode(cs.data(), cs.size(), fullRange, theirs, nullptr, w, h) || w != W || h != H) return false;
                        for (uint16_t& v : theirs) v = uint16_t(v >> (16 - bits));
                        if (!mine2.empty()) {
                            // (the second field's lines are the second picture's)
                            std::vector<uint16_t> woven = mine;
                            const int secondParity = fields == 1 ? 1 : 0;
                            for (int y = secondParity; y < H; y += 2)
                                std::copy(mine2.begin() + std::ptrdiff_t(size_t(y) * size_t(W) * 3), mine2.begin() + std::ptrdiff_t(size_t(y + 1) * size_t(W) * 3),
                                          woven.begin() + std::ptrdiff_t(size_t(y) * size_t(W) * 3));
                            return alikeTo(woven, theirs);
                        }
                        return alikeTo(mine, theirs);
                    } catch (...) {
                        return false;
                    }
                });
            }
            return std::async(std::launch::async, [&alikeTo, W, H, mine = std::move(mine), cs = std::move(cs)] {
                try {
                    std::vector<uint16_t> theirs;
                    int w = 0, h = 0, components = 0, bits = 0;
                    return !cs.empty() && decodeJpeg2000(cs.data(), cs.size(), theirs, w, h, components, bits) && components == 3 && w == W &&
                           h == H && alikeTo(mine, theirs);
                } catch (...) {
                    return false;  // (out of memory: made again)
                }
            });
        };
        // An ungraded master of a display-referred sequence made before those were rendered scene-referred holds the
        // display's picture taken back through the output transform. Where the first frame kept from it matches only
        // made that way, this one is made that way too: its frames kept, the new ones made as they are.
        if (displayReferred.seq && sceneRender) {
            int64_t k0 = 0;
            while (k0 < programme && same[size_t(k0)] < 0) ++k0;
            if (k0 < programme && !startCheck(k0, same[size_t(k0)]).get()) {
                auto otherWay = [&] {
                    std::swap(displayReferred.seq->workingSpace, displayReferred.workingSpace);
                    std::swap(displayReferred.seq->outputTransform, displayReferred.outputTransform);
                    sceneRender = !sceneRender;
                };
                otherWay();
                if (!startCheck(k0, same[size_t(k0)]).get()) otherWay();
            }
        }
        for (int64_t k = 0; k < frames && !stopped; ++k) {
            if (same[size_t(k)] < 0) continue;
            if (differs[size_t(stretchOf[size_t(k)])]) {  // (already to be made again)
                stopped = progress && !progress(0.05 * double(++checked) / double(std::max<int64_t>(1, toCheck)));
                continue;
            }
            checks.emplace_back(k, startCheck(k, same[size_t(k)]));
            collect(inHand);
        }
        collect(0);
        if (stopped) return fail("Stopped");
        for (int64_t k = 0; k < frames; ++k)
            if (same[size_t(k)] >= 0 && differs[size_t(stretchOf[size_t(k)])]) same[size_t(k)] = -1;
        // The earlier package's padding is not written in it: the segments after the one replaced are found where this
        // programme's padding puts them, which is right when the new version changes the length by whole sound samples.
        // Not found there, but a few frames off (where a padding of another length would put them), the change is not
        // whole samples: the later segments would start inside a sample, so it is refused.
        const int64_t wasStart = newAfterStart >= 0 ? int64_t(old.segments[size_t(settings.replaceSegment - 1)].start) : 0;
        auto shifted = [&](int64_t off) {
            const int64_t newLength = replacedLength + off, oldLength = oldAfterStart - wasStart;
            return fail("Segment " + std::to_string(settings.replaceSegment) + "'s new version is " + std::to_string(newLength) + " frames, " +
                        std::to_string(oldLength) + " before: at 29.97 and 59.94 fps a segment replaced before others changes length by a multiple "
                        "of five frames (whole sound samples), so the segments after it still start on one");
        };
        if (newAfterStart >= 0 && newAfterStart < frames && same[size_t(newAfterStart)] < 0 && !wholeSamples(1))
            for (int64_t off = -4; off <= 4; ++off) {
                const int64_t k = newAfterStart + off;
                if (off == 0 || k <= wasStart || k >= programme) continue;
                if (!startCheck(k, oldAfterStart).get() || (k + 1 < programme && !startCheck(k + 1, oldAfterStart + 1).get())) continue;
                return shifted(off);
            }
        // Frames alike a few frames apart (black, a still) at the start of the segments after tell nothing of where they
        // are. The first of the earlier package's frames after the one replaced that none of its four neighbours either
        // side shares (their codestreams compared) do: each looked for in this programme a few frames either side of
        // where it is taken to be. Found there and nowhere else, the segments after are where they were; found only a few
        // frames off, they are not (as above). Alike at more than one place, the next such frame is tried.
        if (newAfterStart >= 0 && newAfterStart < programme && !wholeSamples(1)) {
            constexpr int kTold = 8;  // (those looked for a few frames either side)
            const int64_t oldFrames = oldPicture->length();
            std::map<int64_t, size_t> hashes;  // (the earlier frames' codestreams, by frame: the last few)
            auto hashAt = [&](int64_t j, size_t& h) {
                if (j < 0 || j >= oldFrames) return false;
                if (const auto it = hashes.find(j); it != hashes.end()) return h = it->second, true;
                std::vector<uint8_t> cs;
                const std::vector<ImfResource> r = slice(*oldPicture, j, 1);
                const dcp::ImfTrackReader* f = r.size() == 1 ? oldFiles.get(r[0].trackFile) : nullptr;
                if (!f || !f->frame(r[0].entry, cs)) return false;
                h = std::hash<std::string_view>()(std::string_view(reinterpret_cast<const char*>(cs.data()), cs.size()));
                hashes[j] = h;
                if (hashes.size() > 16) hashes.erase(hashes.begin());
                return true;
            };
            int told = 0;
            // (however long the frames alike go on: a reel may open on a minute of black)
            for (int64_t i = 0; told < kTold; ++i) {
                if (i % 32 == 31 && progress && !progress(0.05)) return fail("Stopped");
                const int64_t j = oldAfterStart + i, k = newAfterStart + i;
                size_t h = 0, other = 0;
                if (k + 4 >= programme || j + 4 >= oldFrames || !hashAt(j, h)) break;
                bool apart = true;
                for (int64_t d = -4; d <= 4 && apart; ++d)
                    if (d != 0 && hashAt(j + d, other) && other == h) apart = false;
                if (!apart) continue;
                ++told;
                int64_t shift = 0;
                int elsewhere = 0;
                for (int64_t off = -4; off <= 4; ++off)
                    if (off != 0 && k + off > wasStart && startCheck(k + off, j).get()) shift = off, ++elsewhere;
                const bool here = same[size_t(k)] >= 0;  // (as checked above)
                if (here && elsewhere == 0) break;
                if (!here && elsewhere == 1) return shifted(shift);
            }
        }
    }

    // Encoders at once, within about 4 GiB for the frames waiting and being coded (an encode holds roughly 30 bytes a
    // pixel, a waiting frame 6, two waiting per encoder): a dozen at UHD, more at HD.
    const int encoders = std::min(std::max(1, int(4294967296.0 / (double(W) * double(H) * (30.0 + 2 * 6.0)))),
                                  settings.threads > 0 ? settings.threads : std::max(1, int(std::thread::hardware_concurrency())));
    if (!settings.codestreams.empty() && (aces || proresApp || supplemental))
        return fail("Only Application #2E masters that are not supplemental are made in segments");
    // A render farm's segment: its frames coded alone into the folder of codestreams, and nothing else.
    if (settings.codeTo > settings.codeFrom) {
        if (settings.codestreams.empty()) return fail("A segment's codestreams need a folder");
        const int64_t from = std::max<int64_t>(0, settings.codeFrom), to = std::min<int64_t>(frames, settings.codeTo);
        if (to <= from) return fail("The segment holds none of the composition's frames");
        if (!QDir().mkpath(QString::fromStdString(settings.codestreams))) return fail("Cannot write in " + settings.codestreams);
        ImfEncoderPool pool(W, H, bits, rsiz, maxBytes, encoders);
        int64_t written = from;
        std::vector<uint8_t> cs;
        auto writeReady = [&](bool wait) {
            while (written < to && pool.take(written, cs, wait)) {
                dcp::J2kHeader h;
                if (!dcp::parseJ2kHeader(cs.data(), cs.size(), h) || h.rsiz != rsiz) {
                    err = rsiz == kHtj2kRsiz ? "OpenJPH could not code the picture as HTJ2K"
                                             : "OpenJPEG could not code the picture in the JPEG 2000 IMF profile";
                    return false;
                }
                QSaveFile f(QString::fromStdString(codestreamFile(settings.codestreams, written)));
                if (!f.open(QIODevice::WriteOnly) || f.write(reinterpret_cast<const char*>(cs.data()), qint64(cs.size())) != qint64(cs.size()) ||
                    !f.commit()) {
                    err = "Cannot write the codestreams in " + settings.codestreams;
                    return false;
                }
                ++written;
                wait = false;
            }
            return pool.error().empty();
        };
        const size_t inHand = size_t(encoders) * 2;
        auto step = [&] { return double(written - from) / double(to - from); };
        for (int64_t j = from; j < to; ++j) {
            std::vector<uint16_t> rgb = pictureAt(j);
            while (pool.pending() >= inHand && written < j)
                if (!writeReady(true)) return fail(err.empty() ? pool.error() : err);
            pool.push(j, std::move(rgb));
            if (!writeReady(false)) return fail(err.empty() ? pool.error() : err);
            if (progress && !progress(step())) return fail("Stopped");
        }
        while (written < to) {
            if (!writeReady(true)) return fail(err.empty() ? pool.error() : err);
            if (progress && !progress(step())) return fail("Stopped");
        }
        pool.finish();
        if (result) {
            *result = ImfResult{};
            result->frames = frames;
            result->codedFrames = to - from;
            result->width = W, result->height = H, result->bits = bits, result->rsiz = rsiz;
            result->rateNum = rate.num, result->rateDen = rate.den;
        }
        return true;
    }

    // The folder.
    const QString title = QString::fromStdString(settings.title.empty() ? "Untitled" : settings.title);
    // (a second supplemental of the day gets a number: a chain can grow by several)
    const QString stem = QString::fromStdString(imfFolderName(settings));
    QString name = stem;
    if (!supplemental && QFileInfo::exists(QDir(QString::fromStdString(parent)).filePath(name)))
        return fail("There is already a folder called " + name.toStdString() + " there");
    for (int n = 2; QFileInfo::exists(QDir(QString::fromStdString(parent)).filePath(name)); ++n) {
        if (n > 99) return fail("There are already 99 folders called " + stem.toStdString() + " there");
        name = stem + QStringLiteral("_%1").arg(n);
    }
    const QString folder = QDir(QString::fromStdString(parent)).filePath(name);
    if (!QDir().mkpath(folder)) return fail("Cannot make the folder " + folder.toStdString());
    bool finished = false;
    struct Cleanup {
        const QString& folder;
        bool& finished;
        ~Cleanup() {
            if (!finished) QDir(folder).removeRecursively();
        }
    } cleanup{folder, finished};
    // The track files this package holds, with the virtual tracks' stretches.
    struct Own {
        QString file, kind, hash;
        dcp::Uuid id{};
        qint64 size = 0;
        QString descriptor;  // its RegXML
        dcp::Uuid descriptorId = dcp::newUuid();
    };
    std::vector<Own> own;
    auto ownFile = [&](const QString& prefix, const QString& kind) {
        Own f;
        f.id = dcp::newUuid();
        f.kind = kind;
        f.file = QStringLiteral("%1_%2.mxf").arg(prefix, QString::fromStdString(dcp::uuidString(f.id)));
        own.push_back(f);
        return own.size() - 1;
    };
    struct Virtual {
        QString kind, trackId;
        QString editRate;
        const ImfVirtualTrack* old = nullptr;  // the earlier composition's, which its old stretches play
        int ownFile = -1;
        int64_t ownDuration = 0;
        std::vector<Run> runs;
        // A timed events track: the tracks it relates to and how (ST 2067-206 9.2.3). Montage's markers: the picture.
        bool events = false;
        std::vector<std::pair<QString, QString>> related;
    };
    std::vector<Virtual> virtuals;
    auto trackIdFor = [&](const ImfVirtualTrack* t) { return t ? QStringLiteral("urn:uuid:") + QString::fromStdString(t->id) : urn(dcp::newUuid()); };
    const QString editRate = QStringLiteral("%1 %2").arg(rate.num).arg(rate.den);

    // Sound: each version's mix at 48 kHz from the first frame's time, as many samples as the frames last (a
    // supplemental's only where it differs from the earlier package's version in the same language and kind).
    const int64_t firstSample = int64_t(std::llround(double(first) * 48000.0 * rate.den / rate.num));
    const int64_t total = sampleAt(frames, rate);
    const int64_t heard = int64_t(std::llround(double(programme) * 48000.0 * rate.den / rate.num));  // then silence
    int64_t newSamples = 0;
    for (size_t vi = 0; vi < sounds.size(); ++vi) {
        const ImfSound& v = sounds[vi];
        Virtual vt;
        vt.kind = QStringLiteral("MainAudioSequence");
        vt.editRate = QStringLiteral("48000 1");
        for (const ImfVirtualTrack& t : old.tracks)
            if (t.kind == "MainAudioSequence" && t.language == v.language && (t.contentKind.empty() ? "PRM" : t.contentKind) == v.kind &&
                t.channels == channels && !t.resources.empty() && t.resources.front().rateNum == 48000 && t.resources.front().rateDen == 1)
                vt.old = &t;
        vt.trackId = trackIdFor(vt.old);
        std::optional<ComposedPcm> before;
        if (vt.old) before.emplace(*vt.old, oldFiles);
        dcp::ImfSoundWriter writer;
        size_t fileIndex = 0;
        bool opened = false;
        Sequence mixSeq = soundVersion(s, v);
        mixSeq.audioLayout = earLevelLayout(s.audioLayout);
        mixSeq.sampleRate = 48000;
        const int chunk = 4800;
        const int in = std::max(2, seqChannels);
        std::vector<float> mix(size_t(chunk) * size_t(in));
        // Stereo as it is; 5.1 as it is; 7.1 (L R C LFE Lb Rb Ls Rs, as FFmpeg orders it) to 7.1 DS (L R C LFE Lss Rss Lrs Rrs).
        std::vector<int> route;
        if (channels == 8) route = {0, 1, 2, 3, 6, 7, 4, 5};
        else if (channels == 6) route = {0, 1, 2, 3, 4, 5};
        else route = {0, 1};
        AudioMixer mixer;
        std::vector<int32_t> pending;  // mixed samples not yet decided on, from sample `pendingAt`
        int64_t pendingAt = 0, block = 0, ownSamples = 0;
        int64_t lastOffset = INT64_MIN;
        // Frame by frame: the earlier version's samples where they are the same (at the offset the picture moved by,
        // or the one before), else this package's own.
        auto decide = [&]() -> bool {
            while (block < frames && sampleAt(block + 1, rate) <= pendingAt + int64_t(pending.size()) / channels) {
                const int64_t at = sampleAt(block, rate), n = sampleAt(block + 1, rate) - at;
                const int32_t* mine = pending.data() + (at - pendingAt) * channels;
                bool reused = false;
                if (before) {
                    int64_t offsets[2] = {lastOffset, same[size_t(block)] >= 0 ? sampleAt(same[size_t(block)], rate) - at : INT64_MIN};
                    for (int64_t d : offsets) {
                        if (d == INT64_MIN) continue;
                        const int32_t* theirs = before->read(at + d, n);
                        if (theirs && std::equal(mine, mine + n * channels, theirs)) {
                            addRun(vt.runs, true, at + d, n);
                            lastOffset = d;
                            reused = true;
                            break;
                        }
                    }
                }
                if (!reused) {
                    if (!opened) {
                        fileIndex = ownFile("AUDIO", vt.kind);
                        if (!writer.open(QDir(folder).filePath(own[fileIndex].file).toStdString(), own[fileIndex].id, channels, v.language,
                                         title.toStdString(), "1", &err, v.kind))
                            return false;
                        opened = true;
                    }
                    if (!writer.writePcm(mine, size_t(n), &err)) return false;
                    addRun(vt.runs, false, ownSamples, n);
                    ownSamples += n;
                }
                ++block;
            }
            const int64_t done = sampleAt(block, rate) - pendingAt;
            pending.erase(pending.begin(), pending.begin() + ptrdiff_t(done * channels));
            pendingAt += done;
            return true;
        };
        for (int64_t done = 0; done < total; done += chunk) {
            const int n = int(std::min<int64_t>(chunk, total - done));
            if (seqChannels > 2) mixer.mixLayout(p, mixSeq, firstSample + done, n, mix.data());
            else mixer.mix(p, mixSeq, firstSample + done, n, mix.data());
            const size_t base = pending.size();
            pending.resize(base + size_t(n) * size_t(channels));
            for (int i = 0; i < n; ++i)
                for (size_t c = 0; c < route.size(); ++c) {
                    const float x = done + i < heard ? mix[size_t(i) * size_t(in) + c] : 0.0f;
                    pending[base + size_t(i) * size_t(channels) + size_t(route[c])] =
                        int32_t(std::lround(std::clamp(double(x), -1.0, 1.0) * 8388607.0));
                }
            if (!decide()) return fail(err);
            if (progress && (done / chunk) % 20 == 0 &&
                !progress(0.05 + 0.05 * (double(vi) + double(done) / double(total)) / double(sounds.size())))
                return fail("Stopped");
        }
        if (opened) {
            if (!writer.close(&err)) return fail(err);
            own[fileIndex].descriptor = descriptorXml([&](QXmlStreamWriter& x) { soundDescriptor(x, writer); });
            vt.ownFile = int(fileIndex);
            vt.ownDuration = writer.duration();
            newSamples += writer.duration();
        }
        virtuals.push_back(std::move(vt));
    }

    // Immersive sound: the programme's mix as beds and objects, an IAB frame (PCM) to each frame of the composition
    // and silence after the programme, in a track file of its own (a supplemental's written whole again).
    int iabBed = 0, iabObjects = 0;
    if (settings.immersive) {
        iab::ProgramSettings ps;
        ps.rateNum = rate.num;
        ps.rateDen = rate.den;
        ps.mixRate = 48000;
        ps.firstSample = firstSample;
        ps.frames = frames;
        ps.heard = heard;
        iab::Program program;
        ImfSound programme{settings.language.empty() ? "en" : settings.language, "PRM", {}};
        if (!program.open(p, soundVersion(s, programme), ps, &err)) return fail(err);
        iabBed = program.bedChannels();
        iabObjects = program.objects();
        Virtual vt;
        vt.kind = QStringLiteral("IABSequence");
        vt.editRate = editRate;
        const ImfVirtualTrack* was = nullptr;  // (the earlier composition's, for its TrackId)
        for (const ImfVirtualTrack& t : old.tracks)
            if (t.kind == "IABSequence") was = &t;
        vt.trackId = trackIdFor(was);
        const size_t fileIndex = ownFile("IAB", vt.kind);
        dcp::ImfIabWriter writer;
        if (!writer.open(QDir(folder).filePath(own[fileIndex].file).toStdString(), own[fileIndex].id, rate, programme.language,
                         title.toStdString(), "1", &err))
            return fail(err);
        std::vector<uint8_t> frame;
        for (int64_t k = 0; k < frames; ++k) {
            if (!program.next(frame, &err) || !writer.write(frame.data(), frame.size(), &err)) return fail(err.empty() ? "Cannot write the immersive sound" : err);
            if (progress && k % 24 == 0 && !progress(0.1)) return fail("Stopped");
        }
        if (!writer.close(&err)) return fail(err);
        own[fileIndex].descriptor = descriptorXml([&](QXmlStreamWriter& x) { iabDescriptor(x, writer); });
        vt.ownFile = int(fileIndex);
        vt.ownDuration = writer.duration();
        addRun(vt.runs, false, 0, frames);
        virtuals.push_back(std::move(vt));
    }

    // Immersive sound as ADM (render/Adm.h's master: the bed's speakers and each object on a channel of its own, the
    // objects where their panners put them): MGA frames each carrying its S-ADM frame (ST 2067-203) and an ADM audio
    // track file (ST 2067-204), silence after the programme, each a track file of its own (a supplemental's written
    // whole again).
    int admBed = 0, admObjects = 0;
    if (settings.sadm || settings.adm) {
        const ImfSound programme{settings.language.empty() ? "en" : settings.language, "PRM", {}};
        const Sequence mixSeq = soundVersion(s, programme);
        AdmScene scene;
        if (!admSceneOf(p, mixSeq, first, end, title.toStdString(), scene, &err)) return fail(err);
        // (through the padding too: the objects stay where they end)
        scene.samples = total;
        for (AdmScene::Object& o : scene.objects)
            if (!o.blocks.empty()) o.blocks.back().to = total;
        ImmersiveMix mix;
        if (!mix.open(p, mixSeq, 48000, &err)) return fail(err);
        const int bedN = mix.bedChannels(), objectN = int(mix.objectTracks().size()), n = scene.channels;
        admBed = bedN, admObjects = objectN;
        const std::vector<AdmTrack> tracks = admTracks(scene);
        auto previous = [&](const char* kind) {
            const ImfVirtualTrack* was = nullptr;
            for (const ImfVirtualTrack& t : old.tracks)
                if (t.kind == kind) was = &t;
            return trackIdFor(was);
        };
        dcp::ImfMgaSadmWriter mga;
        dcp::ImfAdmWriter admFile;
        Virtual mgaVt, admVt;
        size_t mgaIndex = 0, admIndex = 0;
        if (settings.sadm) {
            mgaVt.kind = QStringLiteral("MGASADMSignalSequence");
            mgaVt.editRate = editRate;
            mgaVt.trackId = previous("MGASADMSignalSequence");
            mgaIndex = ownFile("SADM", mgaVt.kind);
            if (!mga.open(QDir(folder).filePath(own[mgaIndex].file).toStdString(), own[mgaIndex].id, rate, n, programme.language,
                          title.toStdString(), "1", "APR_1001", &err))
                return fail(err);
        }
        if (settings.adm) {
            admVt.kind = QStringLiteral("ADMAudioSequence");
            admVt.editRate = QStringLiteral("48000 1");
            admVt.trackId = previous("ADMAudioSequence");
            admIndex = ownFile("ADM", admVt.kind);
            std::vector<dcp::AdmChannelMapping> chna;
            for (const AdmTrack& t : tracks) chna.push_back({uint32_t(t.channel + 1), t.uid, t.trackFormat, t.pack});
            if (!admFile.open(QDir(folder).filePath(own[admIndex].file).toStdString(), own[admIndex].id, n, chna, admDocument(scene),
                              programme.language, title.toStdString(), "1", "APR_1001", &err))
                return fail(err);
        }
        const std::string flow = dcp::uuidString(dcp::newUuid());
        std::vector<float> bed, objects;
        std::vector<float*> objectPtrs(static_cast<size_t>(objectN));
        std::vector<int32_t> pcm;
        for (int64_t k = 0; k < frames; ++k) {
            const int64_t at = sampleAt(k, rate), count = sampleAt(k + 1, rate) - at;
            bed.assign(size_t(count) * size_t(bedN), 0.0f);
            objects.assign(size_t(count) * size_t(std::max(1, objectN)), 0.0f);
            for (int o = 0; o < objectN; ++o) objectPtrs[size_t(o)] = objects.data() + size_t(o) * size_t(count);
            if (const int64_t live = std::clamp<int64_t>(heard - at, 0, count); live > 0) mix.mix(firstSample + at, int(live), bed.data(), objectPtrs.data());
            pcm.resize(size_t(count) * size_t(n));
            auto toPcm = [](float v) { return int32_t(std::lround(std::clamp(double(v), -1.0, 8388607.0 / 8388608.0) * 8388608.0)); };
            for (int64_t i = 0; i < count; ++i) {
                for (int c = 0; c < bedN; ++c) pcm[size_t(i) * size_t(n) + size_t(c)] = toPcm(bed[size_t(i) * size_t(bedN) + size_t(c)]);
                for (int o = 0; o < objectN; ++o) pcm[size_t(i) * size_t(n) + size_t(bedN + o)] = toPcm(objectPtrs[size_t(o)][i]);
            }
            if (settings.sadm && !mga.write(pcm.data(), size_t(count), sadmFrame(scene, k + 1, at, count, flow), &err)) return fail(err);
            if (settings.adm && !admFile.writePcm(pcm.data(), size_t(count), &err)) return fail(err);
            if (progress && k % 24 == 0 && !progress(0.1)) return fail("Stopped");
        }
        if (settings.sadm) {
            if (!mga.close(&err)) return fail(err.empty() ? "Cannot write the S-ADM sound" : err);
            own[mgaIndex].descriptor = descriptorXml([&](QXmlStreamWriter& x) { mgaDescriptor(x, mga); });
            mgaVt.ownFile = int(mgaIndex);
            mgaVt.ownDuration = mga.duration();
            addRun(mgaVt.runs, false, 0, frames);
            virtuals.push_back(std::move(mgaVt));
        }
        if (settings.adm) {
            if (!admFile.close(&err)) return fail(err.empty() ? "Cannot write the ADM sound" : err);
            own[admIndex].descriptor = descriptorXml([&](QXmlStreamWriter& x) { admDescriptor(x, admFile); });
            admVt.ownFile = int(admIndex);
            admVt.ownDuration = admFile.duration();
            addRun(admVt.runs, false, 0, total);
            virtuals.push_back(std::move(admVt));
        }
    }

    // Timed text: each caption track's IMSC 1.1 document (times from the composition's start), unless the earlier
    // package has the same document in the same language and kind.
    std::set<std::string> textTracksUsed;
    for (const TextPlan& plan : textPlans) {
        Virtual vt;
        vt.kind = textSequence(plan.kind);
        vt.editRate = editRate;
        std::vector<Caption> captions;
        for (Caption c : plan.track->captions) {
            c.start = std::max<FrameTime>(c.start - first, 0);
            c.end = std::min<FrameTime>(c.end - first, programme);
            if (c.end > c.start) captions.push_back(c);
        }
        // Pictures (IMSC 1.1 Image): each caption drawn on the master's frame, a PNG in the track file named by its id.
        std::vector<dcp::TimedTextResource> images;
        std::string xml;
        if (plan.image) {
            CaptionTrack drawn = *plan.track;
            drawn.captions = captions;
            const std::vector<CaptionPicture> pictures = captionPictures(drawn, W, H);
            std::vector<std::string> names;
            for (const CaptionPicture& pic : pictures) {
                dcp::TimedTextResource r;
                r.mime = "image/png";
                QByteArray png;
                QBuffer buf(&png);
                buf.open(QIODevice::WriteOnly);
                if (!pic.image.save(&buf, "PNG")) return fail("Cannot make a subtitle picture");
                r.data.assign(png.begin(), png.end());
                // Named by what it shows (a name-based UUID), so the same pictures make the same document again.
                const QByteArray hash = QCryptographicHash::hash(png, QCryptographicHash::Md5);
                std::copy(hash.begin(), hash.begin() + 16, r.id.begin());
                r.id[6] = uint8_t((r.id[6] & 0x0f) | 0x30);
                r.id[8] = uint8_t((r.id[8] & 0x3f) | 0x80);
                names.push_back("urn:uuid:" + dcp::uuidString(r.id));
                // (A picture shown again, the same words in the same place, is one resource.)
                if (std::none_of(images.begin(), images.end(), [&](const dcp::TimedTextResource& o) { return o.id == r.id; }))
                    images.push_back(std::move(r));
            }
            xml = imscImageDocument(pictures, names, s.fps, W, H, plan.track->language);
        } else {
            xml = captionsToTtml(captions, s.fps, plan.track->language, plan.track->style);
        }
        // The earlier version of the same kind and language: its virtual track carried on (a corrected one too), its
        // file played again when the document is the same.
        const ImfVirtualTrack* was = nullptr;
        for (const ImfVirtualTrack& t : old.tracks)
            if (!was && QString::fromStdString(t.kind) == vt.kind && t.language == plan.track->language && !textTracksUsed.count(t.id)) was = &t;
        if (was) {
            textTracksUsed.insert(was->id);
            const std::vector<ImfResource> all = was->length() == frames ? slice(*was, 0, frames) : std::vector<ImfResource>();
            // (one document played whole: one resource, or one per segment, each going on where the one before stopped)
            bool whole = !all.empty() && all[0].entry == 0;
            for (size_t i = 1; whole && i < all.size(); ++i)
                whole = all[i].trackFile == all[0].trackFile && all[i].entry == all[i - 1].entry + all[i - 1].duration;
            const dcp::ImfTrackReader* f = whole ? oldFiles.get(all[0].trackFile) : nullptr;
            std::string theirs;
            if (f && f->text(theirs) && theirs == xml) vt.old = was;
        }
        vt.trackId = trackIdFor(was);
        if (vt.old) {
            addRun(vt.runs, true, 0, frames);
        } else {
            const size_t fileIndex = ownFile("TEXT", vt.kind);
            dcp::ImfTimedTextWriter writer;
            if (!writer.open(QDir(folder).filePath(own[fileIndex].file).toStdString(), own[fileIndex].id, rate, &err) ||
                !writer.write(xml, frames, plan.track->language, &err, images) || !writer.close(&err))
                return fail(err);
            own[fileIndex].descriptor = descriptorXml([&](QXmlStreamWriter& x) { timedTextDescriptor(x, writer); });
            vt.ownFile = int(fileIndex);
            vt.ownDuration = frames;
            addRun(vt.runs, false, 0, frames);
        }
        virtuals.push_back(std::move(vt));
    }

    // Markers: event-based metadata (ST 2067-206), each of the programme's an event of a Simple Scheme document whose
    // timeline is the composition's. A supplemental plays the earlier package's events again where they are the same,
    // and carries only the stretches where they changed (an empty document where they were taken away).
    // In every application (Application #2E to the 2026 edition: its 2021 identification is made as before); as XML
    // or, when asked, JSON (a supplemental keeps the form of the earlier track, as ST 2067-206 9.2.2 holds a virtual
    // track's files to one).
    int eventCount = 0, newEventCount = 0, carriedEventTracks = 0, leftEventTracks = 0;
    const ImfVirtualTrack* wasMarkers = nullptr;
    const bool eventsHere = settings.application != 2 || edition >= 2026;
    if (eventsHere) {
        // (the earlier package's markers: a media events track whose files list Montage's markers scheme)
        for (const ImfVirtualTrack& t : old.tracks) {
            if (wasMarkers || t.kind != kEventsSequence || t.resources.empty()) continue;
            const dcp::ImfTrackReader* f = oldFiles.get(t.resources.front().trackFile);
            if (f && QString::fromStdString(f->eventSchemes()).split(' ', Qt::SkipEmptyParts).contains(QLatin1String(kImfMarkerScheme))) wasMarkers = &t;
        }
    }
    if (settings.events && eventsHere) {
        const std::vector<ImfEvent> events = imfEventsOfMarkers(s.markers, first, programme, frames);
        eventCount = int(events.size());
        const ImfVirtualTrack* was = wasMarkers;
        bool json = settings.eventsJson;
        if (was)
            if (const dcp::ImfTrackReader* f = oldFiles.get(was->resources.front().trackFile)) json = f->textMime() == "application/json";
        if (!events.empty() || was) {
            Virtual vt;
            vt.kind = QString::fromLatin1(kEventsSequence);
            vt.editRate = editRate;
            vt.trackId = trackIdFor(was);
            vt.events = true;
            // Where the events differ from the earlier track's: all of it, unless that is at this edit rate and read.
            std::vector<std::pair<int64_t, int64_t>> stretches{{0, frames}};
            std::vector<ImfEvent> before;
            if (was && was->length() > 0 &&
                std::all_of(was->resources.begin(), was->resources.end(),
                            [&](const ImfResource& r) { return r.rateNum == rate.num && r.rateDen == rate.den; }) &&
                playedEvents(*was, oldFiles, rate, before)) {
                stretches = imfChangedEventStretches(before, events, frames);
                if (was->length() < frames) {
                    // (past the earlier track's end: carried here, joined with the stretches it meets)
                    stretches.emplace_back(was->length(), frames);
                    std::sort(stretches.begin(), stretches.end());
                    std::vector<std::pair<int64_t, int64_t>> joined;
                    for (const auto& x : stretches) {
                        if (!joined.empty() && x.first <= joined.back().second) joined.back().second = std::max(joined.back().second, x.second);
                        else joined.push_back(x);
                    }
                    stretches = std::move(joined);
                }
                vt.old = was;
            }
            std::vector<ImfEvent> mine;
            for (const ImfEvent& e : events)
                for (const auto& [from, to] : stretches)
                    if (e.start >= from && e.start < to) mine.push_back(e);
            int64_t at = 0;
            for (const auto& [from, to] : stretches) {
                if (from > at) addRun(vt.runs, true, at, from - at);
                addRun(vt.runs, false, from, to - from);
                at = to;
            }
            if (at < frames) addRun(vt.runs, true, at, frames - at);
            if (!stretches.empty()) {
                // (the Data Track "a large value" long, ST 2067-206 8.5: a day of edit units, or the composition)
                const int64_t span = std::max<int64_t>(frames, 86400 * int64_t(rate.num) / int64_t(std::max<uint32_t>(1, rate.den)));
                const size_t fileIndex = ownFile("EVENTS", vt.kind);
                dcp::ImfTimedEventsWriter writer;
                if (!writer.open(QDir(folder).filePath(own[fileIndex].file).toStdString(), own[fileIndex].id, rate, &err) ||
                    !writer.write(imfEventsDocument(mine, rate.num, rate.den, json), span, json ? "application/json" : "text/xml",
                                  {kImfMarkerScheme, kImfSimpleScheme}, &err) ||
                    !writer.close(&err))
                    return fail(err);
                own[fileIndex].descriptor = descriptorXml([&](QXmlStreamWriter& x) { timedEventsDescriptor(x, writer); });
                vt.ownFile = int(fileIndex);
                vt.ownDuration = span;
                newEventCount = int(mine.size());
            }
            virtuals.push_back(std::move(vt));
        }
    }
    // Other makers' timed events tracks in the earlier package (any that is not Montage's markers): carried into a
    // supplemental as they are, each playing its track files again for as long as the composition lasts, with the
    // relationships its parameter set gave. One shorter than the new composition is left out (there is nothing to
    // play past its end), which the result says.
    if (supplemental) {
        std::map<std::string, std::vector<std::pair<QString, QString>>> relationships;
        {
            std::string of;
            QString to;
            for (const auto& [path, text] : packageXmlItems(QString::fromStdString(old.path))) {
                if (path.endsWith("ExtensionProperties/TimedEventsVirtualTrackParameterSet")) of.clear();
                else if (path.endsWith("ExtensionProperties/TimedEventsVirtualTrackParameterSet/TrackId")) of = packageBareId(text).toStdString();
                else if (path.endsWith("TimedEventsVirtualTrackParameterSet/TrackRelationship/RelatedTrackId")) to = text.trimmed();
                else if (path.endsWith("TimedEventsVirtualTrackParameterSet/TrackRelationship/RelationshipKind") && !of.empty() && !to.isEmpty())
                    relationships[of].push_back({to, text.trimmed()});
            }
        }
        for (const ImfVirtualTrack& t : old.tracks) {
            if (!isEventsSequence(t.kind) || &t == wasMarkers || t.resources.empty()) continue;
            const ImfResource& r0 = t.resources.front();
            const int64_t want = unitsAt(frames, rate.num, rate.den, r0.rateNum, r0.rateDen);
            if (t.length() < want || want <= 0) {
                ++leftEventTracks;
                continue;
            }
            Virtual vt;
            vt.kind = QString::fromStdString(t.kind);
            vt.editRate = QStringLiteral("%1 %2").arg(r0.rateNum).arg(r0.rateDen);
            vt.trackId = trackIdFor(&t);
            vt.old = &t;
            vt.events = true;
            if (const auto set = relationships.find(t.id); set != relationships.end()) vt.related = set->second;
            addRun(vt.runs, true, 0, want);
            virtuals.push_back(std::move(vt));
            ++carriedEventTracks;
        }
    }

    // The picture: the frames to code (all, or a supplemental's changed ones), several encoding at once.
    dcp::ImfColour colour;
    if (spec) {
        colour.primaries = spec->primaries;
        colour.transfer = spec->transfer;
        colour.codingEquations = spec->codingEquations;
        colour.hdr = spec->hdr;
        // (ProRes descriptors always give them: P3-D65's pictures are coded through Rec.709's matrix, RDD 45 Table 3)
        if (proresApp && colour.codingEquations.empty()) colour.codingEquations = "060e2b34040101010401010102020000";
    }
    if (spec && spec->hdr) {
        // A P3-D65 mastering display (as HDR grading monitors are), at the master's peak.
        const double p3[8] = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290};
        std::copy(std::begin(p3), std::end(p3), colour.display);
        const double peak = supplemental && old.masteringPeak > 0 ? old.masteringPeak
                            : settings.masteringPeak > 0          ? settings.masteringPeak
                                                                  : std::max(1000.0, s.hdrPeakNits);
        colour.maxLuminance = std::clamp(peak, 100.0, 10000.0);
        colour.minLuminance = 0.0001;
    }
    std::vector<int64_t> toCode;
    {
        Virtual vt;
        vt.kind = QStringLiteral("MainImageSequence");
        vt.editRate = editRate;
        vt.old = oldPicture;
        vt.trackId = trackIdFor(vt.old);
        for (int64_t k = 0; k < frames; ++k) {
            if (same[size_t(k)] >= 0) {
                addRun(vt.runs, true, same[size_t(k)], 1);
            } else {
                addRun(vt.runs, false, int64_t(toCode.size()), 1);
                toCode.push_back(k);
            }
        }
        virtuals.insert(virtuals.begin(), std::move(vt));
    }
    dcp::ImfPictureWriter picture;
    std::string amfFile;
    int targetsWritten = 0;
    if (aces && !toCode.empty()) {
        // Application #5: each frame rendered into ACES 2065-1 and written as an ACES image container, then the target
        // frames (those among the frames coded here) through the output transform, as 16-bit TIFF in the display's colour.
        const size_t fileIndex = ownFile("VIDEO", "MainImageSequence");
        const ImfColourSpec* shown = nullptr;
        for (const ImfColourSpec& c : kColours)
            if (findColorSpace(c.space) && findColorSpace(c.space)->id == displayId) shown = &c;
        const ColorSpace* display = shown ? findColorSpace(shown->space) : nullptr;
        if (!display) return fail("The output transform renders for " + displayId + ", which IMF target frames are not in");
        dcp::AcesPicture pic;
        pic.authoring = outputName;
        pic.mastering = true;
        // The display it was made for: Rec.709 at 100 nits (and 0.05), or HDR on a P3-D65 display at its peak.
        const double rec709[8] = {0.640, 0.330, 0.300, 0.600, 0.150, 0.060, 0.3127, 0.3290};
        const double p3[8] = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290};
        std::copy(display->hdr() ? std::begin(p3) : std::begin(rec709), display->hdr() ? std::end(p3) : std::end(rec709), pic.display);
        pic.maxLuminance = display->hdr() ? displayPeak : 100;
        pic.minLuminance = display->hdr() ? 0.0001 : 0.05;
        dcp::ImfAcesWriter writer;
        const int g = std::gcd(W, H);
        if (!writer.open(QDir(folder).filePath(own[fileIndex].file).toStdString(), own[fileIndex].id, rate, W, H, false, pic, uint32_t(W / g),
                         uint32_t(H / g), &err))
            return fail(err);
        std::vector<dcp::AcesTargetFrame> stills;
        const int64_t count = int64_t(toCode.size());
        std::vector<uint8_t> exr;
        for (int64_t j = 0; j < count; ++j) {
            const int64_t k = toCode[size_t(j)];
            const std::vector<float> rgba = acesAt(k);
            if (!writeAcesContainer(W, H, rgba.data(), false, exr, &err) || !writer.write(exr.data(), exr.size(), &err)) return fail(err);
            if (std::binary_search(targets.begin(), targets.end(), k)) {
                Image img(W, H, Image::Uninitialized{});
                std::copy(rgba.begin(), rgba.end(), img.px.begin());
                outputTransform(img, *acesSpace, *display, displayPeak, outputKind, true);
                std::vector<uint16_t> rgb(size_t(W) * size_t(H) * 3);
                for (size_t i = 0, n = size_t(W) * size_t(H); i < n; ++i)
                    for (int c = 0; c < 3; ++c) rgb[i * 3 + size_t(c)] = uint16_t(std::lround(std::clamp(double(img.px[i * 4 + size_t(c)]), 0.0, 1.0) * 65535.0));
                dcp::AcesTargetFrame t;
                if (!encodeTiff16(rgb, W, H, t.data, &err)) return fail(err);
                t.index = j;
                t.transfer = shown->transfer;
                t.primaries = shown->primaries;
                stills.push_back(std::move(t));
            }
            if (progress && !progress(0.1 + 0.85 * double(j + 1) / double(count))) return fail("Stopped");
        }
        targetsWritten = int(stills.size());
        if (!writer.writeTargetFrames(std::move(stills), &err) || !writer.close(&err)) return fail(err);
        own[fileIndex].descriptor = descriptorXml([&](QXmlStreamWriter& x) { acesDescriptor(x, writer, count); });
        virtuals.front().ownFile = int(fileIndex);
        virtuals.front().ownDuration = count;
        if (targetsWritten) {
            // The ACES Metadata File beside them: the pictures already in ACES 2065-1, and the output transform they are for
            // when it is one of ACES's own (Montage's filmic one is named in the composition only).
            AmfDocument amf;
            amf.description = title.toStdString() + " (IMF Application #5, " + (settings.graded ? "graded" : "ungraded") + ")";
            amf.clipName = title.toStdString();
            amf.clipFile = own[fileIndex].file.toStdString();
            if (outputKind == OutputTransformKind::Aces2) {
                amf.hasOutput = true;
                amf.outputTransformId = outputName;
            }
            const std::string xml = writeAmf(amf);
            amfFile = QStringLiteral("AMF_%1.amf").arg(QString::fromStdString(dcp::uuidString(own[fileIndex].id))).toStdString();
            QFile f(QDir(folder).filePath(QString::fromStdString(amfFile)));
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(xml.data(), qint64(xml.size())) != qint64(xml.size()))
                return fail("Cannot write the ACES Metadata File");
        }
    } else if (proresApp && !toCode.empty()) {
        // Application ProRes: each frame coded as it is rendered (the encoder's slices on every core).
        const size_t fileIndex = ownFile("VIDEO", "MainImageSequence");
        dcp::ProResFormat pf;
        pf.width = W;
        pf.height = H;
        pf.profile = proresProfile;
        pf.rgb = prores::fourFourFour(proresProfile) && !ycbcr444;
        pf.bits = bits;
        pf.fields = fields;
        pf.fullRange = fullRange;
        pf.colour = colour;
        const int g = std::gcd(W, H);
        pf.aspectNum = uint32_t(W / g);
        pf.aspectDen = uint32_t(H / g);
        dcp::ImfProResWriter writer;
        prores::Encoder encoder;
        prores::Coding coding;
        coding.fields = fields;
        coding.fullRange = fullRange;
        coding.bits = bits;
        coding.fps = fps;
        if (!encoder.open(W, H, proresProfile, colourId, coding, &err) ||
            !writer.open(QDir(folder).filePath(own[fileIndex].file).toStdString(), own[fileIndex].id, rate, pf, &err))
            return fail(err);
        const int64_t count = int64_t(toCode.size());
        std::vector<uint8_t> frame;
        for (int64_t j = 0; j < count; ++j) {
            std::vector<uint16_t> rgb = pictureAt(toCode[size_t(j)]);
            for (uint16_t& v : rgb) v = widened(v, bits);
            std::vector<uint16_t> rgb2;
            if (fieldsApart) {
                rgb2 = pictureAt(toCode[size_t(j)], true);
                for (uint16_t& v : rgb2) v = widened(v, bits);
            }
            if (!(fieldsApart ? encoder.encodeFields(rgb.data(), nullptr, rgb2.data(), nullptr, frame, &err) : encoder.encode(rgb.data(), frame, &err)) ||
                !writer.write(frame.data(), frame.size(), &err))
                return fail(err);
            if (progress && !progress(0.1 + 0.85 * double(j + 1) / double(count))) return fail("Stopped");
        }
        if (!writer.close(&err)) return fail(err);
        own[fileIndex].descriptor = descriptorXml([&](QXmlStreamWriter& x) { proresDescriptor(x, writer, count); });
        virtuals.front().ownFile = int(fileIndex);
        virtuals.front().ownDuration = count;
    } else if (!aces && !toCode.empty()) {
        const size_t fileIndex = ownFile("VIDEO", "MainImageSequence");
        const int threads = encoders;
        const int g = std::gcd(W, H);
        if (!picture.open(QDir(folder).filePath(own[fileIndex].file).toStdString(), own[fileIndex].id, rate, bits, colour, uint32_t(W / g),
                          uint32_t(H / g), &err))
            return fail(err);
        const int64_t count = int64_t(toCode.size());
        // Coded already, by a render farm's segments: each frame's codestream read and wrapped as it is.
        const bool coded = !settings.codestreams.empty();
        ImfEncoderPool pool(W, H, bits, rsiz, maxBytes, coded ? 0 : threads);
        int64_t written = 0;
        std::vector<uint8_t> cs;
        auto readCoded = [&](int64_t k) {
            QFile f(QString::fromStdString(codestreamFile(settings.codestreams, k)));
            if (!f.open(QIODevice::ReadOnly)) return false;
            const QByteArray b = f.readAll();
            cs.assign(b.begin(), b.end());
            return !cs.empty();
        };
        auto writeReady = [&](bool wait) {
            while (written < count && (coded ? readCoded(toCode[size_t(written)]) : pool.take(written, cs, wait))) {
                if (written == 0) {
                    dcp::J2kHeader h;
                    if (!dcp::parseJ2kHeader(cs.data(), cs.size(), h) || h.rsiz != rsiz) {
                        err = rsiz == kHtj2kRsiz ? "OpenJPH could not code the picture as HTJ2K"
                                                 : "OpenJPEG could not code the picture in the JPEG 2000 IMF profile";
                        return false;
                    }
                }
                if (!picture.write(cs.data(), cs.size(), &err)) return false;
                ++written;
                wait = false;
                if (coded && progress && written % 16 == 0 && !progress(0.1 + 0.85 * double(written) / double(count))) {
                    err = "Stopped";
                    return false;
                }
            }
            return pool.error().empty();
        };
        const size_t inHand = size_t(threads) * 2;
        auto step = [&] { return 0.1 + 0.85 * double(written) / double(count); };
        if (coded) {
            if (!writeReady(false)) return fail(err.empty() ? "The codestream of frame " + std::to_string(written) + " is missing from " + settings.codestreams : err);
            if (written < count) return fail("The codestream of frame " + std::to_string(toCode[size_t(written)]) + " is missing from " + settings.codestreams);
        }
        for (int64_t j = coded ? count : 0; j < count; ++j) {
            std::vector<uint16_t> rgb = pictureAt(toCode[size_t(j)]);
            while (pool.pending() >= inHand && written < j)
                if (!writeReady(true)) return fail(err.empty() ? pool.error() : err);
            pool.push(j, std::move(rgb));
            if (!writeReady(false)) return fail(err.empty() ? pool.error() : err);
            if (progress && !progress(step())) return fail("Stopped");
        }
        while (written < count) {
            if (!writeReady(true)) return fail(err.empty() ? pool.error() : err);
            if (progress && !progress(step())) return fail("Stopped");
        }
        pool.finish();
        if (!picture.close(&err)) return fail(err);
        own[fileIndex].descriptor = descriptorXml([&](QXmlStreamWriter& x) { pictureDescriptor(x, picture, count); });
        virtuals.front().ownFile = int(fileIndex);
        virtuals.front().ownDuration = count;
    }

    // Hashes, then the composition, packing list and asset map.
    qint64 toHash = 1;
    for (const Own& f : own) toHash += QFileInfo(QDir(folder).filePath(f.file)).size();
    qint64 hashed = 0;
    bool stopped = false;
    auto hashing = [&](qint64 n) {
        hashed += n;
        stopped = progress && !progress(0.95 + 0.05 * double(hashed) / double(toHash));
        return !stopped;
    };
    for (Own& f : own) {
        f.hash = packageFileHash(QDir(folder).filePath(f.file), &f.size, hashing);
        if (f.hash.isEmpty()) return fail(stopped ? "Stopped" : "Cannot read the track files back");
    }
    // (the ACES Metadata File, an asset of the package the composition does not play)
    const dcp::Uuid amfId = dcp::newUuid();
    qint64 amfSize = 0;
    const QString amfHash = amfFile.empty() ? QString() : packageFileHash(QDir(folder).filePath(QString::fromStdString(amfFile)), &amfSize);
    if (!amfFile.empty() && amfHash.isEmpty()) return fail("Cannot read the ACES Metadata File back");
    const QString issued = packageTimestamp();
    const QString issuer = QString::fromStdString(settings.issuer.empty() ? "Montage" : settings.issuer);
    const QString lang = QString::fromStdString(sounds.front().language);
    const dcp::Uuid cplId = dcp::newUuid(), pklId = dcp::newUuid(), amId = dcp::newUuid(), versionId = dcp::newUuid(), segmentId = dcp::newUuid();
    const QString cplFile = QStringLiteral("CPL_%1.xml").arg(QString::fromStdString(dcp::uuidString(cplId)));
    const QString pklFile = QStringLiteral("PKL_%1.xml").arg(QString::fromStdString(dcp::uuidString(pklId)));
    // Every resource of each virtual track, and the descriptors they name (the earlier composition's copied as they are).
    struct Res {
        QString trackFile, encoding, hash, editRate;
        int64_t intrinsic = 0, entry = 0, duration = 0;
    };
    std::vector<std::vector<Res>> resources;
    std::vector<std::pair<QString, QString>> descriptors;  // id, RegXML
    std::set<QString> listed;
    for (const Own& f : own) {
        descriptors.push_back({urn(f.descriptorId), f.descriptor});
        listed.insert(urn(f.descriptorId));
    }
    for (const Virtual& vt : virtuals) {
        std::vector<Res> list;
        for (const Run& r : vt.runs) {
            if (!r.old) {
                const Own& f = own[size_t(vt.ownFile)];
                list.push_back({urn(f.id), urn(f.descriptorId), f.hash, vt.editRate, vt.ownDuration, r.at, r.length});
                continue;
            }
            for (const ImfResource& x : slice(*vt.old, r.at, r.length)) {
                const QString enc = QStringLiteral("urn:uuid:") + QString::fromStdString(x.encoding);
                if (!listed.count(enc)) {
                    const auto d = old.descriptors.find(x.encoding);
                    if (d == old.descriptors.end()) return fail("The earlier composition has no essence descriptor " + x.encoding);
                    descriptors.push_back({enc, QString::fromStdString(d->second)});
                    listed.insert(enc);
                }
                list.push_back({QStringLiteral("urn:uuid:") + QString::fromStdString(x.trackFile), enc, QString::fromStdString(x.hash),
                                QStringLiteral("%1 %2").arg(x.rateNum).arg(x.rateDen), x.intrinsic, x.entry, x.duration});
            }
        }
        resources.push_back(std::move(list));
    }
    // Each virtual track's sequence in each segment: its resources cut where the segments start (every track's edit
    // units fall on the segments' starts: the sound's are whole samples there).
    std::vector<std::vector<std::vector<Res>>> sequencesIn(virtuals.size(), std::vector<std::vector<Res>>(segStarts.size()));
    for (size_t i = 0; i < virtuals.size(); ++i) {
        size_t seg = 0;
        long double at = 0;  // where the next resource plays, in composition frames
        for (Res r : resources[i]) {
            const QStringList er = r.editRate.split(' ', Qt::SkipEmptyParts);
            const long double num = er.value(0).toDouble(), den = er.value(1).toDouble();
            if (!(num > 0 && den > 0)) return fail("A resource has no edit rate");
            const long double framesPerUnit = den * (long double)rate.num / (num * (long double)rate.den);
            while (r.duration > 0) {
                if (seg + 1 >= segStarts.size()) {
                    sequencesIn[i][seg].push_back(r);
                    at += (long double)r.duration * framesPerUnit;
                    break;
                }
                const long double units = ((long double)segStarts[seg + 1] - at) / framesPerUnit;  // before the next segment
                if (units >= (long double)r.duration - 1e-6) {
                    sequencesIn[i][seg].push_back(r);
                    at += (long double)r.duration * framesPerUnit;
                    break;
                }
                const int64_t n = std::max<int64_t>(0, std::llround(double(units)));
                if (std::fabs(double(units - (long double)n)) > 1e-6)
                    return fail("Segment " + std::to_string(seg + 2) + " starts inside an edit unit of the " + virtuals[i].kind.toStdString());
                if (n > 0) {
                    Res a = r;
                    a.duration = n;
                    sequencesIn[i][seg].push_back(a);
                    r.entry += n;
                    r.duration -= n;
                    at += (long double)n * framesPerUnit;
                }
                ++seg;
            }
        }
        for (size_t k = 0; k < segStarts.size(); ++k)
            if (sequencesIn[i][k].empty()) return fail("The " + virtuals[i].kind.toStdString() + " plays nothing in segment " + std::to_string(k + 1));
    }
    // (the descriptors' places, by a mark no copied descriptor can hold)
    const QString marker = QString::fromStdString(dcp::uuidString(dcp::newUuid()));
    auto writeXml = [&](const QString& file, const std::function<void(QXmlStreamWriter&)>& body) {
        QByteArray bytes;
        QXmlStreamWriter x(&bytes);
        x.setAutoFormatting(true);
        x.setAutoFormattingIndent(2);
        x.writeStartDocument(QStringLiteral("1.0"), true);
        body(x);
        x.writeEndDocument();
        if (x.hasError()) return false;
        // The descriptors, written in place of their markers.
        for (size_t i = 0; i < descriptors.size(); ++i)
            bytes.replace(QStringLiteral("<!--montage-descriptor-%1-%2-->").arg(marker).arg(i).toUtf8(), descriptors[i].second.toUtf8());
        QFile f(QDir(folder).filePath(file));
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes) == bytes.size() && f.flush();
    };
    auto text = [&](QXmlStreamWriter& x, const QString& el, const QString& value) {
        x.writeStartElement(el);
        x.writeAttribute("language", lang);
        x.writeCharacters(value);
        x.writeEndElement();
    };
    const int64_t runSeconds = int64_t(std::llround(double(frames) / fps));
    const QString running = QStringLiteral("%1:%2:%3")
                                .arg(runSeconds / 3600, 2, 10, QLatin1Char('0'))
                                .arg(runSeconds / 60 % 60, 2, 10, QLatin1Char('0'))
                                .arg(runSeconds % 60, 2, 10, QLatin1Char('0'));
    const bool eventsTracks = std::any_of(virtuals.begin(), virtuals.end(), [](const Virtual& v) { return v.events; });
    const bool cplOk = writeXml(cplFile, [&](QXmlStreamWriter& x) {
        x.writeStartElement("CompositionPlaylist");
        x.writeDefaultNamespace("http://www.smpte-ra.org/schemas/2067-3/2016");
        // (Application #5 was published against ST 2067-2:2016's core constraints, so it keeps their namespace.)
        x.writeNamespace(aces ? "http://www.smpte-ra.org/schemas/2067-2/2016" : "http://www.smpte-ra.org/ns/2067-2/2020", "cc");
        x.writeNamespace("http://www.w3.org/2001/XMLSchema-instance", "xsi");
        if (settings.immersive) x.writeNamespace(QString::fromLatin1(kIabNs), "iab");
        if (settings.sadm) x.writeNamespace(QString::fromLatin1(kSadmNs), "imfsadm");
        if (settings.adm) x.writeNamespace(QString::fromLatin1(kAdmNs), "imfadm");
        if (eventsTracks) {
            x.writeNamespace(QString::fromLatin1(kEventsSequenceNs), "imfses");
            x.writeNamespace(QString::fromLatin1(kEventsCplNs), "imfebm");
        }
        x.writeTextElement("Id", urn(cplId));
        text(x, "Annotation", title);
        x.writeTextElement("IssueDate", issued);
        text(x, "Issuer", issuer);
        text(x, "Creator", "Montage");
        text(x, "ContentOriginator", issuer);
        text(x, "ContentTitle", title);
        // (Application DPP: RDD 59-1 9.1 asks for it, in the DPP's scope for its own kinds)
        x.writeStartElement("ContentKind");
        x.writeAttribute("scope", dpp && dppKind(settings.kind) ? kDppKindScope : kKindScope);
        x.writeCharacters(QString::fromStdString(settings.kind));
        x.writeEndElement();
        x.writeStartElement("ContentVersionList");
        x.writeStartElement("ContentVersion");
        x.writeTextElement("Id", urn(versionId));
        text(x, "LabelText", title + " " + issued.left(10));
        x.writeEndElement();
        x.writeEndElement();
        x.writeStartElement("EssenceDescriptorList");
        for (size_t i = 0; i < descriptors.size(); ++i) {
            x.writeStartElement("EssenceDescriptor");
            x.writeTextElement("Id", descriptors[i].first);
            x.writeComment(QStringLiteral("montage-descriptor-%1-%2").arg(marker).arg(i));
            x.writeEndElement();
        }
        x.writeEndElement();
        x.writeTextElement("EditRate", editRate);
        x.writeTextElement("TotalRunningTime", running);
        x.writeStartElement("ExtensionProperties");
        // (Application #2E: ST 2067-21:2026's identification, or the 2021 one, which the 2023 edition's HTJ2K pictures
        // kept)
        x.writeTextElement("cc:ApplicationIdentification", aces             ? kApp5
                                                           : dpp            ? kAppDpp
                                                           : proresApp      ? kAppProRes
                                                           : edition >= 2026 ? kApp2E2026
                                                                            : kApp2E2021);
        // Each ADM virtual track's parameters: Operational Mode A (every track file holds the whole programme).
        for (const Virtual& v : virtuals) {
            const bool sadm = v.kind == "MGASADMSignalSequence";
            if (!sadm && v.kind != "ADMAudioSequence") continue;
            const QString ns = QString::fromLatin1(sadm ? kSadmNs : kAdmNs);
            x.writeStartElement(ns, sadm ? "MGASADMVirtualTrackParameterSet" : "ADMAudioVirtualTrackParameterSet");
            x.writeTextElement(ns, "Id", urn(dcp::newUuid()));
            x.writeTextElement(ns, "TrackId", v.trackId);
            x.writeTextElement(ns, sadm ? "MGASADMOperationalMode" : "ADMOperationalMode", ns + "#Operational-Mode-A");
            x.writeEndElement();
        }
        // Each timed events virtual track's parameters (ST 2067-206 9.2.3). The markers': the picture, which its
        // events mark. A carried track's: what the earlier composition gave it, where those tracks are still played.
        for (const Virtual& v : virtuals) {
            if (!v.events) continue;
            std::vector<std::pair<QString, QString>> related;
            for (const auto& [to, how] : v.related)
                if (to != v.trackId && std::any_of(virtuals.begin(), virtuals.end(), [&](const Virtual& o) { return o.trackId == to; }))
                    related.push_back({to, how});
            const bool media = v.kind == kEventsSequence;
            if (related.empty() && media) related.push_back({virtuals.front().trackId, QString::fromLatin1(kMarksRelationship)});
            if (related.empty()) continue;  // (a generic events track need relate to none)
            const QString ns = QString::fromLatin1(kEventsCplNs);
            x.writeStartElement(ns, "TimedEventsVirtualTrackParameterSet");
            x.writeTextElement(ns, "Id", urn(dcp::newUuid()));
            x.writeTextElement(ns, "TrackId", v.trackId);
            for (const auto& [to, how] : related) {
                x.writeStartElement(ns, "TrackRelationship");
                x.writeTextElement(ns, "RelatedTrackId", to);
                x.writeTextElement(ns, "RelationshipKind", how);
                x.writeEndElement();
            }
            x.writeEndElement();
        }
        x.writeEndElement();
        x.writeStartElement("SegmentList");
        for (size_t seg = 0; seg < segStarts.size(); ++seg) {
            x.writeStartElement("Segment");
            x.writeTextElement("Id", urn(seg == 0 ? segmentId : dcp::newUuid()));
            if (!segNames[seg].empty()) text(x, "Annotation", QString::fromStdString(segNames[seg]));
            x.writeStartElement("SequenceList");
            for (size_t i = 0; i < virtuals.size(); ++i) {
                // (an IABSequence is ST 2067-201's own)
                if (virtuals[i].kind == "IABSequence") x.writeStartElement(QString::fromLatin1(kIabNs), virtuals[i].kind);
                else if (virtuals[i].kind == "MGASADMSignalSequence") x.writeStartElement(QString::fromLatin1(kSadmNs), virtuals[i].kind);
                else if (virtuals[i].kind == "ADMAudioSequence") x.writeStartElement(QString::fromLatin1(kAdmNs), virtuals[i].kind);
                else if (virtuals[i].events) x.writeStartElement(QString::fromLatin1(kEventsSequenceNs), virtuals[i].kind);
                else x.writeStartElement("cc:" + virtuals[i].kind);
                x.writeTextElement("Id", urn(dcp::newUuid()));
                x.writeTextElement("TrackId", virtuals[i].trackId);
                x.writeStartElement("ResourceList");
                for (const Res& r : sequencesIn[i][seg]) {
                    x.writeStartElement("Resource");
                    x.writeAttribute("xsi:type", "TrackFileResourceType");
                    x.writeTextElement("Id", urn(dcp::newUuid()));
                    x.writeTextElement("EditRate", r.editRate);
                    x.writeTextElement("IntrinsicDuration", QString::number(r.intrinsic));
                    x.writeTextElement("EntryPoint", QString::number(r.entry));
                    x.writeTextElement("SourceDuration", QString::number(r.duration));
                    x.writeTextElement("SourceEncoding", r.encoding);
                    x.writeTextElement("TrackFileId", r.trackFile);
                    if (!r.hash.isEmpty()) {
                        x.writeTextElement("Hash", r.hash);
                        x.writeEmptyElement("HashAlgorithm");
                        x.writeAttribute("Algorithm", "http://www.w3.org/2000/09/xmldsig#sha1");
                    }
                    x.writeEndElement();
                }
                x.writeEndElement();  // ResourceList
                x.writeEndElement();
            }
            x.writeEndElement();  // SequenceList
            x.writeEndElement();  // Segment
        }
        x.writeEndElement();  // SegmentList
        x.writeEndElement();
    });
    if (!cplOk) return fail("Cannot write the composition playlist");
    qint64 cplSize = 0;
    const QString cplHash = packageFileHash(QDir(folder).filePath(cplFile), &cplSize);
    const bool pklOk = writeXml(pklFile, [&](QXmlStreamWriter& x) {
        x.writeStartElement("PackingList");
        x.writeDefaultNamespace("http://www.smpte-ra.org/schemas/2067-2/2016/PKL");
        x.writeTextElement("Id", urn(pklId));
        text(x, "AnnotationText", title);
        x.writeTextElement("IssueDate", issued);
        text(x, "Issuer", issuer);
        text(x, "Creator", "Montage");
        x.writeStartElement("AssetList");
        auto asset = [&](const dcp::Uuid& id, const QString& hash, qint64 size, const QString& type, const QString& file) {
            x.writeStartElement("Asset");
            x.writeTextElement("Id", urn(id));
            text(x, "AnnotationText", file);
            x.writeTextElement("Hash", hash);
            x.writeTextElement("Size", QString::number(size));
            x.writeTextElement("Type", type);
            text(x, "OriginalFileName", file);
            x.writeEmptyElement("HashAlgorithm");
            x.writeAttribute("Algorithm", "http://www.w3.org/2000/09/xmldsig#sha1");
            x.writeEndElement();
        };
        asset(cplId, cplHash, cplSize, "text/xml", cplFile);
        for (const Own& f : own) asset(f.id, f.hash, f.size, "application/mxf", f.file);
        if (!amfFile.empty()) asset(amfId, amfHash, amfSize, "text/xml", QString::fromStdString(amfFile));
        x.writeEndElement();
        x.writeEndElement();
    });
    if (!pklOk) return fail("Cannot write the packing list");
    const qint64 pklSize = QFileInfo(QDir(folder).filePath(pklFile)).size();
    const bool amOk = writeXml("ASSETMAP.xml", [&](QXmlStreamWriter& x) {
        x.writeStartElement("AssetMap");
        x.writeDefaultNamespace("http://www.smpte-ra.org/schemas/429-9/2007/AM");
        x.writeTextElement("Id", urn(amId));
        text(x, "AnnotationText", title);
        text(x, "Creator", "Montage");
        x.writeTextElement("VolumeCount", "1");
        x.writeTextElement("IssueDate", issued);
        text(x, "Issuer", issuer);
        x.writeStartElement("AssetList");
        auto asset = [&](const dcp::Uuid& id, bool pkl, const QString& file, qint64 size) {
            x.writeStartElement("Asset");
            x.writeTextElement("Id", urn(id));
            if (pkl) x.writeTextElement("PackingList", "true");
            x.writeStartElement("ChunkList");
            x.writeStartElement("Chunk");
            x.writeTextElement("Path", file);
            x.writeTextElement("VolumeIndex", "1");
            x.writeTextElement("Offset", "0");
            x.writeTextElement("Length", QString::number(size));
            x.writeEndElement();
            x.writeEndElement();
            x.writeEndElement();
        };
        asset(pklId, true, pklFile, pklSize);
        asset(cplId, false, cplFile, cplSize);
        for (const Own& f : own) asset(f.id, false, f.file, f.size);
        if (!amfFile.empty()) asset(amfId, false, QString::fromStdString(amfFile), amfSize);
        x.writeEndElement();
        x.writeEndElement();
    });
    if (!amOk) return fail("Cannot write the asset map");
    finished = true;
    if (result) {
        result->folder = folder.toStdString();
        result->cpl = QDir(folder).filePath(cplFile).toStdString();
        result->frames = frames;
        result->rateNum = rate.num;
        result->rateDen = rate.den;
        result->width = W;
        result->height = H;
        result->bits = bits;
        result->channels = channels;
        result->rsiz = rsiz;
        result->colour = colourId;
        result->sounds = int(sounds.size());
        result->texts = int(textPlans.size());
        result->supplemental = supplemental;
        result->codedFrames = int64_t(toCode.size());
        result->newSamples = newSamples;
        result->trackFiles.clear();
        for (const Own& f : own) result->trackFiles.push_back(QDir(folder).filePath(f.file).toStdString());
        result->application = settings.application;
        result->edition = edition;
        result->events = eventCount;
        result->newEvents = newEventCount;
        result->carriedEventTracks = carriedEventTracks;
        result->leftEventTracks = leftEventTracks;
        result->segmentStarts = segStarts;
        result->replacedSegment = replacing ? settings.replaceSegment : 0;
        result->prores = proresApp ? prores::profileName(proresProfile) : std::string();
        result->fields = fields == 1 ? "tff" : fields == 2 ? "bff" : "";
        result->ycbcr444 = ycbcr444;
        result->fullRange = fullRange;
        result->outputTransform = outputName;
        result->targetFrames = targetsWritten;
        result->amf = amfFile.empty() ? std::string() : QDir(folder).filePath(QString::fromStdString(amfFile)).toStdString();
        result->immersive = settings.immersive;
        result->sadm = settings.sadm;
        result->adm = settings.adm;
        result->admBedChannels = admBed;
        result->admObjects = admObjects;
        result->iabBedChannels = iabBed;
        result->iabObjects = iabObjects;
    }
    return true;
}

// ---- Checking -----------------------------------------------------------------------------------------------------

namespace {

struct ImfTrack {
    bool ok = false;
    std::string codec;
    int sampleRate = 0, channels = 0, bits = 0;
    int64_t packets = 0, bytes = 0;
    std::vector<uint8_t> firstPacket;
};

ImfTrack probeImfTrack(const std::string& path, const std::function<bool(qint64)>& read) {
    ImfTrack t;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return t;
    if (avformat_find_stream_info(fmt, nullptr) >= 0 && fmt->nb_streams > 0) {
        const AVCodecParameters* cp = fmt->streams[0]->codecpar;
        t.codec = avcodec_get_name(cp->codec_id);
        t.sampleRate = cp->sample_rate;
        t.channels = cp->ch_layout.nb_channels;
        t.bits = cp->bits_per_coded_sample;
        AVPacket* pkt = av_packet_alloc();
        qint64 since = 0;
        bool going = true;
        while (going && av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index == 0) {
                if (t.packets == 0) t.firstPacket.assign(pkt->data, pkt->data + pkt->size);
                ++t.packets;
                t.bytes += pkt->size;
            }
            since += pkt->size;
            if (read && since >= (1 << 20)) going = read(since), since = 0;
            av_packet_unref(pkt);
        }
        if (read && going && since) read(since);
        av_packet_free(&pkt);
        t.ok = true;
    }
    avformat_close_input(&fmt);
    return t;
}

}  // namespace

namespace {

// What RDD 45 asks of an Application ProRes picture track file, as read: its profile, descriptor, size and rate
// (Table 1: sampling, components, frame structure, quantization, colour and depth together), RDD 44's five-byte lengths
// and body partitions of no more than 10.01 seconds, all but the last as long, separate fields as Table 6 has them, no
// alpha (5.2.1), and every frame's header as the descriptor and Table 3 have it. Application DPP (RDD 59-1:2022) narrows
// that: 422 HQ, 4444 or 4444 XQ (Table 3) at 1920 x 1080 or 3840 x 2160, progressive, at up to 60 fps, 4:2:2 at 10 bits
// and 4:4:4 R'G'B' at 12, not in Rec.709 (Table 1), not P3-D65, HLG in narrow range only (5.2.2).
std::vector<std::string> checkProResTrack(const dcp::ImfTrackReader& r, const ImfComposition& comp, const std::function<bool(int64_t bytes)>& read,
                                          bool& stopped) {
    std::vector<std::string> out;
    const bool dpp = comp.application == 59;
    const int profile = r.proresProfile();
    if (profile == 0) return {"its picture coding label is not a ProRes profile"};
    if (profile == 1) out.push_back("it is ProRes 422 Proxy, which Application ProRes does not take");
    if (dpp && profile != 4 && profile != 5 && profile != 6)
        out.push_back("it is " + prores::profileTitle(profile) + "; Application DPP takes 422 HQ, 4444 and 4444 XQ (RDD 59-1 Table 3)");
    if (!comp.prores.empty() && prores::profileName(profile) != comp.prores)
        out.push_back("it is " + prores::profileTitle(profile) + " and the composition's first picture " + prores::profileTitle(prores::profileOf(comp.prores)) +
                      " (a main image virtual track keeps one profile)");
    const bool full = prores::fourFourFour(profile), rgb = r.rgba();
    const int W = r.width(), H = r.height();
    const int layout = r.frameLayout();
    const bool interlaced = layout == 1;
    if (layout != 0 && layout != 1)
        out.push_back("its frame layout (" + std::to_string(layout) + ") is neither full frames nor separate fields (segmented frames are not taken)");
    if (!full && rgb) out.push_back("4:2:2 ProRes is Y'CbCr, described by a CDCI descriptor, not RGBA");
    if (full && !rgb && (W > 1920 || H > 1080)) out.push_back("4:4:4 Y'CbCr is only up to 1920 x 1080");
    if (full && !rgb && dpp) out.push_back("Application DPP's 4:4:4 is R'G'B' (RDD 59-1 Table 1), described by an RGBA descriptor");
    if (!full && (W > 3840 || H > 2160)) out.push_back("4:2:2 pictures are at most 3840 x 2160");
    if (W > 4096 || H > 3112 || W <= 0 || H <= 0) out.push_back("pictures are 1 to 4096 x 1 to 3112");
    if (dpp && !((W == 1920 && H == 1080) || (W == 3840 && H == 2160))) out.push_back("Application DPP pictures are 1920 x 1080 or 3840 x 2160");
    if (full && rgb && r.horizontalSubsampling() > 1) out.push_back("an RGBA descriptor does not subsample");
    if (!rgb && r.horizontalSubsampling() != (full ? 1 : 2))
        out.push_back("its horizontal subsampling (" + std::to_string(r.horizontalSubsampling()) + ") is not the profile's (RDD 44 Table 7)");
    const dcp::EditRate e = r.rate();
    const uint64_t g = std::gcd(uint64_t(e.num), uint64_t(e.den));
    const uint64_t num = g ? e.num / g : 0, den = g ? e.den / g : 0;
    static const std::pair<uint64_t, uint64_t> rates[] = {{24, 1}, {24000, 1001}, {25, 1}, {30, 1}, {30000, 1001}, {50, 1}, {60, 1}, {60000, 1001}};
    const bool rateOk = std::any_of(std::begin(rates), std::end(rates), [&](auto x) { return x.first == num && x.second == den; }) ||
                        (full && rgb && !dpp && num == 120 && den == 1);
    if (!rateOk) out.push_back("its edit rate " + std::to_string(e.num) + "/" + std::to_string(e.den) + " is not one " +
                               (dpp ? "Application DPP" : "Application ProRes") + " takes");
    prores::ColourCodes want;
    const bool known = prores::colourCodes(comp.colour, want);
    if (!known) out.push_back("its colour is not one of RDD 45's");
    if (comp.colour == "p3d65-pq" && !(full && rgb)) out.push_back("P3-D65 PQ (COLOR.6) is 4:4:4 R'G'B' only");
    if (comp.colour == "p3d65-pq" && dpp) out.push_back("Application DPP has no P3-D65 PQ (COLOR.6)");
    if (full && !rgb && comp.colour != "rec709") out.push_back("4:4:4 Y'CbCr is Rec.709 (COLOR.1 to COLOR.3) only");
    if (full && !rgb && double(num) > 61.0 * double(den)) out.push_back("4:4:4 Y'CbCr runs at up to 60 fps");
    // Interlaced (Table 1's second column): 4:2:2 Y'CbCr to 1920 x 1080, monoscopic, at 25, 29.97 or 30, Rec.709;
    // separate fields (the stored height a field's: each frame's header, which gives the frame's, is held to twice it
    // below), DisplayF2Offset as the frames' interlace_mode (RDD 44 Table 6).
    if (interlaced) {
        if (dpp) out.push_back("Application DPP pictures are progressive (RDD 59-1 Table 1)");
        if (full) out.push_back("interlaced pictures are 4:2:2");
        if (W > 1920 || H > 1080) out.push_back("interlaced pictures are at most 1920 x 1080");
        if (!((num == 25 && den == 1) || (num == 30 && den == 1) || (num == 30000 && den == 1001)))
            out.push_back("interlaced pictures run at 25, 29.97 or 30 fps");
        if (comp.colour != "rec709") out.push_back("interlaced pictures are Rec.709 (COLOR.1 to COLOR.3)");
        if (r.displayF2Offset() != 0 && r.displayF2Offset() != -1) out.push_back("its DisplayF2Offset is neither 0 nor -1 (RDD 44 Table 6)");
    }
    // Depth and range: QE.1 (64 to 940 in ten bits, scaled) or QE.2 (0 to the top code, 4:4:4 R'G'B' only); 10 or 12 bits
    // (8 in Rec.709 too). Application DPP: 4:2:2 at 10, 4:4:4 at 12, HLG at QE.1 only.
    const int bits = r.componentBits();
    if (bits != 8 && bits != 10 && bits != 12) out.push_back("its component depth (" + std::to_string(bits) + ") is not 8, 10 or 12 bits");
    else if (bits == 8 && comp.colour != "rec709") out.push_back("8-bit pictures are Rec.709 (COLOR.1 to COLOR.3) only");
    if (dpp && !full && bits != 10) out.push_back("Application DPP's 4:2:2 is 10 bits (RDD 59-1 Table 1)");
    if (dpp && full && bits != 12) out.push_back("Application DPP's 4:4:4 is 12 bits (RDD 59-1 Table 1)");
    if (dpp && full && comp.colour == "rec709") out.push_back("Application DPP's 4:4:4 is not Rec.709 (RDD 59-1 Table 1 has no COLOR.3 for it)");
    if (bits >= 8 && bits <= 12) {
        const int scale = 1 << (bits - 8);  // (QE.1: 16 to 235 in eight bits)
        const bool qe1 = r.componentLow() == 16 * scale && r.componentHigh() == 235 * scale;
        const bool qe2 = r.componentLow() == 0 && r.componentHigh() == (1 << bits) - 1;
        if (!qe1 && !qe2)
            out.push_back("its component range (" + std::to_string(r.componentLow()) + " to " + std::to_string(r.componentHigh()) +
                          ") is neither QE.1 nor QE.2");
        if (qe2 && !(full && rgb)) out.push_back("full range (QE.2) is for 4:4:4 R'G'B' only");
        if (qe2 && dpp && comp.colour == "rec2020-hlg") out.push_back("Application DPP's HLG (COLOR.8) is QE.1 only (RDD 59-1 5.2.2)");
    }
    if (r.alphaBits()) out.push_back("its descriptor gives alpha, which RDD 45 does not take (5.2.1: no encoded alpha)");
    if (r.elementLengthBytes() != 5) out.push_back("its frames' KLV lengths are not all five bytes (RDD 44 6.2.2)");
    const std::vector<int64_t>& parts = r.bodyPartitionFrames();
    if (parts.empty()) out.push_back("its essence is in no body partition");
    for (size_t i = 0; i < parts.size() && e.num; ++i) {
        if (double(parts[i]) * double(e.den) / double(e.num) > 10.01 + 1e-9) {
            out.push_back("body partition " + std::to_string(i + 1) + " is longer than 10.01 seconds (RDD 44 5.3.3)");
            break;
        }
        if (i + 1 < parts.size() && parts[i] != parts[0]) {
            out.push_back("its body partitions are not all as long but the last (RDD 44 5.3.3)");
            break;
        }
    }
    // (separate fields: the first coded first, the top (interlace_mode 1) when DisplayF2Offset is 0, else the bottom)
    const int wantInterlace = interlaced ? (r.displayF2Offset() == -1 ? 2 : 1) : 0;
    std::vector<uint8_t> bytes;
    std::string err;
    for (int64_t k = 0; k < r.frames(); ++k) {
        prores::FrameHeader h;
        if (!r.frame(k, bytes, &err) || !prores::parseFrameHeader(bytes.data(), bytes.size(), h)) {
            out.push_back("frame " + std::to_string(k) + " is not a ProRes frame");
            break;
        }
        if (!read(int64_t(bytes.size()))) {
            stopped = true;
            return out;
        }
        std::string why;
        if (h.frameSize != bytes.size()) why = "its frame_size is not the element's";
        else if (h.width != W || h.height != H) why = "it is " + std::to_string(h.width) + " x " + std::to_string(h.height) + " in a track of " + std::to_string(W) + " x " + std::to_string(H);
        else if (h.chroma != (full ? 3 : 2)) why = "its chroma format is not the profile's";
        else if (h.interlace != wantInterlace)
            why = wantInterlace == 0 ? "it is interlaced in a track of progressive frames"
                  : h.interlace == 0 ? "it is progressive in a track of separate fields"
                                     : "its first field is not the one the descriptor's DisplayF2Offset says (RDD 44 Table 6)";
        else if (h.alpha != 0) why = "it carries alpha (RDD 45 5.2.1)";
        else if (known && (h.primaries != want.primaries || h.transfer != want.transfer || h.matrix != want.matrix))
            why = "its colour codes (" + std::to_string(h.primaries) + ", " + std::to_string(h.transfer) + ", " + std::to_string(h.matrix) +
                  ") are not RDD 45 Table 3's for " + comp.colour;
        if (!why.empty()) {
            out.push_back("frame " + std::to_string(k) + ": " + why);
            break;
        }
    }
    return out;
}

}  // namespace

namespace {

// What ST 2067-2 5.3.6 and RDD 59-1 8 ask of a sound track file's labels that this descriptor (RegXML) lacks. `order`
// (when given) takes a note when a 5.1's or a 7.1's channels are not in the order broadcasters commonly ask for: no
// SMPTE document orders them (channels are told by their labels), so that is advice, not a fault.
QStringList dppSoundLabelIssues(const std::string& regXml, QStringList* order) {
    struct Label {
        QString symbol, dictionary, link, group;
        int channel = 1;  // (5.3.6.5: the id may be left out of channel 1's)
    };
    std::vector<Label> channels, groups;
    int channelCount = 0;
    QXmlStreamReader x(QByteArray::fromStdString(regXml));
    Label* cur = nullptr;
    while (!x.atEnd()) {
        x.readNext();
        if (x.isEndElement() && (x.name() == QLatin1String("AudioChannelLabelSubDescriptor") || x.name() == QLatin1String("SoundfieldGroupLabelSubDescriptor"))) cur = nullptr;
        if (!x.isStartElement()) continue;
        const QString name = x.name().toString();
        if (name == "AudioChannelLabelSubDescriptor") cur = &channels.emplace_back();
        else if (name == "SoundfieldGroupLabelSubDescriptor") cur = &groups.emplace_back();
        else if (name == "ChannelCount") channelCount = x.readElementText().trimmed().toInt();
        else if (cur && name == "MCATagSymbol") cur->symbol = x.readElementText().trimmed();
        else if (cur && name == "MCALabelDictionaryID") cur->dictionary = x.readElementText().trimmed().toLower();
        else if (cur && name == "MCALinkID") cur->link = x.readElementText().trimmed().toLower();
        else if (cur && name == "SoundfieldGroupLinkID") cur->group = x.readElementText().trimmed().toLower();
        else if (cur && name == "MCAChannelID") cur->channel = x.readElementText().trimmed().toInt();
    }
    QStringList out;
    if (groups.size() != 1) {
        out << QStringLiteral("has %1 soundfield group labels, not exactly one (ST 2067-2 5.3.6.3)").arg(groups.size());
        if (groups.empty()) return out;
    }
    const Label& group = groups.front();
    // Each channel one label, each label one channel. (A count past any sound track file's, as a crafted one up to
    // INT_MAX, is told once, and its channels are not gone through one by one.)
    constexpr int kMostChannels = 1024;
    if (channelCount > kMostChannels) out << QStringLiteral("says it has %1 channels, more than any sound track file has (%2 at most here)").arg(channelCount).arg(kMostChannels);
    std::map<int, int> labelled;
    for (const Label& c : channels) ++labelled[c.channel];
    for (int ch = 1; channelCount <= kMostChannels && ch <= channelCount; ++ch) {
        const int n = labelled.count(ch) ? labelled[ch] : 0;
        if (n != 1) out << QStringLiteral("labels channel %1 %2 (ST 2067-2 5.3.6.2: each channel exactly one label)").arg(ch).arg(n ? QStringLiteral("%1 times").arg(n) : QStringLiteral("not at all"));
    }
    for (const auto& [ch, n] : labelled)
        if (ch < 1 || ch > channelCount) out << QStringLiteral("labels channel %1, which it does not have (ST 2067-2 5.3.6.2)").arg(ch);
    for (const Label& c : channels)
        if (c.group != group.link)
            out << QStringLiteral("has the channel label %1 outside its soundfield group (ST 2067-2 5.3.6.3)").arg(c.symbol);
    // The labels: of the MCA label registry both documents draw on (RDD 59-1 8), and a known soundfield's channels its own.
    auto registered = [](const QString& ul) {
        QString hex = ul;
        hex.remove(QStringLiteral("urn:smpte:ul:")).remove('.');
        return hex.size() == 32 && hex.startsWith(QStringLiteral("060e2b3404010")) && hex.mid(16, 4) == QStringLiteral("0302");
    };
    if (!registered(group.dictionary))
        out << QStringLiteral("names its soundfield group %1 by a label of neither ST 2067-8 nor ST 377-42 (RDD 59-1 8)").arg(group.symbol);
    for (const Label& c : channels)
        if (!registered(c.dictionary)) out << QStringLiteral("names channel %1 (%2) by a label of neither ST 2067-8 nor ST 377-42 (RDD 59-1 8)").arg(c.channel).arg(c.symbol);
    static const std::map<QString, QStringList> known = {{"sgST", {"chL", "chR"}},
                                                         {"sg51", {"chL", "chR", "chC", "chLFE", "chLs", "chRs"}},
                                                         {"sg71", {"chL", "chR", "chC", "chLFE", "chLss", "chRss", "chLrs", "chRrs"}}};
    if (const auto own = known.find(group.symbol); own != known.end()) {
        std::map<QString, int> used;
        for (const Label& c : channels) {
            if (!own->second.contains(c.symbol))
                out << QStringLiteral("labels channel %1 %2, which is not a channel of %3 (ST 2067-2 5.3.6.6)").arg(c.channel).arg(c.symbol, group.symbol);
            else if (++used[c.symbol] == 2)
                out << QStringLiteral("labels more than one channel %1 (ST 2067-2 5.3.6.6: %2 has one)").arg(c.symbol, group.symbol);
        }
        if (order && out.isEmpty()) {
            std::vector<Label> sorted = channels;
            std::sort(sorted.begin(), sorted.end(), [](const Label& a, const Label& b) { return a.channel < b.channel; });
            QStringList has;
            for (const Label& c : sorted) has << c.symbol.mid(2);
            QStringList usual;
            for (const QString& sym : own->second)
                if (used.count(sym)) usual << sym.mid(2);
            if (has != usual)
                *order << QStringLiteral("its %1 sound's channels are %2; broadcasters commonly ask for %3 (no SMPTE rule orders them: they are told by their labels)")
                              .arg(group.symbol.mid(2), has.join(", "), usual.join(", "));
        }
    }
    return out;
}

}  // namespace

std::vector<std::string> verifyImf(const std::string& folderPath, const std::function<bool(double)>& progress, std::vector<std::string>* advice) {
    std::vector<std::string> issues;
    auto issue = [&](const QString& s) { issues.push_back(s.toStdString()); };
    if (advice) advice->clear();
    QStringList orderAdvice;
    bool dpp = false;
    // (said once the package has been looked at, however the check ends)
    struct Advise {
        std::vector<std::string>* advice;
        QStringList& order;
        bool& dpp;
        ~Advise() {
            if (!advice) return;
            for (const QString& o : order) advice->push_back(o.toStdString());
            if (dpp)
                advice->push_back("Application DPP's additional metadata for making AS-11 files (Recommendation DPP003, RDD 59-1 9.2) is not in this "
                                  "package: Montage neither writes nor checks it, and RDD 59-1 has no sound or timed text rules beyond its labels, so "
                                  "a broadcaster's own delivery checks may ask for more");
        }
    } advise{advice, orderAdvice, dpp};
    const QDir dir(QString::fromStdString(folderPath));
    if (!dir.exists("ASSETMAP.xml")) {
        issue("No ASSETMAP.xml");
        return issues;
    }
    QString root;
    const auto am = packageXmlItems(dir.filePath("ASSETMAP.xml"), &root);
    if (root != "AssetMap") {
        issue("ASSETMAP.xml is not an asset map");
        return issues;
    }
    struct Asset {
        QString path, hash, type;
        qint64 size = -1, length = -1;
        bool packingList = false;
    };
    std::map<QString, Asset> assets;
    Asset* cur = nullptr;
    for (const auto& [path, text] : am) {
        if (path == "AssetMap/AssetList/Asset") cur = nullptr;
        if (path == "AssetMap/AssetList/Asset/Id") cur = &assets[packageBareId(text)];
        if (!cur) continue;
        if (path.endsWith("/PackingList")) cur->packingList = text == "true";
        if (path.endsWith("/Chunk/Path")) cur->path = text;
        if (path.endsWith("/Chunk/Length")) cur->length = text.toLongLong();
    }
    for (auto& [id, a] : assets) {
        const QFileInfo fi(dir.filePath(a.path));
        if (a.path.isEmpty() || !fi.exists()) issue(QStringLiteral("Missing file for asset %1: %2").arg(id, a.path));
        else if (a.length >= 0 && fi.size() != a.length) issue(QStringLiteral("%1 is %2 bytes; the asset map says %3").arg(a.path).arg(fi.size()).arg(a.length));
    }
    std::vector<QString> cpls;
    int packingLists = 0;
    for (auto& [id, a] : assets) {
        if (!a.packingList) continue;
        ++packingLists;
        const auto pkl = packageXmlItems(dir.filePath(a.path), &root);
        if (root != "PackingList") {
            issue(a.path + " is not a packing list");
            continue;
        }
        QString assetId;
        for (const auto& [path, text] : pkl) {
            if (path == "PackingList/AssetList/Asset/Id") {
                assetId = packageBareId(text);
                if (!assets.count(assetId)) issue(QStringLiteral("Asset %1 is in the packing list but not the asset map").arg(assetId));
            }
            if (assetId.isEmpty() || !assets.count(assetId)) continue;
            Asset& x = assets[assetId];
            if (path.endsWith("Asset/Hash")) x.hash = text;
            if (path.endsWith("Asset/Size")) x.size = text.toLongLong();
            if (path.endsWith("Asset/Type")) {
                x.type = text;
                if (text.contains("xml")) cpls.push_back(assetId);
            }
        }
    }
    if (packingLists == 0) issue("The asset map names no packing list");
    qint64 total = 1, read = 0;
    for (auto& [id, a] : assets)
        if (!a.packingList && !a.hash.isEmpty()) total += 2 * QFileInfo(dir.filePath(a.path)).size();
    bool stopped = false;
    auto reading = [&](qint64 n) {
        read += n;
        if (progress && !progress(std::min(1.0, double(read) / double(total)))) stopped = true;
        return !stopped;
    };
    for (auto& [id, a] : assets) {
        if (a.packingList || a.hash.isEmpty()) continue;
        qint64 size = 0;
        const QString hash = packageFileHash(dir.filePath(a.path), &size, reading);
        if (stopped) {
            issue("Stopped");
            return issues;
        }
        if (hash != a.hash) issue(QStringLiteral("%1 does not match its hash in the packing list (damaged or changed)").arg(a.path));
        if (a.size >= 0 && size != a.size) issue(QStringLiteral("%1 is %2 bytes; the packing list says %3").arg(a.path).arg(size).arg(a.size));
    }
    // Track files a supplemental plays from the packages beside it (checked there; here only that they are what the
    // composition says).
    const std::map<std::string, std::string> beside = imfTrackFiles(folderPath);
    int compositions = 0;
    for (const QString& cplId : cpls) {
        const Asset& c = assets[cplId];
        const auto cplItems = packageXmlItems(dir.filePath(c.path), &root);
        if (root != "CompositionPlaylist") continue;
        ++compositions;
        bool application = false;
        for (const auto& [path, text] : cplItems)
            if (path.endsWith("ExtensionProperties/ApplicationIdentification") &&
                (text.contains("http://www.smpte-ra.org/ns/2067-21/") || text.contains("http://www.smpte-ra.org/ns/2067-50/") ||
                 text.contains("tag:apple.com,2017:imf:rdd45:") || text.contains("http://schema.thedpp.com/imf/RDD59-1/") ||
                 text.contains(QLatin1String(kAppDppBefore))))
                application = true;
        if (!application) issue(c.path + " does not identify IMF Application #2E, #5, ProRes or DPP");
        ImfComposition comp;
        std::string err;
        if (!readImfComposition(dir.filePath(c.path).toStdString(), comp, &err)) {
            issue(QString::fromStdString(err));
            continue;
        }
        const ImfVirtualTrack* picture = comp.picture();
        if (!picture) issue(c.path + " has no picture");
        // Segments (ST 2067-3): each holds one sequence of every virtual track, all of the segment's length (a sound
        // sequence a whole number of samples), and each segment plays something.
        if (comp.segments.empty()) issue(c.path + " has no segment");
        for (size_t i = 0; i < comp.segments.size(); ++i) {
            const ImfSegment& seg = comp.segments[i];
            const QString which = QStringLiteral("%1's segment %2").arg(c.path).arg(i + 1);
            if (seg.repeated) issue(which + " holds two sequences of one virtual track");
            if (picture && seg.duration <= 0) issue(which + " plays no picture");
            for (const ImfVirtualTrack& t : comp.tracks) {
                const auto in = seg.sequences.find(t.id);
                if (in == seg.sequences.end()) {
                    issue(QStringLiteral("%1 has no sequence of the %2 %3").arg(which, QString::fromStdString(t.kind), QString::fromStdString(t.id)));
                    continue;
                }
                if (!picture || &t == picture) continue;
                // (its length in the composition's edit units, exactly: each resource's units at its own rate)
                long double units = 0;
                for (size_t k = in->second.first; k < in->second.second && k < t.resources.size(); ++k) {
                    const ImfResource& r = t.resources[k];
                    units += (long double)(r.duration * r.repeat) * r.rateDen * comp.rateNum / ((long double)r.rateNum * comp.rateDen);
                }
                if (std::fabs(double(units - (long double)seg.duration)) > 1e-6)
                    issue(QStringLiteral("In %1 the %2 lasts %3 of the composition's edit units; the picture %4")
                              .arg(which, QString::fromStdString(t.kind))
                              .arg(double(units), 0, 'g', 10)
                              .arg(seg.duration));
            }
        }
        // Application DPP (RDD 59-1 7 and 9.1): one identification, Table 4's, and a content kind, in the DPP's scope
        // when it is one of Table 5's.
        if (comp.application == 59) {
            int ids = 0;
            for (const auto& [path, text] : cplItems)
                if (path.endsWith("ExtensionProperties/ApplicationIdentification")) ids += int(text.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts).size());
            if (ids > 1) issue(c.path + " identifies more than one application; Application DPP's identification is alone (RDD 59-1 7)");
            if (comp.contentKind.empty()) issue(c.path + " has no ContentKind, which Application DPP asks for (RDD 59-1 9.1)");
            else if (dppKind(comp.contentKind) && comp.contentKindScope != kDppKindScope)
                issue(c.path + " gives the content kind " + QString::fromStdString(comp.contentKind) + " outside the DPP's scope (RDD 59-1 9.1)");
            // Its sound (RDD 59-1 8, which takes ST 377-42's labels beside ST 2067-8's, and ST 2067-2 5.3.6): each
            // sound track file's channels labelled once each, in one soundfield group that holds only its own.
            std::set<std::string> looked;
            for (const ImfVirtualTrack& t : comp.tracks) {
                if (t.kind != "MainAudioSequence") continue;
                for (const ImfResource& r : t.resources) {
                    if (!looked.insert(r.encoding).second) continue;
                    const auto d = comp.descriptors.find(r.encoding);
                    if (d == comp.descriptors.end()) continue;
                    for (const QString& found : dppSoundLabelIssues(d->second, advice ? &orderAdvice : nullptr))
                        issue(QStringLiteral("%1: the sound of track file %2 %3").arg(c.path, QString::fromStdString(r.trackFile), found));
                }
            }
            dpp = true;
        }
        // Application #2E's sizes: to 8192 x 6224 (the 8K profiles) in ST 2067-21:2026, to 4096 x 3112 before it.
        if (comp.application == 2 && comp.width > 0) {
            const bool eightK = comp.edition >= 2026;
            if (comp.width > (eightK ? 8192 : 4096) || comp.height > (eightK ? 6224 : 3112))
                issue(QStringLiteral("%1's picture is %2 x %3, larger than Application #2E's %4 edition allows")
                          .arg(c.path).arg(comp.width).arg(comp.height).arg(eightK ? 2026 : 2021));
            if (!eightK && comp.rsiz != kHtj2kRsiz && ((comp.rsiz & 0xff00) == 0x0600 || (comp.rsiz & 0xff00) == 0x0900))
                issue(c.path + " codes its picture in an 8K profile, which only Application #2E's 2026 edition (ST 2067-21:2026) has");
        }
        // Timed events' parameter sets (ST 2067-206 9.2.3): by the track they are of, the tracks it relates to.
        std::map<std::string, std::vector<std::string>> related;
        std::map<std::string, int> parameterSets;
        {
            std::string of;
            for (const auto& [path, text] : cplItems) {
                if (path.endsWith("ExtensionProperties/TimedEventsVirtualTrackParameterSet")) of.clear();
                else if (path.endsWith("ExtensionProperties/TimedEventsVirtualTrackParameterSet/TrackId")) {
                    of = packageBareId(text).toStdString();
                    ++parameterSets[of];
                    related[of];
                } else if (path.endsWith("TimedEventsVirtualTrackParameterSet/TrackRelationship/RelatedTrackId") && !of.empty())
                    related[of].push_back(packageBareId(text).toStdString());
            }
        }
        std::set<std::string> seen;
        for (const ImfVirtualTrack& t : comp.tracks) {
            const QString kind = QString::fromStdString(t.kind);
            if (isEventsSequence(t.kind)) {
                // Timed events (ST 2067-206): each resource a Timed Events Track File of the package or one beside it,
                // the same encoding, type and schemes along the track, a Simple Scheme document (Annex A) at the
                // resource's edit rate; media events' rate a whole multiple of the composition's, the track related to
                // others of the composition by its parameter set.
                const bool media = t.kind == kEventsSequence;
                if (picture && !t.resources.empty()) {
                    const ImfResource& r0 = t.resources.front();
                    const int64_t want = picture->length() * int64_t(r0.rateNum) * int64_t(comp.rateDen) / (int64_t(r0.rateDen) * int64_t(comp.rateNum));
                    if (t.length() != want) issue(QStringLiteral("A %1 lasts %2 edit units; the picture lasts %3").arg(kind).arg(t.length()).arg(want));
                }
                const auto set = related.find(t.id);
                if (parameterSets[t.id] > 1) issue(QStringLiteral("The %1 %2 has more than one parameter set").arg(kind, QString::fromStdString(t.id)));
                if (media && (set == related.end() || set->second.empty()))
                    issue(QStringLiteral("The %1 %2 names no virtual track its events relate to (ST 2067-206 9.2.3)").arg(kind, QString::fromStdString(t.id)));
                if (set != related.end()) {
                    std::set<std::string> once;
                    for (const std::string& o : set->second) {
                        if (!once.insert(o).second) issue(QStringLiteral("The %1 %2 relates to %3 twice").arg(kind, QString::fromStdString(t.id), QString::fromStdString(o)));
                        if (o == t.id || std::none_of(comp.tracks.begin(), comp.tracks.end(), [&](const ImfVirtualTrack& v) { return v.id == o; }))
                            issue(QStringLiteral("The %1 %2 relates to %3, which is no other virtual track of the composition").arg(kind, QString::fromStdString(t.id), QString::fromStdString(o)));
                    }
                }
                bool firstFile = true;
                std::string encoding, mime, schemes;
                for (const ImfResource& r : t.resources) {
                    const QString id = QString::fromStdString(r.trackFile);
                    if (r.encoding.empty() || !comp.descriptors.count(r.encoding))
                        issue(QStringLiteral("%1 %2 has no essence descriptor in %3").arg(kind, id, c.path));
                    if (r.intrinsic >= 0 && r.entry + r.duration > r.intrinsic) issue(QStringLiteral("%1 %2 plays past its end").arg(kind, id));
                    if (media && (uint64_t(r.rateNum) * comp.rateDen) % (uint64_t(r.rateDen) * comp.rateNum) != 0)
                        issue(QStringLiteral("%1 %2 plays at %3/%4, no whole multiple of the composition's edit rate").arg(kind, id).arg(r.rateNum).arg(r.rateDen));
                    if (!seen.insert(r.trackFile).second) continue;
                    const bool inside = assets.count(id) && !assets[id].hash.isEmpty();
                    const auto out = beside.find(r.trackFile);
                    if (!inside && out == beside.end()) {
                        issue(QStringLiteral("%1 %2 in %3 is neither in the package nor in the packages beside it").arg(kind, id, c.path));
                        continue;
                    }
                    const QString name = inside ? assets[id].path : QFileInfo(QString::fromStdString(out->second)).fileName();
                    const std::string file = inside ? dir.filePath(assets[id].path).toStdString() : out->second;
                    if (!inside && !r.hash.empty()) {
                        const QString hash = packageFileHash(QString::fromStdString(file), nullptr, reading);
                        if (stopped) {
                            issue("Stopped");
                            return issues;
                        }
                        if (hash != QString::fromStdString(r.hash)) {
                            issue(QStringLiteral("%1 (beside the package) does not match its hash in %2").arg(QString::fromStdString(file), c.path));
                            continue;
                        }
                    }
                    dcp::ImfTrackReader reader;
                    std::string xml;
                    if (!reader.open(file, &err)) {
                        issue(QString::fromStdString(err));
                        continue;
                    }
                    if (reader.kind() != dcp::ImfTrackReader::Kind::TimedEvents) {
                        issue(QStringLiteral("%1 is not the timed events its %2 plays").arg(name, kind));
                        continue;
                    }
                    if (r.intrinsic >= 0 && reader.containerDuration() >= 0 && reader.containerDuration() != r.intrinsic)
                        issue(QStringLiteral("%1 has %2 edit units; the composition says %3").arg(name).arg(reader.containerDuration()).arg(r.intrinsic));
                    if (reader.rate().num != r.rateNum || reader.rate().den != r.rateDen)
                        issue(QStringLiteral("%1 is at %2/%3; its resource plays it at %4/%5").arg(name).arg(reader.rate().num).arg(reader.rate().den).arg(r.rateNum).arg(r.rateDen));
                    const QStringList uris = QString::fromStdString(reader.eventSchemes()).split(' ', Qt::SkipEmptyParts);
                    if (!uris.contains(QLatin1String(kImfSimpleScheme)))
                        issue(QStringLiteral("%1 does not list the Simple Scheme among its event schemes").arg(name));
                    if (QSet<QString>(uris.begin(), uris.end()).size() != uris.size()) issue(QStringLiteral("%1 lists an event scheme twice").arg(name));
                    // (a Simple Scheme document is XML or JSON, Annex A)
                    const bool jsonForm = reader.textMime() == "application/json";
                    const bool xmlDocument = reader.textMime() == "text/xml" || reader.textMime() == "application/xml" || jsonForm;
                    if (!xmlDocument)
                        issue(QStringLiteral("%1's document is %2, neither XML nor JSON (ST 2067-206 Annex A)").arg(name, QString::fromStdString(reader.textMime())));
                    if (!firstFile && (reader.textEncoding() != encoding || reader.textMime() != mime || reader.eventSchemes() != schemes))
                        issue(QStringLiteral("%1's encoding, type or schemes differ from the rest of its %2's (ST 2067-206 9.2.2)").arg(name, kind));
                    firstFile = false;
                    encoding = reader.textEncoding(), mime = reader.textMime(), schemes = reader.eventSchemes();
                    if (!xmlDocument) continue;
                    if (!reader.text(xml, &err)) {
                        issue(QStringLiteral("%1 holds no document Montage reads: %2").arg(name, QString::fromStdString(err)));
                        continue;
                    }
                    {
                        // (the document in the form its descriptor says: A.3's XML or A.4's JSON)
                        size_t i = 0;
                        while (i < xml.size() && (uint8_t(xml[i]) <= ' ' || uint8_t(xml[i]) >= 0xef)) ++i;
                        if (i < xml.size() && (xml[i] == '{') != jsonForm)
                            issue(QStringLiteral("%1's document is not the %2 its descriptor says").arg(name, QString::fromStdString(reader.textMime())));
                    }
                    for (const std::string& problem : checkImfEventsDocument(xml)) issue(QStringLiteral("%1: %2").arg(name, QString::fromStdString(problem)));
                    std::vector<ImfEvent> events;
                    uint32_t num = 0, den = 0;
                    if (parseImfEventsDocument(xml, events, num, den) && media && uint64_t(num) * r.rateDen != uint64_t(den) * r.rateNum)
                        issue(QStringLiteral("%1's document is at %2 %3; its resource plays it at %4 %5").arg(name).arg(num).arg(den).arg(r.rateNum).arg(r.rateDen));
                }
                continue;
            }
            const bool image = t.kind == "MainImageSequence", sound = t.kind == "MainAudioSequence", iab = t.kind == "IABSequence";
            const bool mga = t.kind == "MGASADMSignalSequence", admSound = t.kind == "ADMAudioSequence";
            const bool text = isTextSequence(kind);
            if (!image && !sound && !text && !iab && !mga && !admSound) continue;  // (markers, and kinds other tools write that Montage does not read)
            // Every virtual track as long as the picture.
            if (picture && !t.resources.empty()) {
                const ImfResource& r0 = t.resources.front();
                const int64_t want = picture->length() * int64_t(r0.rateNum) * int64_t(comp.rateDen) / (int64_t(r0.rateDen) * int64_t(comp.rateNum));
                if (t.length() != want) issue(QStringLiteral("A %1 lasts %2 edit units; the picture lasts %3").arg(kind).arg(t.length()).arg(want));
            }
            for (const ImfResource& r : t.resources) {
                const QString id = QString::fromStdString(r.trackFile);
                if (r.encoding.empty() || !comp.descriptors.count(r.encoding))
                    issue(QStringLiteral("%1 %2 has no essence descriptor in %3").arg(kind, id, c.path));
                if (r.intrinsic >= 0 && r.entry + r.duration > r.intrinsic) issue(QStringLiteral("%1 %2 plays past its end").arg(kind, id));
                if (!seen.insert(r.trackFile).second) continue;
                const bool inside = assets.count(id) && !assets[id].hash.isEmpty();
                const auto out = beside.find(r.trackFile);
                if (!inside && out == beside.end()) {
                    issue(QStringLiteral("%1 %2 in %3 is neither in the package nor in the packages beside it").arg(kind, id, c.path));
                    continue;
                }
                const QString name = inside ? assets[id].path : QFileInfo(QString::fromStdString(out->second)).fileName();
                const std::string file = inside ? dir.filePath(assets[id].path).toStdString() : out->second;
                // Another package's file: the one the composition names, by its hash.
                if (!inside && !r.hash.empty()) {
                    const QString hash = packageFileHash(QString::fromStdString(file), nullptr, reading);
                    if (stopped) {
                        issue("Stopped");
                        return issues;
                    }
                    if (hash != QString::fromStdString(r.hash)) {
                        issue(QStringLiteral("%1 (beside the package) does not match its hash in %2").arg(QString::fromStdString(file), c.path));
                        continue;
                    }
                }
                const bool acesPicture = image && comp.application == 5;
                const bool proresPicture = image && (comp.application == 45 || comp.application == 59);
                if (text || !inside || acesPicture || proresPicture || iab || mga || admSound) {
                    // Read as Montage reads track files (those of other packages without reading all their essence).
                    dcp::ImfTrackReader reader;
                    if (!reader.open(file, &err)) {
                        issue(QString::fromStdString(err));
                        continue;
                    }
                    using K = dcp::ImfTrackReader::Kind;
                    const K want = image ? K::Picture : sound || admSound ? K::Sound : iab ? K::Iab : mga ? K::Mga : K::TimedText;
                    const int64_t units = image || iab || mga ? reader.frames() : sound || admSound ? reader.samples() : r.intrinsic;
                    std::string xml;
                    std::vector<Caption> captions;
                    if (reader.kind() != want || (admSound && !reader.adm()))
                        issue(QStringLiteral("%1 is not the %2 its %3 plays")
                                  .arg(name, image ? "picture" : sound ? "sound" : iab ? "immersive sound (IAB)" : mga ? "immersive sound (MGA with S-ADM)" : admSound ? "sound with ADM" : "timed text", kind));
                    else if (r.intrinsic >= 0 && units != r.intrinsic)
                        issue(QStringLiteral("%1 has %2 edit units; the composition says %3").arg(name).arg(units).arg(r.intrinsic));
                    else if (acesPicture && !reader.imfAces())
                        issue(QStringLiteral("%1 is not ACES pictures (ST 2065-5)").arg(name));
                    else if (proresPicture && !reader.imfProRes())
                        issue(QStringLiteral("%1 is not ProRes pictures as RDD 44 maps them").arg(name));
                    else if (proresPicture && inside) {
                        bool stop = false;
                        const auto problems = checkProResTrack(reader, comp, [&](int64_t n) { return reading(qint64(n)); }, stop);
                        if (stop) {
                            issue("Stopped");
                            return issues;
                        }
                        for (const std::string& problem : problems) issue(name + ": " + QString::fromStdString(problem));
                    }
                    else if (acesPicture && inside) {
                        // Every frame an ACES image container as ST 2065-4 has it, of the composition's size; every
                        // target frame in its stream, a still of that size.
                        std::vector<uint8_t> bytes;
                        for (int64_t k = 0; k < reader.frames(); ++k) {
                            AcesContainerInfo info;
                            if (!reader.frame(k, bytes, &err) || !readAcesContainer(bytes.data(), bytes.size(), info, nullptr, &err)) {
                                issue(QStringLiteral("%1 frame %2 is not OpenEXR: %3").arg(name).arg(k).arg(QString::fromStdString(err)));
                                break;
                            }
                            if (!info.conforming) {
                                issue(QStringLiteral("%1 frame %2 is not an ACES image container (ST 2065-4): %3").arg(name).arg(k).arg(QString::fromStdString(info.why)));
                                break;
                            }
                            if (comp.width > 0 && (info.width != comp.width || info.height != comp.height)) {
                                issue(QStringLiteral("%1 frame %2 is %3 x %4; the descriptor says %5 x %6").arg(name).arg(k).arg(info.width).arg(info.height).arg(comp.width).arg(comp.height));
                                break;
                            }
                            if (!reading(qint64(bytes.size()))) {
                                issue("Stopped");
                                return issues;
                            }
                        }
                        for (size_t i = 0; i < reader.targetFrames().size(); ++i) {
                            const auto& t = reader.targetFrames()[i];
                            std::vector<uint16_t> rgb;
                            int w = 0, h = 0;
                            if (!t.present) issue(QStringLiteral("%1 names target frame %2 but does not carry it").arg(name).arg(i));
                            else if (t.index < 0 || t.index >= reader.frames()) issue(QStringLiteral("%1's target frame %2 is of no frame of it").arg(name).arg(i));
                            else if (!reader.targetFrame(i, bytes, &err) || !decodeTiff16(bytes, rgb, w, h, &err) || (comp.width > 0 && (w != comp.width || h != comp.height)))
                                issue(QStringLiteral("%1's target frame %2 is not a 16-bit TIFF of the picture's size").arg(name).arg(i));
                        }
                    } else if (iab && inside) {
                        // Every frame an IABitstream frame at the composition's rate.
                        const int code = iab::rateCode(comp.rateNum, comp.rateDen);
                        std::vector<uint8_t> bytes;
                        for (int64_t k = 0; k < reader.frames(); ++k) {
                            iab::Frame f;
                            if (!reader.frame(k, bytes, &err) || !iab::readFrame(bytes.data(), bytes.size(), f, &err)) {
                                issue(QStringLiteral("%1 frame %2 is not an IABitstream frame: %3").arg(name).arg(k).arg(QString::fromStdString(err)));
                                break;
                            }
                            if (f.rate != code) {
                                issue(QStringLiteral("%1's frames are not at the composition's edit rate").arg(name));
                                break;
                            }
                            if (!reading(qint64(bytes.size()))) {
                                issue("Stopped");
                                return issues;
                            }
                        }
                    } else if (mga && inside) {
                        // Every frame a frame's worth of sound (24-bit, 48 kHz) and an S-ADM frame Montage reads. (Compressed
                        // S-ADM read while it comes to at most 32 times what the file holds, and 256 MB over, as an import
                        // reads it: dcp::ImfTrackReader::SadmBudget.)
                        std::vector<int32_t> pcm;
                        std::string sadm;
                        dcp::ImfTrackReader::SadmBudget budget;
                        for (int64_t k = 0; k < reader.frames(); ++k) {
                            const int64_t want = sampleAt(k + 1, {comp.rateNum, comp.rateDen}) - sampleAt(k, {comp.rateNum, comp.rateDen});
                            AdmScene scene;
                            size_t held = 0;
                            if (!reader.mgaFrame(k, &pcm, &sadm, &err, &held)) {
                                issue(QStringLiteral("%1 frame %2 is not a frame of sound with its S-ADM: %3").arg(name).arg(k).arg(QString::fromStdString(err)));
                                break;
                            }
                            if (!budget.take(held, sadm.size())) {
                                issue(QStringLiteral("%1's S-ADM unpacks to more than 32 times its size: it is not read past frame %2").arg(name).arg(k));
                                break;
                            }
                            if (reader.sampleRate() != 48000 || int64_t(pcm.size()) != want * reader.channels() || !parseAdm(sadm, scene, {}, &err)) {
                                issue(QStringLiteral("%1 frame %2 is not a frame of sound with its S-ADM: %3").arg(name).arg(k).arg(QString::fromStdString(err)));
                                break;
                            }
                            if (!reading(qint64(pcm.size() * 3 + sadm.size()))) {
                                issue("Stopped");
                                return issues;
                            }
                        }
                    } else if (admSound) {
                        AdmScene scene;
                        if (reader.sampleRate() != 48000 || !reader.admXml(xml, &err) || !parseAdm(xml, scene, admTracksOf(reader), &err))
                            issue(QStringLiteral("%1 has no ADM Montage reads: %2").arg(name, QString::fromStdString(err)));
                    } else if (text && !reader.text(xml, &err))
                        issue(QStringLiteral("%1 is not timed text Montage reads: %2").arg(name, QString::fromStdString(err)));
                    else if (text && isImscImage(xml)) {
                        // Pictures: the document as the Image profile has it, each image a PNG in the file.
                        for (const std::string& problem : checkImscImage(xml, imscResource(reader), comp.width, comp.height))
                            issue(QStringLiteral("%1: %2").arg(name, QString::fromStdString(problem)));
                        for (const dcp::ImfTrackReader::Resource& res : reader.resources())
                            if (!res.present) issue(QStringLiteral("%1 lists resource %2 but does not carry it").arg(name, QString::fromStdString(dcp::uuidString(res.id))));
                    } else if (text && !parseTtml(xml, Rational{int(comp.rateNum), int(comp.rateDen)}, captions, &err))
                        issue(QStringLiteral("%1 is not timed text Montage reads: %2").arg(name, QString::fromStdString(err)));
                    continue;
                }
                const ImfTrack tr = probeImfTrack(file, reading);
                if (stopped) {
                    issue("Stopped");
                    return issues;
                }
                if (image) {
                    dcp::J2kHeader h;
                    if (!tr.ok || tr.codec != "jpeg2000") issue(QStringLiteral("%1 is not JPEG 2000 pictures").arg(name));
                    else if (!dcp::parseJ2kHeader(tr.firstPacket.data(), tr.firstPacket.size(), h) ||
                             (h.rsiz == kHtj2kRsiz ? !(h.pcap & 0x00020000)  // (HTJ2K: its CAP marker names Part 15)
                                                   : (h.rsiz & 0xff00) < 0x0400 || (h.rsiz & 0xff00) > 0x0900))
                        issue(QStringLiteral("%1 is not in a JPEG 2000 IMF profile").arg(name));
                    else if (h.rsiz == kHtj2kRsiz && j2kWavelet(tr.firstPacket.data(), tr.firstPacket.size()) < 0)
                        issue(QStringLiteral("%1's first codestream has no coding style that can be read").arg(name));
                    else if (h.rsiz == kHtj2kRsiz && (h.ccap.empty() || bool(h.ccap.front() & 0x0020) == j2kReversible(tr.firstPacket.data(), tr.firstPacket.size())))
                        // (Part 15's Ccap: bit 5, HTIRV, set for the irreversible wavelet and only for it)
                        issue(QStringLiteral("%1's CAP marker says the %2 wavelet; its coding uses the other").arg(name, h.ccap.empty() || !(h.ccap.front() & 0x0020) ? "reversible" : "irreversible"));
                    else if (r.intrinsic >= 0 && tr.packets != r.intrinsic)
                        issue(QStringLiteral("%1 has %2 frames; the composition says %3").arg(name).arg(tr.packets).arg(r.intrinsic));
                } else if (sound) {
                    if (!tr.ok || tr.codec.rfind("pcm_s24", 0) != 0 || (tr.sampleRate != 48000 && tr.sampleRate != 96000))
                        issue(QStringLiteral("%1 is not 24-bit 48 or 96 kHz sound").arg(name));
                    else if (r.intrinsic >= 0 && tr.channels > 0 && tr.bytes / (3 * tr.channels) != r.intrinsic)
                        issue(QStringLiteral("%1 has %2 samples; the composition says %3").arg(name).arg(tr.bytes / (3 * tr.channels)).arg(r.intrinsic));
                }
            }
        }
    }
    if (compositions == 0) issue("The package holds no composition playlist");
    return issues;
}

bool readImfFrame(const std::string& mxf, int index, std::vector<uint16_t>& rgb, int& width, int& height, int& bits, std::string* error) {
    // ProRes (RDD 44): decoded by the descriptor's range, given at its depth.
    {
        dcp::ImfTrackReader head, reader;
        if (head.openHeader(mxf) && head.imfProRes() && reader.open(mxf) && reader.imfProRes()) {
            std::vector<uint8_t> frame;
            if (!reader.frame(index, frame, error)) return false;
            if (!prores::decode(frame.data(), frame.size(), reader.fullRange(), rgb, nullptr, width, height, error)) return false;
            bits = reader.componentBits() >= 8 && reader.componentBits() <= 16 ? reader.componentBits() : 10;
            for (uint16_t& v : rgb) v = uint16_t(v >> (16 - bits));
            return true;
        }
    }
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, mxf.c_str(), nullptr, nullptr) < 0) {
        if (error) *error = "Cannot open " + mxf;
        return false;
    }
    bool got = false;
    std::vector<uint8_t> data;
    if (avformat_find_stream_info(fmt, nullptr) >= 0) {
        AVPacket* pkt = av_packet_alloc();
        int n = 0;
        while (!got && av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index == 0 && n++ == index) {
                data.assign(pkt->data, pkt->data + pkt->size);
                got = true;
            }
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
    }
    avformat_close_input(&fmt);
    if (!got) {
        if (error) *error = "No such frame";
        return false;
    }
    int components = 0;
    if (!decodeJpeg2000(data.data(), data.size(), rgb, width, height, components, bits, error)) return false;
    if (components != 3) {
        if (error) *error = "Not RGB";
        return false;
    }
    return true;
}

bool readImfAcesFrame(const std::string& mxf, int index, std::vector<float>& rgba, int& width, int& height, std::string* error) {
    dcp::ImfTrackReader reader;
    std::vector<uint8_t> bytes;
    AcesContainerInfo info;
    if (!reader.open(mxf, error, true)) return false;
    if (!reader.imfAces()) {
        if (error) *error = mxf + " is not an IMF Application #5 picture track file";
        return false;
    }
    if (!reader.frame(index, bytes, error) || !readAcesContainer(bytes.data(), bytes.size(), info, &rgba, error)) return false;
    width = info.width, height = info.height;
    return true;
}

bool readImfTargetFrame(const std::string& mxf, int i, std::vector<uint16_t>& rgb, int& width, int& height, int64_t* frame, std::string* error) {
    dcp::ImfTrackReader reader;
    std::vector<uint8_t> bytes;
    if (!reader.open(mxf, error)) return false;
    if (i < 0 || size_t(i) >= reader.targetFrames().size()) {
        if (error) *error = mxf + " has no target frame " + std::to_string(i);
        return false;
    }
    if (!reader.targetFrame(size_t(i), bytes, error) || !decodeTiff16(bytes, rgb, width, height, error)) return false;
    if (frame) *frame = reader.targetFrames()[size_t(i)].index;
    return true;
}

// ---- Reading compositions -----------------------------------------------------------------------------------------

int64_t ImfVirtualTrack::length() const {
    int64_t n = 0;
    for (const ImfResource& r : resources) n += r.duration * std::max<int64_t>(1, r.repeat);
    return n;
}

const ImfVirtualTrack* ImfComposition::picture() const {
    for (const ImfVirtualTrack& t : tracks)
        if (t.kind == "MainImageSequence") return &t;
    return nullptr;
}

bool readImfComposition(const std::string& cplPath, ImfComposition& out, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    out = {};
    out.path = cplPath;
    QFile f(QString::fromStdString(cplPath));
    if (!f.open(QIODevice::ReadOnly)) return fail("Cannot read " + cplPath);
    const QString all = QString::fromUtf8(f.readAll());
    QXmlStreamReader r(all);
    QStringList path;  // the open elements' local names
    std::vector<QXmlStreamNamespaceDeclarations> scopes;
    // What each essence descriptor says, by its id.
    struct Info {
        int width = 0, height = 0, bits = 0, channels = 0;
        uint16_t rsiz = 0;
        QString transfer, primaries, language, contentKind, container, authoring, compression;
        double peak = 0;
        // (pictures: the descriptor's kind, frame layout, field offset and the low and high codes, CDCI's or RGBA's)
        bool cdci = false;
        QString layout;
        int f2Offset = 0, low = -1, high = -1;
    };
    std::map<std::string, Info> info;
    QString descriptorId, inject;
    qint64 descriptorStart = -1;
    std::map<QString, size_t> byTrackId;
    int track = -1;
    QString sequenceKind;
    while (!r.atEnd()) {
        const QXmlStreamReader::TokenType token = r.readNext();
        if (token == QXmlStreamReader::StartElement) {
            path << r.name().toString();
            scopes.push_back(r.namespaceDeclarations());
            const int d = int(path.size());
            const QString& name = path.back();
            if (d == 1 && name != "CompositionPlaylist") return fail(cplPath + " is not a composition playlist");
            QString value;
            bool leaf = false;
            auto take = [&] {
                value = r.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
                leaf = true;
            };
            if (d == 3 && path[1] == "ExtensionProperties" && name == "ApplicationIdentification") {
                take();
                if (value.contains("http://www.smpte-ra.org/ns/2067-50/")) out.application = 5;
                else if (value.contains("http://www.smpte-ra.org/ns/2067-21/")) {
                    out.application = 2;
                    out.edition = value.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts).contains(QLatin1String(kApp2E2026)) ? 2026 : 2021;
                } else if (value.contains("http://schema.thedpp.com/imf/RDD59-1/") || value.contains(QLatin1String(kAppDppBefore))) out.application = 59;
                else if (value.contains("tag:apple.com,2017:imf:rdd45:")) out.application = 45;
                else out.application = 0;
            } else if (d == 2 && name == "ContentKind") {
                out.contentKindScope = r.attributes().value("scope").toString().toStdString();
                take();
                out.contentKind = value.toStdString();
            } else if (d == 2 && (name == "Id" || name == "ContentTitle" || name == "EditRate" || name == "IssueDate")) {
                take();
                if (name == "Id") out.id = packageBareId(value).toStdString();
                if (name == "ContentTitle") out.title = value.toStdString();
                if (name == "IssueDate") out.issued = value.toStdString();
                if (name == "EditRate") {
                    const QStringList parts = value.split(' ', Qt::SkipEmptyParts);
                    if (parts.size() == 2) out.rateNum = parts[0].toUInt(), out.rateDen = parts[1].toUInt();
                }
            } else if (d == 4 && path[1] == "EssenceDescriptorList" && path[2] == "EssenceDescriptor") {
                if (name == "Id") {
                    take();
                    descriptorId = packageBareId(value);
                } else if (descriptorStart < 0 && !descriptorId.isEmpty()) {
                    info[descriptorId.toStdString()].cdci = name == "CDCIDescriptor";
                    // The descriptor as written, with the namespaces declared above it added to its own element.
                    descriptorStart = all.lastIndexOf(QLatin1Char('<'), r.characterOffset() - 1);
                    std::map<QString, QString> inScope;
                    for (size_t i = 0; i + 1 < scopes.size(); ++i)
                        for (const QXmlStreamNamespaceDeclaration& n : scopes[i]) inScope[n.prefix().toString()] = n.namespaceUri().toString();
                    for (const QXmlStreamNamespaceDeclaration& n : scopes.back()) inScope.erase(n.prefix().toString());
                    inject.clear();
                    for (const auto& [prefix, uri] : inScope)
                        inject += prefix.isEmpty() ? QStringLiteral(" xmlns=\"%1\"").arg(uri.toHtmlEscaped())
                                                   : QStringLiteral(" xmlns:%1=\"%2\"").arg(prefix, uri.toHtmlEscaped());
                }
            } else if (d > 4 && descriptorStart >= 0) {
                static const QStringList fields = {"StoredWidth", "StoredHeight", "Rsiz", "ComponentSize", "TransferCharacteristic", "ColorPrimaries",
                                                   "MasteringDisplayMaximumLuminance", "ChannelCount", "RFC5646SpokenLanguage",
                                                   "MCAAudioContentKind", "RFC5646LanguageTagList", "ContainerFormat",
                                                   "ACESAuthoringInformation", "ACESMasteringDisplayMaximumLuminance", "ComponentDepth",
                                                   "PictureCompression", "FrameLayout", "DisplayF2Offset", "BlackRefLevel",
                                                   "WhiteRefLevel", "ComponentMinRef", "ComponentMaxRef"};
                if (fields.contains(name)) {
                    take();
                    Info& x = info[descriptorId.toStdString()];
                    if (name == "StoredWidth") x.width = value.toInt();
                    if (name == "StoredHeight") x.height = value.toInt();
                    if (name == "Rsiz") x.rsiz = uint16_t(value.toUInt());
                    if ((name == "ComponentSize" || name == "ComponentDepth") && !x.bits) x.bits = value.toInt();
                    if (name == "PictureCompression") x.compression = value.toLower();
                    if (name == "TransferCharacteristic") x.transfer = value.toLower();
                    if (name == "ColorPrimaries") x.primaries = value.toLower();
                    if (name == "MasteringDisplayMaximumLuminance") x.peak = value.toDouble() / 10000.0;
                    if (name == "ChannelCount") x.channels = value.toInt();
                    if ((name == "RFC5646SpokenLanguage" || name == "RFC5646LanguageTagList") && x.language.isEmpty())
                        x.language = value.split(',').value(0).trimmed();
                    if (name == "MCAAudioContentKind" && x.contentKind.isEmpty()) x.contentKind = value;
                    if (name == "ContainerFormat") x.container = value.toLower();
                    if (name == "ACESAuthoringInformation") x.authoring = value;
                    if (name == "ACESMasteringDisplayMaximumLuminance") x.peak = value.toDouble() / 10000.0;
                    if (name == "FrameLayout") x.layout = value;
                    if (name == "DisplayF2Offset") x.f2Offset = value.toInt();
                    if (name == "BlackRefLevel" || name == "ComponentMinRef") x.low = value.toInt();
                    if (name == "WhiteRefLevel" || name == "ComponentMaxRef") x.high = value.toInt();
                }
            } else if (d == 3 && path[1] == "SegmentList" && name == "Segment") {
                out.segments.emplace_back();
            } else if (d == 4 && path[1] == "SegmentList" && path[2] == "Segment" && (name == "Id" || name == "Annotation") &&
                       !out.segments.empty()) {
                take();
                (name == "Id" ? out.segments.back().id : out.segments.back().annotation) =
                    (name == "Id" ? packageBareId(value) : value).toStdString();
            } else if (d >= 5 && path[1] == "SegmentList" && path[2] == "Segment" && path[3] == "SequenceList") {
                // CompositionPlaylist/SegmentList/Segment/SequenceList/<kind>/TrackId, .../ResourceList/Resource/<field>
                if (d == 5) {
                    sequenceKind = name;
                    track = -1;
                } else if (d == 6 && name == "TrackId") {
                    take();
                    auto it = byTrackId.find(value);
                    if (it == byTrackId.end()) {
                        ImfVirtualTrack t;
                        t.kind = sequenceKind.toStdString();
                        t.id = packageBareId(value).toStdString();
                        out.tracks.push_back(t);
                        it = byTrackId.emplace(value, out.tracks.size() - 1).first;
                    }
                    track = int(it->second);
                    // (the segment's sequence of that track: its resources from here)
                    if (!out.segments.empty()) {
                        ImfSegment& seg = out.segments.back();
                        const std::string& id = out.tracks[size_t(track)].id;
                        const size_t at = out.tracks[size_t(track)].resources.size();
                        if (seg.sequences.count(id)) ++seg.repeated;
                        else seg.sequences[id] = {at, at};
                    }
                } else if (d == 7 && name == "Resource" && track >= 0) {
                    ImfResource res;
                    res.intrinsic = res.duration = -1;
                    res.rateNum = 0;
                    out.tracks[size_t(track)].resources.push_back(res);
                    if (!out.segments.empty())
                        if (auto seq = out.segments.back().sequences.find(out.tracks[size_t(track)].id); seq != out.segments.back().sequences.end())
                            seq->second.second = out.tracks[size_t(track)].resources.size();
                } else if (d == 8 && path[6] == "Resource" && track >= 0 && !out.tracks[size_t(track)].resources.empty()) {
                    ImfResource& res = out.tracks[size_t(track)].resources.back();
                    take();
                    if (name == "EditRate") {
                        const QStringList parts = value.split(' ', Qt::SkipEmptyParts);
                        if (parts.size() == 2) res.rateNum = parts[0].toUInt(), res.rateDen = parts[1].toUInt();
                    }
                    if (name == "IntrinsicDuration") res.intrinsic = value.toLongLong();
                    if (name == "EntryPoint") res.entry = value.toLongLong();
                    if (name == "SourceDuration") res.duration = value.toLongLong();
                    if (name == "RepeatCount") res.repeat = value.toLongLong();
                    if (name == "SourceEncoding") res.encoding = packageBareId(value).toStdString();
                    if (name == "TrackFileId") res.trackFile = packageBareId(value).toStdString();
                    if (name == "Hash") res.hash = value.toStdString();
                }
            }
            if (leaf) {
                path.removeLast();
                scopes.pop_back();
            }
        } else if (token == QXmlStreamReader::EndElement) {
            if (descriptorStart >= 0 && path.size() == 4) {
                QString xml = all.mid(descriptorStart, r.characterOffset() - descriptorStart).trimmed();
                const qsizetype tagEnd = xml.indexOf(QRegularExpression(QStringLiteral("[\\s/>]")), 1);
                if (tagEnd > 0) xml.insert(tagEnd, inject);
                out.descriptors[descriptorId.toStdString()] = xml.toStdString();
                descriptorStart = -1;
                descriptorId.clear();
            }
            if (!path.isEmpty()) path.removeLast();
            if (!scopes.empty()) scopes.pop_back();
        }
    }
    if (r.hasError()) return fail(cplPath + " does not read: " + r.errorString().toStdString());
    if (!out.rateNum || !out.rateDen) return fail(cplPath + " has no edit rate");
    // (a package from anywhere: numbers that would play for ever, backwards or past what a track can hold refused)
    // Edit rates: whole numbers to a million, at least one unit a second, at most 1000 pictures or 384 kHz of sound.
    auto rateOk = [](uint32_t num, uint32_t den, uint32_t most) {
        return num >= 1 && den >= 1 && num <= 1000000 && den <= 1000000 && num >= den && uint64_t(num) <= uint64_t(most) * den;
    };
    if (!rateOk(out.rateNum, out.rateDen, 1000)) return fail(cplPath + " has an edit rate that does not make sense");
    constexpr int64_t kMaxUnits = int64_t(1) << 40;  // edit units in a virtual track: years of 96 kHz sound
    int64_t plays = 0;                               // resources played, repeats counted (each opens as a clip)
    for (ImfVirtualTrack& t : out.tracks) {
        int64_t length = 0;
        for (ImfResource& res : t.resources) {
            if (!res.rateNum || !res.rateDen) res.rateNum = out.rateNum, res.rateDen = out.rateDen;
            if (!rateOk(res.rateNum, res.rateDen, 384000)) return fail(cplPath + " has a resource with an edit rate that does not make sense");
            // (an intrinsic duration of -1 is none given)
            const bool bad = res.entry < 0 || res.entry > kMaxUnits || res.intrinsic < -1 || res.intrinsic > kMaxUnits;
            if (!bad && res.duration < 0) res.duration = std::max<int64_t>(0, res.intrinsic - res.entry);
            if (bad || res.duration > kMaxUnits || (res.intrinsic >= 0 && res.entry + res.duration > res.intrinsic) || res.repeat < 1 ||
                res.repeat > 100000 || res.duration * res.repeat > kMaxUnits - length || (plays += res.repeat) > 1000000)
                return fail(cplPath + " has a resource that does not make sense (its entry point, duration or repeat count)");
            length += res.duration * res.repeat;
        }
        if (t.resources.empty()) continue;
        const auto it = info.find(t.resources.front().encoding);
        if (it == info.end()) continue;
        t.language = it->second.language.toStdString();
        t.contentKind = it->second.contentKind.toStdString();
        t.channels = it->second.channels;
    }
    // Each segment's place and length, as its picture sequence plays (the first track's, with no picture).
    {
        const ImfVirtualTrack* p = out.picture();
        if (!p && !out.tracks.empty()) p = &out.tracks.front();
        int64_t at = 0;
        for (ImfSegment& seg : out.segments) {
            seg.start = at;
            seg.duration = 0;
            if (p)
                if (const auto it = seg.sequences.find(p->id); it != seg.sequences.end())
                    for (size_t i = it->second.first; i < it->second.second && i < p->resources.size(); ++i) {
                        const ImfResource& res = p->resources[i];
                        seg.duration += unitsAt(res.duration * res.repeat, res.rateNum, res.rateDen, out.rateNum, out.rateDen);
                    }
            at += seg.duration;
        }
    }
    if (const ImfVirtualTrack* p = out.picture(); p && !p->resources.empty()) {
        const auto it = info.find(p->resources.front().encoding);
        if (it != info.end()) {
            const Info& x = it->second;
            out.width = x.width;
            out.height = x.height;
            out.bits = x.bits;
            out.rsiz = x.rsiz;
            out.masteringPeak = x.peak;
            for (const ImfColourSpec& c : kColours)
                if (ulUrn(std::string(c.transfer)) == x.transfer && ulUrn(std::string(c.primaries)) == x.primaries) out.colour = c.id;
            // ACES 2065-1 pictures (ST 2065-5): half floats, the output transform they were made for.
            if (x.container == ulUrn(std::string(dcp::ImfAcesWriter::kContainer)) && x.primaries == ulUrn(std::string(dcp::ImfAcesWriter::kPrimaries))) {
                out.colour = "aces2065-1";
                out.bits = 16;
                out.acesAuthoring = x.authoring.toStdString();
            }
            // ProRes pictures (RDD 44): the profile their coding label names.
            // (06.0e.2b.34.04.01.01.vv.04.01.02.02.03.06.<profile>.00, whatever the version byte)
            QString coding = x.compression;
            coding.remove('.');
            if (x.container == ulUrn(std::string(dcp::ImfProResWriter::kContainer)) && coding.size() == 45 && coding.mid(13, 14) == "060e2b34040101" &&
                coding.mid(29, 12) == "040102020306") {
                out.prores = prores::profileName(coding.mid(41, 2).toInt(nullptr, 16));
                // Separate fields: the stored height is a field's, DisplayF2Offset -1 the bottom field first (RDD 44 Table 6).
                if (x.layout == "SeparateFields") {
                    out.fields = x.f2Offset == -1 ? "bff" : "tff";
                    out.height *= 2;
                }
                out.ycbcr444 = x.cdci && prores::fourFourFour(prores::profileOf(out.prores));
                out.fullRange = x.bits > 0 && x.bits <= 16 && x.low == 0 && x.high == (1 << x.bits) - 1;
            }
        }
    }
    return true;
}

namespace {

// An asset map's assets: id and the absolute path of its file.
std::vector<std::pair<std::string, QString>> assetMapPaths(const QDir& dir) {
    std::vector<std::pair<std::string, QString>> out;
    if (!dir.exists("ASSETMAP.xml")) return out;
    QString root, id;
    for (const auto& [path, text] : packageXmlItems(dir.filePath("ASSETMAP.xml"), &root)) {
        if (path == "AssetMap/AssetList/Asset/Id") id = packageBareId(text);
        if (path == "AssetMap/AssetList/Asset/ChunkList/Chunk/Path" && !id.isEmpty()) out.emplace_back(id.toStdString(), dir.absoluteFilePath(text));
    }
    return root == "AssetMap" ? out : decltype(out){};
}

}  // namespace

std::string imfCompositionIn(const std::string& folder) {
    const QDir dir(QString::fromStdString(folder));
    std::string best, bestIssued;
    for (const auto& [id, file] : assetMapPaths(dir)) {
        if (!file.endsWith(".xml", Qt::CaseInsensitive)) continue;
        QString root, issued;
        for (const auto& [path, text] : packageXmlItems(file, &root))
            if (path == "CompositionPlaylist/IssueDate") issued = text;
        if (root == "CompositionPlaylist" && (best.empty() || issued.toStdString() > bestIssued)) best = file.toStdString(), bestIssued = issued.toStdString();
    }
    return best;
}

std::map<std::string, std::string> imfTrackFiles(const std::string& folder) {
    std::map<std::string, std::string> out;
    const QDir own(QString::fromStdString(folder));
    for (const auto& [id, file] : assetMapPaths(own)) out.emplace(id, file.toStdString());
    QDir parent(own.absolutePath());
    if (!parent.cdUp()) return out;
    for (const QString& sub : parent.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        const QDir d(parent.filePath(sub));
        if (d.absolutePath() == own.absolutePath()) continue;
        for (const auto& [id, file] : assetMapPaths(d)) out.emplace(id, file.toStdString());  // (the package's own come first)
    }
    return out;
}

// ---- Opening as a sequence ----------------------------------------------------------------------------------------

bool isImfPackage(const std::string& path) {
    const QFileInfo info(QString::fromStdString(path));
    if (info.isDir()) return QFileInfo::exists(QDir(info.filePath()).filePath(QStringLiteral("ASSETMAP.xml")));
    if (info.fileName().compare(QStringLiteral("ASSETMAP.xml"), Qt::CaseInsensitive) == 0) return true;
    if (info.suffix().compare(QStringLiteral("xml"), Qt::CaseInsensitive) != 0) return false;
    QFile head(info.filePath());
    return head.open(QIODevice::ReadOnly) && head.read(4096).contains("CompositionPlaylist");
}

namespace {

// The composition a package path names: a CPL, or a folder's or asset map's latest.
std::string compositionAt(const std::string& path) {
    const QFileInfo fi(QString::fromStdString(path));
    if (fi.isDir()) return imfCompositionIn(path);
    if (fi.fileName().compare("ASSETMAP.xml", Qt::CaseInsensitive) == 0) return imfCompositionIn(fi.absolutePath().toStdString());
    return path;
}

// The immersive virtual track a composition plays: ADM, else S-ADM, else IAB.
const ImfVirtualTrack* immersiveTrackOf(const ImfComposition& c) {
    for (const char* kind : {"ADMAudioSequence", "MGASADMSignalSequence", "IABSequence"})
        for (const ImfVirtualTrack& t : c.tracks)
            if (t.kind == kind && !t.resources.empty()) return &t;
    return nullptr;
}

}  // namespace

std::vector<std::pair<std::string, std::string>> imfAdmProgrammes(const std::string& path, std::string* error) {
    const std::string cpl = compositionAt(path);
    ImfComposition c;
    if (cpl.empty() || !readImfComposition(cpl, c, error)) return {};
    const ImfVirtualTrack* immersive = immersiveTrackOf(c);
    if (!immersive || immersive->kind == "IABSequence") return {};
    const std::map<std::string, std::string> files = imfTrackFiles(QFileInfo(QString::fromStdString(cpl)).absolutePath().toStdString());
    for (const ImfResource& r : immersive->resources)
        if (const auto it = files.find(r.trackFile); it != files.end()) {
            AdmScene scene;
            if (immersiveTrackScene(it->second, scene, error)) return scene.programmes;
            return {};
        }
    if (error) *error = "The immersive sound's track files are not in the package";
    return {};
}

ImportResult importImf(Project& p, const std::string& path, const MediaProber& probe, const std::string& admProgramme) {
    ImportResult res;
    const std::string cpl = compositionAt(path);
    if (cpl.empty()) {
        res.error = "There is no IMF composition in " + path;
        return res;
    }
    ImfComposition c;
    if (!readImfComposition(cpl, c, &res.error)) return res;
    const ImfVirtualTrack* picture = c.picture();
    if (!picture) {
        res.error = "The composition has no picture";
        return res;
    }
    const std::map<std::string, std::string> files = imfTrackFiles(QFileInfo(QString::fromStdString(cpl)).absolutePath().toStdString());
    const Rational fps{int(c.rateNum), int(c.rateDen)};
    TimelineBuilder b(p, c.title.empty() ? "IMF" : c.title, fps, probe);
    std::string space = "rec709";
    if (const ImfColourSpec* spec = colourSpec(c.colour)) space = spec->space;
    {
        Sequence& seq = b.sequence();
        if (c.width > 0 && c.height > 0) seq.width = c.width, seq.height = c.height;
        seq.colorSpace = space;
        if (c.masteringPeak > 0) seq.hdrPeakNits = c.masteringPeak;
        if (c.colour == "aces2065-1") {
            // An archival master: graded in ACES 2065-1, delivered through the output transform it names.
            space = "aces2065-1";
            seq.workingSpace = space;
            std::string display;
            double peak = 0;
            bool aces2 = false;
            if (parseImfOutputTransform(c.acesAuthoring, display, peak, aces2)) {
                seq.colorSpace = display;
                seq.outputTransform = aces2 ? "aces2" : "";
                if (const ColorSpace* d = findColorSpace(display); d && d->hdr() && peak > 0) seq.hdrPeakNits = peak;
            } else {
                seq.colorSpace = "rec709";
                if (!c.acesAuthoring.empty()) b.warn("The output transform " + c.acesAuthoring + " is not one Montage has: shown through Rec.709");
            }
        }
    }
    auto media = [&](const ImfResource& r, bool video, double seconds) {
        const auto it = files.find(r.trackFile);
        const Id id = b.media(it == files.end() ? std::string() : it->second, it == files.end() ? r.trackFile : std::string(), video, !video, seconds);
        if (MediaItem* m = p.findMedia(id); m && video && m->colorOverride.empty()) m->colorOverride = space;  // full-range RGB as the descriptor says
        return id;
    };
    FrameTime at = 0;
    for (const ImfResource& r : picture->resources)
        for (int64_t k = 0; k < std::max<int64_t>(1, r.repeat); ++k) {
            b.addClip(TrackKind::Video, 0, media(r, true, double(r.intrinsic > 0 ? r.intrinsic : r.entry + r.duration) / fps.toDouble()), at,
                      r.duration, double(r.entry));
            at += r.duration;
        }
    // Sound: a track for each virtual track, the first programme heard.
    int audio = 0, heard = -1;
    for (const ImfVirtualTrack& t : c.tracks)
        if (t.kind == "MainAudioSequence" && heard < 0 && (t.contentKind.empty() || t.contentKind == "PRM")) heard = audio++;
    audio = 0;
    int channels = 2;
    for (const ImfVirtualTrack& t : c.tracks) {
        if (t.kind != "MainAudioSequence") continue;
        const int index = audio++;
        Track& track = b.track(TrackKind::Audio, index);
        const std::string kind = t.contentKind.empty() ? "PRM" : t.contentKind;
        track.name = (t.language.empty() ? std::string("Sound") : t.language) + " " +
                     (kind == "PRM" ? "programme" : kind == "ME" ? "music and effects" : kind == "DV" ? "described" : kind);
        track.muted = index != (heard < 0 ? 0 : heard);
        if (!track.muted && t.channels > 0) channels = t.channels;
        int64_t pos = 0;
        for (const ImfResource& r : t.resources)
            for (int64_t k = 0; k < std::max<int64_t>(1, r.repeat); ++k) {
                const double perUnit = fps.toDouble() * double(r.rateDen) / double(r.rateNum);  // sequence frames an edit unit
                const FrameTime start = FrameTime(std::llround(double(pos) * perUnit));
                const FrameTime stop = FrameTime(std::llround(double(pos + r.duration) * perUnit));
                b.addClip(TrackKind::Audio, index, media(r, false, double(r.intrinsic > 0 ? r.intrinsic : r.entry + r.duration) * double(r.rateDen) / double(r.rateNum)),
                          start, stop - start, double(r.entry) * perUnit);
                pos += r.duration;
            }
    }
    b.sequence().audioLayout = channels == 8 ? "7.1" : channels == 6 ? "5.1" : "stereo";
    // Immersive sound (ADM, else S-ADM, else IAB): a mono track for each of its bed's speakers and each object, playing
    // that channel of the track file, panned to the speaker or moving as the object does; the main sound is muted.
    const ImfVirtualTrack* immersive = immersiveTrackOf(c);
    if (immersive) {
        std::map<std::string, AdmScene> scenes;  // by track file
        auto sceneOf = [&](const ImfResource& r) -> const AdmScene* {
            const auto it = files.find(r.trackFile);
            if (it == files.end()) return nullptr;
            auto [at, added] = scenes.try_emplace(it->second);
            if (added) {
                std::string err;
                std::vector<std::string> warnings;
                if (!immersiveTrackScene(it->second, at->second, &err, &warnings, admProgramme)) {
                    b.warn("The immersive sound in " + it->second + " was not read: " + err);
                    at->second = AdmScene();
                }
                for (const std::string& w : warnings) b.warn(w);
            }
            return at->second.channels > 0 ? &at->second : nullptr;
        };
        const AdmScene* first = nullptr;
        for (const ImfResource& r : immersive->resources)
            if (!first) first = sceneOf(r);
        if (first) {
            for (int i = 0; i < audio; ++i) b.track(TrackKind::Audio, i).muted = true;
            std::string layout = first->layout.empty() ? "7.1" : first->layout;
            bool high = false;
            for (size_t k = 0; k < first->objects.size(); ++k)
                for (const AdmBlock& blk : first->objects[k].blocks) high = high || blk.at.z > 1e-6;
            if (high && !immersiveLayout(layout)) layout = layoutChannels(earLevelLayout(layout)) == 6 ? "5.1.4" : "7.1.4";
            b.sequence().audioLayout = layout;
            // The lanes: the bed's speakers, then the objects.
            struct Lane {
                int speaker = -1;  // index in the first scene's layout
                int object = -1;
            };
            std::vector<Lane> lanes;
            const std::vector<Speaker>& speakers = layoutSpeakers(first->layout);
            for (size_t i = 0; i < first->bed.size() && i < speakers.size(); ++i)
                if (first->bed[i] >= 0) lanes.push_back({int(i), -1});
            for (size_t k = 0; k < first->objects.size(); ++k) lanes.push_back({-1, int(k)});
            const int base = audio;
            struct Path {
                bool started = false, moves = false;
                SurroundPan first;
                std::optional<SurroundPan> last;  // where the clip before left it
                std::vector<Keyframe> x, y, z;
            };
            std::vector<Path> paths(lanes.size());
            for (size_t l = 0; l < lanes.size(); ++l) {
                Track& track = b.track(TrackKind::Audio, base + int(l));
                if (lanes[l].speaker >= 0) {
                    const Speaker& sp = speakers[size_t(lanes[l].speaker)];
                    track.name = std::string("Bed ") + sp.name;
                    track.surround = admPanPosition(admSpeakerPoint(sp));
                    if (sp.lfe) track.surround.lfeOnly = true, track.surround.lfeDb = 0;
                } else {
                    const AdmScene::Object& o = first->objects[size_t(lanes[l].object)];
                    track.name = o.name.empty() ? "Object " + std::to_string(lanes[l].object + 1) : o.name;
                    track.surround = admPanPosition(first->objectAt(size_t(lanes[l].object), 0));
                    track.surround.object = true;
                }
            }
            int64_t pos = 0;
            for (const ImfResource& r : immersive->resources)
                for (int64_t k = 0; k < std::max<int64_t>(1, r.repeat); ++k) {
                    const double perUnit = fps.toDouble() * double(r.rateDen) / double(r.rateNum);
                    const FrameTime start = FrameTime(std::llround(double(pos) * perUnit));
                    const FrameTime stop = FrameTime(std::llround(double(pos + r.duration) * perUnit));
                    pos += r.duration;
                    const AdmScene* scene = sceneOf(r);
                    if (!scene) continue;
                    const double seconds = double(r.intrinsic > 0 ? r.intrinsic : r.entry + r.duration) * double(r.rateDen) / double(r.rateNum);
                    const double sourceIn = double(r.entry) * perUnit;  // sequence frames
                    const Id id = media(r, false, seconds);
                    const std::vector<Speaker>& here = layoutSpeakers(scene->layout);
                    for (size_t l = 0; l < lanes.size(); ++l) {
                        int channel = -1;
                        if (lanes[l].speaker >= 0) {
                            // (the same speaker in this file's bed)
                            const char* name = speakers[size_t(lanes[l].speaker)].name;
                            for (size_t i = 0; i < here.size() && i < scene->bed.size(); ++i)
                                if (std::string(here[i].name) == name) channel = scene->bed[i];
                        } else if (size_t(lanes[l].object) < scene->objects.size()) {
                            channel = scene->objects[size_t(lanes[l].object)].channel;
                        }
                        if (channel < 0) continue;
                        Clip* clip = b.addClip(TrackKind::Audio, base + int(l), id, start, stop - start, sourceIn);
                        if (!clip) continue;
                        clip->channels = {channel};
                        // (a mono clip panned to one speaker plays there at +3 dB)
                        clip->audio.params["gain_db"] = Param(-3.0103);
                        if (lanes[l].object < 0) continue;
                        // Where the object is: a key a frame over the clip, thinned to those the path needs.
                        const size_t o = size_t(lanes[l].object);
                        Path& path = paths[l];
                        const SurroundPan at0 = admPanPosition(scene->objectAt(o, sourceIn * double(scene->rate) / fps.toDouble()));
                        std::vector<Keyframe> xs, ys, zs;
                        for (FrameTime f = start; f < stop; ++f) {
                            const double sample = (sourceIn + double(f - start)) * double(scene->rate) / fps.toDouble();
                            const SurroundPan pan = admPanPosition(scene->objectAt(o, sample));
                            xs.push_back(Keyframe{f, pan.x});
                            ys.push_back(Keyframe{f, pan.y});
                            zs.push_back(Keyframe{f, pan.z});
                            path.moves = path.moves || std::fabs(pan.x - at0.x) > 1e-9 || std::fabs(pan.y - at0.y) > 1e-9 || std::fabs(pan.z - at0.z) > 1e-9;
                        }
                        if (!path.started) path.started = true, path.first = at0;
                        if (path.last && (std::fabs(path.last->x - at0.x) > 1e-9 || std::fabs(path.last->y - at0.y) > 1e-9 || std::fabs(path.last->z - at0.z) > 1e-9))
                            path.moves = true;  // (somewhere else from this clip on)
                        if (!xs.empty()) path.last = SurroundPan{xs.back().v, ys.back().v, 0, -100, zs.back().v};
                        for (auto* keys : {&xs, &ys, &zs}) thinKeys(*keys, 1e-5);
                        path.x.insert(path.x.end(), xs.begin(), xs.end());
                        path.y.insert(path.y.end(), ys.begin(), ys.end());
                        path.z.insert(path.z.end(), zs.begin(), zs.end());
                    }
                }
            // Objects that stay put: where they are; the others keyed along the whole path.
            for (size_t l = 0; l < lanes.size(); ++l) {
                const Path& path = paths[l];
                if (lanes[l].object < 0 || !path.started) continue;
                Track& track = b.track(TrackKind::Audio, base + int(l));
                track.surround.x = path.first.x, track.surround.y = path.first.y, track.surround.z = path.first.z;
                if (!path.moves) continue;
                auto lay = [](Param& lane, const std::vector<Keyframe>& keys) {
                    for (const Keyframe& key : keys) lane.addKey(key.t, key.v);
                };
                lay(track.surroundXAuto, path.x);
                lay(track.surroundYAuto, path.y);
                lay(track.surroundZAuto, path.z);
            }
        }
    }
    // Timed text: a caption track each, the document's captions placed where its resources play them.
    for (const ImfVirtualTrack& t : c.tracks) {
        const QString kind = QString::fromStdString(t.kind);
        if (!isTextSequence(kind)) continue;
        CaptionTrack track;
        track.id = p.newId();
        track.language = t.language.empty() ? "en" : t.language;
        track.name = (kind == "SubtitlesSequence" ? "Subtitles" : kind == "HearingImpairedCaptionsSequence" ? "Captions"
                      : kind == "ForcedNarrativeSequence"                 ? "Forced narrative"
                                                                          : "Text") +
                     std::string(" (") + track.language + ")";
        FrameTime pos = 0;
        for (const ImfResource& r : t.resources) {
            const auto it = files.find(r.trackFile);
            dcp::ImfTrackReader reader;
            std::string xml, err;
            std::vector<Caption> captions;
            bool read = it != files.end() && reader.open(it->second, &err) && reader.text(xml, &err);
            if (read && isImscImage(xml)) {
                // Pictures, read by OCR (in the track's language).
                DecodedSubtitles pictures;
                ImageSubtitleImport in;
                read = decodeImscImage(xml, imscResource(reader), pictures, &err) &&
                       readSubtitlePictures(pictures, fps, in, track.language, {}, nullptr, &err);
                captions = in.track.captions;
                if (read && !in.track.captions.empty()) track.style = in.track.style;
            } else if (read) {
                read = parseTtml(xml, fps, captions, &err);
            }
            if (!read) {
                b.warn("The timed text " + r.trackFile + " could not be read" + (err.empty() ? std::string() : ": " + err));
                pos += r.duration * std::max<int64_t>(1, r.repeat);
                continue;
            }
            for (int64_t k = 0; k < std::max<int64_t>(1, r.repeat); ++k, pos += r.duration)
                for (Caption cap : captions) {
                    const FrameTime from = std::max<FrameTime>(cap.start, r.entry), to = std::min<FrameTime>(cap.end, r.entry + r.duration);
                    if (to <= from) continue;
                    cap.start = from - r.entry + pos;
                    cap.end = to - r.entry + pos;
                    track.captions.push_back(cap);
                }
        }
        normalizeCaptions(track.captions);
        b.sequence().captionTracks.push_back(std::move(track));
    }
    // Timed events (ST 2067-206 Simple Scheme XML): the sequence's markers, where the composition plays them.
    {
        TrackFiles events(files);
        bool any = false;
        for (const ImfVirtualTrack& t : c.tracks) {
            if (!isEventsSequence(t.kind)) continue;
            std::vector<ImfEvent> played;
            std::string err;
            if (!playedEvents(t, events, {c.rateNum, c.rateDen}, played, &err)) {
                b.warn("The timed events of track " + t.id + " could not be read" + (err.empty() ? std::string() : ": " + err));
                continue;
            }
            for (const ImfEvent& e : played) b.sequence().markers.push_back(markerOfImfEvent(e, e.start, e.end - e.start));
            any = any || !played.empty();
        }
        if (any)
            std::stable_sort(b.sequence().markers.begin(), b.sequence().markers.end(), [](const Marker& x, const Marker& y) { return x.t < y.t; });
    }
    // Segments (reels or acts): each starts at a chapter marker named after it (its annotation, else "Segment n"), so a
    // master made again at the chapter markers has the same segments; a chapter marker already there is kept.
    if (c.segments.size() > 1) {
        std::vector<Marker>& markers = b.sequence().markers;
        for (size_t i = 0; i < c.segments.size(); ++i) {
            const FrameTime at = FrameTime(c.segments[i].start);
            if (std::any_of(markers.begin(), markers.end(), [&](const Marker& m) { return m.chapter && m.t == at; })) continue;
            Marker m;
            m.t = at;
            m.chapter = true;
            m.name = c.segments[i].annotation.empty() ? "Segment " + std::to_string(i + 1) : c.segments[i].annotation;
            markers.push_back(m);
        }
        std::stable_sort(markers.begin(), markers.end(), [](const Marker& x, const Marker& y) { return x.t < y.t; });
    }
    return b.finish();
}

}  // namespace montage
