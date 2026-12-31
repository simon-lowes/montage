#include "ModelRest.h"

#include <algorithm>
#include <mutex>
#include <utility>

#include "core/ResourceUse.h"

namespace montage {

namespace {
struct Holders {
    std::mutex m;
    std::vector<ModelRest*> all;
};
// (never freed: a model held to the end of the program leaves the list as the program ends)
Holders& holders() {
    static auto* h = new Holders;
    return *h;
}
}  // namespace

ModelRest::ModelRest(LetGo letGo) : letGo_(std::move(letGo)) {
    Holders& h = holders();
    std::lock_guard lock(h.m);
    h.all.push_back(this);
}

ModelRest::~ModelRest() {
    Holders& h = holders();
    std::lock_guard lock(h.m);  // (so none is being asked as it goes)
    h.all.erase(std::remove(h.all.begin(), h.all.end(), this), h.all.end());
}

std::vector<std::shared_ptr<void>> takeUnusedModels(std::chrono::milliseconds unused) {
    std::vector<std::shared_ptr<void>> out;
    Holders& h = holders();
    std::lock_guard lock(h.m);
    for (ModelRest* r : h.all)
        if (std::shared_ptr<void> model = r->letGo_(unused)) out.push_back(std::move(model));
    return out;
}

void freeModels(std::vector<std::shared_ptr<void>> taken) {
    if (taken.empty()) return;
    taken.clear();
    handBackFreeMemory();
}

int restModels(std::chrono::milliseconds unused) {
    std::vector<std::shared_ptr<void>> taken = takeUnusedModels(unused);
    const int n = int(taken.size());
    freeModels(std::move(taken));
    return n;
}

}  // namespace montage
