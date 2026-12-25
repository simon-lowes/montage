#include "OGraf.h"

#include "HeadlessBrowser.h"
#include "audio/PluginHost.h"
#include "core/Preferences.h"
#include "core/Folders.h"
#include "core/Numbers.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrl>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace montage {

namespace {

QString qs(const std::string& s) { return QString::fromStdString(s); }
QString number(double v) { return QString::number(v, 'g', 15); }

QJsonObject parseObject(const std::string& json) {
    const QJsonDocument d = QJsonDocument::fromJson(QByteArray::fromStdString(json));
    return d.isObject() ? d.object() : QJsonObject{};
}

QString compact(const QJsonValue& v) {
    if (v.isObject()) return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
    if (v.isArray()) return QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
    // A bare value: wrapped, then unwrapped.
    const QString a = QString::fromUtf8(QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact));
    return a.mid(1, a.size() - 2);
}

using Browser = HeadlessBrowser;

// Installed before the page's own scripts. Until __ografStart() time is the real one; after, it stands still but for
// __ografAdvance(ms), which runs the timers due in order (each followed by its promise jobs), then the animation
// frames, and puts every CSS transition, CSS animation and Web Animation (in shadow trees too) at its time.
const char* const kClock = R"js((() => {
  const real = { now: performance.now.bind(performance), dateNow: Date.now, raf: window.requestAnimationFrame.bind(window),
    caf: window.cancelAnimationFrame.bind(window), st: window.setTimeout.bind(window), si: window.setInterval.bind(window),
    ct: window.clearTimeout.bind(window), ci: window.clearInterval.bind(window) };
  let on = false, now = 0, base = 0, seq = 1e9;
  const timers = new Map(), seen = new WeakMap();
  let frames = new Map();
  performance.now = () => on ? now : real.now();
  Date.now = () => on ? base + now : real.dateNow();
  window.requestAnimationFrame = cb => { if (!on) return real.raf(cb); const id = ++seq; frames.set(id, cb); return id; };
  window.cancelAnimationFrame = id => { frames.delete(id); real.caf(id); };
  window.setTimeout = (cb, ms, ...a) => { if (!on) return real.st(cb, ms, ...a); const id = ++seq;
    timers.set(id, { at: now + Math.max(0, +ms || 0), cb, a, every: 0 }); return id; };
  window.setInterval = (cb, ms, ...a) => { if (!on) return real.si(cb, ms, ...a); const id = ++seq; const every = Math.max(1, +ms || 0);
    timers.set(id, { at: now + every, cb, a, every }); return id; };
  window.clearTimeout = id => { timers.delete(id); real.ct(id); };
  window.clearInterval = id => { timers.delete(id); real.ci(id); };
  const call = (cb, a) => { try { typeof cb === 'function' ? cb(...a) : (0, eval)(String(cb)); } catch (e) { console.error(e); } };
  const animations = () => {
    const all = document.getAnimations();
    const walk = root => { for (const el of root.querySelectorAll('*')) if (el.shadowRoot) { all.push(...el.shadowRoot.getAnimations()); walk(el.shadowRoot); } };
    walk(document);
    return [...new Set(all)];
  };
  window.__ografStart = () => { base = real.dateNow(); now = 0; on = true;
    for (const a of animations()) { seen.set(a, -(a.currentTime || 0)); a.pause(); } };
  window.__ografAdvance = async t => {
    for (;;) {
      let next = null;
      for (const [id, x] of timers) if (x.at <= t && (!next || x.at < next[1].at || (x.at === next[1].at && id < next[0]))) next = [id, x];
      if (!next) break;
      const [id, x] = next;
      now = x.at;
      if (x.every) x.at += x.every; else timers.delete(id);
      call(x.cb, x.a);
      await null;
    }
    now = t;
    const due = frames;
    frames = new Map();
    for (const cb of due.values()) call(cb, [now]);
    await null;
    for (const a of animations()) { if (!seen.has(a)) seen.set(a, now); a.pause(); a.currentTime = Math.max(0, now - seen.get(a)); }
  };
})();)js";

QString mimeType(const QString& file) {
    const QString e = QFileInfo(file).suffix().toLower();
    if (e == "js" || e == "mjs") return "text/javascript";
    if (e == "json") return "application/json";
    if (e == "html" || e == "htm") return "text/html";
    if (e == "css") return "text/css";
    if (e == "svg") return "image/svg+xml";
    if (e == "png") return "image/png";
    if (e == "jpg" || e == "jpeg") return "image/jpeg";
    if (e == "gif") return "image/gif";
    if (e == "webp") return "image/webp";
    if (e == "woff2") return "font/woff2";
    if (e == "woff") return "font/woff";
    if (e == "ttf") return "font/ttf";
    if (e == "otf") return "font/otf";
    if (e == "mp4") return "video/mp4";
    if (e == "webm") return "video/webm";
    if (e == "wasm") return "application/wasm";
    return "application/octet-stream";
}

const char* const kHost = "ograf.localhost";

}  // namespace

bool isOGrafManifest(const std::string& path) { return qs(path).toLower().endsWith(".ograf.json"); }

bool readOGraf(const std::string& manifest, OGrafGraphic& out, std::string* error) {
    QFile f(qs(manifest));
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = "Cannot read " + manifest;
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!d.isObject()) {
        if (error) *error = "Not an OGraf manifest (" + pe.errorString().toStdString() + ")";
        return false;
    }
    const QJsonObject o = d.object();
    OGrafGraphic g;
    g.manifest = QFileInfo(qs(manifest)).absoluteFilePath().toStdString();
    g.main = o.value("main").toString().toStdString();
    if (g.main.empty()) {
        if (error) *error = "The OGraf manifest names no main module";
        return false;
    }
    g.id = o.value("id").toString().toStdString();
    g.name = o.value("name").toString(QFileInfo(qs(manifest)).fileName().section('.', 0, 0)).toStdString();
    g.description = o.value("description").toString().toStdString();
    g.version = o.value("version").toVariant().toString().toStdString();
    g.realTime = o.value("supportsRealTime").toBool(true);
    g.nonRealTime = o.value("supportsNonRealTime").toBool(false);
    g.stepCount = o.value("stepCount").toInt(1);
    const QJsonObject schema = o.value("schema").toObject();
    g.schema = compact(schema).toStdString();
    const QJsonObject props = schema.value("properties").toObject();
    for (auto it = props.begin(); it != props.end(); ++it) {
        const QJsonObject p = it.value().toObject();
        OGrafField fd;
        fd.key = it.key().toStdString();
        fd.title = p.value("title").toString(it.key()).toStdString();
        fd.description = p.value("description").toString().toStdString();
        QString type = p.value("type").toString();
        if (p.value("type").isArray())
            for (const QJsonValue& v : p.value("type").toArray())
                if (v.toString() != "null") {
                    type = v.toString();
                    break;
                }
        fd.type = type == "string" || type == "number" || type == "integer" || type == "boolean" ? type.toStdString() : "json";
        for (const QJsonValue& v : p.value("enum").toArray())
            if (v.isString()) fd.choices.push_back(v.toString().toStdString());
        fd.multiline = p.value("gddType").toString() == "multi-line";
        g.fields.push_back(fd);
    }
    for (const QJsonValue& v : o.value("customActions").toArray()) {
        const QJsonObject a = v.toObject();
        if (!a.value("id").toString().isEmpty())
            g.customActions.push_back({a.value("id").toString().toStdString(), a.value("name").toString(a.value("id").toString()).toStdString()});
    }
    out = std::move(g);
    return true;
}

std::string ografDefaultData(const OGrafGraphic& g) {
    const QJsonObject props = parseObject(g.schema).value("properties").toObject();
    QJsonObject data;
    for (auto it = props.begin(); it != props.end(); ++it)
        if (it.value().toObject().contains("default")) data[it.key()] = it.value().toObject().value("default");
    return compact(data).toStdString();
}

std::string ografBrowser() {
    const QString env = prefs::text(QStringLiteral("programs/browser"));
    if (!env.isEmpty()) return QFileInfo(env).isExecutable() ? env.toStdString() : std::string();
    QStringList candidates;
#if defined(Q_OS_MACOS)
    for (const char* app : {"Google Chrome.app/Contents/MacOS/Google Chrome", "Chromium.app/Contents/MacOS/Chromium",
                            "Microsoft Edge.app/Contents/MacOS/Microsoft Edge", "Brave Browser.app/Contents/MacOS/Brave Browser"}) {
        candidates << QStringLiteral("/Applications/") + app << QDir::homePath() + "/Applications/" + app;
    }
#elif defined(Q_OS_WIN)
    for (const char* root : {"PROGRAMFILES", "PROGRAMFILES(X86)", "LOCALAPPDATA"}) {
        const QString r = qEnvironmentVariable(root);
        if (r.isEmpty()) continue;
        candidates << r + "/Google/Chrome/Application/chrome.exe" << r + "/Microsoft/Edge/Application/msedge.exe"
                   << r + "/Chromium/Application/chrome.exe";
    }
#endif
    for (const QString& c : candidates)
        if (QFileInfo(c).isExecutable()) return c.toStdString();
    for (const char* name : {"google-chrome", "google-chrome-stable", "chromium", "chromium-browser", "microsoft-edge",
                             "microsoft-edge-stable", "chrome", "msedge"}) {
        const QString found = QStandardPaths::findExecutable(name);
        if (!found.isEmpty()) return found.toStdString();
    }
    return {};
}

namespace {

// A graphic loaded in a browser of its own and played frame by frame: on a clock the player steps (its timers,
// animation frames, transitions and animations) or, when it can go to any time, told each frame's. renderOGraf takes
// every frame in turn; the live player (ografFrame for playback) the ones it is asked for, stepping through those
// between so each is the same picture.
class Player {
public:
    // Starts the browser and loads the graphic with the job's data. False with why.
    bool open(const OGrafJob& job, const std::atomic<bool>* cancel, std::string* error) {
        job_ = job;
        cancel_ = cancel;
        error_ = error;
        frame_ = -1;
        nextAction_ = 0;
        if (!readOGraf(job.manifest, g_, error)) return false;
        if (job.frames <= 0 || job.width < 1 || job.height < 1 || !(job.fps > 0)) return fail("Nothing to render");
        const std::string exe = ografBrowser();
        if (exe.empty()) return fail("OGraf graphics need Chrome, Chromium or Edge installed (or MONTAGE_CHROMIUM set to one)");
        root_ = QFileInfo(qs(g_.manifest)).absoluteDir();
        rootPath_ = QFileInfo(root_.absolutePath()).canonicalFilePath();

        // Sandboxed, as browsing is, unless it cannot be: Chrome refuses root (containers), and some systems forbid the
        // namespaces its sandbox needs. The page is offline either way.
        bool sandbox = true;
#ifndef _WIN32
        sandbox = geteuid() != 0;
#endif
        // Each frame drawn as soon as it is asked for: not held to a display's rate (60 a second, a picture taking two
        // or three of them, which left about 25 frames a second at most: none to spare for a 25p output and too few for
        // 30p or 50p), and never slowed as a page out of sight.
        Browser::Options options;
        options.extraArgs = {"--disable-gpu-vsync", "--disable-frame-rate-limit", "--disable-renderer-backgrounding",
                             "--disable-backgrounding-occluded-windows", "--disable-background-timer-throttling"};
        browser_ = std::make_unique<Browser>();
        browser_->cancel = cancel;
        if (!browser_->start(exe, job.width, job.height, sandbox, error, options)) {
            if (!sandbox || !browser_->log().toLower().contains("sandbox")) return false;
            browser_ = std::make_unique<Browser>();
            browser_->cancel = cancel;
            if (!browser_->start(exe, job.width, job.height, false, error, options)) return false;
        }
        Browser& b = *browser_;
        harness_ =
            QStringLiteral(
                "<!doctype html><html><head><meta charset=\"utf-8\"><style>html,body{margin:0;padding:0;width:100%;height:100%;"
                "overflow:hidden;background:transparent}</style></head><body><script type=\"module\">\n"
                "window.__ograf = (async () => {\n"
                "  const mod = await import(%1);\n"
                "  const G = mod.default;\n"
                "  if (typeof G !== 'function') throw new Error('The graphic\\'s module has no default export (its element class)');\n"
                "  customElements.define('montage-ograf-graphic', G);\n"
                "  const el = document.createElement('montage-ograf-graphic');\n"
                "  el.style.cssText = 'position:absolute;left:0;top:0;width:100%;height:100%;display:block';\n"
                "  document.body.appendChild(el);\n"
                "  window.__graphic = el;\n"
                "  return true;\n"
                "})();\n"
                "</script></body></html>")
                .arg(compact(QJsonValue("/" + QString::fromStdString(g_.main).remove(QRegularExpression("^(\\./|/)+")))))
                .toUtf8();
        b.onEvent = [this](const QString& method, const QJsonObject& p) { event(method, p); };
        if (!call("Page.enable", {}) || !call("Runtime.enable", {}) ||
            !call("Page.addScriptToEvaluateOnNewDocument", {{"source", QString::fromUtf8(kClock)}}) ||
            !call("Fetch.enable", {{"patterns", QJsonArray{QJsonObject{{"urlPattern", "*"}}}}}) ||
            !call("Emulation.setDeviceMetricsOverride", {{"width", job.width}, {"height", job.height}, {"deviceScaleFactor", 1}, {"mobile", false}}) ||
            !call("Emulation.setDefaultBackgroundColorOverride", {{"color", QJsonObject{{"r", 0}, {"g", 0}, {"b", 0}, {"a", 0}}}}))
            return false;
        return load();
    }

    // Loads the graphic afresh in the page (again from its first frame).
    bool load() {
        frame_ = -1;
        nextAction_ = 0;
        pageError_.clear();
        loaded_ = false;
        if (!call("Page.navigate", {{"url", QStringLiteral("http://%1/__montage/harness.html").arg(kHost)}}) ||
            !browser_->until([&] { return loaded_; }, 60000, error_))
            return false;
        if (!eval("window.__ograf")) return false;

        QJsonValue canSeek;
        if (!eval("typeof __graphic.goToTime === 'function' && typeof __graphic.setActionsSchedule === 'function'", &canSeek)) return false;
        seek_ = g_.nonRealTime && canSeek.toBool();
        const QString data = compact(QJsonDocument::fromJson(QByteArray::fromStdString(job_.data)).isObject()
                                         ? QJsonValue(parseObject(job_.data))
                                         : QJsonValue(QJsonObject{}));
        // (In one go: the data may hold "%1".)
        if (!eval(QStringLiteral("__graphic.load({data: %1, renderType: '%2', renderCharacteristics: {resolution: {width: %3, height: %4}, "
                                 "frameRate: %5}}).then(() => document.fonts.ready).then(() => true)")
                      .arg(data, seek_ ? QStringLiteral("non-realtime") : QStringLiteral("realtime"), QString::number(job_.width),
                           QString::number(job_.height), number(job_.fps))))
            return false;
        actions_ = job_.actions;
        std::stable_sort(actions_.begin(), actions_.end(), [](const OGrafAction& a, const OGrafAction& c) { return a.at < c.at; });
        if (seek_) {
            QStringList schedule;
            for (const OGrafAction& a : actions_)
                schedule << QStringLiteral("{timestamp: %1, action: {type: %2, params: %3}}")
                                .arg(number(a.at * 1000), compact(QJsonValue(qs(a.type))), paramsOf(a));
            if (!eval("__graphic.setActionsSchedule({schedule: [" + schedule.join(',') + "]}).then(() => true)")) return false;
        } else if (!eval("__ografStart(), true")) {
            return false;
        }
        return true;
    }

    int frame() const { return frame_; }
    bool seekable() const { return seek_; }

    // Puts the graphic at frame i: the clock stepped through every frame up to it, or (when it can go to any time)
    // told the time.
    bool step(int i) {
        if (seek_) {
            if (!eval(QStringLiteral("__graphic.goToTime({timestamp: %1}).then(() => true)").arg(number(i * 1000.0 / job_.fps)))) return false;
            frame_ = i;
            return pageError_.empty() || fail("The graphic failed: " + pageError_);
        }
        if (i < frame_ + 1) return fail("The graphic's clock cannot go back");
        while (frame_ < i) {
            if (cancel_ && cancel_->load()) return fail("Cancelled");
            const int f = frame_ + 1;
            const double ms = f * 1000.0 / job_.fps;
            // The actions due by now, each at its own time (not awaited: they finish as the clock runs on).
            for (; nextAction_ < actions_.size() && actions_[nextAction_].at * 1000 <= ms + 1e-6; ++nextAction_) {
                const OGrafAction& a = actions_[nextAction_];
                const QString type = qs(a.type);
                if (type != "playAction" && type != "stopAction" && type != "updateAction" && type != "customAction") continue;
                // (One that fails says so when the frame is taken.)
                if (!eval(QStringLiteral("__ografAdvance(%1).then(() => { Promise.resolve(__graphic.%2(%3)).catch(e => { "
                                         "window.__ografFailed = window.__ografFailed || '%2: ' + ((e && e.message) || e); }); "
                                         "return true; })")
                              .arg(number(a.at * 1000), type, paramsOf(a))))
                    return false;
            }
            QJsonValue failed;
            if (!eval(QStringLiteral("__ografAdvance(%1).then(() => window.__ografFailed || true)").arg(number(ms)), &failed)) return false;
            if (failed.isString()) return fail("The graphic failed: " + failed.toString().toStdString());
            frame_ = f;
            if (!pageError_.empty()) return fail("The graphic failed: " + pageError_);
        }
        return true;
    }

    // The page as it is now: PNG, RGBA with straight alpha.
    bool capture(QByteArray& png) {
        QJsonObject shot;
        if (!call("Page.captureScreenshot", {{"format", "png"}, {"captureBeyondViewport", false}}, &shot)) return false;
        png = QByteArray::fromBase64(shot.value("data").toString().toLatin1());
        return !png.isEmpty() || fail("The browser gave no picture of the graphic");
    }

private:
    bool fail(const std::string& message) {
        if (error_) *error_ = message;
        return false;
    }
    bool call(const char* method, const QJsonObject& params, QJsonObject* r = nullptr) { return browser_->call(method, params, r, error_); }
    // Runs `js` in the page (awaiting what it returns); false with the graphic's error when it throws.
    bool eval(const QString& js, QJsonValue* value = nullptr) {
        QJsonObject r;
        if (!call("Runtime.evaluate", {{"expression", js}, {"awaitPromise", true}, {"returnByValue", true}}, &r)) return false;
        if (r.contains("exceptionDetails")) {
            const QJsonObject d = r.value("exceptionDetails").toObject();
            const QString text = d.value("exception").toObject().value("description").toString(d.value("text").toString());
            return fail("The graphic failed: " + text.section('\n', 0, 0).toStdString());
        }
        if (value) *value = r.value("result").toObject().value("value");
        return true;
    }
    static QString paramsOf(const OGrafAction& a) {
        const QJsonDocument d = QJsonDocument::fromJson(QByteArray::fromStdString(a.params));
        return d.isObject() ? compact(d.object()) : QStringLiteral("{}");
    }

    void event(const QString& method, const QJsonObject& p) {
        Browser& b = *browser_;
        if (method == "Page.loadEventFired") {
            loaded_ = true;
        } else if (method == "Fetch.requestPaused") {
            const QUrl url(p.value("request").toObject().value("url").toString());
            const QString urlPath = url.path(QUrl::FullyDecoded);
            const QString id = p.value("requestId").toString();
            if (url.host() != kHost) {
                b.post("Fetch.failRequest", {{"requestId", id}, {"errorReason", "BlockedByClient"}});
                return;
            }
            QByteArray body;
            QString type = "text/plain";
            int code = 404;
            const QString path = QDir::cleanPath(urlPath);
            if (path == "/__montage/harness.html") {
                body = harness_;
                type = "text/html";
                code = 200;
            } else {
                // Only files really inside its folder (a link out of it is not followed).
                const QString file = QFileInfo(QDir::cleanPath(root_.absoluteFilePath(path.mid(1)))).canonicalFilePath();
                QFile f(file);
                if (!file.isEmpty() && file.startsWith(rootPath_ + "/") && QFileInfo(file).isFile() && f.open(QIODevice::ReadOnly)) {
                    body = f.readAll();
                    type = mimeType(file);
                    code = 200;
                }
            }
            b.post("Fetch.fulfillRequest", {{"requestId", id},
                                            {"responseCode", code},
                                            {"responseHeaders", QJsonArray{QJsonObject{{"name", "Content-Type"}, {"value", type}},
                                                                           QJsonObject{{"name", "Cache-Control"}, {"value", "no-store"}}}},
                                            {"body", QString::fromLatin1(body.toBase64())}});
        } else if (method == "Runtime.exceptionThrown") {
            const QJsonObject d = p.value("exceptionDetails").toObject();
            const QString text = d.value("exception").toObject().value("description").toString(d.value("text").toString());
            if (pageError_.empty()) pageError_ = text.section('\n', 0, 0).toStdString();
        }
    }

    OGrafJob job_;
    OGrafGraphic g_;
    const std::atomic<bool>* cancel_ = nullptr;
    std::string* error_ = nullptr;
    std::unique_ptr<Browser> browser_;
    QDir root_;
    QString rootPath_;
    QByteArray harness_;
    std::string pageError_;  // the graphic's own: an uncaught exception
    bool loaded_ = false, seek_ = false;
    std::vector<OGrafAction> actions_;
    size_t nextAction_ = 0;
    int frame_ = -1;
};

}  // namespace

bool renderOGraf(const OGrafJob& job, const std::string& folder, const OGrafProgress& progress, const std::atomic<bool>* cancel,
                 std::string* error) {
    {
        OGrafGraphic g;
        if (!readOGraf(job.manifest, g, error)) return false;
    }
    if (job.frames <= 0 || job.width < 1 || job.height < 1 || !(job.fps > 0)) {
        if (error) *error = "Nothing to render";
        return false;
    }
    if (ografBrowser().empty()) {
        if (error) *error = "OGraf graphics need Chrome, Chromium or Edge installed (or MONTAGE_CHROMIUM set to one)";
        return false;
    }
    if (!QDir().mkpath(qs(folder))) {
        if (error) *error = "Cannot write " + folder;
        return false;
    }
    Player player;
    if (!player.open(job, cancel, error)) return false;
    for (int i = 0; i < job.frames; ++i) {
        if (cancel && cancel->load()) {
            if (error) *error = "Cancelled";
            return false;
        }
        QByteArray png;
        if (!player.step(i) || !player.capture(png)) return false;
        QFile out(qs(folder) + QStringLiteral("/frame_%1.png").arg(i, 5, 10, QLatin1Char('0')));
        if (!out.open(QIODevice::WriteOnly) || out.write(png) <= 0) {
            if (error) *error = "Cannot write the graphic's frames to " + folder;
            return false;
        }
        if (progress) progress(double(i + 1) / job.frames);
    }
    return true;
}

// ---- On the timeline ------------------------------------------------------------------------------------------

// ---- Keyed data ---------------------------------------------------------------------------------------------------

OGrafDataKeys ografDataKeys(const Effect& g) {
    OGrafDataKeys out;
    const QJsonObject o = parseObject(g.s("dataKeys"));
    for (auto it = o.begin(); it != o.end(); ++it) {
        std::vector<OGrafDataKey> keys;
        for (const QJsonValue& v : it.value().toArray()) {
            const QJsonObject k = v.toObject();
            if (!k.contains("frame")) continue;
            OGrafDataKey key;
            key.frame = roundedNumber(k.value("frame").toDouble());
            key.value = compact(k.value("value")).toStdString();
            key.hold = k.value("hold").toBool(false);
            keys.push_back(key);
        }
        std::stable_sort(keys.begin(), keys.end(), [](const OGrafDataKey& a, const OGrafDataKey& b) { return a.frame < b.frame; });
        // (One key a frame: the last written.)
        std::vector<OGrafDataKey> unique;
        for (const OGrafDataKey& k : keys) {
            if (!unique.empty() && unique.back().frame == k.frame) unique.back() = k;
            else unique.push_back(k);
        }
        if (!unique.empty()) out[it.key().toStdString()] = std::move(unique);
    }
    return out;
}

void setOGrafDataKeys(Effect& g, const OGrafDataKeys& keys) {
    QJsonObject o;
    for (const auto& [field, list] : keys) {
        if (list.empty()) continue;
        QJsonArray a;
        for (const OGrafDataKey& k : list) {
            QJsonObject key{{"frame", double(k.frame)}};
            const QJsonDocument v = QJsonDocument::fromJson(QByteArray("[" + QByteArray::fromStdString(k.value) + "]"));
            key["value"] = v.isArray() && v.array().size() == 1 ? v.array().at(0) : QJsonValue();
            if (k.hold) key["hold"] = true;
            a.append(key);
        }
        o[qs(field)] = a;
    }
    if (o.isEmpty()) g.strings.erase("dataKeys");
    else g.strings["dataKeys"] = compact(o).toStdString();
}

bool setOGrafDataKey(Effect& g, const std::string& field, FrameTime t, const std::string& valueJson, bool hold) {
    OGrafDataKeys keys = ografDataKeys(g);
    std::vector<OGrafDataKey>& list = keys[field];
    // (Written as JSON is: a value that is not JSON is taken as text.)
    const QJsonDocument v = QJsonDocument::fromJson(QByteArray("[" + QByteArray::fromStdString(valueJson) + "]"));
    const std::string value = v.isArray() && v.array().size() == 1 ? compact(v.array().at(0)).toStdString() : compact(QJsonValue(qs(valueJson))).toStdString();
    auto at = std::find_if(list.begin(), list.end(), [t](const OGrafDataKey& k) { return k.frame >= t; });
    if (at != list.end() && at->frame == t) {
        if (at->value == value && at->hold == hold) return false;
        at->value = value;
        at->hold = hold;
    } else {
        list.insert(at, OGrafDataKey{t, value, hold});
    }
    setOGrafDataKeys(g, keys);
    return true;
}

bool removeOGrafDataKey(Effect& g, const std::string& field, FrameTime t) {
    OGrafDataKeys keys = ografDataKeys(g);
    const auto f = keys.find(field);
    if (f == keys.end()) return false;
    const auto at = std::find_if(f->second.begin(), f->second.end(), [t](const OGrafDataKey& k) { return k.frame == t; });
    if (at == f->second.end()) return false;
    f->second.erase(at);
    setOGrafDataKeys(g, keys);
    return true;
}

namespace {

// The keyed data parsed once, for asking it frame after frame.
struct KeyedData {
    QJsonObject base;
    std::map<QString, std::vector<std::pair<FrameTime, std::pair<QJsonValue, bool>>>> keys;  // field -> (frame, (value, hold))
    std::set<QString> integers;

    KeyedData(const Effect& g, const OGrafGraphic* graphic) {
        base = parseObject(g.s("data"));
        for (const auto& [field, list] : ografDataKeys(g)) {
            auto& out = keys[qs(field)];
            for (const OGrafDataKey& k : list) {
                const QJsonDocument v = QJsonDocument::fromJson(QByteArray("[" + QByteArray::fromStdString(k.value) + "]"));
                out.push_back({k.frame, {v.isArray() && v.array().size() == 1 ? v.array().at(0) : QJsonValue(), k.hold}});
            }
        }
        if (graphic)
            for (const OGrafField& f : graphic->fields)
                if (f.type == "integer") integers.insert(qs(f.key));
    }
    bool empty() const { return keys.empty(); }

    QJsonObject at(FrameTime t) const {
        QJsonObject d = base;
        for (const auto& [field, list] : keys) {
            if (list.empty()) continue;
            // The last key at or before t (the first before them all).
            size_t i = 0;
            while (i + 1 < list.size() && list[i + 1].first <= t) ++i;
            QJsonValue v = list[i].second.first;
            if (t > list[i].first && i + 1 < list.size() && !list[i].second.second && v.isDouble() && list[i + 1].second.first.isDouble()) {
                const double a = v.toDouble(), b = list[i + 1].second.first.toDouble();
                const double u = double(t - list[i].first) / double(list[i + 1].first - list[i].first);
                double x = a + (b - a) * u;
                if (integers.count(field)) x = std::round(x);
                v = x;
            }
            d[field] = v;
        }
        return d;
    }
};

}  // namespace

std::string ografDataAt(const Effect& g, FrameTime t, const OGrafGraphic* graphic) {
    const KeyedData k(g, graphic);
    if (k.empty()) {
        const std::string d = g.s("data");
        return d.empty() ? "{}" : d;
    }
    return compact(k.at(t)).toStdString();
}

OGrafJob ografClipJob(const Effect& g, int width, int height, double fps, FrameTime duration) {
    OGrafJob job;
    const auto m = g.strings.find("manifest");
    if (m == g.strings.end() || m->second.empty()) return job;
    job.manifest = m->second;
    const auto d = g.strings.find("data");
    job.data = d != g.strings.end() && !d->second.empty() ? d->second : "{}";
    job.width = width;
    job.height = height;
    job.fps = fps;
    job.frames = int(std::max<FrameTime>(0, duration));
    const double length = fps > 0 ? double(job.frames) / fps : 0;
    OGrafGraphic graphic;
    bool read = false, readOk = false;
    auto graphicRead = [&]() -> const OGrafGraphic* {
        if (!read) readOk = readOGraf(job.manifest, graphic), read = true;
        return readOk ? &graphic : nullptr;
    };
    const auto a = g.strings.find("actions");
    const QJsonDocument given = QJsonDocument::fromJson(QByteArray::fromStdString(a != g.strings.end() ? a->second : std::string()));
    if (given.isArray()) {
        for (const QJsonValue& v : given.array()) {
            const QJsonObject o = v.toObject();
            OGrafAction act;
            act.at = o.value("at").toDouble();
            act.type = o.value("type").toString().toStdString();
            act.params = compact(o.value("params").toObject()).toStdString();
            job.actions.push_back(act);
        }
    } else {
        // Played in at the start, on a step every `advance` seconds (when it has steps), out `out` seconds before the end.
        job.actions.push_back({0, "playAction", "{\"delta\":1}"});
        const double advance = g.p("advance", 0, 0), out = g.p("out", 0, 1);
        const double stopAt = std::max(0.0, length - out);
        if (advance > 0 && graphicRead() && graphic.stepCount != 1) {
            // (Its steps but the first; -1: as many as it likes; 0: none.)
            int steps = graphic.stepCount > 1 ? graphic.stepCount - 1 : graphic.stepCount < 0 ? 1000 : 0;
            for (double t = advance; t < stopAt && steps-- > 0; t += advance) job.actions.push_back({t, "playAction", "{\"delta\":1}"});
        }
        if (out > 0) job.actions.push_back({stopAt, "stopAction", "{}"});
    }
    // Keyed data: loaded as it is on the first frame, then sent whole at each frame it changes.
    if (g.strings.count("dataKeys") && fps > 0) {
        const KeyedData keyed(g, graphicRead());
        if (!keyed.empty()) {
            QJsonObject last = keyed.at(0);
            job.data = compact(last).toStdString();
            for (int f = 1; f < job.frames; ++f) {
                QJsonObject now = keyed.at(f);
                if (now == last) continue;
                job.actions.push_back({f / fps, "updateAction", compact(QJsonObject{{"data", now}}).toStdString()});
                last = std::move(now);
            }
        }
    }
    return job;
}

namespace {

// Every file of a graphic's folder by size and time (an edited graphic renders again), looked at once every two
// seconds at most (frames ask for it one after another).
QString cacheBase() {
    const QString base = prefs::text(QStringLiteral("media/graphicsCache"));
    if (!base.isEmpty()) return base;
    // (in the cache folder when one is chosen; else where it has always been)
    if (!prefs::text(QStringLiteral("cache/folder")).isEmpty()) return cacheFolder() + "/ograf";
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/montage/ograf";
}

// How many whole-clip jobs ografFrame has made (and hashed into their folders).
std::atomic<uint64_t> gClipJobsMade{0};

// (The folder is looked through with nothing locked: one on a slow or sleeping network drive takes seconds, and every
// other graphic's frames would wait for it. Meanwhile frames of the same graphic go by what was last seen; only its
// first look, when nothing has been, is waited for.)
QByteArray folderStamp(const QString& manifest) {
    struct Seen {
        qint64 when = 0;
        QByteArray stamp;
        bool looking = false;
    };
    static std::mutex m;
    static std::condition_variable looked;
    static std::map<QString, Seen> memo;
    static QElapsedTimer clock;
    std::unique_lock lock(m);
    if (!clock.isValid()) clock.start();
    Seen& seen = memo[manifest];  // (never erased: a map's entries stay where they are)
    looked.wait(lock, [&] { return !seen.looking || !seen.stamp.isEmpty(); });
    if (!seen.stamp.isEmpty() && (seen.looking || clock.elapsed() - seen.when < 2000)) return seen.stamp;
    seen.looking = true;
    lock.unlock();
    if (const auto& hook = ografFolderLook()) hook(manifest.toStdString());
    QStringList files;
    QDirIterator it(QFileInfo(manifest).absolutePath(), QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext() && files.size() < 2000) {
        const QFileInfo fi(it.next());
        files << QStringLiteral("%1|%2|%3").arg(fi.absoluteFilePath()).arg(fi.size()).arg(fi.lastModified().toMSecsSinceEpoch());
    }
    files.sort();
    const QByteArray stamp = QCryptographicHash::hash(files.join('\n').toUtf8(), QCryptographicHash::Sha1);
    lock.lock();
    seen.stamp = stamp;
    seen.when = clock.elapsed();
    seen.looking = false;
    looked.notify_all();
    return stamp;
}

}  // namespace

std::function<void(const std::string&)>& ografFolderLook() {
    static std::function<void(const std::string&)> hook;
    return hook;
}

std::string ografCacheFolder(const OGrafJob& job) {
    if (job.manifest.empty()) return {};
    QCryptographicHash h(QCryptographicHash::Sha1);
    const QString manifest = QFileInfo(qs(job.manifest)).absoluteFilePath();
    // (Montage's way of rendering them, and the browser, render differently when they change.)
    const QString browser = qs(ografBrowser());
    h.addData(QByteArrayLiteral("ograf-render-1|"));
    h.addData((browser + "|" + QString::number(QFileInfo(browser).lastModified().toMSecsSinceEpoch()) + "|").toUtf8());
    h.addData(manifest.toUtf8());
    h.addData(folderStamp(manifest));
    h.addData(("|" + qs(job.data) + "|" + QString::number(job.width) + "x" + QString::number(job.height) + "|" + number(job.fps) + "|" +
               QString::number(job.frames)).toUtf8());
    for (const OGrafAction& a : job.actions) h.addData(("|" + number(a.at) + "|" + qs(a.type) + "|" + qs(a.params)).toUtf8());
    return (cacheBase() + "/" + QString::fromLatin1(h.result().toHex())).toStdString();
}

bool ografCached(const OGrafJob& job) {
    const std::string folder = ografCacheFolder(job);
    return !folder.empty() && QFileInfo::exists(qs(folder) + "/done");
}

namespace {

struct Pending {
    std::mutex m;
    std::condition_variable cv;
    bool done = false, ok = false;
    std::string error;
    std::atomic<double> fraction{0};
};
std::mutex gMutex;
std::map<std::string, std::shared_ptr<Pending>> gRunning;
// Renders that failed, and when: not tried again for every frame, but again after a while (the browser was busy, or
// has been installed since).
struct Failure {
    std::string error;
    qint64 at = 0;
};
std::map<std::string, Failure> gFailed;
constexpr qint64 kRetryAfterMs = 120000;

// Keeps the cache to MONTAGE_OGRAF_CACHE_MB (default 2048): the renders finished longest ago go first. Renders left
// half done by a crash go after a day.
void pruneCache(const QString& keep) {
    const QDir base(cacheBase());
    const qint64 limit = prefs::whole(QStringLiteral("media/graphicsCacheMb"));
    struct Entry {
        QString path;
        qint64 bytes = 0, when = 0;
    };
    std::vector<Entry> entries;
    qint64 total = 0;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (const QFileInfo& d : base.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (d.fileName().contains(".part-")) {
            if (now - d.lastModified().toMSecsSinceEpoch() > 24 * 3600 * 1000) QDir(d.absoluteFilePath()).removeRecursively();
            continue;
        }
        const QFileInfo done(d.absoluteFilePath() + "/done");
        if (!done.exists()) continue;
        Entry e{d.absoluteFilePath(), 0, done.lastModified().toMSecsSinceEpoch()};
        for (const QFileInfo& f : QDir(e.path).entryInfoList(QDir::Files)) e.bytes += f.size();
        total += e.bytes;
        entries.push_back(e);
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.when < b.when; });
    for (const Entry& e : entries) {
        if (total <= limit * 1024 * 1024) break;
        if (e.path == keep) continue;
        QDir(e.path).removeRecursively();
        total -= e.bytes;
    }
}

bool prepare(const OGrafJob& job, bool retry, const OGrafProgress& progress, const std::atomic<bool>* cancel, std::string* error) {
    const std::string folder = ografCacheFolder(job);
    if (folder.empty()) {
        if (error) *error = "No graphic chosen";
        return false;
    }
    if (QFileInfo::exists(qs(folder) + "/done")) return true;
    std::shared_ptr<Pending> pending;
    bool mine = false;
    {
        std::lock_guard lock(gMutex);
        if (!retry) {
            const auto f = gFailed.find(folder);
            if (f != gFailed.end() && QDateTime::currentMSecsSinceEpoch() - f->second.at < kRetryAfterMs) {
                if (error) *error = f->second.error;
                return false;
            }
        }
        auto& slot = gRunning[folder];
        if (!slot) {
            slot = std::make_shared<Pending>();
            mine = true;
        }
        pending = slot;
    }
    if (!mine) {
        // Waiting for the render already running (its progress shown; Cancel stops waiting, not it).
        std::unique_lock lock(pending->m);
        while (!pending->cv.wait_for(lock, std::chrono::milliseconds(100), [&] { return pending->done; })) {
            if (progress) progress(pending->fraction.load());
            if (cancel && cancel->load()) {
                if (error) *error = "Cancelled";
                return false;
            }
        }
        if (!pending->ok && error) *error = pending->error;
        return pending->ok;
    }
    // Rendered beside the cache's place and moved there whole.
    const QString part = qs(folder) + QStringLiteral(".part-%1").arg(QRandomGenerator::global()->generate(), 8, 16, QLatin1Char('0'));
    std::string err;
    bool ok = renderOGraf(job, part.toStdString(), [&](double f) {
        pending->fraction = f;
        if (progress) progress(f);
    }, cancel, &err);
    if (ok) {
        QFile done(part + "/done");
        ok = done.open(QIODevice::WriteOnly) && done.write(QByteArray::number(job.frames)) > 0;
        done.close();
        ok = ok && (QDir().rename(part, qs(folder)) || QFileInfo::exists(qs(folder) + "/done"));
        if (!ok) err = "Cannot store the graphic's frames in " + folder;
    }
    if (QFileInfo::exists(part)) QDir(part).removeRecursively();
    if (ok) pruneCache(qs(folder));
    {
        std::lock_guard lock(gMutex);
        gRunning.erase(folder);
        if (ok) gFailed.erase(folder);
        else if (!(cancel && cancel->load())) gFailed[folder] = {err, QDateTime::currentMSecsSinceEpoch()};
    }
    {
        std::lock_guard lock(pending->m);
        pending->done = true;
        pending->ok = ok;
        pending->error = err;
    }
    pending->cv.notify_all();
    if (!ok && error) *error = err;
    return ok;
}

}  // namespace

bool prepareOGraf(const OGrafJob& job, const OGrafProgress& progress, const std::atomic<bool>* cancel, std::string* error) {
    return prepare(job, true, progress, cancel, error);
}

std::string ografFailure(const OGrafJob& job) {
    const std::string folder = ografCacheFolder(job);
    std::lock_guard lock(gMutex);
    const auto f = gFailed.find(folder);
    return f != gFailed.end() ? f->second.error : std::string();
}

// ---- Live: frames drawn as they are asked for ----------------------------------------------------------------

namespace {

// A graphic played in a browser of its own on a thread of its own, its frames drawn as playback asks for them and a
// few ahead, each the picture the whole render would give for it. Let go after half a minute unasked; three at most
// (the one asked for longest ago goes first).
struct Live {
    OGrafJob job;
    std::string key;  // (its cache folder)
    std::mutex m;
    std::condition_variable cv;
    std::multiset<int> asked;     // frames waited for now
    int want = -1;                // the frame asked for last (and those after it rendered ahead)
    std::map<int, QImage> frames; // drawn, premultiplied
    std::string error;
    bool failed = false, done = false;
    std::atomic<bool> stop{false};
    std::chrono::steady_clock::time_point lastAsked = std::chrono::steady_clock::now();
    uint64_t askedAs = 0;  // (the count of live frames asked for, of every graphic, when this one was last: gLiveMutex's)
    std::thread worker;

    static constexpr int kAhead = 12;
    static constexpr int kIdleSeconds = 30;

    // The frame to draw next: the first one waited for that is not drawn, else the first not drawn of those after the
    // last asked. -1 for none. (Caller holds m.)
    int next() const {
        for (int f : asked)
            if (!frames.count(f)) return f;
        if (want < 0) return -1;
        for (int f = want; f < std::min(job.frames, want + kAhead); ++f)
            if (!frames.count(f)) return f;
        return -1;
    }

    void run() {
        Player player;
        bool opened = false;
        std::string err;
        for (;;) {
            int target = -1;
            {
                std::unique_lock lock(m);
                cv.wait_for(lock, std::chrono::milliseconds(250), [&] { return stop.load() || next() >= 0; });
                if (stop) break;
                target = next();
                if (target < 0) {
                    if (std::chrono::steady_clock::now() - lastAsked > std::chrono::seconds(kIdleSeconds)) break;
                    continue;
                }
            }
            bool ok = true;
            if (!opened) ok = opened = player.open(job, &stop, &err);
            // (Back from where its clock is: played again from its first frame.)
            else if (!player.seekable() && target <= player.frame()) ok = player.load();
            QByteArray png;
            ok = ok && player.step(target) && player.capture(png);
            QImage img;
            if (ok) {
                img = QImage::fromData(png, "PNG").convertToFormat(QImage::Format_RGBA8888_Premultiplied);
                if (img.isNull()) ok = false, err = "The browser's picture of the graphic could not be read";
            }
            std::lock_guard lock(m);
            if (!ok) {
                if (!stop) {
                    failed = true;
                    error = err.empty() ? std::string("The graphic could not be drawn") : err;
                }
                break;
            }
            frames[target] = std::move(img);
            // Kept: a few before the last asked (frames asked again while playing back), those ahead, and those waited for.
            for (auto it = frames.begin(); it != frames.end();) {
                if ((it->first < want - 8 || it->first >= want + kAhead + 8) && !asked.count(it->first)) it = frames.erase(it);
                else ++it;
            }
            cv.notify_all();
        }
        std::lock_guard lock(m);
        done = true;
        cv.notify_all();
    }
};

std::mutex gLiveMutex;
uint64_t gLiveAsks = 0;  // (live frames asked for so far, of every graphic: gLiveMutex's)
struct LiveRegistry {
    std::map<std::string, std::shared_ptr<Live>> lives;
    ~LiveRegistry() { stopAll(); }
    void stopAll() {
        std::map<std::string, std::shared_ptr<Live>> all;
        {
            std::lock_guard lock(gLiveMutex);
            all.swap(lives);
        }
        for (auto& [key, live] : all) {
            live->stop = true;
            live->cv.notify_all();
        }
        for (auto& [key, live] : all)
            if (live->worker.joinable()) live->worker.join();
    }
};
LiveRegistry& liveRegistry() {
    static LiveRegistry r;
    return r;
}

// Frame i of the job, drawn live; a null image (and why in gFailed) when it cannot be.
QImage liveFrame(const OGrafJob& job, const std::string& key, int i, bool again = true) {
    std::shared_ptr<Live> live;
    std::vector<std::shared_ptr<Live>> finished;
    {
        std::lock_guard lock(gLiveMutex);
        {
            std::lock_guard fail(gMutex);
            const auto f = gFailed.find(key);
            if (f != gFailed.end() && QDateTime::currentMSecsSinceEpoch() - f->second.at < kRetryAfterMs) return {};
        }
        auto& lives = liveRegistry().lives;
        // (Those that ended: let go.)
        for (auto it = lives.begin(); it != lives.end();) {
            bool over;
            {
                std::lock_guard l(it->second->m);
                over = it->second->done;
            }
            if (over) finished.push_back(it->second), it = lives.erase(it);
            else ++it;
        }
        auto& slot = lives[key];
        if (!slot) {
            // Three kept that are not being shown; those asked for in the last two seconds or among the last eight
            // frames asked for (on screen together, however long each took to start) kept as well, up to eight in all,
            // so several graphics at once do not each start a browser again every frame.
            const auto now = std::chrono::steady_clock::now();
            while (lives.size() > 3) {
                auto oldest = lives.end();
                bool idle = false;
                for (auto it = lives.begin(); it != lives.end(); ++it) {
                    if (it->first == key) continue;
                    const bool itIdle = now - it->second->lastAsked > std::chrono::seconds(2) && gLiveAsks - it->second->askedAs >= 8;
                    if (oldest == lives.end() || (itIdle && !idle) || (itIdle == idle && it->second->lastAsked < oldest->second->lastAsked))
                        oldest = it, idle = itIdle;
                }
                if (oldest == lives.end() || (!idle && lives.size() <= 8)) break;
                oldest->second->stop = true;
                oldest->second->cv.notify_all();
                finished.push_back(oldest->second);
                lives.erase(oldest);
            }
            slot = std::make_shared<Live>();
            slot->job = job;
            slot->key = key;
            Live* l = slot.get();
            slot->worker = std::thread([l] { l->run(); });
        }
        live = slot;
        live->askedAs = ++gLiveAsks;
    }
    for (auto& f : finished)
        if (f->worker.joinable()) f->worker.join();
    std::unique_lock lock(live->m);
    live->asked.insert(i);
    live->want = i;
    live->lastAsked = std::chrono::steady_clock::now();
    live->cv.notify_all();
    // (The first frame waits for the browser to start and the graphic to load.)
    live->cv.wait_for(lock, std::chrono::seconds(90), [&] { return live->frames.count(i) || live->failed || live->done; });
    live->asked.erase(live->asked.find(i));
    if (live->frames.count(i)) return live->frames.at(i);
    if (live->failed) {
        std::lock_guard fail(gMutex);
        gFailed[key] = {live->error, QDateTime::currentMSecsSinceEpoch()};
        return {};
    }
    // (It had just been let go for want of asking: a new one.)
    const bool ended = live->done;
    lock.unlock();
    return ended && again ? liveFrame(job, key, i, false) : QImage();
}

}  // namespace

uint64_t ografClipJobsMade() { return gClipJobsMade.load(); }

int ografLivePlayers() {
    std::lock_guard lock(gLiveMutex);
    int n = 0;
    for (const auto& [key, live] : liveRegistry().lives) {
        std::lock_guard l(live->m);
        n += live->done ? 0 : 1;
    }
    return n;
}

void ografStopLive() { liveRegistry().stopAll(); }

Image ografFrame(const Effect& g, FrameTime t, int w, int h, int sequenceWidth, int sequenceHeight, FrameTime duration, double fps, bool live) {
    Image img(w, h);
    if (w <= 0 || h <= 0 || sequenceWidth <= 0 || sequenceHeight <= 0) return img;
    // Always rendered at the sequence's size (one render for every preview size and transform), then scaled. The job
    // (its keyed data made into actions over the whole clip) and its folder (a hash of all of it) are kept for the few
    // graphics last shown, not made again each frame. Every two seconds the graphic's files (and the browser) are looked
    // at: the job and its hash are made again only when one of them has changed.
    struct Made {
        Effect g;
        int width, height;
        double fps;
        FrameTime duration;
        std::shared_ptr<const OGrafJob> job;
        std::string folder;
        std::chrono::steady_clock::time_point at;
        QByteArray files;  // the graphic's folder and the browser as they were when it was made
    };
    static std::mutex madeMutex;
    static std::deque<Made> made;
    std::shared_ptr<const OGrafJob> jobPtr;
    std::string folder;
    {
        // (what the job and its folder hash read: the graphic's files, and the browser that renders it)
        auto files = [&] {
            const auto m = g.strings.find("manifest");
            if (m == g.strings.end() || m->second.empty()) return QByteArray();
            const QString browser = qs(ografBrowser());
            return folderStamp(QFileInfo(qs(m->second)).absoluteFilePath()) + "|" + browser.toUtf8() + "|" +
                   QByteArray::number(QFileInfo(browser).lastModified().toMSecsSinceEpoch());
        };
        // (Looking at the files, on a drive that can be slow, and making a job are done with nothing locked: other
        // graphics' frames, and this one's on other threads, go on meanwhile. So the entry is found again after it.)
        using Clock = std::chrono::steady_clock;
        auto entry = [&] {
            return std::find_if(made.begin(), made.end(), [&](const Made& m) {
                return m.width == sequenceWidth && m.height == sequenceHeight && m.fps == fps && m.duration == duration && m.g == g;
            });
        };
        std::unique_lock lock(madeMutex);
        QByteArray stamp;
        if (auto it = entry(); it != made.end()) {
            jobPtr = it->job;
            folder = it->folder;
            if (Clock::now() - it->at > std::chrono::seconds(2)) {
                const QByteArray had = it->files;
                lock.unlock();
                stamp = files();
                lock.lock();
                it = entry();
                if (stamp == had) {
                    if (it != made.end() && it->files == had) it->at = Clock::now();  // (unchanged)
                } else {
                    if (it != made.end() && it->files == had) made.erase(it);
                    jobPtr = nullptr;
                }
            }
        }
        lock.unlock();
        if (!jobPtr) {
            if (stamp.isEmpty()) stamp = files();
            jobPtr = std::make_shared<const OGrafJob>(ografClipJob(g, sequenceWidth, sequenceHeight, fps, duration));
            folder = ografCacheFolder(*jobPtr);
            gClipJobsMade.fetch_add(1);
            lock.lock();
            // (one that another thread made meanwhile gives way: this one's files were looked at later or as late)
            if (auto it = entry(); it != made.end()) made.erase(it);
            made.push_front({g, sequenceWidth, sequenceHeight, fps, duration, jobPtr, folder, Clock::now(), stamp});
            if (made.size() > 8) made.pop_back();
        }
    }
    const OGrafJob& job = *jobPtr;
    if (job.manifest.empty() || job.frames <= 0) return img;
    const int i = int(std::clamp<FrameTime>(t, 0, job.frames - 1));
    // (Playback marks its thread live: audio/PluginHost.h.)
    live = live || plugins::renderingRealtime();
    QImage q;
    if (!folder.empty() && QFileInfo::exists(qs(folder) + "/done")) {
        q = QImage(qs(folder) + QStringLiteral("/frame_%1.png").arg(i, 5, 10, QLatin1Char('0')));
    } else if (live) {
        // Playing: drawn now, as it is shown (rather than the whole clip first).
        q = liveFrame(job, folder, i);
    } else {
        if (!prepare(job, false, {}, nullptr, nullptr)) return img;
        q = QImage(qs(ografCacheFolder(job)) + QStringLiteral("/frame_%1.png").arg(i, 5, 10, QLatin1Char('0')));
    }
    if (q.isNull()) return img;
    q = q.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    if (q.width() != w || q.height() != h) q = q.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    for (int y = 0; y < h; ++y) {
        const uchar* s = q.constScanLine(y);
        float* d = img.row(y);
        for (int x = 0; x < w * 4; ++x) d[x] = s[x] / 255.0f;
    }
    return img;
}

}  // namespace montage
