// Prints the idea generator's output for the shared fixtures as JSON so native and WebAssembly builds can be compared.
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

#include "IdeaHarness.h"

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    using namespace ideatest;
    QJsonArray out;
    for (const char* name : {"holiday", "interview", "tiny"}) {
        Fixture fx;
        QString err;
        if (!loadFixture(QString::fromUtf8(name), fx, &err)) {
            std::fprintf(stderr, "load %s failed: %s\n", name, qPrintable(err));
            return 1;
        }
        montage::ideas::IdeaGenerator gen(montage::ideas::builtinRecipes(), 1);
        const auto ideas = gen.first(fx.material);
        QJsonArray arr;
        for (const auto& idea : ideas) {
            arr.append(QJsonObject{
                {"recipe", QString::fromStdString(idea.recipe)},
                {"seconds", idea.seconds},
                {"why", QString::fromStdString(idea.why)},
            });
        }
        out.append(QJsonObject{
            {"fixture", QString::fromUtf8(name)},
            {"ideas", arr},
        });
    }
    const QByteArray bytes = QJsonDocument(out).toJson(QJsonDocument::Indented);
    std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout);
    return 0;
}
