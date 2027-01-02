// One browser tester's Simple-mode session: project, undo history, idea generator, and media bridge.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/History.h"
#include "core/IdeaGenerator.h"
#include "core/Model.h"

namespace montage::web {

class Session {
public:
    Session();

    std::string addMedia(const std::string& json);
    void addFrames(const std::string& path, const std::vector<double>& times, const uint8_t* rgba, size_t count);
    void setSound(const std::string& path, std::vector<float> stereo48k);
    std::string analyse(double id);

    std::string ideas(int count);
    std::string nextIdea(const std::string& onScreenJson);
    std::string previewIdea(const std::string& key);
    std::string useIdea(const std::string& key);
    std::string dismissIdea(const std::string& key, int reasons);
    std::string adjustIdea(const std::string& key, const std::string& settingsJson);

    std::string edit(const std::string& actionJson);
    std::string undo();
    std::string redo();
    std::string sequence() const;
    std::string looks() const;
    std::string exportProject() const;
    std::vector<uint8_t> titleImage(double clipId, int w, int h, double frame = -1) const;
    std::string reframe(double clipId, const std::string& shape = "phone") const;

    std::string measureLoudness(const std::vector<float>& stereo48k) const;
    std::string preferences() const;
    std::string setPreferences(const std::string& json);
    std::string forgetPreferences();
    double bytesHeld() const;

private:
    std::string sequenceOf(const Project& p, const Sequence& s) const;
    std::string rememberIdea(const ideas::Idea& idea);
    static ideas::RecipeList webRecipes();
    static std::string errJson(const std::string& msg);

    Project project_;
    std::unique_ptr<Project> previewProject_;
    Id previewSeqId_ = 0;
    History history_;
    ideas::IdeaPreferences prefs_;
    std::unique_ptr<ideas::IdeaGenerator> generator_;
    std::map<std::string, ideas::Idea> offered_;
    std::vector<proposal::Dismissed> dismissed_;
    uint64_t seed_ = 1;
};

}  // namespace montage::web
