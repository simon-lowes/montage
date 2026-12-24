// Montage — the caption formats beyond SubRip, WebVTT and SCC: TTML / IMSC,
// EBU STL and Advanced SubStation Alpha, written and read.

#include <QDate>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QXmlStreamReader>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <numeric>

#include "Captions.h"
#include "Cea708.h"
#include "Model.h"
#include "Numbers.h"

namespace montage {

namespace {

double frameRate(Rational fps, double fallback) { return fps.valid() ? fps.toDouble() : fallback; }

std::string xmlEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const uint8_t c = uint8_t(s[i]);
        if (c < 0x80) {
            switch (c) {
                case '&': out += "&amp;"; break;
                case '<': out += "&lt;"; break;
                case '>': out += "&gt;"; break;
                case '"': out += "&quot;"; break;
                // (control characters other than tab and line breaks are not allowed in XML at all, even escaped)
                default:
                    if (c >= 0x20 || c == '\t' || c == '\n' || c == '\r') out += char(c);
            }
            ++i;
            continue;
        }
        // A character of more bytes, kept as it is when it is whole UTF-8 (the shortest way of writing it) and one XML
        // allows: not a surrogate, U+FFFE or U+FFFF. Bytes that are not UTF-8 become U+FFFD, the replacement character.
        const int more = c >= 0xC2 && c <= 0xDF ? 1 : c >= 0xE0 && c <= 0xEF ? 2 : c >= 0xF0 && c <= 0xF4 ? 3 : -1;
        uint32_t cp = more == 1 ? c & 0x1Fu : more == 2 ? c & 0x0Fu : c & 0x07u;
        bool whole = more > 0 && i + size_t(more) < s.size();
        for (int k = 1; whole && k <= more; ++k) {
            const uint8_t b = uint8_t(s[i + size_t(k)]);
            if ((b & 0xC0) != 0x80) whole = false;
            else cp = (cp << 6) | (b & 0x3Fu);
        }
        if (whole && ((more == 2 && cp < 0x800) || (more == 3 && (cp < 0x10000 || cp > 0x10FFFF)))) whole = false;
        if (!whole) {
            out += "\xEF\xBF\xBD";
            ++i;
            continue;
        }
        if (!(cp >= 0xD800 && cp <= 0xDFFF) && cp != 0xFFFE && cp != 0xFFFF) out.append(s, i, size_t(more) + 1);
        i += size_t(more) + 1;
    }
    return out;
}

int byte01(double v) { return std::clamp(int(std::lround(v * 255)), 0, 255); }

// Lines of a caption, trimmed, without empty ones.
QStringList captionLines(const std::string& text) {
    QStringList lines;
    for (const QString& l : QString::fromStdString(text).split('\n'))
        if (const QString t = l.simplified(); !t.isEmpty()) lines << t;
    return lines;
}

FrameTime toFrames(double seconds, double f) { return FrameTime(roundedNumber(seconds * f)); }

}  // namespace

// ---- TTML / IMSC 1.1 -------------------------------------------------------------

namespace {

std::string ttmlClock(double seconds) {
    const int64_t ms = std::max<int64_t>(0, roundedNumber(seconds * 1000));
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02lld:%02lld:%02lld.%03lld", static_cast<long long>(ms / 3600000),
                  static_cast<long long>(ms / 60000 % 60), static_cast<long long>(ms / 1000 % 60), static_cast<long long>(ms % 1000));
    return buf;
}

// A TTML time expression in seconds: clock time ("00:00:01.500", "00:00:01:12" with frames) or an
// offset ("1.5s", "1500ms", "36f", "10t", "0.5m", "1h"). -1 if malformed.
double ttmlTime(const QString& text, double frameRate, double subFrameRate, double tickRate) {
    const QString s = text.trimmed();
    static const QRegularExpression clock(QStringLiteral("^(\\d+):(\\d{2}):(\\d{2})(?:(\\.\\d+)|:(\\d+)(?:\\.(\\d+))?)?$"));
    if (const auto m = clock.match(s); m.hasMatch()) {
        double t = m.captured(1).toDouble() * 3600 + m.captured(2).toDouble() * 60 + m.captured(3).toDouble();
        if (!m.captured(4).isEmpty()) t += m.captured(4).toDouble();
        if (!m.captured(5).isEmpty()) t += m.captured(5).toDouble() / frameRate;
        if (!m.captured(6).isEmpty()) t += m.captured(6).toDouble() / (subFrameRate * frameRate);
        return t;
    }
    static const QRegularExpression offset(QStringLiteral("^(\\d+(?:\\.\\d+)?)(h|ms|m|s|f|t)$"));
    if (const auto m = offset.match(s); m.hasMatch()) {
        const double v = m.captured(1).toDouble();
        const QString unit = m.captured(2);
        if (unit == QStringLiteral("h")) return v * 3600;
        if (unit == QStringLiteral("m")) return v * 60;
        if (unit == QStringLiteral("s")) return v;
        if (unit == QStringLiteral("ms")) return v / 1000;
        if (unit == QStringLiteral("f")) return v / frameRate;
        return v / tickRate;
    }
    return -1;
}

// A name without its prefix: TTML has had several namespaces, and files are read without checking them
// (an undeclared prefix is a common slip that should not lose the captions).
QString local(QStringView qualified) { return qualified.mid(qualified.lastIndexOf(':') + 1).toString(); }

QString attr(const QXmlStreamAttributes& attrs, const char* name) {
    for (const QXmlStreamAttribute& a : attrs)
        if (local(a.qualifiedName()) == QLatin1String(name)) return a.value().toString();
    return {};
}

}  // namespace

namespace {
// A text profile TTML document (IMSC 1.1, IMSC 1.3): `profile` the root element's profile attributes.
std::string imscText(const std::vector<Caption>& captions, Rational fps, const std::string& language, const CaptionStyle& style,
                     const std::string& profile) {
    const double f = frameRate(fps, 30);
    char colour[16], box[16];
    std::snprintf(colour, sizeof colour, "#%02x%02x%02x", byte01(style.textR), byte01(style.textG), byte01(style.textB));
    std::snprintf(box, sizeof box, "#%02x%02x%02x%02x", byte01(style.boxR), byte01(style.boxG), byte01(style.boxB),
                  byte01(style.boxOpacity));
    // Font size in cells of a 32 x 15 grid; the region ends where the captions' bottom sits.
    const int fontSize = std::clamp(int(std::lround(style.size * 15 * 100)), 20, 300);
    const int bottom = std::clamp(int(std::lround(style.position * 100)), 20, 100);
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<tt xmlns=\"http://www.w3.org/ns/ttml\" xmlns:ttp=\"http://www.w3.org/ns/ttml#parameter\" "
           "xmlns:tts=\"http://www.w3.org/ns/ttml#styling\" xmlns:ttm=\"http://www.w3.org/ns/ttml#metadata\" "
           "ttp:timeBase=\"media\" ttp:cellResolution=\"32 15\" " + profile + " xml:lang=\"" +
           xmlEscape(language.empty() ? "en" : language) + "\">\n";
    out += "  <head>\n    <styling>\n";
    out += "      <style xml:id=\"caption\" tts:fontFamily=\"proportionalSansSerif\" tts:fontSize=\"" + std::to_string(fontSize) +
           "%\" tts:lineHeight=\"125%\" tts:textAlign=\"center\" tts:color=\"" + colour + "\"" +
           (style.boxOpacity > 0 ? std::string(" tts:backgroundColor=\"") + box + "\"" : std::string()) +
           (style.bold ? " tts:fontWeight=\"bold\"" : "") + "/>\n";
    out += "      <style xml:id=\"left\" tts:textAlign=\"left\"/>\n      <style xml:id=\"right\" tts:textAlign=\"right\"/>\n";
    out += "      <style xml:id=\"italic\" tts:fontStyle=\"italic\"/>\n";
    out += "    </styling>\n    <layout>\n";
    // Captions sit at the bottom; ones moved to the top keep the same margin from it.
    out += "      <region xml:id=\"bottom\" tts:origin=\"10% 10%\" tts:extent=\"80% " + std::to_string(bottom - 10) +
           "%\" tts:displayAlign=\"after\" tts:textAlign=\"center\"/>\n";
    out += "      <region xml:id=\"top\" tts:origin=\"10% " + std::to_string(100 - bottom) + "%\" tts:extent=\"80% " +
           std::to_string(bottom - 10) + "%\" tts:displayAlign=\"before\" tts:textAlign=\"center\"/>\n";
    out += "      <region xml:id=\"middle\" tts:origin=\"10% 10%\" tts:extent=\"80% 80%\" tts:displayAlign=\"center\" "
           "tts:textAlign=\"center\"/>\n";
    out += "    </layout>\n  </head>\n  <body region=\"bottom\">\n    <div>\n";
    int n = 0;
    for (const Caption& c : captions) {
        const QStringList lines = captionLines(c.text);
        if (lines.isEmpty() || c.end <= c.start) continue;
        std::string body;
        for (int i = 0; i < lines.size(); ++i) body += (i ? "<br/>" : "") + xmlEscape(lines[i].toStdString());
        std::string place;
        if (c.vertical == kCaptionTop) place += " region=\"top\"";
        else if (c.vertical == kCaptionMiddle) place += " region=\"middle\"";
        if (c.align == kCaptionLeft) place += " style=\"left\"";
        else if (c.align == kCaptionRight) place += " style=\"right\"";
        std::string own;  // the caption's own colour
        if (int r, g, b; captionColour(c, r, g, b)) {
            char hex[24];
            std::snprintf(hex, sizeof hex, " tts:color=\"#%02x%02x%02x\"", r, g, b);
            own = hex;
        }
        out += "      <p xml:id=\"c" + std::to_string(++n) + "\" begin=\"" + ttmlClock(double(c.start) / f) + "\" end=\"" +
               ttmlClock(double(c.end) / f) + "\"" + place + "><span style=\"caption" + (c.italic ? " italic" : "") + "\"" + own + ">" + body +
               "</span></p>\n";
    }
    out += "    </div>\n  </body>\n</tt>\n";
    return out;
}
}  // namespace

std::string captionsToTtml(const std::vector<Caption>& captions, Rational fps, const std::string& language, const CaptionStyle& style) {
    return imscText(captions, fps, language, style, "ttp:profile=\"http://www.w3.org/ns/ttml/profile/imsc1.1/text\"");
}

std::string captionsToImsc13(const std::vector<Caption>& captions, Rational fps, const std::string& language, const CaptionStyle& style,
                             int width, int height) {
    // (it conforms to IMSC 1.1's Text Profile too, which is named beside it for players that know only that)
    std::string profile = "ttp:contentProfiles=\"http://www.w3.org/ns/ttml/profile/imsc1.1/text "
                          "http://www.w3.org/ns/ttml/profile/imsc1.3/text\"";
    if (width > 0 && height > 0) {
        const int g = std::gcd(width, height);
        profile += " ttp:displayAspectRatio=\"" + std::to_string(width / g) + " " + std::to_string(height / g) + "\"";
    }
    return imscText(captions, fps, language, style, profile);
}

EbuTtDMetadata ebuTtDMetadataFor(const Sequence& seq) {
    EbuTtDMetadata m;
    m.originatingSystem = std::string("Montage ") + MONTAGE_VERSION;
    if (seq.width > 0 && seq.height > 0) {
        const int g = std::gcd(seq.width, seq.height);
        m.aspectRatio = std::to_string(seq.width / g) + ":" + std::to_string(seq.height / g);
    }
    return m;
}

bool readEbuTtDMetadata(const std::string& text, EbuTtDMetadata& out) {
    QXmlStreamReader x(QByteArray(text.data(), qsizetype(text.size())));
    x.setNamespaceProcessing(false);
    out = {};
    bool any = false;
    while (!x.atEnd()) {
        if (x.readNext() != QXmlStreamReader::StartElement) continue;
        const QString name = local(x.qualifiedName());
        const QXmlStreamAttributes as = x.attributes();
        auto number = [&](const char* a) {
            bool ok = false;
            const int v = attr(as, a).toInt(&ok);
            return ok ? v : -1;
        };
        if (name == QLatin1String("documentOriginatingSystem")) out.originatingSystem = x.readElementText().trimmed().toStdString(), any = true;
        else if (name == QLatin1String("documentTargetAspectRatio")) out.aspectRatio = x.readElementText().trimmed().toStdString(), any = true;
        else if (name == QLatin1String("documentTargetActiveFormatDescriptor")) out.activeFormat = x.readElementText().trimmed().toStdString(), any = true;
        else if (name == QLatin1String("documentIntendedTargetBarData")) {
            out.topBarEnd = number("lineNumberEndOfTopBar"), out.bottomBarStart = number("lineNumberStartOfBottomBar");
            out.leftBarEnd = number("pixelNumberEndOfLeftBar"), out.rightBarStart = number("pixelNumberStartOfRightBar");
            any = true;
        } else if (name == QLatin1String("body")) {
            break;
        }
    }
    return any;
}

std::string captionsToEbuTtD(const std::vector<Caption>& captions, Rational fps, const std::string& language, const CaptionStyle& style,
                             const EbuTtDMetadata& metadata) {
    const double f = frameRate(fps, 30);
    char colour[16], box[16];
    std::snprintf(colour, sizeof colour, "#%02x%02x%02x", byte01(style.textR), byte01(style.textG), byte01(style.textB));
    std::snprintf(box, sizeof box, "#%02x%02x%02x%02x", byte01(style.boxR), byte01(style.boxG), byte01(style.boxB),
                  byte01(style.boxOpacity));
    const int fontSize = std::clamp(int(std::lround(style.size * 15 * 100)), 20, 300);
    const int bottom = std::clamp(int(std::lround(style.position * 100)), 20, 100);
    // Each colour a caption has of its own, as a style (EBU-TT-D styles text only by reference).
    std::map<std::string, std::string> colours;  // #rrggbb: style id
    for (const Caption& c : captions)
        if (int r, g, b; captionColour(c, r, g, b)) {
            char hex[16];
            std::snprintf(hex, sizeof hex, "%02x%02x%02x", r, g, b);
            colours.emplace(std::string("#") + hex, std::string("colour") + hex);
        }
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<tt xmlns=\"http://www.w3.org/ns/ttml\" xmlns:ttp=\"http://www.w3.org/ns/ttml#parameter\" "
           "xmlns:tts=\"http://www.w3.org/ns/ttml#styling\" xmlns:ttm=\"http://www.w3.org/ns/ttml#metadata\" "
           "xmlns:ebuttm=\"urn:ebu:tt:metadata\" xmlns:ebutts=\"urn:ebu:tt:style\" "
           "ttp:timeBase=\"media\" ttp:cellResolution=\"32 15\" xml:lang=\"" +
           xmlEscape(language.empty() ? "en" : language) + "\">\n";
    out += "  <head>\n    <metadata>\n      <ebuttm:documentMetadata>\n"
           "        <ebuttm:conformsToStandard>urn:ebu:tt:distribution:2018-04</ebuttm:conformsToStandard>\n";
    // The optional document metadata, in the order EBU-TT-D's schema has it.
    auto item = [&](const char* name, const std::string& value) {
        if (!value.empty()) out += std::string("        <ebuttm:") + name + ">" + xmlEscape(value) + "</ebuttm:" + name + ">\n";
    };
    item("documentOriginatingSystem", metadata.originatingSystem);
    item("documentTargetAspectRatio", metadata.aspectRatio);
    item("documentTargetActiveFormatDescriptor", metadata.activeFormat);
    // Bar data: top and bottom bars, or else left and right ones (never both pairs).
    const bool rows = metadata.topBarEnd >= 0 || metadata.bottomBarStart >= 0, columns = metadata.leftBarEnd >= 0 || metadata.rightBarStart >= 0;
    if (rows || columns) {
        auto at = [](const char* name, int v) { return v >= 0 ? std::string(" ") + name + "=\"" + std::to_string(v) + "\"" : std::string(); };
        out += std::string("        <ebuttm:documentIntendedTargetBarData position=\"") + (rows ? "topBottom\"" : "leftRight\"") +
               (rows ? at("lineNumberEndOfTopBar", metadata.topBarEnd) + at("lineNumberStartOfBottomBar", metadata.bottomBarStart)
                     : at("pixelNumberEndOfLeftBar", metadata.leftBarEnd) + at("pixelNumberStartOfRightBar", metadata.rightBarStart)) +
               "/>\n";
    }
    out += "      </ebuttm:documentMetadata>\n    </metadata>\n";
    out += "    <styling>\n";
    out += "      <style xml:id=\"paragraph\" tts:fontFamily=\"proportionalSansSerif\" tts:fontSize=\"" + std::to_string(fontSize) +
           "%\" tts:lineHeight=\"125%\" tts:textAlign=\"center\" ebutts:linePadding=\"0.5c\"/>\n";
    out += std::string("      <style xml:id=\"text\" tts:color=\"") + colour + "\"" +
           (style.boxOpacity > 0 ? std::string(" tts:backgroundColor=\"") + box + "\"" : std::string()) +
           (style.bold ? " tts:fontWeight=\"bold\"" : "") + "/>\n";
    out += "      <style xml:id=\"left\" tts:textAlign=\"left\"/>\n      <style xml:id=\"right\" tts:textAlign=\"right\"/>\n";
    out += "      <style xml:id=\"italic\" tts:fontStyle=\"italic\"/>\n";
    for (const auto& [hex, id] : colours) out += "      <style xml:id=\"" + id + "\" tts:color=\"" + hex + "\"/>\n";
    out += "    </styling>\n    <layout>\n";
    out += "      <region xml:id=\"bottom\" tts:origin=\"10% 10%\" tts:extent=\"80% " + std::to_string(bottom - 10) +
           "%\" tts:displayAlign=\"after\"/>\n";
    out += "      <region xml:id=\"top\" tts:origin=\"10% " + std::to_string(100 - bottom) + "%\" tts:extent=\"80% " +
           std::to_string(bottom - 10) + "%\" tts:displayAlign=\"before\"/>\n";
    out += "      <region xml:id=\"middle\" tts:origin=\"10% 10%\" tts:extent=\"80% 80%\" tts:displayAlign=\"center\"/>\n";
    out += "    </layout>\n  </head>\n";
    std::string div;
    int n = 0;
    for (const Caption& c : captions) {
        const QStringList lines = captionLines(c.text);
        if (lines.isEmpty() || c.end <= c.start) continue;
        std::string body;
        for (int i = 0; i < lines.size(); ++i) body += (i ? "<br/>" : "") + xmlEscape(lines[i].toStdString());
        const char* region = c.vertical == kCaptionTop ? "top" : c.vertical == kCaptionMiddle ? "middle" : "bottom";
        const char* align = c.align == kCaptionLeft ? " left" : c.align == kCaptionRight ? " right" : "";
        std::string spanStyle = c.italic ? "text italic" : "text";
        if (int r, g, b; captionColour(c, r, g, b)) {
            char hex[16];
            std::snprintf(hex, sizeof hex, "#%02x%02x%02x", r, g, b);
            spanStyle += " " + colours[hex];
        }
        div += "      <p xml:id=\"sub" + std::to_string(++n) + "\" begin=\"" + ttmlClock(double(c.start) / f) + "\" end=\"" +
               ttmlClock(double(c.end) / f) + "\" region=\"" + region + "\" style=\"paragraph" + align + "\"><span style=\"" + spanStyle +
               "\">" + body + "</span></p>\n";
    }
    // (a div holds one paragraph at least: with no captions, an empty body)
    out += n ? "  <body>\n    <div>\n" + div + "    </div>\n  </body>\n</tt>\n" : std::string("  <body/>\n</tt>\n");
    return out;
}

bool parseTtml(const std::string& text, Rational fps, std::vector<Caption>& out, std::string* error) {
    const double f = frameRate(fps, 30);
    QXmlStreamReader x(QByteArray(text.data(), qsizetype(text.size())));
    x.setNamespaceProcessing(false);
    double rate = 30, sub = 1, ticks = 1;
    bool tickSet = false;
    struct Span {
        double begin, end;
        QString region;  // the region its content goes to (inherited)
        int align;       // its text alignment (inherited), -1 if none was given
        bool italic;     // in italics (inherited)
        QString colour;  // its text's colour, "#rrggbb" (inherited), "" if none was given
    };
    std::vector<Span> stack;
    bool inP = false;
    QString buf;
    double pBegin = 0, pEnd = 0;
    int italicText = 0, uprightText = 0;  // the paragraph's letters each way
    Caption placed;  // the paragraph's place
    // Where each region puts text (the third of the frame it lands in) and each style's alignment.
    std::map<QString, int> regionPlace, regionAlign, styleAlign;
    std::map<QString, bool> styleItalic;
    std::map<QString, QString> styleColour;
    QString pColour;  // the colour of the paragraph's first text
    // (#rgb, #rrggbb or #rrggbbaa as #rrggbb; "" for anything else)
    auto hexColour = [](const QString& v) -> QString {
        QString t = v.trimmed().toLower();
        if (!t.startsWith('#')) return {};
        if (t.size() == 4) t = QStringLiteral("#") + t[1] + t[1] + t[2] + t[2] + t[3] + t[3];
        return t.size() == 7 || t.size() == 9 ? t.left(7) : QString();
    };
    auto alignOf = [](const QString& v) {
        if (v == QStringLiteral("left") || v == QStringLiteral("start")) return int(kCaptionLeft);
        if (v == QStringLiteral("right") || v == QStringLiteral("end")) return int(kCaptionRight);
        return v.isEmpty() ? -1 : int(kCaptionCentre);
    };
    auto percent = [](const QString& pair, int i) {
        const QStringList v = pair.split(' ', Qt::SkipEmptyParts);
        return i < v.size() && v[i].endsWith('%') ? v[i].chopped(1).toDouble() : -1.0;
    };
    bool sawTt = false;
    std::vector<Caption> caps;
    while (!x.atEnd()) {
        x.readNext();
        if (x.isStartElement()) {
            const QString name = local(x.qualifiedName());
            const QXmlStreamAttributes a = x.attributes();
            if (name == QStringLiteral("tt")) {
                sawTt = true;
                if (const QString v = attr(a, "frameRate"); !v.isEmpty()) rate = std::max(1.0, v.toDouble());
                if (const QString v = attr(a, "frameRateMultiplier"); !v.isEmpty()) {
                    const QStringList nd = v.split(' ', Qt::SkipEmptyParts);
                    if (nd.size() == 2 && nd[1].toDouble() > 0) rate *= nd[0].toDouble() / nd[1].toDouble();
                }
                if (const QString v = attr(a, "subFrameRate"); !v.isEmpty()) sub = std::max(1.0, v.toDouble());
                if (const QString v = attr(a, "tickRate"); !v.isEmpty()) ticks = std::max(1.0, v.toDouble()), tickSet = true;
                if (!tickSet && !attr(a, "frameRate").isEmpty()) ticks = rate * sub;
            }
            // Times nest: an element's begin and end count from its parent's begin.
            const double parentBegin = stack.empty() ? 0 : stack.back().begin;
            const double parentEnd = stack.empty() ? std::numeric_limits<double>::infinity() : stack.back().end;
            const QString b = attr(a, "begin"), e = attr(a, "end"), d = attr(a, "dur");
            const double tb = b.isEmpty() ? 0 : ttmlTime(b, rate, sub, ticks);
            const double begin = parentBegin + std::max(0.0, tb);
            double end = parentEnd;
            if (!e.isEmpty() && ttmlTime(e, rate, sub, ticks) >= 0) end = std::min(parentEnd, parentBegin + ttmlTime(e, rate, sub, ticks));
            else if (!d.isEmpty() && ttmlTime(d, rate, sub, ticks) >= 0) end = std::min(parentEnd, begin + ttmlTime(d, rate, sub, ticks));
            const QString id = attr(a, "id");
            if (name == QStringLiteral("region") && !id.isEmpty()) {
                const double y = percent(attr(a, "origin"), 1), h = percent(attr(a, "extent"), 1);
                if (y >= 0) {
                    const QString display = attr(a, "displayAlign");
                    const double at = display == QStringLiteral("after")    ? y + std::max(0.0, h)
                                      : display == QStringLiteral("center") ? y + std::max(0.0, h) / 2
                                                                            : y;
                    regionPlace[id] = at < 33 ? kCaptionTop : at < 67 ? kCaptionMiddle : kCaptionBottom;
                }
                if (const int al = alignOf(attr(a, "textAlign")); al >= 0) regionAlign[id] = al;
            } else if (name == QStringLiteral("style") && !id.isEmpty()) {
                if (const int al = alignOf(attr(a, "textAlign")); al >= 0) styleAlign[id] = al;
                if (const QString v = attr(a, "fontStyle"); !v.isEmpty()) styleItalic[id] = v == QStringLiteral("italic") || v == QStringLiteral("oblique");
                if (const QString v = hexColour(attr(a, "color")); !v.isEmpty()) styleColour[id] = v;
            }
            Span span{begin, end, stack.empty() ? QString() : stack.back().region, stack.empty() ? -1 : stack.back().align,
                      !stack.empty() && stack.back().italic, stack.empty() ? QString() : stack.back().colour};
            if (const QString r = attr(a, "region"); !r.isEmpty()) span.region = r;
            for (const QString& st : attr(a, "style").split(' ', Qt::SkipEmptyParts)) {
                if (auto it = styleAlign.find(st); it != styleAlign.end()) span.align = it->second;
                if (auto it = styleItalic.find(st); it != styleItalic.end()) span.italic = it->second;
                if (auto it = styleColour.find(st); it != styleColour.end()) span.colour = it->second;
            }
            if (const QString v = hexColour(attr(a, "color")); !v.isEmpty() && name != QStringLiteral("style") && name != QStringLiteral("region"))
                span.colour = v;
            if (const int al = alignOf(attr(a, "textAlign")); al >= 0) span.align = al;
            if (const QString v = attr(a, "fontStyle"); !v.isEmpty()) span.italic = v == QStringLiteral("italic") || v == QStringLiteral("oblique");
            stack.push_back(span);
            if (name == QStringLiteral("p")) {
                inP = true;
                buf.clear();
                italicText = uprightText = 0;
                pColour.clear();
                pBegin = begin;
                pEnd = end;
                placed = {};
                if (auto it = regionPlace.find(span.region); it != regionPlace.end()) placed.vertical = it->second;
                int al = span.align;
                if (al < 0)
                    if (auto it = regionAlign.find(span.region); it != regionAlign.end()) al = it->second;
                if (al >= 0) placed.align = al;
            } else if (name == QStringLiteral("br") && inP) {
                buf += '\n';
            }
        } else if (x.isCharacters() && inP) {
            QString t = x.text().toString();
            t.replace('\n', ' ').replace('\t', ' ').replace('\r', ' ');
            buf += t;
            (!stack.empty() && stack.back().italic ? italicText : uprightText) += int(t.trimmed().size());
            if (pColour.isEmpty() && !t.trimmed().isEmpty() && !stack.empty()) pColour = stack.back().colour;
        } else if (x.isEndElement()) {
            if (!stack.empty()) stack.pop_back();
            if (local(x.qualifiedName()) == QStringLiteral("p") && inP) {
                inP = false;
                QStringList lines;
                for (const QString& l : buf.split('\n'))
                    if (const QString s = l.simplified(); !s.isEmpty()) lines << s;
                if (!lines.isEmpty() && std::isfinite(pEnd) && pEnd > pBegin) {
                    Caption c = placed;
                    c.start = toFrames(pBegin, f);
                    c.end = toFrames(pEnd, f);
                    c.text = lines.join('\n').toStdString();
                    c.italic = italicText > 0 && uprightText == 0;
                    c.colour = pColour.toStdString();
                    caps.push_back(std::move(c));
                }
            }
        }
    }
    // A caption's own colour is one other than the track's: the colour of the text style Montage writes (TTML's
    // "caption", EBU-TT-D's "text"), else the one most captions have.
    std::string usual;
    if (auto it = styleColour.find(QStringLiteral("text")); it != styleColour.end()) usual = it->second.toStdString();
    else if (auto at = styleColour.find(QStringLiteral("caption")); at != styleColour.end()) usual = at->second.toStdString();
    else {
        std::map<std::string, int> uses;
        for (const Caption& c : caps) ++uses[c.colour];
        for (const auto& [colourOf, n] : uses)
            if (n > uses[usual] || (n == uses[usual] && colourOf < usual)) usual = colourOf;
    }
    for (Caption& c : caps)
        if (c.colour == usual) c.colour.clear();
    normalizeCaptions(caps);
    if (caps.empty()) {
        if (error)
            *error = x.hasError() ? "The TTML file is not well-formed: " + x.errorString().toStdString()
                     : sawTt     ? "No timed captions found in the TTML file"
                                 : "Not a TTML file";
        return false;
    }
    out = std::move(caps);
    return true;
}

// ---- EBU STL (Tech 3264) -----------------------------------------------------------

namespace {

// ISO 6937 (the Latin character code table 00): the characters above 0xA0 that are not accented letters.
const std::map<char32_t, uint8_t>& iso6937Specials() {
    static const std::map<char32_t, uint8_t> m = {
        {U'¡', 0xA1}, {U'¢', 0xA2}, {U'£', 0xA3}, {U'¥', 0xA5}, {U'§', 0xA7}, {U'¤', 0xA8}, {U'‘', 0xA9}, {U'“', 0xAA},
        {U'«', 0xAB}, {U'←', 0xAC}, {U'↑', 0xAD}, {U'→', 0xAE}, {U'↓', 0xAF}, {U'°', 0xB0}, {U'±', 0xB1}, {U'²', 0xB2},
        {U'³', 0xB3}, {U'×', 0xB4}, {U'µ', 0xB5}, {U'¶', 0xB6}, {U'·', 0xB7}, {U'÷', 0xB8}, {U'’', 0xB9}, {U'”', 0xBA},
        {U'»', 0xBB}, {U'¼', 0xBC}, {U'½', 0xBD}, {U'¾', 0xBE}, {U'¿', 0xBF}, {U'―', 0xD0}, {U'—', 0xD0}, {U'¹', 0xD1},
        {U'®', 0xD2}, {U'©', 0xD3}, {U'™', 0xD4}, {U'♪', 0xD5}, {U'¬', 0xD6}, {U'¦', 0xD7}, {U'⅛', 0xDC}, {U'⅜', 0xDD},
        {U'⅝', 0xDE}, {U'⅞', 0xDF}, {U'Ω', 0xE0}, {U'Æ', 0xE1}, {U'Đ', 0xE2}, {U'ª', 0xE3}, {U'Ħ', 0xE4}, {U'Ĳ', 0xE6},
        {U'Ŀ', 0xE7}, {U'Ł', 0xE8}, {U'Ø', 0xE9}, {U'Œ', 0xEA}, {U'º', 0xEB}, {U'Þ', 0xEC}, {U'Ŧ', 0xED}, {U'Ŋ', 0xEE},
        {U'ŉ', 0xEF}, {U'ĸ', 0xF0}, {U'æ', 0xF1}, {U'đ', 0xF2}, {U'ð', 0xF3}, {U'ħ', 0xF4}, {U'ı', 0xF5}, {U'ĳ', 0xF6},
        {U'ŀ', 0xF7}, {U'ł', 0xF8}, {U'ø', 0xF9}, {U'œ', 0xFA}, {U'ß', 0xFB}, {U'þ', 0xFC}, {U'ŧ', 0xFD}, {U'ŋ', 0xFE},
    };
    return m;
}

// The non-spacing diacritics, sent before the letter they go on.
const std::map<char32_t, uint8_t>& iso6937Diacritics() {
    static const std::map<char32_t, uint8_t> m = {
        {0x300, 0xC1}, {0x301, 0xC2}, {0x302, 0xC3}, {0x303, 0xC4}, {0x304, 0xC5}, {0x306, 0xC6}, {0x307, 0xC7},
        {0x308, 0xC8}, {0x30A, 0xCA}, {0x327, 0xCB}, {0x30B, 0xCD}, {0x328, 0xCE}, {0x30C, 0xCF},
    };
    return m;
}

std::string toIso6937(const QString& text) {
    std::string out;
    for (uint u : text.toUcs4()) {
        if (u >= 0x20 && u < 0x7f) {
            out += char(u);
            continue;
        }
        if (auto it = iso6937Specials().find(char32_t(u)); it != iso6937Specials().end()) {
            out += char(it->second);
            continue;
        }
        if (u == 0x2013) {
            out += '-';
            continue;
        }
        if (u == 0x2026) {
            out += "...";
            continue;
        }
        // An accented letter: its diacritic, then the letter.
        const char32_t one = char32_t(u);
        const QList<uint> d = QString::fromUcs4(&one, 1).normalized(QString::NormalizationForm_D).toUcs4();
        if (d.size() == 2 && d[0] < 0x7f)
            if (auto it = iso6937Diacritics().find(char32_t(d[1])); it != iso6937Diacritics().end()) {
                out += char(it->second);
                out += char(d[0]);
                continue;
            }
        if (!d.isEmpty() && d[0] >= 0x20 && d[0] < 0x7f) out += char(d[0]);  // the letter without what it cannot carry
    }
    return out;
}

QString fromIso6937(const std::string& bytes) {
    QString out;
    for (size_t i = 0; i < bytes.size(); ++i) {
        const uint8_t c = uint8_t(bytes[i]);
        if (c == 0x8A) {
            out += '\n';
        } else if (c >= 0x20 && c < 0x7f) {
            out += QChar(char16_t(c));
        } else if (c >= 0xC1 && c <= 0xCF && i + 1 < bytes.size()) {
            // A diacritic on the next letter.
            char32_t mark = 0;
            for (const auto& [m, b] : iso6937Diacritics())
                if (b == c) mark = m;
            const uint8_t base = uint8_t(bytes[++i]);
            if (base >= 0x20 && base < 0x7f) {
                const char32_t pair[2] = {char32_t(base), mark};
                out += mark ? QString::fromUcs4(pair, 2).normalized(QString::NormalizationForm_C) : QString(QChar(char16_t(base)));
            }
        } else if (c >= 0xA0) {
            if (c == 0xA4) out += '$';
            else if (c == 0xA6) out += '#';
            else
                for (const auto& [u, b] : iso6937Specials())
                    if (b == c) {
                        out += QString::fromUcs4(&u, 1);
                        break;
                    }
        }
        // Teletext controls (0x00-0x1f), styles (0x80-0x85) and unused space (0x8f) are not text.
    }
    return out;
}

// EBU's language codes (Tech 3264 appendix 3) for ISO 639-1 codes.
const std::map<std::string, std::string>& ebuLanguages() {
    static const std::map<std::string, std::string> m = {
        {"sq", "01"}, {"br", "02"}, {"ca", "03"}, {"hr", "04"}, {"cy", "05"}, {"cs", "06"}, {"da", "07"}, {"de", "08"},
        {"en", "09"}, {"es", "0A"}, {"eo", "0B"}, {"et", "0C"}, {"eu", "0D"}, {"fo", "0E"}, {"fr", "0F"}, {"fy", "10"},
        {"ga", "11"}, {"gd", "12"}, {"gl", "13"}, {"is", "14"}, {"it", "15"}, {"la", "17"}, {"lv", "18"}, {"lb", "19"},
        {"lt", "1A"}, {"hu", "1B"}, {"mt", "1C"}, {"nl", "1D"}, {"no", "1E"}, {"nb", "1E"}, {"nn", "1E"}, {"oc", "1F"},
        {"pl", "20"}, {"pt", "21"}, {"ro", "22"}, {"rm", "23"}, {"sr", "24"}, {"sk", "25"}, {"sl", "26"}, {"fi", "27"},
        {"sv", "28"}, {"tr", "29"},
    };
    return m;
}

std::string stlTimecodeText(int64_t frames, int rate) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%02lld%02lld%02lld%02lld", static_cast<long long>(frames / (3600LL * rate) % 100),
                  static_cast<long long>(frames / (60LL * rate) % 60), static_cast<long long>(frames / rate % 60),
                  static_cast<long long>(frames % rate));
    return buf;
}

void putTimecode(std::string& block, size_t at, int64_t frames, int rate) {
    block[at] = char(frames / (3600LL * rate) % 100);
    block[at + 1] = char(frames / (60LL * rate) % 60);
    block[at + 2] = char(frames / rate % 60);
    block[at + 3] = char(frames % rate);
}

}  // namespace

std::string captionsToStl(const std::vector<Caption>& captions, Rational fps, const std::string& language, const std::string& title) {
    const double f = frameRate(fps, 25);
    const int rate = (std::fabs(f - 25) < 0.5 || std::fabs(f - 50) < 0.5) ? 25 : 30;
    auto stlFrames = [&](FrameTime t) { return int64_t(roundedNumber(double(t) / f * rate)); };
    // The subtitles' text fields: centred double-height teletext lines, up to three of 35 characters.
    struct Sub {
        int64_t in, out;
        int lines;
        std::string tf;
        int vertical, align;
    };
    std::vector<Sub> subs;
    for (const Caption& c : captions) {
        QStringList lines = captionLines(c.text);
        if (lines.isEmpty() || c.end <= c.start) continue;
        // A caption's own colour as the nearest teletext colour (an alphanumeric colour code before the text, which
        // takes a cell of the row: a character fewer to a line).
        static const std::vector<NamedColour> teletext = {{"\x01", 255, 0, 0},   {"\x02", 0, 255, 0},   {"\x03", 255, 255, 0},
                                                          {"\x04", 0, 0, 255},   {"\x05", 255, 0, 255}, {"\x06", 0, 255, 255},
                                                          {"", 255, 255, 255}};
        std::string colour;
        if (int r, g, b; captionColour(c, r, g, b)) colour = nearestColour(r, g, b, teletext);
        const int most = colour.empty() ? 35 : 34;
        if (lines.size() > 3 || std::any_of(lines.begin(), lines.end(), [most](const QString& l) { return l.size() > most; }))
            lines = captionLines(wrapCaptionText(lines.join(' ').toStdString(), most, 3));
        while (lines.size() > 3) lines.removeLast();
        std::string tf;
        for (int i = 0; i < lines.size(); ++i) {
            if (i) tf += "\x8A\x8A";
            tf += "\x0D" + colour + "\x0B\x0B" + toIso6937(lines[i]) + "\x0A\x0A";
        }
        subs.push_back({stlFrames(c.start), stlFrames(c.end), int(lines.size()), tf, c.vertical, c.align});
    }
    size_t blocks = 0;
    for (const Sub& s : subs) blocks += std::max<size_t>(1, (s.tf.size() + 111) / 112);

    std::string gsi(1024, ' ');
    auto field = [&gsi](size_t at, size_t len, std::string v) {
        v.resize(len, ' ');
        gsi.replace(at, len, v);
    };
    auto number = [](size_t v, int width) {
        char buf[16];
        std::snprintf(buf, sizeof buf, "%0*zu", width, v);
        return std::string(buf);
    };
    const QString today = QDate::currentDate().toString(QStringLiteral("yyMMdd"));
    std::string lang = "00";
    if (auto it = ebuLanguages().find(language.substr(0, 2)); it != ebuLanguages().end()) lang = it->second;
    const std::string name = toIso6937(QString::fromStdString(title));
    field(0, 3, "850");                                  // code page of the GSI block
    field(3, 8, rate == 25 ? "STL25.01" : "STL30.01");   // disk format
    field(11, 1, "1");                                   // display standard: level-1 teletext
    field(12, 2, "00");                                  // character code table: Latin
    field(14, 2, lang);                                  // language
    field(16, 32, name);                                 // original programme title
    field(80, 32, name);                                 // translated programme title
    field(224, 6, today.toStdString());                  // creation date
    field(230, 6, today.toStdString());                  // revision date
    field(236, 2, "00");                                 // revision number
    field(238, 5, number(blocks, 5));                    // TTI blocks
    field(243, 5, number(subs.size(), 5));               // subtitles
    field(248, 3, "001");                                // subtitle groups
    field(251, 2, "40");                                 // characters per row
    field(253, 2, "23");                                 // rows
    field(255, 1, "1");                                  // time codes are for intended use
    field(256, 8, "00000000");                           // start of programme
    field(264, 8, stlTimecodeText(subs.empty() ? 0 : subs.front().in, rate));  // first in-cue
    field(272, 1, "1");                                  // disks
    field(273, 1, "1");                                  // this disk
    std::string out = gsi;
    for (size_t n = 0; n < subs.size(); ++n) {
        const Sub& s = subs[n];
        const size_t parts = std::max<size_t>(1, (s.tf.size() + 111) / 112);
        for (size_t k = 0; k < parts; ++k) {
            std::string tti(128, '\0');
            tti[0] = 0;  // subtitle group
            tti[1] = char(n & 0xff);
            tti[2] = char((n >> 8) & 0xff);
            tti[3] = char(k + 1 == parts ? 0xFF : k);  // extension block number
            tti[4] = 0;                                // cumulative status: none
            putTimecode(tti, 5, s.in, rate);
            putTimecode(tti, 9, s.out, rate);
            // Vertical position: the bottom rows (or the top, or the middle), each line double height.
            tti[13] = char(s.vertical == kCaptionTop      ? 1
                           : s.vertical == kCaptionMiddle ? 12 - (s.lines - 1)
                                                          : std::max(1, 22 - 2 * (s.lines - 1)));
            tti[14] = char(s.align == kCaptionLeft ? 1 : s.align == kCaptionRight ? 3 : 2);  // justification
            tti[15] = 0;                                          // not a comment
            std::string tf = s.tf.substr(k * 112, 112);
            tf.resize(112, '\x8F');
            tti.replace(16, 112, tf);
            out += tti;
        }
    }
    return out;
}

bool parseStl(const std::string& data, Rational fps, std::vector<Caption>& out, std::string* error) {
    if (data.size() < 1024 || data.compare(3, 3, "STL") != 0) {
        if (error) *error = "Not an EBU STL file";
        return false;
    }
    const double f = frameRate(fps, 25);
    int rate = std::atoi(data.substr(6, 2).c_str());
    if (rate <= 0 || rate > 60) rate = 25;
    const bool latin = data.substr(12, 2) == "00" || data.substr(12, 2) == "  ";
    auto seconds = [rate](const uint8_t* tc) { return tc[0] * 3600.0 + tc[1] * 60.0 + tc[2] + double(tc[3]) / rate; };
    double programmeStart = 0;
    {
        const std::string tcp = data.substr(256, 8);
        if (std::all_of(tcp.begin(), tcp.end(), [](char c) { return c >= '0' && c <= '9'; }))
            programmeStart = std::stoi(tcp.substr(0, 2)) * 3600.0 + std::stoi(tcp.substr(2, 2)) * 60.0 + std::stoi(tcp.substr(4, 2)) +
                             double(std::stoi(tcp.substr(6, 2))) / rate;
    }
    struct Sub {
        double in, out;
        std::string tf;
        int row, justification;
    };
    std::vector<Sub> subs;
    int current = -1;
    bool done = true;
    for (size_t off = 1024; off + 128 <= data.size(); off += 128) {
        const auto* b = reinterpret_cast<const uint8_t*>(data.data() + off);
        const int sn = b[1] | (b[2] << 8);
        const uint8_t ebn = b[3];
        if (ebn == 0xFE || b[15] == 1) continue;  // user data, comments
        if (sn != current || done) {
            subs.push_back({seconds(b + 5), seconds(b + 9), {}, b[13], b[14]});
            current = sn;
        }
        subs.back().tf.append(reinterpret_cast<const char*>(b + 16), 112);
        done = ebn == 0xFF;
    }
    // Times count from the start of programme when the subtitles do.
    double minIn = std::numeric_limits<double>::infinity();
    for (const Sub& s : subs) minIn = std::min(minIn, s.in);
    const double zero = (programmeStart > 0 && minIn >= programmeStart) ? programmeStart : 0;
    std::vector<Caption> caps;
    for (const Sub& s : subs) {
        QString text;
        if (latin) {
            text = fromIso6937(s.tf);
        } else {
            for (char c : s.tf) {
                const uint8_t u = uint8_t(c);
                if (u == 0x8A) text += '\n';
                else if (u >= 0x20 && u < 0x7f) text += QChar(char16_t(u));
            }
        }
        QStringList lines;
        for (const QString& l : text.split('\n'))
            if (const QString t = l.simplified(); !t.isEmpty()) lines << t;
        if (lines.isEmpty()) continue;
        Caption c{toFrames(s.in - zero, f), toFrames(s.out - zero, f), lines.join('\n').toStdString(), {}};
        // Rows 0-23: the top few, the middle, the bottom; justification 1 left, 2 centred, 3 right.
        c.vertical = s.row <= 6 ? kCaptionTop : s.row <= 14 ? kCaptionMiddle : kCaptionBottom;
        c.align = s.justification == 1 ? kCaptionLeft : s.justification == 3 ? kCaptionRight : kCaptionCentre;
        caps.push_back(std::move(c));
    }
    normalizeCaptions(caps);
    if (caps.empty()) {
        if (error) *error = "No subtitles found in the STL file";
        return false;
    }
    out = std::move(caps);
    return true;
}

// ---- Advanced SubStation Alpha ---------------------------------------------------

namespace {

std::string assTime(double seconds) {
    const int64_t cs = std::max<int64_t>(0, roundedNumber(seconds * 100));
    char buf[32];
    std::snprintf(buf, sizeof buf, "%lld:%02lld:%02lld.%02lld", static_cast<long long>(cs / 360000), static_cast<long long>(cs / 6000 % 60),
                  static_cast<long long>(cs / 100 % 60), static_cast<long long>(cs % 100));
    return buf;
}

// &HAABBGGRR, alpha 00 opaque.
std::string assColour(double r, double g, double b, double opacity) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "&H%02X%02X%02X%02X", 255 - byte01(opacity), byte01(b), byte01(g), byte01(r));
    return buf;
}

double assSeconds(const QString& s) {
    static const QRegularExpression re(QStringLiteral("^(\\d+):(\\d{1,2}):(\\d{1,2})(?:[.,](\\d+))?$"));
    const auto m = re.match(s.trimmed());
    if (!m.hasMatch()) return -1;
    double t = m.captured(1).toDouble() * 3600 + m.captured(2).toDouble() * 60 + m.captured(3).toDouble();
    if (!m.captured(4).isEmpty()) t += (QStringLiteral("0.") + m.captured(4)).toDouble();
    return t;
}

}  // namespace

std::string captionsToAss(const std::vector<Caption>& captions, Rational fps, const CaptionStyle& style, int width, int height) {
    const double f = frameRate(fps, 30);
    const int W = width > 0 ? width : 1920, H = height > 0 ? height : 1080;
    const int size = std::max(1, int(std::lround(style.size * H)));
    const bool box = style.boxOpacity > 0;
    const std::string text = assColour(style.textR, style.textG, style.textB, 1);
    const std::string back = box ? assColour(style.boxR, style.boxG, style.boxB, style.boxOpacity) : assColour(0, 0, 0, 0.5);
    const std::string outline = box ? back : assColour(style.outlineR, style.outlineG, style.outlineB, 1);
    // Without a box, ASS draws the shadow in the back colour.
    const std::string shadowColour = assColour(0, 0, 0, style.shadowOpacity);
    const int border = box ? std::max(1, int(std::lround(size * 0.15))) : int(std::lround(style.outline * size));
    std::string font = style.font.empty() ? "Sans Serif" : style.font;
    std::replace(font.begin(), font.end(), ',', ' ');
    std::string out = "[Script Info]\n; Written by Montage\nScriptType: v4.00+\nPlayResX: " + std::to_string(W) +
                      "\nPlayResY: " + std::to_string(H) + "\nWrapStyle: 0\nScaledBorderAndShadow: yes\n\n";
    out += "[V4+ Styles]\nFormat: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, "
           "Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, "
           "MarginV, Encoding\n";
    const int shadow = box ? 0 : int(std::lround(style.shadow * size));
    out += "Style: Default," + font + "," + std::to_string(size) + "," + text + "," + text + "," + outline + "," +
           (box || shadow == 0 ? back : shadowColour) + "," + (style.bold ? "-1" : "0") + ",0,0,0,100,100,0,0," + (box ? "3" : "1") + "," +
           std::to_string(border) + "," + std::to_string(shadow) + ",2," +
           std::to_string(W / 20) + "," + std::to_string(W / 20) + "," +
           std::to_string(std::max(0, int(std::lround((1 - style.position) * H)))) + ",1\n\n";
    out += "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";
    for (const Caption& c : captions) {
        const QStringList lines = captionLines(c.text);
        if (lines.isEmpty() || c.end <= c.start) continue;
        QString t = lines.join(QStringLiteral("\\N"));
        if (style.allCaps) t = t.toUpper();  // the line breaks are \N already
        t.replace('{', '(').replace('}', ')');  // braces open override tags
        QString tags;  // italics, and the caption's own colour (blue, green, red)
        if (c.italic) tags += QStringLiteral("\\i1");
        if (int r, g, b; captionColour(c, r, g, b)) tags += QString::asprintf("\\1c&H%02X%02X%02X&", b, g, r);
        if (!tags.isEmpty()) t.prepend(QLatin1Char('{') + tags + QLatin1Char('}'));
        if (const int k = captionKeypad(c); k != 2) t.prepend(QStringLiteral("{\\an%1}").arg(k));
        out += "Dialogue: 0," + assTime(double(c.start) / f) + "," + assTime(double(c.end) / f) + ",Default,,0,0,0,," +
               t.toStdString() + "\n";
    }
    return out;
}

bool parseAss(const std::string& text, Rational fps, std::vector<Caption>& out, std::string* error) {
    const double f = frameRate(fps, 30);
    QString all = QString::fromUtf8(text.data(), qsizetype(text.size()));
    if (all.startsWith(QChar(0xFEFF))) all.remove(0, 1);
    QStringList format = {"layer", "start", "end", "style", "name", "marginl", "marginr", "marginv", "effect", "text"};
    QStringList styleFormat;
    std::map<QString, int> styleKeypad;  // each style's alignment
    std::map<QString, bool> styleItalic;
    bool events = false, styles = false, legacy = false;
    static const QRegularExpression an(QStringLiteral("\\\\(an?)(\\d+)"));
    static const QRegularExpression overrides(QStringLiteral("\\{[^}]*\\}"));
    std::vector<Caption> caps;
    for (QString line : all.split('\n')) {
        line = line.trimmed();
        if (line.startsWith('[')) {
            events = line.compare(QStringLiteral("[Events]"), Qt::CaseInsensitive) == 0;
            styles = line.contains(QStringLiteral("Styles]"), Qt::CaseInsensitive);
            if (styles) legacy = !line.contains('+');  // SSA's [V4 Styles] number alignments their own way
            continue;
        }
        if (styles) {
            if (line.startsWith(QStringLiteral("Format:"), Qt::CaseInsensitive)) {
                styleFormat.clear();
                for (const QString& name : line.mid(7).split(',')) styleFormat << name.trimmed().toLower();
            } else if (line.startsWith(QStringLiteral("Style:"), Qt::CaseInsensitive)) {
                const QStringList v = line.mid(6).split(',');
                const int ni = styleFormat.indexOf(QStringLiteral("name")), ai = styleFormat.indexOf(QStringLiteral("alignment"));
                if (ni >= 0 && ai >= 0 && ai < v.size() && ni < v.size())
                    if (const int k = keypadFromAss(v[ai].trimmed().toInt(), legacy)) styleKeypad[v[ni].trimmed()] = k;
                if (const int ii = styleFormat.indexOf(QStringLiteral("italic")); ni >= 0 && ii >= 0 && ii < v.size() && ni < v.size())
                    styleItalic[v[ni].trimmed()] = v[ii].trimmed().toInt() != 0;
            }
            continue;
        }
        if (!events) continue;
        if (line.startsWith(QStringLiteral("Format:"), Qt::CaseInsensitive)) {
            format.clear();
            for (const QString& name : line.mid(7).split(',')) format << name.trimmed().toLower();
            continue;
        }
        if (!line.startsWith(QStringLiteral("Dialogue:"), Qt::CaseInsensitive)) continue;  // comments, pictures, sounds
        const QString rest = line.mid(9);
        // The text is the last field and may hold commas.
        QStringList fields;
        int from = 0;
        for (int i = 0; i + 1 < format.size(); ++i) {
            const int comma = rest.indexOf(',', from);
            if (comma < 0) break;
            fields << rest.mid(from, comma - from).trimmed();
            from = comma + 1;
        }
        fields << rest.mid(from);
        if (fields.size() != format.size()) continue;
        // (a Format line without a start, end or text field: no event can be read)
        const int si = format.indexOf(QStringLiteral("start")), ei = format.indexOf(QStringLiteral("end")), ti = format.indexOf(QStringLiteral("text"));
        if (si < 0 || ei < 0 || ti < 0) continue;
        const double a = assSeconds(fields[si]);
        const double b = assSeconds(fields[ei]);
        if (a < 0 || b <= a) continue;
        QString t = fields[ti];
        // Its place: the style's, or an alignment tag in the text.
        int keypad = 2;
        bool italic = false;
        if (const int si = format.indexOf(QStringLiteral("style")); si >= 0) {
            const QString style = fields[si].trimmed().remove('*');
            if (auto it = styleKeypad.find(style); it != styleKeypad.end()) keypad = it->second;
            if (auto it = styleItalic.find(style); it != styleItalic.end()) italic = it->second;
        }
        // Italics throughout: the style's, or \i1 before the text with no \i0 after it.
        static const QRegularExpression italicOn(QStringLiteral("^\\{[^}]*\\\\i1[^}]*\\}")), italicOff(QStringLiteral("\\\\i0"));
        if (italicOn.match(t).hasMatch()) italic = true;
        if (t.contains(italicOff)) italic = false;
        for (auto it = overrides.globalMatch(t); it.hasNext();)
            if (const auto m = an.match(it.next().captured()); m.hasMatch())
                if (const int k = keypadFromAss(m.captured(2).toInt(), m.captured(1) == QStringLiteral("a"))) keypad = k;
        t.remove(overrides);
        t.replace(QStringLiteral("\\N"), QStringLiteral("\n")).replace(QStringLiteral("\\n"), QStringLiteral("\n"));
        t.replace(QStringLiteral("\\h"), QStringLiteral(" "));
        QStringList lines;
        for (const QString& l : t.split('\n'))
            if (const QString s = l.simplified(); !s.isEmpty()) lines << s;
        if (lines.isEmpty()) continue;
        Caption c{toFrames(a, f), toFrames(b, f), lines.join('\n').toStdString(), {}};
        setCaptionKeypad(c, keypad);
        c.italic = italic;
        caps.push_back(std::move(c));
    }
    normalizeCaptions(caps);
    if (caps.empty()) {
        if (error) *error = "No dialogue found in the ASS file";
        return false;
    }
    out = std::move(caps);
    return true;
}

// ---- Digital cinema subtitles (ST 428-7) ------------------------------------------------

namespace {

std::string dcstTime(int64_t frames, int rate) {
    rate = std::max(1, rate);
    frames = std::max<int64_t>(0, frames);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02lld:%02lld:%02lld:%02lld", (long long)(frames / (3600LL * rate)), (long long)(frames / (60LL * rate) % 60),
                  (long long)(frames / rate % 60), (long long)(frames % rate));
    return buf;
}

std::string argb(double r, double g, double b) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "FF%02X%02X%02X", byte01(r), byte01(g), byte01(b));
    return buf;
}

}  // namespace

namespace {

// The subtitle list both kinds share: one Font with the track's look, a Subtitle per caption and a Text per line.
// `interop`: Interop DCSubtitle's spelling (Id, Underlined, VAlign and so on, no Direction) and times in 4 ms ticks;
// `indent`, the Font's.
std::string dcstSubtitles(const std::vector<Caption>& captions, const CaptionStyle& style, const DcstInfo& info, bool interop, const std::string& indent) {
    const int rate = std::max(1, info.editRate);
    // ST 428-7 sizes are points of a screen 11 inches high (Interop's the same).
    const int points = std::clamp(int(std::lround(style.size * 11 * 72)), 10, 200);
    const double line = std::clamp(style.size, 0.02, 0.2) * 100 * 1.2;  // percent of the height from line to line
    const double margin = std::clamp((1 - style.position) * 100, 2.0, 40.0);
    std::string effect = "none", effectColour = "FF000000";
    if (style.outline > 0) effect = "border", effectColour = argb(style.outlineR, style.outlineG, style.outlineB);
    else if (style.shadow > 0) effect = "shadow";
    else if (style.boxOpacity > 0) effect = "border", effectColour = argb(style.boxR, style.boxG, style.boxB);
    // Interop's times: HH:MM:SS:TTT in ticks of 4 ms, a frame's start to the nearest tick.
    auto time = [&](int64_t frames) {
        if (!interop) return dcstTime(frames, rate);
        const int64_t ticks = roundedNumber(double(std::max<int64_t>(0, frames)) * 250.0 / rate);
        char buf[32];
        std::snprintf(buf, sizeof buf, "%02lld:%02lld:%02lld:%03lld", (long long)(ticks / 900000), (long long)(ticks / 15000 % 60),
                      (long long)(ticks / 250 % 60), (long long)(ticks % 250));
        return std::string(buf);
    };
    std::string out;
    out += indent + "<Font " + (interop ? "Id" : "ID") + "=\"" + xmlEscape(info.fontId) + "\" Size=\"" + std::to_string(points) + "\" Color=\"" +
           argb(style.textR, style.textG, style.textB) + "\" Effect=\"" + effect + "\" EffectColor=\"" + effectColour +
           "\" Weight=\"" + (style.bold ? "bold" : "normal") + "\" Italic=\"no\" Script=\"normal\"" +
           (interop ? " Underlined=\"no\">\n" : " AspectAdjust=\"1.0\" Underline=\"no\">\n");
    int spot = 0;
    char num[32];
    const std::string fade = interop ? "0" : "00:00:00:00";
    for (const Caption& c : captions) {
        QStringList lines = captionLines(c.text);
        if (lines.isEmpty() || c.end <= c.start) continue;
        if (style.allCaps)
            for (QString& l : lines) l = l.toUpper();
        out += indent + "  <Subtitle SpotNumber=\"" + std::to_string(++spot) + "\" TimeIn=\"" + time(c.start) + "\" TimeOut=\"" + time(c.end) +
               "\" FadeUpTime=\"" + fade + "\" FadeDownTime=\"" + fade + "\">\n";
        const int n = int(lines.size());
        for (int i = 0; i < n; ++i) {
            // Each line's place: counted up from the bottom, down from the top, or around the middle.
            std::string valign;
            double v = 0;
            if (c.vertical == kCaptionTop) valign = "top", v = margin + line * (i + 1);
            else if (c.vertical == kCaptionMiddle) valign = "top", v = 50 + line * (i + 1 - n / 2.0);
            else valign = "bottom", v = margin + line * (n - 1 - i);
            std::snprintf(num, sizeof num, "%.1f", std::clamp(v, 1.0, 99.0));
            const char* va = interop ? "VAlign" : "Valign";
            const char* vp = interop ? "VPosition" : "Vposition";
            const char* ha = interop ? "HAlign" : "Halign";
            const char* hp = interop ? "HPosition" : "Hposition";
            std::string place = std::string(va) + "=\"" + valign + "\" " + vp + "=\"" + num + "\"";
            if (c.align == kCaptionLeft) place += std::string(" ") + ha + "=\"left\" " + hp + "=\"10\"";
            else if (c.align == kCaptionRight) place += std::string(" ") + ha + "=\"right\" " + hp + "=\"10\"";
            else place += std::string(" ") + ha + "=\"center\" " + hp + "=\"0\"";
            const std::string text = xmlEscape(lines[i].toStdString());
            std::string font;
            if (c.italic) font += " Italic=\"yes\"";
            if (int r, g, b; captionColour(c, r, g, b)) font += " Color=\"" + argb(r / 255.0, g / 255.0, b / 255.0) + "\"";
            out += indent + "    <Text " + place + (interop ? "" : " Direction=\"ltr\"") + ">" +
                   (font.empty() ? text : "<Font" + font + ">" + text + "</Font>") + "</Text>\n";
        }
        out += indent + "  </Subtitle>\n";
    }
    out += indent + "</Font>\n";
    return out;
}

}  // namespace

std::string captionsToDcst(const std::vector<Caption>& captions, const CaptionStyle& style, const DcstInfo& info) {
    const int rate = std::max(1, info.editRate);
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<SubtitleReel xmlns=\"http://www.smpte-ra.org/schemas/428-7/2014/DCST\">\n";  // one namespace only (Bv2.1)
    out += "  <Id>urn:uuid:" + xmlEscape(info.id) + "</Id>\n";
    out += "  <ContentTitleText>" + xmlEscape(info.title.empty() ? "Untitled" : info.title) + "</ContentTitleText>\n";
    if (!info.annotation.empty()) out += "  <AnnotationText>" + xmlEscape(info.annotation) + "</AnnotationText>\n";
    out += "  <IssueDate>" + xmlEscape(info.issueDate) + "</IssueDate>\n";
    out += "  <ReelNumber>" + std::to_string(std::max(1, info.reel)) + "</ReelNumber>\n";
    out += "  <Language>" + xmlEscape(info.language.empty() ? "en" : info.language) + "</Language>\n";
    out += "  <EditRate>" + std::to_string(rate) + " 1</EditRate>\n";
    out += "  <TimeCodeRate>" + std::to_string(rate) + "</TimeCodeRate>\n";
    out += "  <StartTime>00:00:00:00</StartTime>\n";
    out += "  <LoadFont ID=\"" + xmlEscape(info.fontId) + "\">urn:uuid:" + xmlEscape(info.fontUuid) + "</LoadFont>\n";
    out += "  <SubtitleList>\n";
    out += dcstSubtitles(captions, style, info, false, "    ");
    out += "  </SubtitleList>\n</SubtitleReel>\n";
    return out;
}

std::string captionsToInteropSubtitle(const std::vector<Caption>& captions, const CaptionStyle& style, const DcstInfo& info,
                                      const std::string& fontFile) {
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<DCSubtitle Version=\"1.0\">\n";
    out += "  <SubtitleID>" + xmlEscape(info.id) + "</SubtitleID>\n";
    out += "  <MovieTitle>" + xmlEscape(info.title.empty() ? "Untitled" : info.title) + "</MovieTitle>\n";
    out += "  <ReelNumber>" + std::to_string(std::max(1, info.reel)) + "</ReelNumber>\n";
    out += "  <Language>" + xmlEscape(info.language.empty() ? "en" : info.language) + "</Language>\n";
    out += "  <LoadFont Id=\"" + xmlEscape(info.fontId) + "\" URI=\"" + xmlEscape(fontFile) + "\"/>\n";
    out += dcstSubtitles(captions, style, info, true, "  ");
    out += "</DCSubtitle>\n";
    return out;
}

bool parseDcst(const std::string& xml, Rational fps, std::vector<Caption>& out, std::string* error, DcstInfo* info) {
    const double f = frameRate(fps, 24);
    QXmlStreamReader x(QByteArray(xml.data(), qsizetype(xml.size())));
    bool interop = false, sawRoot = false;
    int rate = 24;
    double start = 0;  // seconds
    DcstInfo got;
    // SMPTE: HH:MM:SS:EE at TimeCodeRate; Interop: HH:MM:SS:TTT in 4 ms ticks (or HH:MM:SS.sss).
    auto seconds = [&](const QString& t) -> double {
        const QStringList p = t.trimmed().split(':');
        if (p.size() == 3 && p[2].contains('.')) return p[0].toDouble() * 3600 + p[1].toDouble() * 60 + p[2].toDouble();
        if (p.size() != 4) return -1;
        const double whole = p[0].toDouble() * 3600 + p[1].toDouble() * 60 + p[2].toDouble();
        return whole + (interop ? p[3].toDouble() / 250 : p[3].toDouble() / std::max(1, rate));
    };
    struct Open {
        bool italic;
    };
    std::vector<Open> fonts;  // the Font elements open around here
    std::vector<Caption> caps;
    Caption cur;
    bool inSubtitle = false, inText = false;
    QString textBuf, element;
    int italicChars = 0, uprightChars = 0;
    QStringList lines;
    int topLine = -1;  // the first line's place, for the caption's
    while (!x.atEnd()) {
        x.readNext();
        if (x.isStartElement()) {
            const QString name = x.name().toString();
            const QXmlStreamAttributes a = x.attributes();
            auto at = [&](const char* n) {
                for (const auto& attr : a)
                    if (attr.name().compare(QLatin1String(n), Qt::CaseInsensitive) == 0) return attr.value().toString();
                return QString();
            };
            element = name;
            if (!sawRoot) {
                sawRoot = true;
                interop = name == QStringLiteral("DCSubtitle");
                if (!interop && name != QStringLiteral("SubtitleReel")) break;
            } else if (name == QStringLiteral("Font")) {
                const QString it = at("Italic");
                fonts.push_back({it.isEmpty() ? (!fonts.empty() && fonts.back().italic) : it == QStringLiteral("yes")});
            } else if (name == QStringLiteral("Subtitle")) {
                cur = {};
                const double a0 = seconds(at("TimeIn")), b0 = seconds(at("TimeOut"));
                inSubtitle = a0 >= 0 && b0 > a0;
                cur.start = toFrames(std::max(0.0, a0 - start), f);
                cur.end = toFrames(std::max(0.0, b0 - start), f);
                lines.clear();
                italicChars = uprightChars = 0;
                topLine = -1;
            } else if (name == QStringLiteral("Text") && inSubtitle) {
                inText = true;
                textBuf.clear();
                if (topLine < 0) {
                    topLine = 1;
                    const QString v = at("Valign"), h = at("Halign");
                    const double pos = at("Vposition").toDouble();
                    if (v == QStringLiteral("top")) cur.vertical = pos >= 33 ? kCaptionMiddle : kCaptionTop;
                    else if (v == QStringLiteral("center")) cur.vertical = kCaptionMiddle;
                    else cur.vertical = pos >= 33 ? kCaptionMiddle : kCaptionBottom;
                    cur.align = h == QStringLiteral("left") ? kCaptionLeft : h == QStringLiteral("right") ? kCaptionRight : kCaptionCentre;
                }
            } else if (name == QStringLiteral("LoadFont")) {
                got.fontId = (interop ? at("Id") : at("ID")).toStdString();
            }
        } else if (x.isCharacters()) {
            if (inText) {
                const QString t = x.text().toString();
                textBuf += t;
                (!fonts.empty() && fonts.back().italic ? italicChars : uprightChars) += int(t.trimmed().size());
            } else if (element == QStringLiteral("TimeCodeRate")) {
                rate = std::max(1, x.text().toString().trimmed().toInt());
            } else if (element == QStringLiteral("EditRate") && !x.text().trimmed().isEmpty()) {
                got.editRate = std::max(1, x.text().toString().trimmed().section(' ', 0, 0).toInt());
            } else if (element == QStringLiteral("StartTime") && !x.text().trimmed().isEmpty()) {
                start = std::max(0.0, seconds(x.text().toString()));
            } else if ((element == QStringLiteral("Id") || element == QStringLiteral("SubtitleID")) && !x.text().trimmed().isEmpty()) {
                got.id = x.text().toString().trimmed().remove(QStringLiteral("urn:uuid:")).toStdString();
            } else if (element == QStringLiteral("Language") && !x.text().trimmed().isEmpty()) {
                got.language = x.text().toString().trimmed().toStdString();
            } else if ((element == QStringLiteral("ContentTitleText") || element == QStringLiteral("MovieTitle")) && !x.text().trimmed().isEmpty()) {
                got.title = x.text().toString().trimmed().toStdString();
            } else if (element == QStringLiteral("LoadFont") && !x.text().trimmed().isEmpty()) {
                got.fontUuid = x.text().toString().trimmed().remove(QStringLiteral("urn:uuid:")).toStdString();
            }
        } else if (x.isEndElement()) {
            const QString name = x.name().toString();
            element.clear();
            if (name == QStringLiteral("Font") && !fonts.empty()) fonts.pop_back();
            else if (name == QStringLiteral("Text") && inText) {
                inText = false;
                if (const QString l = textBuf.simplified(); !l.isEmpty()) lines << l;
            } else if (name == QStringLiteral("Subtitle") && inSubtitle) {
                inSubtitle = false;
                if (!lines.isEmpty()) {
                    // Lines placed from the top come in order down the screen; from the bottom, the same.
                    cur.text = lines.join('\n').toStdString();
                    cur.italic = italicChars > 0 && uprightChars == 0;
                    caps.push_back(cur);
                }
            }
        }
    }
    if (!sawRoot || x.hasError()) {
        if (error) *error = x.hasError() ? "The subtitle file is not well-formed: " + x.errorString().toStdString() : "Not a DCP subtitle file";
        return false;
    }
    normalizeCaptions(caps);
    if (caps.empty()) {
        if (error) *error = "No subtitles found in the DCP subtitle file";
        return false;
    }
    if (info) *info = got;
    out = std::move(caps);
    return true;
}

// ---- By extension ------------------------------------------------------------------

namespace {
std::string formatOf(std::string ext) {
    if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (ext == "xml" || ext == "dfxp" || ext == "imsc" || ext == "ttml") return "ttml";
    if (ext == "ssa" || ext == "ass") return "ass";
    if (ext == "srt" || ext == "vtt" || ext == "scc" || ext == "stl" || ext == "mcc") return ext;
    if (ext == "ebu-tt-d" || ext == "ebuttd") return "ebuttd";
    if (ext == "imsc-1.3" || ext == "imsc13") return "imsc13";
    return {};
}
}  // namespace

bool captionFormatKnown(const std::string& extension) { return !formatOf(extension).empty(); }

std::string exportCaptions(const CaptionTrack& track, const Sequence& seq, const std::string& extension, const EbuTtDMetadata* ebu) {
    const std::string f = formatOf(extension);
    if (f == "srt") return captionsToSrt(track.captions, seq.fps);
    if (f == "vtt") return captionsToVtt(track.captions, seq.fps);
    if (f == "scc") return captionsToScc(track.captions, seq.fps);
    if (f == "mcc") return captionsToMcc(track.captions, seq.fps, track.style);
    if (f == "ttml") return captionsToTtml(track.captions, seq.fps, track.language, track.style);
    if (f == "ebuttd") return captionsToEbuTtD(track.captions, seq.fps, track.language, track.style, ebu ? *ebu : ebuTtDMetadataFor(seq));
    if (f == "imsc13") return captionsToImsc13(track.captions, seq.fps, track.language, track.style, seq.width, seq.height);
    if (f == "stl") return captionsToStl(track.captions, seq.fps, track.language, seq.name);
    if (f == "ass") return captionsToAss(track.captions, seq.fps, track.style, seq.width, seq.height);
    return {};
}

}  // namespace montage
