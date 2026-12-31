#include "IdeaSource.h"

#include <QCoreApplication>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>

#include "EditorState.h"
#include "WorkThreads.h"
#include "media/LanguageModel.h"
#include "media/ModelRest.h"
#include "render/IdeaTitles.h"

namespace montage {

// What the asks share with the window: the language model, loaded once (on a worker, the first time a title or a theme
// is wanted once it is installed), and used by one at a time.
struct IdeaSource::Shared {
    std::mutex model;
    std::function<bool()> installed = [] { return languageModelAvailable() && ::montage::languageModel().installed(); };
    std::function<std::shared_ptr<LanguageModel>()> load = [] { return installedLanguageModel(); };
    bool tried = false, worked = false;
    std::shared_ptr<LanguageModel> loaded;
    // (with `model` held) Looked for again while it is not installed, so one downloaded after startup is used from then
    // on; one installed that fails to load is not tried again, unless it did load before (it is then, after a while).
    // Let go when unused for a while, and then looked for again.
    LanguageModel* languageModel() {
        if (!loaded && (!tried || (worked && asked.before(kModelTriedAgain))) && installed()) {
            tried = true;
            loaded = load();
            worked = worked || loaded;
            asked.now();
        }
        used.now();
        return loaded.get();
    }
    LastUse used, asked;
    ModelRest rest{[this](std::chrono::milliseconds unused) -> std::shared_ptr<void> {
        std::unique_lock lock(model, std::try_to_lock);
        if (!lock || !loaded || !used.before(unused)) return nullptr;
        tried = false;
        return std::exchange(loaded, nullptr);
    }};
};

namespace {

IdeaTitleRequest titleRequest(const Project& p, const ideas::Idea& idea) {
    IdeaTitleRequest r;
    r.recipe = idea.recipe;
    r.name = idea.recipeName;
    r.seconds = idea.seconds;
    if (idea.settings.shape != ideas::Shape::Widescreen) r.shape = ideas::shapeName(idea.settings.shape);
    if (idea.kind != ideas::Kind::Vertical) r.pace = ideas::paceName(idea.settings.pace);  // (a vertical short has no pace of its own)
    r.subject = idea.settings.subject;
    r.music = idea.plan.polish.music || idea.settings.music;
    std::vector<Id> media;
    for (const proposal::Moment& m : idea.plan.moments)
        if (std::find(media.begin(), media.end(), m.media) == media.end()) media.push_back(m.media);
    r.footage = footageLines(p, media);
    r.seed = idea.seed;
    return r;
}

}  // namespace

IdeaSource::IdeaSource(EditorState* state, uint64_t seed, QObject* parent)
    : QObject(parent), state_(state), generator_(std::make_unique<ideas::IdeaGenerator>(ideas::builtinRecipes(), seed)),
      shared_(std::make_shared<Shared>()) {
    generator_->setPreferences(ideas::IdeaPreferences::load(), true);
    // New themes when the generator widens: the model's, when it is installed, else the footage's own commonest words.
    // (Called on the worker, from the copy of the generator an ask runs.)
    std::shared_ptr<Shared> shared = shared_;
    generator_->setThemeSource([shared](const ideas::Material& m, uint64_t themeSeed, int count) {
        std::lock_guard lock(shared->model);
        return suggestThemes(m.p(), m.footage(), themeSeed, count, shared->languageModel(), m.cancel);
    });
}

IdeaSource::~IdeaSource() {
    cancel();
    // (the language model's titles for ideas already answered too: quitting does not wait for them)
    for (const std::weak_ptr<std::atomic<bool>>& t : titling_)
        if (const auto stop = t.lock()) stop->store(true);
}

void IdeaSource::setLanguageModelLookup(std::function<bool()> installed, std::function<std::shared_ptr<LanguageModel>()> load) {
    std::lock_guard lock(shared_->model);
    shared_->installed = std::move(installed);
    shared_->load = std::move(load);
    shared_->tried = false;
    shared_->loaded.reset();
}

void IdeaSource::cancel() {
    if (running_) running_->store(true);
    running_.reset();
}

bool IdeaSource::busy() const { return running_ && !running_->load(); }

std::string IdeaSource::templateTitle(const Project& p, const ideas::Idea& idea) {
    if (idea.kind == ideas::Kind::Polish) return idea.plan.title;  // (a polish idea's name says what it does)
    return templateIdeaTitle(titleRequest(p, idea)).text;
}

IdeasPanel::Source IdeaSource::source() {
    IdeasPanel::Source source;
    QPointer<IdeaSource> self(this);
    source.ask = [self](const IdeasPanel::Source::Ask& a, std::function<void(std::optional<ideas::Idea>)> done) {
        if (!self) {
            QTimer::singleShot(0, [done] { done(std::nullopt); });
            return;
        }
        self->cancel();  // (one at a time)
        auto stop = std::make_shared<std::atomic<bool>>(false);
        self->running_ = stop;
        auto project = std::make_shared<const Project>(self->state_->project());
        auto gen = std::make_shared<ideas::IdeaGenerator>(*self->generator_);
        std::shared_ptr<Shared> shared = self->shared_;
        const std::function<void()> hook = self->workHook;
        const std::function<void(const std::atomic<bool>&)> titleHook = self->titleHook;
        // (its title is written by a language model, and one ask waits for another's: not on the threads drawing uses)
        longWork()->start([self, stop, project, gen, shared, hook, titleHook, a, done]() {
            if (hook) hook();
            ideas::Material m = ideas::materialOf(*project);
            m.cancel = stop.get();
            std::optional<ideas::Idea> idea = a.from ? gen->adjusted(m, *a.from, a.settings, a.onScreen) : gen->next(m, a.onScreen);
            if (idea) idea->plan.title = templateTitle(*project, *idea);
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, stop, gen, idea, done]() {
                    if (!self || stop->load()) return;  // (stopped: what it made is for a project or sequence gone)
                    self->generator_->adopt(*gen);
                    if (self->running_ == stop) self->running_.reset();
                    // (its title may still be being made: stopped when the source goes)
                    std::erase_if(self->titling_, [](const std::weak_ptr<std::atomic<bool>>& t) { return t.expired(); });
                    if (idea && idea->kind != ideas::Kind::Polish) self->titling_.push_back(stop);
                    done(idea);
                },
                Qt::QueuedConnection);
            // Then the language model's title, when it is installed (the card keeps the template's meanwhile).
            if (!idea || idea->kind == ideas::Kind::Polish || stop->load()) return;
            std::lock_guard lock(shared->model);
            if (titleHook) titleHook(*stop);
            LanguageModel* model = shared->languageModel();
            if (!model || stop->load()) return;
            const IdeaTitle t = ideaTitle(titleRequest(*project, *idea), model, stop.get());
            if (!t.fromModel || stop->load()) return;
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, key = QString::fromStdString(idea->key), text = QString::fromStdString(t.text)]() {
                    if (self) emit self->retitled(key, text);
                },
                Qt::QueuedConnection);
        });
    };
    source.cancel = [self] {
        if (self) self->cancel();
    };
    source.dismissed = [self](const ideas::Idea& idea) {
        if (self) self->generator_->dismiss(ideas::materialOf(self->state_->project()), idea);
    };
    source.reasons = [self](const ideas::Idea& idea, unsigned reasons) {
        if (self) self->generator_->learnReasons(ideas::materialOf(self->state_->project()), idea, reasons);
    };
    source.used = [self](const ideas::Idea& idea) {
        if (self) self->generator_->used(ideas::materialOf(self->state_->project()), idea);
    };
    return source;
}

}  // namespace montage
