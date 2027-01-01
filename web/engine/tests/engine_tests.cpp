// Minimal C++ checks for the WebAssembly engine build, run under Node.
#include <cstdio>
#include <cstdlib>

#include "core/IdeaGenerator.h"
#include "media/VisualSearch.h"

namespace {

int gPassed = 0;
int gFailed = 0;

#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                       \
            ++gFailed;                                                                        \
            return;                                                                           \
        }                                                                                     \
    } while (0)

void builtinRecipesLink() {
    CHECK(!montage::ideas::builtinRecipes().empty());
    ++gPassed;
}

void visualSearchSaysNo() {
    CHECK(!montage::visualSearchAvailable());
    ++gPassed;
}

}  // namespace

int main() {
    builtinRecipesLink();
    visualSearchSaysNo();
    std::printf("%d passed, %d failed\n", gPassed, gFailed);
    return gFailed == 0 ? 0 : 1;
}
