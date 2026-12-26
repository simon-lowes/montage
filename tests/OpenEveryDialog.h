// Montage tests — opens every dialog the application has, one after another, for what looks at each (EveryDialog.h's
// DialogWatch): every command, menu entry and button whose name ends in "…" is used, with each clip of a project that
// has every kind of clip, bin, transcript, script and camera angle in it, and so is every such button inside the
// dialogs that open. The few that open some other way have a line of their own at the end.
#pragma once

#include <QAction>
#include <QComboBox>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QToolButton>
#include <set>

#include "AutoDuckDialog.h"
#include "CaptionsPanel.h"
#include "CompareDialog.h"
#include "EditorState.h"
#include "EveryDialog.h"
#include "EveryKindProject.h"
#include "ExportDialog.h"
#include "GettingStarted.h"
#include "HelpManual.h"
#include "InterpretFootageDialog.h"
#include "Keymap.h"
#include "LensCorrectionDialog.h"
#include "LinkMediaDialog.h"
#include "LinedScriptPanel.h"
#include "MainWindow.h"
#include "MediaBinWidget.h"
#include "MulticamPanel.h"
#include "Multiviewer.h"
#include "PreferencesDialog.h"
#include "RepairMediaDialog.h"
#include "Settings.h"
#include "SimpleAnalysis.h"
#include "SoundSamplesDialog.h"
#include "StartWindow.h"
#include "StemsDialog.h"
#include "TranscribeDialog.h"
#include "TranscriptPanel.h"
#include "VoiceConvert.h"
#include "core/ProjectIO.h"
#include "media/LensDatabase.h"
#include "media/Decoder.h"
#include "render/Exporter.h"

namespace montage::testing {

// everyKindProject with what some dialogs need besides: two camera files, a multicam clip of them, the speech's words, a
// script and a generated caption track's text. Saved in `folder`; false when a camera file could not be made.
inline bool saveProjectForDialogs(const std::string& data, const QString& folder, QString* path) {
    Project p = everyKindProject(data);
    std::vector<Id> cameras;
    for (int i = 0; i < 2; ++i) {
        Project one;
        one.sequences.push_back(makeSequence(one, "camera", 192, 108, Rational{25, 1}, 1, 1));
        one.activeSequence = one.sequences.back().id;
        Clip c = makeGeneratorClip(one, "color", 30);
        c.generator.params["color.r"] = i ? 0.8 : 0.1;
        edit::overwrite(one, *one.active(), {TrackKind::Video, 0}, c);
        ExportSettings s;
        s.path = QDir(folder).filePath(i ? QStringLiteral("camera-b.mp4") : QStringLiteral("camera-a.mp4")).toStdString();
        s.audioCodec = "none", s.preset = "ultrafast";
        MediaItem m;
        if (!exportSequence(one, *one.active(), s, {}, nullptr, nullptr) || !probeMedia(s.path, m)) return false;
        m.id = p.newId();
        p.media.push_back(m);
        cameras.push_back(m.id);
    }
    auto words = std::make_shared<Transcript>();
    words->language = "en";
    TranscriptSegment seg;
    double t = 0.3;
    for (const char* w : {"And", "so,", "my", "fellow", "Americans,", "ask", "not", "what", "your", "country", "can", "do", "for", "you."}) {
        seg.words.push_back({t, t + 0.4, w, 1});
        t += 0.6;
    }
    words->segments.push_back(seg);
    for (MediaItem& m : p.media)
        if (m.name == "jfk.wav") m.transcript = words;
    p.script.text = "INT. HALL - DAY\n\nA speaker at a desk.\n\nSPEAKER\nAnd so, my fellow Americans.\n";
    p.bins.push_back("Cameras");
    if (!edit::placeMedia(p, *p.active(), cameras[0], 400, 0, 30, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false).ok) return false;
    *path = QDir(folder).filePath(QStringLiteral("every.montage"));
    return saveProject(p, path->toStdString());
}

// (the test language stands in brackets, after marks that make it longer)
inline bool opensSomething(QString text) {
    while (text.endsWith(QLatin1Char('~')) || text.endsWith(QLatin1Char(' ')) || text.endsWith(QChar(0x27E7))) text.chop(1);
    return text.endsWith(QStringLiteral("…")) || text.endsWith(QStringLiteral("..."));
}

// Which button or menu entry it is, the same in every language: its panel, its name, and its place among those alike.
inline QString placeOf(const QObject* o, std::map<QString, int>& alike) {
    QStringList in{o->objectName().isEmpty() ? QString::fromLatin1(o->metaObject()->className()) : o->objectName()};
    for (const QObject* p = o->parent(); p; p = p->parent())
        if (const auto* dock = qobject_cast<const QDockWidget*>(p)) in.prepend(dock->objectName());
    const QString name = in.join(QLatin1Char('/'));
    return QStringLiteral("%1 %2").arg(name).arg(alike[name]++);
}

// Which commands and buttons opened a dialog no other had before them, and with which clip: found by the first time
// through, so the same dialogs in another language take a fraction of the time.
struct DialogPlan {
    std::map<QString, size_t> openers;
    bool made = false;
};

// Opens them all. `project` is saveProjectForDialogs'.
inline void openEveryDialog(MainWindow& w, DialogWatch& watch, const QString& project, const QString& folder, DialogPlan& plan) {
    EditorState* st = w.state();
    auto load = [&] {
        st->newProject();
        w.openProject(project);
        st->setPlayhead(0);
    };
    auto settle = [] {
        QApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    // Inside each dialog, once: its own buttons that open something more.
    std::set<QString> been;
    auto press = [&](QDialog* d, const QString& name) {
        if (!been.insert(name).second || d->inherits("QFileDialog") || d->inherits("QMessageBox")) return;
        const QPointer<QDialog> kept = d;
        QList<QPointer<QAbstractButton>> buttons;
        for (auto* b : d->findChildren<QAbstractButton*>())
            if (opensSomething(b->text()) || b->objectName() == QLatin1String("showCrashReport")) buttons << b;
        for (const auto& b : buttons)
            if (kept && kept->isVisible() && b && b->window() == kept && b->isEnabled()) {
                b->click();
                watch.finish();
            }
    };
    // A file a dialog asks for while this is set.
    QString file;
    watch.then = [&](QDialog* d, const QString& name) {
        const QPointer<QDialog> kept = d;
        if (auto* asks = qobject_cast<QFileDialog*>(d); asks && !file.isEmpty()) {
            if (auto* name = asks->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"))) name->setText(QDir::toNativeSeparators(file));
            QMetaObject::invokeMethod(asks, "accept");
            if (kept && kept->isVisible()) DialogWatch::shut(kept);
            return;
        }
        press(d, name);
        if (kept) DialogWatch::shut(kept);
    };

    // The commands, each with the clips it takes until it opens something.
    load();
    size_t named = watch.seen.size();
    std::vector<Id> clips{0};
    for (const auto* tracks : {&st->sequence()->videoTracks, &st->sequence()->audioTracks})
        for (const Track& t : *tracks)
            for (const Clip& c : t.clips) clips.push_back(c.id);
    const auto commands = keymap::actions(&w);
    const std::set<QAction*> known(commands.begin(), commands.end());
    for (QAction* a : commands) {
        if (!opensSomething(a->text())) continue;
        const QString id = keymap::idOf(a);
        const auto planned = plan.openers.find(id);
        if (plan.made && planned == plan.openers.end()) continue;
        bool opened = false;
        for (size_t i = plan.made ? planned->second : 0; i < clips.size() && !opened; ++i) {
            load();
            if (clips[i]) {
                st->setSelection({clips[i]});
                st->setPlayhead(edit::clipById(*st->sequence(), clips[i])->start);
            }
            settle();
            if (!a->isEnabled()) continue;
            const size_t before = watch.count;
            watch.open(id, [&] { a->trigger(); });
            opened = watch.count > before;
            if (watch.seen.size() > named && !plan.made) plan.openers[id] = i;
            named = watch.seen.size();
        }
    }
    // Every panel's buttons and menus, with a clip of each kind selected.
    for (const char* kind : {"Title", "jfk.wav"}) {
        load();
        for (const Id id : clips)
            if (const Clip* c = id ? edit::clipById(*st->sequence(), id) : nullptr; c && c->name == kind) st->setSelection({id});
        for (auto* panel : w.findChildren<QDockWidget*>()) panel->show();
        w.findChild<TranscriptPanel*>()->setMode(TranscriptPanel::Mode::Sequence);
        w.findChild<TranscriptPanel*>()->selectWords(2, 3);
        settle();
        QList<QPointer<QAbstractButton>> buttons;
        for (auto* b : w.findChildren<QAbstractButton*>())
            if (opensSomething(b->text()) || b->objectName().startsWith(QLatin1String("expression_"))) buttons << b;
        // (what opened nothing new the first time is passed over the next)
        auto use = [&](const QString& which, const QString& by, const std::function<void()>& open) {
            if (plan.made && !plan.openers.count(which)) return;
            watch.open(by, open);
            if (watch.seen.size() > named && !plan.made) plan.openers[which] = 0;
            named = watch.seen.size();
        };
        bool formula = false;  // (one of them: they all open the same)
        std::map<QString, int> alike;
        QStringList places;
        for (const auto& b : buttons) places << QStringLiteral("%1 button %2").arg(QLatin1String(kind), placeOf(b, alike));
        for (int i = 0; i < buttons.size(); ++i) {
            const auto& b = buttons[i];
            const QString which = places[i];
            if (!b || !b->isEnabled() || qobject_cast<QDialog*>(b->window())) continue;
            if (b->objectName().startsWith(QLatin1String("expression_")) && std::exchange(formula, true)) continue;
            use(which, QStringLiteral("button %1 “%2”").arg(b->objectName(), b->text()), [&] { b->click(); });
        }
        QList<QPointer<QAction>> actions;
        for (auto* a : w.findChildren<QAction*>())
            if (!known.count(a) && opensSomething(a->text())) actions << a;
        places.clear();
        for (const auto& a : actions) places << QStringLiteral("%1 menu %2").arg(QLatin1String(kind), placeOf(a, alike));
        for (int i = 0; i < actions.size(); ++i) {
            const auto& a = actions[i];
            const QString which = places[i];
            if (a && a->isEnabled()) use(which, QStringLiteral("menu %1 “%2”").arg(a->objectName(), a->text()), [&] { a->trigger(); });
        }
    }

    // Those that open some other way.
    load();
    const Project& p = st->project();
    auto media = [&](const char* name) -> const MediaItem* {
        for (const MediaItem& m : p.media)
            if (m.name == name) return &m;
        return nullptr;
    };
    auto clip = [&](const char* name) -> Id {
        for (const Id id : clips)
            if (const Clip* c = id ? edit::clipById(*st->sequence(), id) : nullptr; c && c->name == name) return id;
        return 0;
    };
    auto made = [&](const char* by, auto make) {
        watch.open(QLatin1String(by), [&] {
            auto* d = make();
            d->setAttribute(Qt::WA_DeleteOnClose);
            d->show();
        });
    };
    const Id speech = clip("jfk.wav"), camera = media("camera-a.mp4") ? media("camera-a.mp4")->id : 0, other = media("camera-b.mp4") ? media("camera-b.mp4")->id : 0;
    made("Lower Under Speech", [&] { return new AutoDuckDialog(st, {speech}, &w); });
    made("Interpret Footage", [&] { return new InterpretFootageDialog(*media("camera-a.mp4"), 1, &w); });
    made("Keyboard Shortcuts", [&] { return new keymap::Dialog(&w); });
    made("Correct Lens", [&] { return new LensCorrectionDialog(lensDatabase(), LensChoice(), QStringLiteral("camera-a.mp4"), &w); });
    made("Link Media", [&] { return new LinkMediaDialog(st, &w); });
    made("Optional models", [&] { return new ModelOfferDialog(simpleModels(), &w); });
    made("Repair Media", [&] { return new RepairMediaDialog(st, &w); });
    made("Sound samples", [&] { return new SoundSamplesDialog(st, speech, &w); });
    made("Separate Stems", [&] { return new StemsDialog(&w); });
    made("Transcribe", [&] { return new TranscribeDialog(2, &w); });
    made("Convert Voice", [&] { return new VoiceConvertDialog(st, speech, 0, &w); });
    made("Getting started", [&] { return new GettingStartedDialog(&w); });
    made("Manual", [&] { return new HelpManual(&w); });
    watch.open(QStringLiteral("Compare Sequences"), [&] { w.compareWith(p.sequences.back().id); });
    watch.open(QStringLiteral("Speed Editor keys"), [&] { w.speedEditorKeysDialog()->show(); });
    watch.open(QStringLiteral("Create Multicam Clip"), [&] { MulticamPanel::createMulticamDialog(st, {camera, other}, &w); });
    watch.open(QStringLiteral("Merge Clips"), [&] { w.findChild<MediaBinWidget*>()->mergeClipsDialog(camera, {media("jfk.wav")->id}); });
    watch.open(QStringLiteral("Create Proxy Media"), [&] { w.findChild<MediaBinWidget*>()->proxyOptionsDialog(); });
    watch.open(QStringLiteral("Sounds to Caption"), [&] { w.findChild<CaptionsPanel*>()->editSoundCaptions(); });
    watch.open(QStringLiteral("Generate Captions"), [&] { w.findChild<CaptionsPanel*>()->generateDialog(); });
    watch.open(QStringLiteral("A job’s progress"), [&] {
        qputenv("MONTAGE_JOBS_PAUSE_AT", "0");  // (held at its start, so it lasts until its progress is seen)
        AutoDuckDialog::apply(st, {st->sequence()->audioTracks[1].clips.back().id}, {0}, DuckOptions(), &w);
        qunsetenv("MONTAGE_JOBS_PAUSE_AT");
    });
    watch.open(QStringLiteral("Start window, the first time"), [&] {
        const QVariant was = appSettings().value(QStringLiteral("welcome/seen"));
        appSettings().remove(QStringLiteral("welcome/seen"));
        auto* d = new StartWindow(&w);
        d->setAttribute(Qt::WA_DeleteOnClose);
        if (was.isValid()) appSettings().setValue(QStringLiteral("welcome/seen"), was);
        d->show();
    });
    if (auto* again = w.findChild<QAction*>(QStringLiteral("regenerateWords"))) {
        auto* transcript = w.findChild<TranscriptPanel*>();
        transcript->setMode(TranscriptPanel::Mode::Sequence);
        transcript->selectWords(2, 3);
        watch.open(QStringLiteral("Regenerate Words"), [&] { again->trigger(); });
    }
    {
        Multiviewer inputs(st, &w);
        watch.open(QStringLiteral("Multiviewer, Add Input"), [&] { inputs.findChild<QAbstractButton*>(QStringLiteral("multiviewAdd"))->click(); });
    }
    // The multicam clip, made and placed, and its speakers' turns.
    load();
    if (const Id show = MulticamPanel::createMulticam(st, {camera, other}, MulticamPanel::Sync::InPoints, QStringLiteral("Show"), &w)) {
        st->apply(QStringLiteral("Place"), [show](Project& q, Sequence& s) { return edit::placeMedia(q, s, show, 500, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false); });
        st->setPlayhead(505);
        settle();
        watch.open(QStringLiteral("Auto Switch by Speaker"), [&] { w.findChild<MulticamPanel*>()->autoSwitch(); });
    }
    // A broadcaster's metadata, in the Export dialog; settings read from a file; a report of a crash; a note on a line of
    // the script; another project's sequences.
    watch.open(QStringLiteral("AS-11 Metadata"), [&] {
        const auto d = std::make_unique<ExportDialog>(st, &w);  // (closed while its own dialog is open, so not deleted by it)
        auto* preset = d->findChild<QComboBox*>(QStringLiteral("exportPreset"));
        auto* delivery = d->findChild<QComboBox*>(QStringLiteral("exportMxfDelivery"));
        auto* metadata = d->findChild<QAbstractButton*>(QStringLiteral("exportAs11Metadata"));
        for (int i = 0; preset && i < preset->count() && !metadata->isEnabled(); ++i) {
            preset->setCurrentIndex(i);
            for (int k = delivery->count() - 1; k > 0 && !metadata->isEnabled(); --k) delivery->setCurrentIndex(k);
        }
        been.insert(QStringLiteral("ExportDialog"));
        d->show();
        metadata->click();
    });
    const QString settings = QDir(folder).filePath(QStringLiteral("settings.json")), report = QDir(folder).filePath(QStringLiteral("crash-1.txt"));
    PreferencesDialog preferences(&w);
    QString why;
    if (QFile f(settings); f.open(QIODevice::WriteOnly)) f.write(R"({"montage-settings": 1, "settings": {"jobs/at_once": 7, "programs/python": "/elsewhere/python"}})");
    watch.open(QStringLiteral("Read Settings"), [&] {
        QDialog* review = nullptr;
        preferences.loadFrom(settings, nullptr, &why, &review);
        if (review) review->show();
    });
    if (QFile f(report); f.open(QIODevice::WriteOnly)) f.write("Montage crash report\n");
    watch.open(QStringLiteral("Crash Report"), [&] { w.offerCrashReports({report}); });
    if (auto* script = w.findChild<QWidget*>(QStringLiteral("linedScriptPages"))) {
        watch.choose = [](QMenu* menu) -> QAction* {
            for (QAction* a : menu->actions())
                if (opensSomething(a->text())) return a;
            return nullptr;
        };
        if (auto* dock = w.findChild<QDockWidget*>(QStringLiteral("linedScript"))) dock->show(), dock->raise();
        settle();
        watch.open(QStringLiteral("Script Note"), [&] {
            // (somewhere on the first page is a line)
            for (int y = 10; y < script->height() && !watch.seen.count(QStringLiteral("scriptNoteDialog")); y += 6)
                for (const double x : {0.25, 0.4, 0.55}) {
                    const QPointF where(script->width() * x, y);
                    QMouseEvent e(QEvent::MouseButtonPress, where, script->mapToGlobal(where), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
                    QApplication::sendEvent(script, &e);
                }
        });
        watch.choose = {};
    }
    file = project;
    for (QAction* a : commands)
        if (keymap::idOf(a).contains(QLatin1String("Import from Project"))) watch.open(keymap::idOf(a), [&] { a->trigger(); });
    file.clear();
    watch.then = {};
    plan.made = true;
    st->newProject();
}

}  // namespace montage::testing
