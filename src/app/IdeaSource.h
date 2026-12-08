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
// model's when it is installed, else the footage's own commonest words. The model is loaded once, on the worker (looked
// for again until it is installed), and never downloaded from here. Its titles still being made stop when the source
// goes.
#pragma once

#include <QObject>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "IdeasPanel.h"
#include "core/IdeaGenerator.h"

namespace montage {

class EditorState;
class LanguageModel;

class IdeaSource : public QObject {
    Q_OBJECT
public:
    // `seed`: where the generator's choices start; its learning is the user's (IdeaPreferences, kept as it goes).
    IdeaSource(EditorState* state, uint64_t seed, QObject* parent = nullptr);
    ~IdeaSource() override;  // stops what runs, the language model's titles too (without waiting for it)

    // The panel's source: asks off the window's thread, and Not this, the reasons and Use this learned at once.
    IdeasPanel::Source source();
    // The generator (the window's own; asks run on copies of it).
    ideas::IdeaGenerator* generator() const { return generator_.get(); }
    // Stops the ask running; its answer is dropped. (A title still being made for an idea already answered goes on: its
    // card still shows the idea.)
    void cancel();
    // An ask is running.
    bool busy() const;

    // The title a card shows for an idea at once (whole cuts get one from templateIdeaTitle; polish ideas keep theirs).
    static std::string templateTitle(const Project& p, const ideas::Idea& idea);

    // For tests: called on the worker at the start of each ask.
    std::function<void()> workHook;
    // For tests: called on the worker where the language model's title for an answered idea starts (with the model
    // held), given the flag that stops it.
    std::function<void(const std::atomic<bool>& stop)> titleHook;
    // For tests: whether the language model is installed, and loading it (installedLanguageModel by default). It is
    // looked for again while it is not installed, so one downloaded after startup is used; one that fails to load is
    // not tried again.
    void setLanguageModelLookup(std::function<bool()> installed, std::function<std::shared_ptr<LanguageModel>()> load);

signals:
    // A better title for the idea with this key (the language model's).
    void retitled(const QString& key, const QString& title);

private:
    struct Shared;
    EditorState* state_;
    std::unique_ptr<ideas::IdeaGenerator> generator_;
    std::shared_ptr<Shared> shared_;
    std::shared_ptr<std::atomic<bool>> running_;  // the running ask's stop flag
    // The flags of asks answered whose language-model title may still be being made (set when the source goes).
    std::vector<std::weak_ptr<std::atomic<bool>>> titling_;
};

}  // namespace montage
