#include "VectorLayers.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <algorithm>
#include <cmath>
#include <set>

#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/Numbers.h"
#include "media/Decoder.h"
#include "media/Pdf.h"
#include "render/ShapeLayers.h"

namespace montage {

namespace {

QString lowerSuffix(const std::string& path) { return QFileInfo(QString::fromStdString(path)).suffix().toLower(); }

// Where things are in an SVG's text: its layers (the drawn elements at its top) and its text elements.
struct SvgPiece {
    qsizetype start = 0, tagEnd = 0, end = 0;  // the element, and where its start tag ends
    std::string name;
    bool hidden = false;
};
struct SvgPieces {
    std::vector<SvgPiece> layers, texts;
};

bool drawnElement(const QStringView name) {
    static const std::set<QString> drawn = {"g", "path", "rect", "circle", "ellipse", "line", "polyline", "polygon",
                                            "text", "image", "use", "switch", "a"};
    return drawn.count(name.toString()) > 0;
}

bool hiddenByStyle(const QXmlStreamAttributes& attrs) {
    if (attrs.value("display").trimmed() == QLatin1String("none") || attrs.value("visibility").trimmed() == QLatin1String("hidden")) return true;
    static const QRegularExpression none(QStringLiteral("(^|;)\\s*(display\\s*:\\s*none|visibility\\s*:\\s*hidden)\\s*(;|$)"));
    return none.match(attrs.value("style").toString()).hasMatch();
}

bool scanSvg(const QString& s, SvgPieces& out, std::string* error) {
    QXmlStreamReader r(s);
    int depth = 0, textDepth = 0;
    SvgPiece layer, text;
    int layerCount = 0;
    while (!r.atEnd()) {
        r.readNext();
        const qsizetype at = r.characterOffset();
        if (r.isStartElement()) {
            ++depth;
            // (where its tag starts: '<' cannot be in an attribute's value)
            const qsizetype start = s.lastIndexOf(QLatin1Char('<') + r.qualifiedName().toString(), at - 1);
            if (depth == 2 && r.prefix().isEmpty() && drawnElement(r.name())) {
                layer = SvgPiece{start, at, at, {}, hiddenByStyle(r.attributes())};
                ++layerCount;
                QString name;
                for (const QXmlStreamAttribute& a : r.attributes())
                    if (a.qualifiedName() == QLatin1String("inkscape:label")) name = a.value().toString();
                if (name.isEmpty()) name = r.attributes().value("id").toString();
                if (name.isEmpty()) name = QStringLiteral("Layer %1").arg(layerCount);
                layer.name = name.toStdString();
            }
            if (r.name() == QLatin1String("text") && r.prefix().isEmpty() && !textDepth) {
                textDepth = depth;
                text = SvgPiece{start, at, at, {}, false};
            }
        } else if (r.isEndElement()) {
            if (depth == 2 && layer.tagEnd) {
                layer.end = at;
                out.layers.push_back(layer);
                layer = SvgPiece{};
            }
            if (depth == textDepth) {
                text.end = at;
                out.texts.push_back(text);
                textDepth = 0;
            }
            --depth;
        }
    }
    if (r.hasError()) {
        if (error) *error = "Not a readable SVG drawing: " + r.errorString().toStdString();
        return false;
    }
    return true;
}

// The drawing as SVG text: an SVG file as it is, a PDF read into SVG.
bool drawingSvg(const std::string& file, QString& svg, std::string* error) {
    if (lowerSuffix(file) == "pdf") {
        std::string text;
        if (!pdfToSvg(file, text, error)) return false;
        svg = QString::fromStdString(text);
        return true;
    }
    QFile f(QString::fromStdString(file));
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = "Cannot open " + file;
        return false;
    }
    svg = QString::fromUtf8(f.readAll());
    return true;
}

}  // namespace

bool isLayeredVectorFile(const std::string& path) {
    const QString e = lowerSuffix(path);
    return e == "svg" || e == "pdf";
}

bool parseVectorLayerPath(const std::string& path, std::string& file, int& layer) {
    const size_t at = path.rfind("#layer=");
    if (at == std::string::npos || !isLayeredVectorFile(path.substr(0, at))) return false;
    file = path.substr(0, at);
    layer = std::atoi(path.c_str() + at + 7);
    return layer >= 0;
}

std::string vectorLayerPath(const std::string& file, int layer) { return file + "#layer=" + std::to_string(layer); }

bool readVectorLayers(const std::string& file, std::vector<VectorArtLayer>& layers, std::string* error) {
    QString svg;
    SvgPieces pieces;
    if (!drawingSvg(file, svg, error) || !scanSvg(svg, pieces, error)) return false;
    layers.clear();
    for (size_t i = 0; i < pieces.layers.size(); ++i) layers.push_back({int(i), pieces.layers[i].name, !pieces.layers[i].hidden});
    return true;
}

bool vectorLayerSvg(const std::string& file, int layer, bool withoutText, std::string& out, std::string* error) {
    QString svg;
    SvgPieces pieces;
    if (!drawingSvg(file, svg, error) || !scanSvg(svg, pieces, error)) return false;
    if (layer >= int(pieces.layers.size())) {
        if (error) *error = file + " has no layer " + std::to_string(layer + 1);
        return false;
    }
    // What goes, from the end back (so what is before keeps its place): the other layers, the text.
    struct Cut {
        qsizetype start, end;
        QString with;
    };
    std::vector<Cut> cuts;
    for (int i = 0; i < int(pieces.layers.size()); ++i) {
        const SvgPiece& l = pieces.layers[size_t(i)];
        if (layer >= 0 && i != layer) cuts.push_back({l.start, l.end, {}});
        if (i == layer && l.hidden) {
            // Shown on its own, though the file hides it.
            QString tag = svg.mid(l.start, l.tagEnd - l.start);
            static const QRegularExpression attr(QStringLiteral("\\s(display\\s*=\\s*([\"'])\\s*none\\s*\\2|visibility\\s*=\\s*([\"'])\\s*hidden\\s*\\3)"));
            static const QRegularExpression style(QStringLiteral("(display\\s*:\\s*none|visibility\\s*:\\s*hidden)\\s*;?"));
            tag.replace(attr, QString());
            const qsizetype st = tag.indexOf(QRegularExpression(QStringLiteral("\\sstyle\\s*=")));
            if (st >= 0) {
                const qsizetype q = tag.indexOf(QRegularExpression(QStringLiteral("[\"']")), st);
                const qsizetype qe = q >= 0 ? tag.indexOf(tag[q], q + 1) : -1;
                if (qe > q) tag = tag.left(q + 1) + tag.mid(q + 1, qe - q - 1).replace(style, QString()) + tag.mid(qe);
            }
            cuts.push_back({l.start, l.tagEnd, tag});
        }
    }
    if (withoutText)
        for (const SvgPiece& t : pieces.texts) cuts.push_back({t.start, t.end, {}});
    // (Text in a layer that goes, goes with it.)
    std::sort(cuts.begin(), cuts.end(), [](const Cut& a, const Cut& b) { return a.start < b.start; });
    std::vector<Cut> kept;
    for (const Cut& c : cuts)
        if (kept.empty() || c.start >= kept.back().end) kept.push_back(c);
    for (auto it = kept.rbegin(); it != kept.rend(); ++it) svg.replace(it->start, it->end - it->start, it->with);
    out = svg.toStdString();
    return true;
}

std::vector<Id> importVectorLayers(Project& p, const std::string& file, double seconds, std::string* error) {
    std::vector<VectorArtLayer> layers;
    if (!readVectorLayers(file, layers, error)) return {};
    if (layers.empty()) {
        if (error) *error = file + " has no layers";
        return {};
    }
    MediaItem whole;
    if (!probeMedia(file, whole, error)) return {};
    const QFileInfo fi(QString::fromStdString(file));
    const std::string base = fi.completeBaseName().toStdString();
    const std::string bin = base + " Layers";
    if (std::find(p.bins.begin(), p.bins.end(), bin) == p.bins.end()) p.bins.push_back(bin);
    std::vector<Id> made;
    Rational fps{25, 1};
    if (const Sequence* active = p.active()) fps = active->fps;
    Sequence s = makeSequence(p, base, whole.width, whole.height, fps, 0, 1);
    const FrameTime length = std::max<FrameTime>(1, FrameTime(roundedNumber(seconds * fps.toDouble())));
    QTemporaryDir scratch;
    for (const VectorArtLayer& l : layers) {
        MediaItem m;
        m.id = p.newId();
        m.bin = bin;
        if (!probeMedia(vectorLayerPath(file, l.index), m, error)) return {};
        m.name = base + " - " + l.name;
        p.media.push_back(m);
        made.push_back(m.id);
        const int track = int(s.videoTracks.size());
        edit::addTrack(p, s, TrackKind::Video);
        s.videoTracks.back().name = l.name;
        const edit::Result r = edit::placeMedia(p, s, m.id, 0, 0, length, {TrackKind::Video, track}, {TrackKind::Audio, 0}, false);
        if (!r.ok || s.videoTracks[size_t(track)].clips.empty()) {
            if (error) *error = r.error.empty() ? "A layer could not be placed" : r.error;
            return {};
        }
        Clip& c = s.videoTracks[size_t(track)].clips.front();
        c.name = l.name;
        c.enabled = l.visible;
        // Its text: titles on a track right above it.
        std::string svg, why;
        std::vector<SvgText> texts;
        if (scratch.isValid() && vectorLayerSvg(file, l.index, false, svg, &why) && svg.find("<text") != std::string::npos) {
            const QString temp = scratch.filePath(QStringLiteral("layer%1.svg").arg(l.index));
            QFile out(temp);
            if (out.open(QIODevice::WriteOnly)) {
                out.write(QByteArray::fromStdString(svg));
                out.close();
                Effect shapes;
                double w = 0, h = 0;
                importSvgShapes(temp.toStdString(), shapes, w, h, nullptr, nullptr, &texts);
                // (The texts are where they are in the drawing at its size: the sequence's.)
                const double k = w > 0 ? whole.width / w : 1.0;
                for (const SvgText& t : texts) {
                    // Each piece of text a title on a track of its own above the layer (and its text before it).
                    const TrackRef ref = edit::addTrack(p, s, TrackKind::Video);
                    s.videoTracks.back().name = l.name + " text";
                    Clip title = makeGeneratorClip(p, "title", length);
                    const Id id = title.generator.id;
                    title.generator = svgTextTitle(t, k);
                    title.generator.id = id;
                    title.start = 0;
                    title.enabled = l.visible;
                    title.name = QString::fromStdString(t.text).left(40).toStdString();
                    edit::overwrite(p, s, ref, title);
                }
            }
        }
    }
    MediaItem item;
    item.id = p.newId();
    item.kind = MediaKind::Sequence;
    item.name = s.name;
    item.sequenceId = s.id;
    item.hasVideo = true;
    item.width = s.width;
    item.height = s.height;
    item.fps = s.fps;
    item.bin = bin;
    p.sequences.push_back(std::move(s));
    p.media.push_back(item);
    made.push_back(item.id);
    return made;
}

}  // namespace montage
