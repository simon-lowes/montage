// Montage — where Simple mode's Ideas cards get their ideas: the idea generator (core/IdeaGenerator) over the open
// project, run off the window's thread, with the cards' titles and the generator's themes from render/IdeaTitles.
//
// Each ask runs on a copy of the generator and a snapshot of the project, so the window goes on while a recipe reads
// footage (the polish ideas measure every shot; a vertical short looks for its subject). The panel asks one thing at a
// time (IdeasPanel::Source::ask); what the copy advanced is taken back when its answer comes (IdeaGenerator::adopt),
// and what is learned meanwhile stays. Another project or sequence, or the view going, stops the ask running: its
// recipes stop reading footage and its answer is dropped.
//
// A whole-cut idea's card shows its template title at once (templateIdeaTitle); when the local language model is
// installed, the model's title follows (retitled). Themes, when the generator widens, come from suggestThemes: the
// model's when it is installed, else the footage's own commonest words. The model is loaded once, on the worker, and
// never downloaded from here.
#pragma once

#include <QObject>
#include <functional>
#include <memory>
#include <string>

#include "IdeasPanel.h"
#include "core/IdeaGenerator.h"

namespace montage {

class EditorState;

class IdeaSource : public QObject {
    Q_OBJECT
public:
    // `seed`: where the generator's choices start; its learning is the user's (IdeaPreferences, kept as it goes).
    IdeaSource(EditorState* state, uint64_t seed, QObject* parent = nullptr);
    ~IdeaSource() override;  // stops what runs (without waiting for it)

    // The panel's source: asks off the window's thread, and Not this, the reasons and Use this learned at once.
    IdeasPanel::Source source();
    // The generator (the window's own; asks run on copies of it).
    ideas::IdeaGenerator* generator() const { return generator_.get(); }
    // Stops the ask running; its answer is dropped.
    void cancel();
    // An ask is running.
    bool busy() const;

    // The title a card shows for an idea at once (whole cuts get one from templateIdeaTitle; polish ideas keep theirs).
    static std::string templateTitle(const Project& p, const ideas::Idea& idea);

    // For tests: called on the worker at the start of each ask.
    std::function<void()> workHook;

signals:
    // A better title for the idea with this key (the language model's).
    void retitled(const QString& key, const QString& title);

private:
    struct Shared;
    EditorState* state_;
    std::unique_ptr<ideas::IdeaGenerator> generator_;
    std::shared_ptr<Shared> shared_;
    std::shared_ptr<std::atomic<bool>> running_;  // the running ask's stop flag
};

}  // namespace montage
