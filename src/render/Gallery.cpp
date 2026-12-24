#include "Gallery.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <set>
#include <tuple>

#include "ColorSpace.h"
#include "Compositor.h"
#include "media/Exr.h"
#include "media/Jxl.h"
#include "core/GradeGraph.h"
#include "core/GradeVersions.h"
#include "core/History.h"
#include "core/Numbers.h"
#include "core/ProjectIO.h"

namespace montage {

namespace {

QString qs(const std::string& s) { return QString::fromStdString(s); }

// An album's name as a folder: no separators, no leading dot.
bool validAlbum(const std::string& name) {
    const QString n = qs(name).trimmed();
    return !n.isEmpty() && n == qs(name) && !n.startsWith('.') && !n.contains('/') && !n.contains('\\') && n != "..";
}

QJsonObject objectOf(const std::string& json) { return QJsonDocument::fromJson(QByteArray::fromStdString(json)).object(); }

QString stillJson(const std::string& folder, const GalleryStill& s) { return qs(folder) + "/" + qs(s.album) + "/" + qs(s.id) + ".json"; }

bool writeStill(const std::string& folder, const GalleryStill& s, std::string* error) {
    // The grade as a clip of its own (the project file's form), with what a clip does not hold beside it.
    Clip graded;
    graded.effects = s.effects;
    graded.grade = s.graph;
    QJsonArray anchors, shared;
    for (int a : s.anchors) anchors.append(a);
    for (const SharedNode& n : s.sharedNodes) {
        QJsonArray effects;
        for (const Effect& e : n.effects) effects.append(objectOf(effectToJsonString(e)));
        shared.append(QJsonObject{{"id", double(n.id)}, {"name", qs(n.name)}, {"effects", effects}});
    }
    const QJsonObject o{{"label", qs(s.label)},       {"picture", QFileInfo(qs(s.picture)).fileName()},
                        {"clip", qs(s.clip)},         {"sequence", qs(s.sequence)},
                        {"timecode", qs(s.timecode)}, {"created", qs(s.created)},
                        {"width", s.width},           {"height", s.height},
                        {"grade", objectOf(clipToJsonString(graded))},
                        {"anchors", anchors},         {"shared_nodes", shared}};
    QJsonObject withHdr = o;
    QJsonArray mattes;
    for (const auto& [id, file] : s.matteMedia) mattes.append(QJsonObject{{"id", QString::number(id)}, {"path", qs(file)}});
    if (!mattes.isEmpty()) withHdr.insert("matte_media", mattes);
    if (!s.hdrPicture.empty()) {
        withHdr.insert("hdr_picture", QFileInfo(qs(s.hdrPicture)).fileName());
        withHdr.insert("hdr_space", qs(s.hdrSpace));
    }
    // (Whole or not at all: a still whose JSON is cut short is lost.)
    QSaveFile f(stillJson(folder, s));
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(withHdr).toJson()) <= 0 || !f.commit()) {
        if (error) *error = "Cannot write " + stillJson(folder, s).toStdString();
        return false;
    }
    return true;
}

bool readStill(const QString& json, const std::string& album, GalleryStill& out) {
    QFile f(json);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    if (o.isEmpty()) return false;
    GalleryStill s;
    s.id = QFileInfo(json).completeBaseName().toStdString();
    s.album = album;
    s.label = o.value("label").toString().toStdString();
    // Beside the JSON whatever it says (removing a still removes its picture).
    QString picture = QFileInfo(o.value("picture").toString()).fileName();
    if (picture.isEmpty() || picture.startsWith('.')) picture = QString::fromStdString(s.id) + ".png";
    s.picture = (QFileInfo(json).absolutePath() + "/" + picture).toStdString();
    // (beside the JSON too, and only an EXR)
    if (const QString hdr = QFileInfo(o.value("hdr_picture").toString()).fileName();
        !hdr.isEmpty() && !hdr.startsWith('.') && hdr.endsWith(".exr", Qt::CaseInsensitive) && findColorSpace(o.value("hdr_space").toString().toStdString())) {
        s.hdrPicture = (QFileInfo(json).absolutePath() + "/" + hdr).toStdString();
        s.hdrSpace = o.value("hdr_space").toString().toStdString();
    }
    s.clip = o.value("clip").toString().toStdString();
    s.sequence = o.value("sequence").toString().toStdString();
    s.timecode = o.value("timecode").toString().toStdString();
    s.created = o.value("created").toString().toStdString();
    s.width = o.value("width").toInt();
    s.height = o.value("height").toInt();
    Clip graded;
    if (!clipFromJsonString(QJsonDocument(o.value("grade").toObject()).toJson(QJsonDocument::Compact).toStdString(), graded)) return false;
    s.effects = graded.effects;
    s.graph = graded.grade;
    for (const QJsonValue& a : o.value("anchors").toArray()) s.anchors.push_back(a.toInt());
    for (const QJsonValue& v : o.value("shared_nodes").toArray()) {
        const QJsonObject n = v.toObject();
        SharedNode node;
        node.id = wholeNumber(n.value("id").toDouble());
        node.name = n.value("name").toString().toStdString();
        for (const QJsonValue& e : n.value("effects").toArray()) {
            Effect effect;
            if (effectFromJsonString(QJsonDocument(e.toObject()).toJson(QJsonDocument::Compact).toStdString(), effect))
                node.effects.push_back(effect);
        }
        s.sharedNodes.push_back(node);
    }
    for (const QJsonValue& v : o.value("matte_media").toArray()) {
        const QJsonObject m = v.toObject();
        if (const Id id = m.value("id").toString().toULongLong(); id && m.value("path").isString())
            s.matteMedia[id] = m.value("path").toString().toStdString();
    }
    // A graph that does not hold together (a damaged or hand-made still, as a shared album can bring) is read as the
    // stack it amounts to, and effects naming nodes not there are outside the graph, as a project file's are; applied
    // as it was, the renderer would leave every node's effect out and refuse every later edit to the graph.
    if (!s.graph.empty() && !validGrade(s.graph)) {
        Sequence nodes;
        nodes.sharedNodes = s.sharedNodes;
        s.effects = flattenedEffects(nodes, s.graph, s.effects);
        s.anchors.clear();
        s.graph = {};
    }
    std::erase_if(s.effects, [&](const Effect& e) { return e.type == "grade_node" && !findGradeNode(s.graph, e.node); });
    for (Effect& e : s.effects)
        if (e.node && !findGradeNode(s.graph, e.node)) e.node = 0;
    out = std::move(s);
    return true;
}

// What a shared node does, its ids aside.
std::string nodeContent(const SharedNode& n) {
    std::string k = n.name;
    for (Effect e : n.effects) {
        e.id = 0;
        k += '\n' + effectToJsonString(e);
    }
    return k;
}

// A new still's id and when it was made: the time (each a millisecond after the last at least, so stills made together
// keep their order) and four random hex digits.
std::pair<std::string, QDateTime> newStillId() {
    static std::mutex clockLock;
    static qint64 lastGrab = 0;
    QDateTime now = QDateTime::currentDateTime();
    {
        std::lock_guard lock(clockLock);
        if (now.toMSecsSinceEpoch() <= lastGrab) now = QDateTime::fromMSecsSinceEpoch(lastGrab + 1);
        lastGrab = now.toMSecsSinceEpoch();
    }
    return {(now.toString("yyyyMMdd-HHmmss-zzz") + QStringLiteral("-%1").arg(QRandomGenerator::global()->bounded(0x10000), 4, 16, QLatin1Char('0')))
                .toStdString(),
            now};
}

// The next label of an album.
std::string nextLabel(const std::string& folder, const std::string& album) {
    int last = 0;
    for (const GalleryStill& g : galleryStills(folder, album)) last = std::max(last, QString::fromStdString(g.label).toInt());
    return std::to_string(last + 1);
}

// The albums in a folder, oldest first.
std::vector<std::string> albumsIn(const std::string& folder) {
    std::vector<std::pair<qint64, std::string>> found;
    for (const QFileInfo& d : QDir(qs(folder)).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
        found.push_back({d.birthTime().isValid() ? d.birthTime().toMSecsSinceEpoch() : d.lastModified().toMSecsSinceEpoch(),
                         d.fileName().toStdString()});
    std::sort(found.begin(), found.end());
    std::vector<std::string> albums;
    for (const auto& [when, name] : found) albums.push_back(name);
    return albums;
}

std::mutex sharedMutex;
std::string sharedOverride;

// The stills grabbed while the project had no file, by this run (moveUntitledStills).
std::mutex untitledMutex;
std::set<std::pair<std::string, std::string>> untitledStills;  // album, id

}  // namespace

std::string galleryFolder(const std::string& projectPath) {
    if (projectPath.empty())
        return (QStandardPaths::writableLocation(QStandardPaths::MusicLocation) + "/Montage/Gallery/Untitled").toStdString();
    const QFileInfo fi(qs(projectPath));
    return (fi.absolutePath() + "/Gallery/" + fi.completeBaseName()).toStdString();
}

std::vector<std::string> galleryAlbums(const std::string& folder) {
    std::vector<std::string> albums{kDefaultAlbum};
    for (const std::string& name : albumsIn(folder))
        if (name != kDefaultAlbum) albums.push_back(name);
    return albums;
}

std::string sharedGalleryFolder() {
    {
        const std::lock_guard<std::mutex> lock(sharedMutex);
        if (!sharedOverride.empty()) return sharedOverride;
    }
    return (QStandardPaths::writableLocation(QStandardPaths::MusicLocation) + "/Montage/Shared Albums").toStdString();
}

void setSharedGalleryFolder(const std::string& folder) {
    const std::lock_guard<std::mutex> lock(sharedMutex);
    sharedOverride = folder;
}

std::vector<std::string> sharedAlbums() { return albumsIn(sharedGalleryFolder()); }

bool addAlbum(const std::string& folder, const std::string& name, std::string* error) {
    if (!validAlbum(name)) {
        if (error) *error = "An album needs a name without slashes";
        return false;
    }
    if (!QDir().mkpath(qs(folder) + "/" + qs(name))) {
        if (error) *error = "Cannot make " + folder + "/" + name;
        return false;
    }
    return true;
}

std::vector<GalleryStill> galleryStills(const std::string& folder, const std::string& album) {
    std::vector<GalleryStill> stills;
    if (!validAlbum(album)) return stills;
    const QDir dir(qs(folder) + "/" + qs(album));
    for (const QFileInfo& f : dir.entryInfoList({"*.json"}, QDir::Files, QDir::Name)) {
        GalleryStill s;
        if (readStill(f.absoluteFilePath(), album, s)) stills.push_back(std::move(s));
    }
    // (Ids begin with the time they were grabbed.)
    std::stable_sort(stills.begin(), stills.end(), [](const GalleryStill& a, const GalleryStill& b) { return a.created < b.created; });
    return stills;
}

bool findStill(const std::string& folder, const std::string& album, const std::string& idOrLabel, GalleryStill& out) {
    const std::vector<GalleryStill> stills = galleryStills(folder, album);
    for (const GalleryStill& s : stills)
        if (s.id == idOrLabel) {
            out = s;
            return true;
        }
    // A label names a still only when one has it.
    const GalleryStill* found = nullptr;
    for (const GalleryStill& s : stills)
        if (s.label == idOrLabel) {
            if (found) return false;
            found = &s;
        }
    if (found) out = *found;
    return found;
}

bool grabStill(const Project& p, const Sequence& s, FrameTime t, const std::string& folder, const std::string& album,
               GalleryStill& out, std::string* error, int maxWidth) {
    auto fail = [&](const std::string& message) {
        if (error) *error = message;
        return false;
    };
    if (!validAlbum(album)) return fail("An album needs a name without slashes");
    // The clip it shows: the top one with a picture there (a track matte's hidden source is not it).
    const Clip* clip = nullptr;
    const std::vector<bool> mattes = hiddenMatteTracks(s, t);
    for (int i = int(s.videoTracks.size()) - 1; i >= 0 && !clip; --i)
        if (!s.videoTracks[size_t(i)].muted && !mattes[size_t(i)])
            if (const Clip* c = edit::clipAt(s, TrackRef{TrackKind::Video, i}, t); c && c->enabled) clip = c;
    if (!clip) return fail("No clip at the playhead to grab a still of");
    if (!QDir().mkpath(qs(folder) + "/" + qs(album))) return fail("Cannot make " + folder + "/" + album);

    RenderOptions o;
    o.scale = std::min(1.0, double(std::max(16, maxWidth)) / std::max(1, s.width));
    o.highQuality = true;
    o.displaySpace = "rec709";
    const Image view = renderProgramFrame(p, s, t, o);
    if (view.width <= 0 || view.height <= 0) return fail("Nothing to grab");
    QImage picture(view.width, view.height, QImage::Format_RGBA8888);
    toRgba8(view, picture.bits(), size_t(picture.bytesPerLine()));

    GalleryStill still;
    QDateTime now;
    std::tie(still.id, now) = newStillId();
    still.album = album;
    still.label = nextLabel(folder, album);
    still.picture = (qs(folder) + "/" + qs(album) + "/" + qs(still.id) + ".png").toStdString();
    still.clip = clip->name;
    still.sequence = s.name;
    still.timecode = formatTimecode(t, s.fps);
    still.created = now.toString(Qt::ISODateWithMs).toStdString();
    still.width = view.width;
    still.height = view.height;
    gradeOf(*clip, still.effects, still.anchors);
    still.graph = clip->grade;
    still.matteMedia = matteMediaFiles(p, still.graph);
    // (The shared nodes its grade shows, not its versions'.)
    for (const SharedNode& n : sharedNodesUsed(s, *clip)) {
        bool shows = false;
        forEachGradeNode(clip->grade, [&](const GradeNode& g) { shows = shows || g.shared == n.id; });
        if (shows) still.sharedNodes.push_back(n);
    }
    // An HDR sequence's picture as it is too, before the view's tone mapping: linear light in its primaries (1.0 at
    // SDR white), half float.
    const ColorSpace* space = findColorSpace(s.colorSpace);
    if (space && space->hdr()) {
        RenderOptions own = o;
        own.displaySpace.clear();
        const Image hdr = renderProgramFrame(p, s, t, own);
        if (hdr.width == view.width && hdr.height == view.height) {
            ExrOutLayer layer;
            layer.channels = {"R", "G", "B", "A"};
            layer.data.resize(hdr.px.size());
            for (size_t i = 0; i < hdr.px.size(); i += 4) {
                const float a = hdr.px[i + 3];
                for (size_t c = 0; c < 3; ++c) {
                    // (premultiplied codes: the colour's code, its light, premultiplied again)
                    const double code = a > 0 ? double(hdr.px[i + c]) / a : 0.0;
                    layer.data[i + c] = float(toLinear(space->transfer, code) * a);
                }
                layer.data[i + 3] = a;
            }
            ColorSpace linear = *space;
            linear.id.clear();
            linear.transfer = Transfer::Linear;
            still.hdrPicture = (qs(folder) + "/" + qs(album) + "/" + qs(still.id) + ".exr").toStdString();
            still.hdrSpace = space->id;
            std::string why;
            if (!writeExr(still.hdrPicture, hdr.width, hdr.height, {layer}, "zip",
                          {{"colorInteropID", colorInteropId(linear)}, {"montageStillSpace", space->id}}, &why))
                return fail(why.empty() ? "Cannot write " + still.hdrPicture : why);
        }
    }
    auto removePictures = [&] {
        QFile::remove(qs(still.picture));
        if (!still.hdrPicture.empty()) QFile::remove(qs(still.hdrPicture));
    };
    if (!picture.save(qs(still.picture), "PNG")) {
        removePictures();
        return fail("Cannot write " + still.picture);
    }
    if (!writeStill(folder, still, error)) {
        removePictures();
        return false;
    }
    if (folder == galleryFolder("")) {
        const std::lock_guard<std::mutex> lock(untitledMutex);
        untitledStills.insert({album, still.id});
    }
    out = std::move(still);
    return true;
}

int moveUntitledStills(const std::string& folder) {
    const std::string from = galleryFolder("");
    if (folder == from) return 0;
    const std::lock_guard<std::mutex> lock(untitledMutex);
    int moved = 0;
    for (auto it = untitledStills.begin(); it != untitledStills.end();) {
        const auto& [album, id] = *it;
        const QString src = qs(from) + "/" + qs(album) + "/" + qs(id), dst = qs(folder) + "/" + qs(album) + "/" + qs(id);
        if (QFileInfo::exists(src + ".json") && QDir().mkpath(qs(folder) + "/" + qs(album)) && !QFileInfo::exists(dst + ".json") &&
            QFile::rename(src + ".json", dst + ".json")) {
            QFile::rename(src + ".png", dst + ".png");
            if (QFileInfo::exists(src + ".exr")) QFile::rename(src + ".exr", dst + ".exr");
            ++moved;
        }
        it = untitledStills.erase(it);
    }
    return moved;
}

void forgetUntitledStills() {
    const std::lock_guard<std::mutex> lock(untitledMutex);
    untitledStills.clear();
}

bool exportStillPicture(const GalleryStill& still, const std::string& path, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    const QString suffix = QFileInfo(QString::fromStdString(path)).suffix();
    // An HDR still as it is kept: the EXR itself, or 16-bit JPEG XL in its space.
    if (!still.hdrPicture.empty() && !suffix.compare(QStringLiteral("exr"), Qt::CaseInsensitive)) {
        if (QFileInfo::exists(QString::fromStdString(path)) && !QFile::remove(QString::fromStdString(path))) return fail("Cannot write " + path);
        if (!QFile::copy(QString::fromStdString(still.hdrPicture), QString::fromStdString(path))) return fail("Cannot write " + path);
        return true;
    }
    if (!still.hdrPicture.empty() && !suffix.compare(QStringLiteral("jxl"), Qt::CaseInsensitive)) {
        Image hdr;
        if (!readStillHdr(still, hdr, error)) return false;
        JxlWriteOptions o;
        o.bits = 16;
        o.colorSpace = still.hdrSpace;
        o.sourcePremultiplied = true;
        return writeJxl(path, hdr.width, hdr.height, hdr.px.data(), o, error);
    }
    const QImage picture = QImage(QString::fromStdString(still.picture)).convertToFormat(QImage::Format_RGBA8888);
    if (picture.isNull()) return fail("The still's picture is missing");
    if (!suffix.compare(QStringLiteral("exr"), Qt::CaseInsensitive)) {
        // An SDR still: its Rec.709 codes as linear light, half float.
        ExrOutLayer layer;
        layer.channels = {"R", "G", "B", "A"};
        layer.data.resize(size_t(picture.width()) * size_t(picture.height()) * 4);
        for (int y = 0; y < picture.height(); ++y) {
            const uchar* row = picture.constScanLine(y);
            for (int x = 0; x < picture.width(); ++x) {
                float* d = layer.data.data() + (size_t(y) * size_t(picture.width()) + size_t(x)) * 4;
                for (int c = 0; c < 3; ++c) d[c] = float(toLinear(Transfer::Bt1886, row[x * 4 + c] / 255.0));
                d[3] = 1;
            }
        }
        ColorSpace linear;
        linear.primaries = Primaries::Bt709;
        linear.transfer = Transfer::Linear;
        return writeExr(path, picture.width(), picture.height(), {layer}, "zip", {{"colorInteropID", colorInteropId(linear)}}, error);
    }
    if (!suffix.compare(QStringLiteral("jxl"), Qt::CaseInsensitive)) {
        // Lossless, 8 bits, its codes as they are, stated as Rec.709.
        std::vector<float> rgba(size_t(picture.width()) * size_t(picture.height()) * 4);
        for (int y = 0; y < picture.height(); ++y) {
            const uchar* row = picture.constScanLine(y);
            for (int i = 0; i < picture.width() * 4; ++i) rgba[size_t(y) * size_t(picture.width()) * 4 + size_t(i)] = float(row[i]) / 255.0f;
        }
        JxlWriteOptions o;
        o.bits = 8;
        o.colorSpace = "rec709";
        return writeJxl(path, picture.width(), picture.height(), rgba.data(), o, error);
    }
    if (!picture.convertToFormat(QImage::Format_RGB888).save(QString::fromStdString(path))) return fail("Cannot write " + path);
    return true;
}

bool readStillHdr(const GalleryStill& still, Image& out, std::string* error) {
    const ColorSpace* space = findColorSpace(still.hdrSpace);
    if (still.hdrPicture.empty() || !space) {
        if (error) *error = "The still has no HDR picture";
        return false;
    }
    int w = 0, h = 0;
    std::vector<float> rgba;
    if (!readExrLayer(still.hdrPicture, "", w, h, rgba, error) || w <= 0 || h <= 0 || rgba.size() != size_t(w) * size_t(h) * 4) return false;
    Image img(w, h, Image::Uninitialized{});
    for (size_t i = 0; i < rgba.size(); i += 4) {
        const float a = std::clamp(rgba[i + 3], 0.0f, 1.0f);
        for (size_t c = 0; c < 3; ++c) {
            const double light = a > 0 ? double(rgba[i + c]) / a : 0.0;
            img.px[i + c] = float(fromLinear(space->transfer, std::isfinite(light) ? light : 0.0) * a);
        }
        img.px[i + 3] = a;
    }
    out = std::move(img);
    return true;
}

bool removeStill(const std::string& folder, const GalleryStill& still) {
    const bool json = QFile::remove(stillJson(folder, still));
    QFile::remove(qs(still.picture));
    if (!still.hdrPicture.empty()) QFile::remove(qs(still.hdrPicture));
    return json;
}

bool copyStill(const std::string& fromFolder, const GalleryStill& still, const std::string& toFolder, const std::string& album,
               GalleryStill* copied, std::string* error) {
    (void)fromFolder;  // (the still's pictures are named whole)
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (!validAlbum(album)) return fail("An album needs a name without slashes");
    if (!QFileInfo::exists(qs(still.picture))) return fail("The still's picture is missing");
    if (!QDir().mkpath(qs(toFolder) + "/" + qs(album))) return fail("Cannot make " + toFolder + "/" + album);
    GalleryStill c = still;
    QDateTime when;
    std::tie(c.id, when) = newStillId();
    c.album = album;
    c.label = nextLabel(toFolder, album);
    const QString base = qs(toFolder) + "/" + qs(album) + "/" + qs(c.id);
    c.picture = (base + ".png").toStdString();
    if (!QFile::copy(qs(still.picture), qs(c.picture))) return fail("Cannot write " + c.picture);
    if (!still.hdrPicture.empty() && QFileInfo::exists(qs(still.hdrPicture))) {
        c.hdrPicture = (base + ".exr").toStdString();
        if (!QFile::copy(qs(still.hdrPicture), qs(c.hdrPicture))) {
            QFile::remove(qs(c.picture));
            return fail("Cannot write " + c.hdrPicture);
        }
    } else {
        c.hdrPicture.clear();
        c.hdrSpace.clear();
    }
    if (!writeStill(toFolder, c, error)) {
        QFile::remove(qs(c.picture));
        if (!c.hdrPicture.empty()) QFile::remove(qs(c.hdrPicture));
        return false;
    }
    if (toFolder == galleryFolder("")) {
        const std::lock_guard<std::mutex> lock(untitledMutex);
        untitledStills.insert({album, c.id});
    }
    if (copied) *copied = std::move(c);
    return true;
}

std::vector<SplitCell> splitScreenCells(int count, int width, int height) {
    std::vector<SplitCell> cells;
    count = std::clamp(count, 0, kMaxSplitStills);
    if (count == 0 || width <= 0 || height <= 0) return cells;
    const int cols = int(std::ceil(std::sqrt(double(count)))), rows = (count + cols - 1) / cols;
    for (int i = 0; i < count; ++i) {
        const int c = i % cols, r = i / cols;
        const int x0 = int(int64_t(width) * c / cols), x1 = int(int64_t(width) * (c + 1) / cols);
        const int y0 = int(int64_t(height) * r / rows), y1 = int(int64_t(height) * (r + 1) / rows);
        cells.push_back({x0, y0, x1 - x0, y1 - y0});
    }
    return cells;
}

QImage splitScreenPicture(const std::vector<GalleryStill>& stills, int width, int height) {
    if (width <= 0 || height <= 0) return {};
    QImage out(width, height, QImage::Format_RGBA8888);
    out.fill(Qt::black);
    const std::vector<SplitCell> cells = splitScreenCells(int(stills.size()), width, height);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    for (size_t i = 0; i < cells.size(); ++i) {
        const QImage picture(qs(stills[i].picture));
        const SplitCell& cell = cells[i];
        if (picture.isNull() || cell.width <= 0 || cell.height <= 0) continue;
        const QSize fitted = picture.size().scaled(cell.width, cell.height, Qt::KeepAspectRatio);
        const QRect at(cell.x + (cell.width - fitted.width()) / 2, cell.y + (cell.height - fitted.height()) / 2, fitted.width(), fitted.height());
        p.drawImage(at, picture);
    }
    p.end();
    return out;
}

bool renameStill(const std::string& folder, GalleryStill& still, const std::string& label, std::string* error) {
    if (label.empty()) return false;
    for (const GalleryStill& g : galleryStills(folder, still.album))
        if (g.id != still.id && (g.label == label || g.id == label)) {
            if (error) *error = "Another still is called " + label;
            return false;
        }
    GalleryStill renamed = still;
    renamed.label = label;
    if (!writeStill(folder, renamed, error)) return false;
    still = std::move(renamed);
    return true;
}

namespace edit {

Result applyStillGrade(Project& p, Sequence& s, const GalleryStill& still, const std::vector<Id>& clips) {
    Result res;
    std::string why;
    // The still's shared nodes (those its graph shows) once for them all: the sequence's own when one does just the
    // same (the same node, or a copy from an earlier apply), else a copy of the still's, fresh ids and all, so one of
    // another project's (whose ids could be anything's here) or one changed since stays as the still has it. Those
    // inside compound nodes count as those at the top do.
    std::map<Id, Id> sharedIds;
    std::set<Id> shown;
    forEachGradeNode(still.graph, [&](const GradeNode& g) {
        if (g.shared) shown.insert(g.shared);
    });
    auto adopt = [&] {
        for (const SharedNode& n : still.sharedNodes) {
            if (sharedIds.count(n.id) || !shown.count(n.id)) continue;
            const std::string content = nodeContent(n);
            const SharedNode* same = findSharedNode(s, n.id);
            if (same && nodeContent(*same) != content) same = nullptr;
            for (size_t i = 0; i < s.sharedNodes.size() && !same; ++i)
                if (nodeContent(s.sharedNodes[i]) == content) same = &s.sharedNodes[i];
            if (same) {
                sharedIds[n.id] = same->id;
                continue;
            }
            SharedNode copy = n;
            copy.id = p.newId();
            for (Effect& e : copy.effects) e.id = p.newId();
            sharedIds[n.id] = copy.id;
            s.sharedNodes.push_back(std::move(copy));
        }
    };
    // Its mattes' media this project's own (another project's ids could be anything's here).
    GradeGraph graph = still.graph;
    adoptMatteMedia(p, graph, still.matteMedia);
    bool adopted = false;
    for (Id id : clips) {
        const auto loc = locate(s, id);
        if (!loc || loc->track.kind != TrackKind::Video) continue;
        const Track* t = trackAt(s, loc->track);
        if (!t || t->locked) {
            why = "Its track is locked";
            continue;
        }
        if (!adopted) adopt(), adopted = true;
        const Result r = replaceGrade(p, s, id, still.effects, still.anchors, graph, sharedIds);
        if (r.ok) ++res.applied;
        else why = r.error;
    }
    if (res.applied == 0) return Result::fail(why.empty() ? "No picture clips to grade" : why);
    return res;
}

}  // namespace edit

}  // namespace montage
