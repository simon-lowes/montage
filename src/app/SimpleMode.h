// Montage — Simple mode: an optional view over the same project and the same application. One switch (Simple / Full,
// at the top right of the menu bar and in the View menu, remembered per user) turns the window into four parts — the
// media as big tiles with an "Add photos, videos and music" button and drag and drop, one player (play, a scrub bar,
// full screen), the story row and the Ideas cards — under three menus (File, Edit and Help) with the basic shortcuts.
//
// Nothing is converted and nothing is taken away. Simple edits go through the same edit operations and undo history,
// and the Program monitor's controller plays both views. Switching back to Full puts back exactly what was there:
// the panels as they were laid out, every menu and every shortcut (a Full-only shortcut has no key while Simple is on,
// and gets its own key back). The first time the start window shows, its held place asks how the editor wants to
// start: "Just want to make a video?" (Simple) or "I know editing" (Full).
#pragma once

#include <QByteArray>
#include <QKeySequence>
#include <QList>
#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "core/Model.h"

class QAction;
class QButtonGroup;
class QDockWidget;
class QLabel;
class QListView;
class QMainWindow;
class QMenu;
class QPushButton;
class QShortcut;
class QSlider;
class QToolButton;

namespace montage {

class EditorState;
class IdeaSource;
class IdeasPanel;
namespace ideas {
class IdeaGenerator;
}
class MediaBinModel;
class PlaybackController;
class SimpleAnalysis;
class StartWindow;
class StarterPackMenu;
class StoryClipSettings;
class StoryRow;
class ViewerWidget;

// The Simple window's central widget: media tiles, the player, the story row's place and the Ideas panel's place.
class SimpleView : public QWidget {
    Q_OBJECT
public:
    // `restoreProgram` puts the Program monitor's controller back on the open sequence after an idea's preview;
    // `fullScreen` is the window's Full Screen Program command.
    SimpleView(EditorState* state, PlaybackController* program, std::function<void()> restoreProgram, QAction* fullScreen,
               QWidget* parent = nullptr);
    ~SimpleView() override;

    QListView* mediaTiles() const { return tiles_; }
    MediaBinModel* mediaModel() const { return model_; }
    QPushButton* addButton() const { return add_; }
    ViewerWidget* player() const { return player_; }
    QToolButton* playButton() const { return play_; }
    QSlider* scrubBar() const { return scrub_; }
    QToolButton* fullScreenButton() const { return fullScreen_; }
    // The Ideas panel, its ideas from an ideas::IdeaGenerator over the open project (learning kept for this user), made
    // off the window's thread (app/IdeaSource).
    IdeasPanel* ideas() const { return ideas_; }
    IdeaSource* ideaSource() const { return ideaSource_; }
    ideas::IdeaGenerator* generator() const;
    // Places other parts fill: the story row ("simpleStoryRow"), the selected clip's settings ("simpleClipSettings")
    // the one-button export ("simpleExportPlace", beside the media's Add button) and the Ideas panel ("simpleIdeas").
    // Each has a layout of its own.
    QWidget* storyRowPlace() const { return storyRow_; }
    QWidget* clipSettingsPlace() const { return clipSettings_; }
    QWidget* exportPlace() const { return export_; }
    QWidget* ideasPlace() const { return ideasPlace_; }
    // The story row (app/StoryRow.h) and the selected clip's settings, in their places.
    StoryRow* storyRow() const { return story_; }
    StoryClipSettings* clipSettings() const { return settings_; }
    // Simple's own Play / Pause (Space while the media, the player or the story row has the focus) and Add (Ctrl+I).
    QAction* playAction() const { return playAction_; }
    QAction* addMediaAction() const { return addAction_; }
    // The starter pack (its music, sounds and titles), from the button beside Add and from Simple's File menu.
    StarterPackMenu* starterMenu() const { return starter_; }
    // "Get more ideas (size)" under the ideas, while optional models are missing: the one prompt for them
    // (offerSimpleModels, or offerModelsHook for tests), and the ideas asked for again afterwards.
    QPushButton* moreIdeasButton() const { return moreIdeas_; }
    void refreshModelsOffer();
    std::function<bool()> offerModelsHook;
    // Edit › Forget My Idea Preferences: what was learned from Not this and Use this is cleared for this user.
    QAction* forgetPreferencesAction() const { return forget_; }

    // Imports files as the Add button and a drop of files do (the ids made).
    std::vector<Id> addFiles(const QStringList& paths);
    // The Add button: files chosen in a dialog (or by chooseFilesHook, for tests).
    void addDialog();
    std::function<QStringList()> chooseFilesHook;

    // The media shown as tiles (every picture, video and sound, as the project lists them).
    std::vector<Id> shownMedia() const;

signals:
    // A tile opened (Enter or a double-click): it is put at the end of the story (sound alone, of the music row).
    void tileActivated(montage::Id media);

private:
    void refreshMedia();
    void refreshScrub();
    void showPosition(FrameTime t);

    EditorState* state_;
    PlaybackController* program_;
    QListView* tiles_ = nullptr;
    MediaBinModel* model_ = nullptr;
    QPushButton* add_ = nullptr;
    QLabel* empty_ = nullptr;
    ViewerWidget* player_ = nullptr;
    QToolButton* play_ = nullptr;
    QSlider* scrub_ = nullptr;
    QLabel* time_ = nullptr;
    QToolButton* fullScreen_ = nullptr;
    QWidget* storyRow_ = nullptr;
    QWidget* clipSettings_ = nullptr;
    QWidget* export_ = nullptr;
    QWidget* ideasPlace_ = nullptr;
    StoryRow* story_ = nullptr;
    StoryClipSettings* settings_ = nullptr;
    IdeasPanel* ideas_ = nullptr;
    IdeaSource* ideaSource_ = nullptr;
    QAction* playAction_ = nullptr;
    QAction* addAction_ = nullptr;
    StarterPackMenu* starter_ = nullptr;
    QPushButton* moreIdeas_ = nullptr;
    QAction* forget_ = nullptr;
    QTimer refresh_;
    bool scrubbing_ = false;
};

// The switch and what it does to the window.
class SimpleMode : public QObject {
    Q_OBJECT
public:
    // Made after the window's menus (before its keys are loaded, so View › Simple Mode can be given a key).
    SimpleMode(QMainWindow* window, EditorState* state, PlaybackController* program, std::function<void()> restoreProgram);
    ~SimpleMode() override;

    bool isSimple() const { return simple_; }
    // Switches the window (remembered for this user); nothing happens when it is already in that mode.
    void setSimple(bool on);
    // The mode remembered for this user ("simple/mode"), applied as the window starts.
    static bool rememberedSimple();
    void applyRemembered();
    // Whether the editor has been asked how they want to start (once, in the start window).
    static bool asked();
    // Fills the start window's held place with the question, the first time it shows.
    void askIn(StartWindow* window);

    // The Full layout, to keep when the window closes in Simple mode (the window's saveState while Full).
    QByteArray fullState() const;
    // An idea playing in the player (the editor's playhead stays where it is meanwhile).
    bool previewing() const;

    // View › Simple Mode, and the switch at the top right of the menu bar (two buttons, "Simple" and "Full").
    QAction* switchAction() const { return action_; }
    QWidget* switchWidget() const { return switch_; }
    // The Simple view (made the first time Simple mode is switched on), and Simple's three menus.
    SimpleView* view() const { return view_; }
    QMenu* fileMenu() const { return file_; }
    QMenu* editMenu() const { return edit_; }
    QMenu* helpMenu() const { return help_; }
    // The background analysis of the project's media, on while Simple mode is shown (made with the Simple view).
    SimpleAnalysis* analysis() const { return analysis_; }
    // Off: Simple mode leaves the media alone (for tests of the switch itself, whose project and layout must not change
    // under them while an analysis lands).
    bool analyseMedia = true;
    // Asked before Simple's Export asks where to save (SimpleExportButton::before).
    std::function<bool()> beforeExport;

    // The ids of the window's commands that keep their keys in Simple mode.
    static const QStringList& basicCommands();

signals:
    void modeChanged(bool simple);

private:
    void build();
    void enter();
    void leave();
    void sync();

    QMainWindow* window_;
    EditorState* state_;
    PlaybackController* program_;
    std::function<void()> restoreProgram_;
    bool simple_ = false;
    QAction* action_ = nullptr;
    QWidget* switch_ = nullptr;
    QButtonGroup* buttons_ = nullptr;
    SimpleView* view_ = nullptr;
    SimpleAnalysis* analysis_ = nullptr;
    QMenu* file_ = nullptr;
    QMenu* edit_ = nullptr;
    QMenu* help_ = nullptr;
    // What Simple mode put away, to put back as it was.
    QPointer<QWidget> full_;
    QByteArray fullState_;
    bool statusBarShown_ = true;
    std::vector<std::pair<QPointer<QAction>, bool>> menusShown_;
    std::vector<std::pair<QPointer<QAction>, QList<QKeySequence>>> keys_;
    std::vector<std::pair<QPointer<QShortcut>, QList<QKeySequence>>> shortcuts_;
    std::vector<QPointer<QWidget>> stack_;            // the window's widgets, bottom to top
    std::vector<std::pair<QPointer<QDockWidget>, QString>> tabsShown_;  // the tab shown in each group of tabbed panels
                                                                         // (its panel, and its title)
};

}  // namespace montage
