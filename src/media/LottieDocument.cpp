#include "LottieDocument.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainterPath>
#include <QRawFont>
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <set>

#include "core/Zip.h"

namespace montage {

namespace {

QString qs(const std::string& s) { return QString::fromStdString(s); }

QString lowerSuffix(const QString& name) { return QFileInfo(name).suffix().toLower(); }

QString imageMime(const QString& name) {
    const QString e = lowerSuffix(name);
    if (e == "jpg" || e == "jpeg") return "image/jpeg";
    if (e == "webp") return "image/webp";
    if (e == "gif") return "image/gif";
    if (e == "svg") return "image/svg+xml";
    return "image/png";
}

// Every list of layers in the animation: its own and each composition's in its assets.
void eachLayerList(QJsonObject& root, const std::function<void(QJsonArray&)>& fn) {
    QJsonArray layers = root.value("layers").toArray();
    fn(layers);
    root["layers"] = layers;
    QJsonArray assets = root.value("assets").toArray();
    for (qsizetype i = 0; i < assets.size(); ++i) {
        QJsonObject a = assets[i].toObject();
        if (!a.contains("layers")) continue;
        QJsonArray l = a.value("layers").toArray();
        fn(l);
        a["layers"] = l;
        assets[i] = a;
    }
    if (root.contains("assets")) root["assets"] = assets;
}

// A text layer's documents (its keys' "s"), changed by `fn`.
void eachTextDocument(QJsonObject& layer, const std::function<void(QJsonObject&)>& fn) {
    QJsonObject t = layer.value("t").toObject();
    QJsonObject d = t.value("d").toObject();
    QJsonArray keys = d.value("k").toArray();
    for (qsizetype i = 0; i < keys.size(); ++i) {
        QJsonObject k = keys[i].toObject();
        QJsonObject s = k.value("s").toObject();
        fn(s);
        k["s"] = s;
        keys[i] = k;
    }
    d["k"] = keys;
    t["d"] = d;
    layer["t"] = t;
}

// A glyph outline as Lottie shapes ({"ty": "sh"} paths in one group), its points relative to the baseline at the
// size it is drawn at.
QJsonArray glyphShapes(const QPainterPath& path) {
    QJsonArray items;
    auto pt = [](double x, double y) { return QJsonArray{std::round(x * 1000) / 1000, std::round(y * 1000) / 1000}; };
    struct Vertex {
        QPointF v, in, out;  // in and out relative to v
    };
    std::vector<Vertex> sub;
    auto flush = [&] {
        if (sub.size() >= 2 && QLineF(sub.front().v, sub.back().v).length() < 1e-6) {
            // (Closed back to its start: the last point is the first.)
            sub.front().in = sub.back().in;
            sub.pop_back();
        }
        if (sub.size() >= 2) {
            QJsonArray v, i, o;
            for (const Vertex& x : sub) {
                v.append(pt(x.v.x(), x.v.y()));
                i.append(pt(x.in.x(), x.in.y()));
                o.append(pt(x.out.x(), x.out.y()));
            }
            items.append(QJsonObject{{"ty", "sh"}, {"ks", QJsonObject{{"a", 0}, {"k", QJsonObject{{"i", i}, {"o", o}, {"v", v}, {"c", true}}}}}});
        }
        sub.clear();
    };
    for (int k = 0; k < path.elementCount(); ++k) {
        const QPainterPath::Element e = path.elementAt(k);
        if (e.isMoveTo()) {
            flush();
            sub.push_back({QPointF(e.x, e.y), {}, {}});
        } else if (e.isLineTo()) {
            if (sub.empty()) sub.push_back({QPointF(e.x, e.y), {}, {}});
            else sub.push_back({QPointF(e.x, e.y), {}, {}});
        } else if (e.isCurveTo() && k + 2 < path.elementCount()) {
            const QPointF c1(e.x, e.y), c2(path.elementAt(k + 1).x, path.elementAt(k + 1).y), to(path.elementAt(k + 2).x, path.elementAt(k + 2).y);
            if (sub.empty()) sub.push_back({c1, {}, {}});
            sub.back().out = c1 - sub.back().v;
            sub.push_back({to, c2 - to, {}});
            k += 2;
        }
    }
    flush();
    QJsonArray shapes;
    if (!items.isEmpty()) shapes.append(QJsonObject{{"ty", "gr"}, {"it", items}, {"nm", "glyph"}});
    return shapes;
}

}  // namespace

bool isDotLottiePath(const std::string& path) { return lowerSuffix(qs(path)) == "lottie"; }

bool unpackDotLottie(const std::string& bytes, std::string& json, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    ZipReader zip;
    if (!zip.open(bytes)) return fail("Not a packaged Lottie animation (not a zip archive)");
    std::string text;
    // The animation: the one the manifest starts on, else its first, else the first in the package.
    QStringList ids;
    QString start;
    if (zip.find("manifest.json") && zip.read("manifest.json", text)) {
        const QJsonObject m = QJsonDocument::fromJson(QByteArray::fromStdString(text)).object();
        for (const QJsonValue& a : m.value("animations").toArray())
            if (!a.toObject().value("id").toString().isEmpty()) ids << a.toObject().value("id").toString();
        start = m.value("initial").toObject().value("animation").toString(m.value("activeAnimationId").toString());
    }
    if (!start.isEmpty()) ids.prepend(start);
    const ZipReader::Entry* entry = nullptr;
    for (const QString& id : ids) {
        for (const QString& dir : {QStringLiteral("a/"), QStringLiteral("animations/")})
            if ((entry = zip.find((dir + id + ".json").toStdString()))) break;
        if (entry) break;
    }
    if (!entry)
        for (const ZipReader::Entry& e : zip.entries()) {
            const QString n = qs(e.name);
            if ((n.startsWith("a/") || n.startsWith("animations/")) && n.endsWith(".json") && n.count('/') == 1) {
                entry = &e;
                break;
            }
        }
    if (!entry) return fail("The packaged Lottie holds no animation");
    std::string anim, why;
    if (!zip.read(*entry, anim, &why)) return fail("Cannot read the packaged Lottie's animation: " + why);
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(anim));
    if (!doc.isObject()) return fail("The packaged Lottie's animation is not Lottie JSON");
    // Its images and fonts, from the package into the animation (data: URLs), so nothing is looked for beside it.
    QJsonObject root = doc.object();
    bool changed = false;
    auto packaged = [&](const QString& u, const QString& p, const QStringList& dirs, std::string& out) {
        QStringList names;
        QString given = (u + p);
        while (given.startsWith('/')) given.remove(0, 1);
        names << given;
        for (const QString& d : dirs) names << d + QFileInfo(p).fileName();
        for (const QString& n : names)
            if (!n.isEmpty() && zip.find(n.toStdString()) && zip.read(n.toStdString(), out)) return true;
        return false;
    };
    // Each picture read and encoded once, however many assets name it; and at most kMaxEmbedded of them put in all
    // told, counted before any is (a crafted package naming one large picture from thousands of assets would otherwise
    // make an animation of gigabytes).
    constexpr qsizetype kMaxEmbedded = qsizetype(512) << 20;
    qsizetype embedded = 0;
    std::map<std::pair<QString, QString>, QString> encoded;
    std::vector<std::pair<qsizetype, const QString*>> put;
    QJsonArray assets = root.value("assets").toArray();
    for (qsizetype i = 0; i < assets.size(); ++i) {
        const QJsonObject a = assets[i].toObject();
        const QString p = a.value("p").toString();
        if (p.isEmpty() || a.contains("layers") || a.value("e").toInt() == 1 || p.startsWith("data:")) continue;
        const auto key = std::make_pair(a.value("u").toString(), p);
        auto it = encoded.find(key);
        if (it == encoded.end()) {
            std::string data;
            if (!packaged(key.first, p, {"i/", "images/"}, data)) continue;
            it = encoded.emplace(key, "data:" + imageMime(p) + ";base64," + QString::fromLatin1(QByteArray::fromStdString(data).toBase64())).first;
        }
        if ((embedded += it->second.size()) > kMaxEmbedded)
            return fail("The packaged Lottie's pictures and fonts come to more than 512 MB put into its animation");
        put.push_back({i, &it->second});
    }
    for (const auto& [i, url] : put) {
        QJsonObject a = assets[i].toObject();
        a["u"] = "";
        a["p"] = *url;
        a["e"] = 1;
        assets[i] = a;
        changed = true;
    }
    if (changed) root["assets"] = assets;
    QJsonObject fonts = root.value("fonts").toObject();
    QJsonArray list = fonts.value("list").toArray();
    bool fontsChanged = false;
    for (qsizetype i = 0; i < list.size(); ++i) {
        QJsonObject f = list[i].toObject();
        const QString path = f.value("fPath").toString();
        if (path.startsWith("data:")) continue;
        std::string data;
        QString found;
        for (const QString& ext : {QStringLiteral("ttf"), QStringLiteral("otf")}) {
            const QString byName = f.value("fName").toString() + "." + ext;
            if ((!path.isEmpty() && packaged("", path, {"f/", "fonts/"}, data)) || packaged("", byName, {"f/", "fonts/"}, data)) {
                found = lowerSuffix(path.isEmpty() ? byName : path) == "otf" ? "otf" : "ttf";
                break;
            }
        }
        if (found.isEmpty()) continue;
        const QString url = "data:font/" + found + ";base64," + QString::fromLatin1(QByteArray::fromStdString(data).toBase64());
        if ((embedded += url.size()) > kMaxEmbedded)
            return fail("The packaged Lottie's pictures and fonts come to more than 512 MB put into its animation");
        f["fPath"] = url;
        f["origin"] = 3;
        list[i] = f;
        fontsChanged = true;
    }
    if (fontsChanged) {
        fonts["list"] = list;
        root["fonts"] = fonts;
    }
    // (Nothing to put in: the animation exactly as packaged.)
    json = changed || fontsChanged ? QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString() : anim;
    return true;
}

std::vector<LottieTextLayer> lottieTextLayers(const std::string& json) {
    std::vector<LottieTextLayer> out;
    QJsonObject root = QJsonDocument::fromJson(QByteArray::fromStdString(json)).object();
    std::map<QString, QJsonObject> fonts;
    for (const QJsonValue& f : root.value("fonts").toObject().value("list").toArray()) fonts[f.toObject().value("fName").toString()] = f.toObject();
    std::set<std::string> seen;
    eachLayerList(root, [&](QJsonArray& layers) {
        for (const QJsonValue& v : layers) {
            const QJsonObject l = v.toObject();
            if (l.value("ty").toInt() != 5) continue;
            LottieTextLayer t;
            t.name = l.value("nm").toString().toStdString();
            if (!seen.insert(t.name).second) continue;
            const QJsonObject s = l.value("t").toObject().value("d").toObject().value("k").toArray().at(0).toObject().value("s").toObject();
            t.text = s.value("t").toString().replace('\r', '\n').toStdString();
            t.font = s.value("f").toString().toStdString();
            const QJsonObject f = fonts[s.value("f").toString()];
            t.family = f.value("fFamily").toString(qs(t.font)).toStdString();
            t.style = f.value("fStyle").toString().toStdString();
            out.push_back(t);
        }
    });
    return out;
}

std::string lottieTextsLayer(const LottieTexts& texts) {
    if (texts.empty()) return {};
    QJsonObject o;
    for (const auto& [layer, text] : texts) o[qs(layer)] = qs(text);
    return "text:" + QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}

bool parseLottieTextsLayer(const std::string& layer, LottieTexts& texts) {
    texts.clear();
    if (layer.rfind("text:", 0) != 0) return false;
    const QJsonDocument d = QJsonDocument::fromJson(QByteArray::fromStdString(layer.substr(5)));
    if (!d.isObject()) return false;
    const QJsonObject o = d.object();
    for (auto it = o.begin(); it != o.end(); ++it) texts[it.key().toStdString()] = it.value().toString().toStdString();
    return true;
}

bool readLottieJson(const std::string& file, std::string& json, std::string* error) {
    QFile f(qs(file));
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = "Cannot open " + file;
        return false;
    }
    const QByteArray bytes = f.readAll();
    if (isDotLottiePath(file)) return unpackDotLottie(bytes.toStdString(), json, error);
    json = bytes.toStdString();
    return true;
}

std::string prepareLottie(const std::string& json, const LottieTexts& texts, std::vector<std::string>* notes) {
    // (Only Lottie JSON with text needs anything.)
    if (json.find("\"ty\":5") == std::string::npos && json.find("\"ty\": 5") == std::string::npos && texts.empty()) return json;
    QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json));
    if (!doc.isObject()) return json;
    QJsonObject root = doc.object();
    bool changed = false;
    // The clip's words, and every character each font is asked for.
    std::map<QString, std::set<char32_t>> used;
    eachLayerList(root, [&](QJsonArray& layers) {
        for (qsizetype i = 0; i < layers.size(); ++i) {
            QJsonObject l = layers[i].toObject();
            if (l.value("ty").toInt() != 5) continue;
            const auto words = texts.find(l.value("nm").toString().toStdString());
            eachTextDocument(l, [&](QJsonObject& s) {
                if (words != texts.end()) {
                    // (Lottie breaks lines with a carriage return.)
                    QString t = qs(words->second);
                    t.replace("\r\n", "\r").replace('\n', '\r');
                    if (s.value("t").toString() != t) s["t"] = t, changed = true;
                }
                auto& chars = used[s.value("f").toString()];
                const int caps = s.value("ca").toInt();
                for (char32_t c : s.value("t").toString().toUcs4()) {
                    if (c == '\r' || c == '\n' || c == 3) continue;
                    chars.insert(c);
                    // (Small capitals draw a lower-case letter as its capital.)
                    if (caps) chars.insert(QChar::toUpper(c));
                }
            });
            layers[i] = l;
        }
    });
    // Fonts the file does not carry: their glyphs from the installed font (outlines need a GUI application's fonts).
    const bool fontsHere = qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr;
    QJsonObject fonts = root.value("fonts").toObject();
    QJsonArray list = fonts.value("list").toArray();
    QJsonArray chars = root.value("chars").toArray();
    bool glyphsAdded = false;
    for (qsizetype i = 0; i < list.size(); ++i) {
        QJsonObject f = list[i].toObject();
        const QString name = f.value("fName").toString();
        const auto wanted = used.find(name);
        if (wanted == used.end() || wanted->second.empty()) continue;
        if (f.value("fPath").toString().startsWith("data:font/")) continue;  // (embedded: ThorVG draws it)
        const QString family = f.value("fFamily").toString(name), style = f.value("fStyle").toString();
        // Glyphs the file has for it already.
        std::set<char32_t> have;
        if (f.value("origin").toInt() == 0)
            for (const QJsonValue& g : chars) {
                const QJsonObject o = g.toObject();
                if (o.value("fFamily").toString() == family && o.value("style").toString() == style)
                    for (char32_t c : o.value("ch").toString().toUcs4()) have.insert(c);
            }
        std::vector<char32_t> missing;
        for (char32_t c : wanted->second)
            if (!have.count(c)) missing.push_back(c);
        if (missing.empty()) continue;
        if (!fontsHere) {
            if (notes) notes->push_back("The font " + family.toStdString() + " cannot be read here");
            continue;
        }
        QFont font(family);
        if (!style.isEmpty()) font.setStyleName(style);
        font.setPixelSize(100);
        font.setHintingPreference(QFont::PreferNoHinting);
        font.setKerning(false);
        if (notes && QFontInfo(font).family().compare(family, Qt::CaseInsensitive) != 0)
            notes->push_back("The font " + family.toStdString() + " is not installed: drawn in " + QFontInfo(font).family().toStdString());
        const QRawFont raw = QRawFont::fromFont(font);
        if (!raw.isValid()) continue;
        for (char32_t c : missing) {
            const QString ch = QString::fromUcs4(&c, 1);
            const QList<quint32> glyphs = raw.glyphIndexesForString(ch);
            const quint32 index = glyphs.isEmpty() ? 0 : glyphs.first();
            const QList<QPointF> advances = raw.advancesForGlyphIndexes(QList<quint32>{index});
            chars.append(QJsonObject{{"ch", ch},
                                     {"size", 100},
                                     {"style", style},
                                     {"w", std::round((advances.isEmpty() ? 0.0 : advances.first().x()) * 1000) / 1000},
                                     {"fFamily", family},
                                     {"data", QJsonObject{{"shapes", glyphShapes(raw.pathForGlyph(index))}}}});
        }
        f["fFamily"] = family;
        f["fStyle"] = style;
        f["origin"] = 0;
        f.remove("fPath");
        if (!f.contains("ascent")) f["ascent"] = std::round(raw.ascent() * 1000) / 1000;
        list[i] = f;
        glyphsAdded = true;
    }
    if (glyphsAdded) {
        fonts["list"] = list;
        root["fonts"] = fonts;
        root["chars"] = chars;
    }
    if (!changed && !glyphsAdded) return json;
    return QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString();
}

}  // namespace montage
