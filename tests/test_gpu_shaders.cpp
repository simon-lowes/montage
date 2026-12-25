// Montage tests: the GPU compositor's shaders (src/render/shaders). Direct3D's compiler is stricter than the others and runs only on
// Windows, when Montage starts there: a shader it refuses leaves every Windows computer without the GPU compositor, and
// the tests that draw with it skipped for want of one. So here the rules it holds shaders to are checked in their source,
// on every system; it compiles every one of them on Windows; and a device that is there must build them.
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QRegularExpression>
#include <QtTest>

#include <atomic>
#include <cmath>
#include <future>
#include <set>

#include "Direct3DCompile.h"
#include "render/GpuCompositor.h"
#include "render/ShaderStore.h"

using namespace montage;

namespace {

QString withoutComments(QString text) {
    static const QRegularExpression line("//[^\n]*"), block("/\\*.*?\\*/", QRegularExpression::DotMatchesEverythingOption);
    return text.remove(block).remove(line);
}

// Where the bracket opened at `open` closes.
qsizetype closing(const QString& t, qsizetype open) {
    int depth = 0;
    for (qsizetype k = open; k < t.size(); ++k) {
        if (t[k] == '(' || t[k] == '{') ++depth;
        if ((t[k] == ')' || t[k] == '}') && --depth == 0) return k;
    }
    return t.size();
}

// The names in an expression (not a vector's .x).
std::set<QString> wordsOf(const QString& t) {
    static const QRegularExpression word("(?<![\\w.])[A-Za-z_]\\w*");
    std::set<QString> out;
    for (auto it = word.globalMatch(t); it.hasNext();) out.insert(it.next().captured());
    return out;
}

// Loops whose length is known only as they run and that do not say [[dont_unroll]].
QStringList unmarkedLoops(const QString& shader) {
    const QString t = withoutComments(shader);
    static const QRegularExpression loop("\\b(for|while)\\s*\\("), number("^-?\\d+u?$"), fixed("^\\w+ *(<|<=|>|>=|!=) *-?\\d+u?( *&&.*)?$"),
        marked("\\[\\[dont_unroll\\]\\]\\s*$");
    QStringList out;
    for (auto it = loop.globalMatch(t); it.hasNext();) {
        const auto m = it.next();
        const qsizetype open = m.capturedEnd() - 1;
        const QString head = t.mid(open + 1, closing(t, open) - open - 1);
        const QStringList parts = head.split(';');
        const bool known = m.captured(1) == "for" && parts.size() == 3 && number.match(parts[0].section('=', 1).trimmed()).hasMatch() &&
                           fixed.match(parts[1].trimmed()).hasMatch();
        if (!known && !marked.match(t.left(m.capturedStart())).hasMatch()) out << m.captured(1) + " (" + head + ")";
    }
    return out;
}

// What a barrier in a compute shader waits behind that differs from thread to thread: a condition or loop around it, or a
// return before it. (Followed by name through the shader: a value worked out from the thread's number, or read from a
// buffer, is the thread's own, and so is what is worked out from it.)
QStringList barriersThatDependOnTheThread(const QString& shader) {
    const QString t = withoutComments(shader);
    std::set<QString> own = {"gl_GlobalInvocationID", "gl_LocalInvocationID", "gl_LocalInvocationIndex"};
    static const QRegularExpression buffer("buffer\\s+\\w+\\s*\\{[^}]*?(\\w+)\\s*\\[\\s*\\]"), shared("shared\\s+\\w+\\s+(\\w+)"),
        given("(?<![\\w.])(\\w+)(?:\\s*\\[[^=;]*\\])?(?:\\.\\w+)?\\s*(?:[-+*/|&^]|<<|>>)?=(?!=)\\s*([^;]*)");
    for (auto it = buffer.globalMatch(t); it.hasNext();) own.insert(it.next().captured(1));
    for (auto it = shared.globalMatch(t); it.hasNext();) own.insert(it.next().captured(1));
    auto ofTheThread = [&](const QString& expression) {
        for (const QString& w : wordsOf(expression))
            if (own.count(w)) return true;
        return false;
    };
    // (each part of "int a = .., b = ..;" by itself, and no further than the bracket that closes around it)
    auto parts = [](const QString& s) {
        QStringList out;
        int depth = 0;
        qsizetype from = 0;
        for (qsizetype k = 0; k <= s.size(); ++k) {
            const bool end = k == s.size() || (s[k] == ')' && depth == 0);
            if (end || (s[k] == ',' && depth == 0)) out << s.mid(from, k - from), from = k + 1;
            if (end) break;
            if (s[k] == '(' || s[k] == '[') ++depth;
            else if (s[k] == ')' || s[k] == ']') --depth;
        }
        return out;
    };
    for (bool more = true; more;) {
        more = false;
        for (auto it = given.globalMatch(t); it.hasNext();) {
            const auto m = it.next();
            const QStringList all = parts(m.captured(1) + " = " + m.captured(2));
            for (const QString& one : all) {
                const QString name = one.section('=', 0, 0).trimmed();
                if (wordsOf(name).size() == 1 && !own.count(name) && ofTheThread(one.section('=', 1))) own.insert(name), more = true;
            }
        }
    }
    // The conditions around each place: blocks with braces, by the text that leads each.
    auto around = [&](qsizetype at) {
        QStringList out;
        std::vector<qsizetype> open;
        for (qsizetype k = 0; k < at; ++k) {
            if (t[k] == '{') open.push_back(k);
            if (t[k] == '}' && !open.empty()) open.pop_back();
        }
        for (const qsizetype k : open) {
            const qsizetype from = std::max({t.lastIndexOf('}', k - 1), t.lastIndexOf('{', k - 1), qsizetype(-1)}) + 1;
            const QString lead = t.mid(from, k - from);
            static const QRegularExpression head("\\b(if|for|while)\\s*\\(");
            QRegularExpressionMatch last;
            for (auto it = head.globalMatch(lead); it.hasNext();) last = it.next();
            if (last.hasMatch()) out << lead.mid(last.capturedEnd(), closing(lead, last.capturedEnd() - 1) - last.capturedEnd());
        }
        return out;
    };
    QStringList out;
    const qsizetype lastBarrier = t.lastIndexOf("barrier()");
    static const QRegularExpression wait("\\bbarrier\\s*\\(\\s*\\)"), leave("\\breturn\\b"), body("\\bvoid\\s+main\\s*\\(");
    const qsizetype begins = std::max<qsizetype>(0, body.match(t).capturedStart());
    for (auto it = wait.globalMatch(t); it.hasNext();)
        for (const QString& c : around(it.next().capturedStart()))
            if (ofTheThread(c)) out << "a barrier within (" + c + ")";
    for (auto it = leave.globalMatch(t, begins); it.hasNext();) {
        const qsizetype at = it.next().capturedStart();
        if (at > lastBarrier) break;
        // (a return without braces: its own condition is the one just before it)
        QStringList conditions = around(at);
        const QString before = t.left(at).trimmed();
        if (before.endsWith(')')) {
            int depth = 0;
            qsizetype k = before.size() - 1;
            for (; k >= 0; --k) {
                if (before[k] == ')') ++depth;
                if (before[k] == '(' && --depth == 0) break;
            }
            conditions << before.mid(k + 1, before.size() - k - 2);
        }
        for (const QString& c : conditions)
            if (ofTheThread(c)) out << "a return where (" + c + "), and a barrier after it";
    }
    return out;
}

// Functions that leave early from more places than Direct3D's compiler (shader model 5) can follow: it keeps what comes after
// `if (..) { .. return ..; }` inside that condition, 64 deep at the most, and past that refuses every loop, however it is
// written ("can't unroll loops marked with loop attribute"). Counted here: a function's own ifs, not those within them.
constexpr int kMostEarlyLeaves = 48;
QStringList functionsLeavingTooOften(const QString& shader) {
    const QString t = withoutComments(shader);
    static const QRegularExpression function("^\\w+ (\\w+)\\([^;{}]*\\)\\s*\\{", QRegularExpression::MultilineOption), leave("\\breturn\\b"),
        condition("\\bif\\s*\\(");
    QStringList out;
    for (auto it = function.globalMatch(t); it.hasNext();) {
        const auto m = it.next();
        const qsizetype open = m.capturedEnd() - 1, end = closing(t, open);
        int leaves = 0;
        for (qsizetype k = open + 1; k < end;) {
            const auto next = condition.match(t, k);
            if (!next.hasMatch() || next.capturedStart() >= end) break;
            qsizetype body = closing(t, next.capturedEnd() - 1) + 1;
            while (body < end && t[body].isSpace()) ++body;
            const qsizetype after = body < end && t[body] == '{' ? closing(t, body) : t.indexOf(';', body);
            if (t.mid(body, after - body).contains(leave)) ++leaves;
            k = after + 1;
        }
        if (leaves > kMostEarlyLeaves) out << QString("%1 leaves early from %2 places, %3 at the most").arg(m.captured(1)).arg(leaves).arg(kMostEarlyLeaves);
    }
    return out;
}

// The buffers and pictures a shader has bound for writing. Direct3D 11.0, which is what Qt asks for, lets a compute shader
// have eight, and Qt binds the buffers it only reads as it does those it writes.
constexpr int kMostBound = 8;
int boundForWriting(const QString& shader) {
    static const QRegularExpression bound("\\bbuffer\\s+\\w+\\s*\\{|\\buniform\\s+(\\w+\\s+)*[iu]?image\\w+\\s+\\w+\\s*;");
    int count = 0;
    for (auto it = bound.globalMatch(withoutComments(shader)); it.hasNext(); it.next()) ++count;
    return count;
}

QString sourceOf(const QString& name) {
    QFile f(QStringLiteral(MONTAGE_SHADER_DIR "/") + name);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

}  // namespace

class TestGpuShaders : public QObject {
    Q_OBJECT
private slots:
    // The rules, on small shaders that break them and small ones that do not.
    void theRulesAreCheckedForReal() {
        const QString head = "layout(std430, binding = 1) readonly buffer A { float a[]; };\nshared float s[64];\nvoid main() {\n"
                             "const int n = int(p[0].x), i = int(gl_GlobalInvocationID.x), l = i % 64;\n";
        QCOMPARE(barriersThatDependOnTheThread(head + "if (i >= n) return;\ns[l] = 1.0;\nbarrier();\n}").size(), 1);
        QCOMPARE(barriersThatDependOnTheThread(head + "if (l > 3) { barrier(); }\n}").size(), 1);
        QCOMPARE(barriersThatDependOnTheThread(head + "const int most = int(a[0]);\nfor (int k = 0; k < most; ++k) { barrier(); }\n}").size(), 1);
        QCOMPARE(barriersThatDependOnTheThread(head + "for (int k = 0; k < n; ++k) { s[l] = a[i]; barrier(); }\nif (i >= n) return;\n}").size(), 0);
        QCOMPARE(barriersThatDependOnTheThread(head + "if (n == 3) { return; }\nbarrier();\n}").size(), 0);
        QCOMPARE(barriersThatDependOnTheThread(head + "const int x = l * 2;\nfor (uint off = 1u; off < 9u; off <<= 1u) { s[l] = a[i + off]; barrier(); }\n"
                                                      "if (int(p[1].x) == 3) { barrier(); }\n}").size(), 0);
        QCOMPARE(unmarkedLoops("for (int k = 0; k < n; ++k) x += k;").size(), 1);
        QCOMPARE(unmarkedLoops("while (i < end) ++i;").size(), 1);
        QCOMPARE(unmarkedLoops("[[dont_unroll]] for (int k = 0; k < n; ++k) x += k;\n for (int c = 0; c < 3; ++c) o[c] = 0.0;").size(), 0);
        auto leaving = [](int places) {
            QString f = "bool drawn(int mode, vec4 px) {\n";
            for (int k = 0; k < places; ++k) f += QString("    if (mode == %1) {\n        if (px.a > 0.0) px *= 2.0;\n        return true;\n    }\n").arg(k);
            return f + "    if (mode > 99) px = vec4(0.0);\n    return false;\n}\n";
        };
        QCOMPARE(functionsLeavingTooOften(leaving(kMostEarlyLeaves + 1)).size(), 1);
        QCOMPARE(functionsLeavingTooOften(leaving(kMostEarlyLeaves) + leaving(kMostEarlyLeaves)).size(), 0);
        QCOMPARE(boundForWriting(head + "}\nlayout(std430, binding = 2) buffer B { float b[]; };\n// buffer C { float c[]; };\n"
                                        "layout(binding = 3, rgba32f) uniform writeonly image2D shown;\nlayout(std140, binding = 0) uniform U { vec4 p[4]; };"), 3);
    }

    // Nightly 25 Dec #19: the depth network's tiled kernels waited for each other (barrier) after threads past the last had
    // left (return), which Direct3D's compiler refuses, and which is undefined elsewhere. And Direct3D's compiler tried to
    // unroll a loop of gpufilter.frag's whose length is known only as it runs, could not, and refused the shader: no
    // Windows computer had the GPU compositor.
    void theShadersKeepDirect3DsRules_data() {
        QTest::addColumn<QString>("name");
        for (const char* name : {"gpucolor.frag", "gpucomposite.frag", "gpueffects.frag", "gpufilter.frag", "gpumix.frag", "gpuoutput.frag",
                                 "gpusplat.frag", "gpusplat.vert", "gpuquad.vert", "gpusplatsort.comp", "gpunet.comp"})
            QTest::newRow(name) << QString(name);
    }
    void theShadersKeepDirect3DsRules() {
        QFETCH(QString, name);
        const QString source = sourceOf(name);
        QVERIFY2(!source.isEmpty(), "the shader's source could not be read");
        const QStringList loops = unmarkedLoops(source), waits = barriersThatDependOnTheThread(source);
        QVERIFY2(loops.isEmpty(), qPrintable("without [[dont_unroll]]: " + loops.join("; ")));
        QVERIFY2(waits.isEmpty(), qPrintable(waits.join("; ")));
        const QStringList crowded = functionsLeavingTooOften(source);
        QVERIFY2(crowded.isEmpty(), qPrintable(crowded.join("; ")));
        // (the splats' sort had ten, and no Windows computer drew splats on the GPU)
        const int bound = boundForWriting(source);
        QVERIFY2(bound <= kMostBound, qPrintable(QString("%1 buffers and pictures, %2 at the most").arg(bound).arg(kMostBound)));
        if (name.endsWith(".comp")) QVERIFY(source.contains("barrier()") && bound > 1);
        // (Direct3D's compiler works these out within 1e-5 and 1e-4 only: angleOf instead)
        static const QRegularExpression angles("\\b(atan|asin|acos)\\s*\\(");
        QVERIFY(!withoutComments(source).contains(angles));
    }

    // Every shader as it is shipped, compiled by Direct3D's compiler, with no graphics device needed.
    void direct3DCompilesTheShaders_data() {
        QTest::addColumn<int>("which");
        const auto all = gpu::hlslShadersForTesting();
        for (size_t k = 0; k < all.size(); ++k) QTest::newRow(all[k].name.c_str()) << int(k);
        if (all.empty()) QTest::newRow("none") << -1;
    }
    void direct3DCompilesTheShaders() {
        QFETCH(int, which);
        if (which < 0) QSKIP("this build has no GPU compositor");
        const auto shader = gpu::hlslShadersForTesting()[size_t(which)];
        QVERIFY2(!shader.source.empty(), "it was baked without its HLSL");
        QVERIFY(!shader.entry.empty());
#ifdef Q_OS_WIN
        QElapsedTimer t;
        t.start();
        bool compiled = false;
        const QString said = QString::fromStdString(compileForDirect3D(shader.source, shader.entry, shader.profile, &compiled));
        qInfo("%s: %lld ms", shader.name.c_str(), static_cast<long long>(t.elapsed()));
        // (its warnings run to hundreds of lines: the errors alone, and the shader's lines they name)
        QStringList errors;
        const QStringList lines = QString::fromStdString(shader.source).split('\n');
        for (const QString& line : said.split('\n')) {
            if (!line.contains("error")) continue;
            const int at = QRegularExpression("\\((\\d+),").match(line).captured(1).toInt();
            errors << line.trimmed() + (at > 0 && at <= lines.size() ? " [" + lines[at - 1].trimmed() + "]" : QString());
        }
        QVERIFY2(compiled, qPrintable(errors.isEmpty() ? said.left(2000) : errors.join("\n")));
#else
        QSKIP("Direct3D's compiler is on Windows alone (its HLSL is there)");
#endif
    }

    // What a graphics system built of the shaders, kept on disk: given back whole, never damaged, and only for the same
    // shaders; what an older version kept goes.
    void whatWasBuiltIsKept() {
        QTemporaryDir dir;
        const QString file = shaderstore::fileFor(dir.path(), "D3D11", "the shaders");
        QVERIFY(shaderstore::read(file).isEmpty());
        QVERIFY(!shaderstore::write(file, {}));
        const QByteArray built(100000, 'b');
        QVERIFY(shaderstore::write(file, built));
        QCOMPARE(shaderstore::read(file), built);
        const QString other = shaderstore::fileFor(dir.path(), "D3D12", "the shaders"), newer = shaderstore::fileFor(dir.path(), "D3D11", "changed");
        QVERIFY(newer != file && other != file);
        QVERIFY(shaderstore::write(other, "another backend's"));
        QVERIFY(shaderstore::read(newer).isEmpty());
        {
            QFile f(file);
            QVERIFY(f.open(QIODevice::ReadWrite) && f.seek(5000) && f.putChar('x'));
        }
        QVERIFY(shaderstore::read(file).isEmpty());  // (damaged)
        QVERIFY(shaderstore::write(file, built));
        QVERIFY(QFile::resize(file, 3000));
        QVERIFY(shaderstore::read(file).isEmpty());  // (cut short)
        QVERIFY(QFile::resize(file, 10));
        QVERIFY(shaderstore::read(file).isEmpty());
        QVERIFY(shaderstore::write(newer, built));
        QVERIFY(!QFile::exists(file));
        QCOMPARE(shaderstore::read(newer), built);
        QCOMPARE(shaderstore::read(other), QByteArray("another backend's"));
        // (nowhere to keep it: said, and nothing else)
        QVERIFY(!shaderstore::write(newer + "/shaders/d3d11-1.bin", built));
    }

    // A device given what the one before it built starts from that and draws; on Windows, where building takes seconds, it is
    // built ahead on another thread (gpu::prepareShaders), and can be stopped.
    void theNextStartUsesWhatWasBuilt() {
        QTemporaryDir dir;
        const QByteArray was = qgetenv("MONTAGE_CACHE_DIR");
        qputenv("MONTAGE_CACHE_DIR", dir.path().toUtf8());
        gpu::shutdown();
        gpu::keepShadersForTesting(true);
        auto back = qScopeGuard([&] {
            gpu::shutdown();
            gpu::keepShadersForTesting(false);
            was.isEmpty() ? qunsetenv("MONTAGE_CACHE_DIR") : qputenv("MONTAGE_CACHE_DIR", was);
        });
        auto kept = [&] { return QDir(dir.path() + "/shaders").entryList(QDir::Files); };
        std::string why;
        QElapsedTimer t;
#ifdef Q_OS_WIN
        QVERIFY(gpu::startsSlowly());
        std::atomic<bool> stop{true};
        QVERIFY(!std::async(std::launch::async, [&] { return gpu::prepareShaders(stop, &why); }).get());
        QVERIFY(gpu::startsSlowly() && kept().isEmpty());
        stop = false;
        t.start();
        const bool prepared = std::async(std::launch::async, [&] { return gpu::prepareShaders(stop, &why); }).get();
        if (!prepared) {
            QVERIFY2(why.find("cannot build") == std::string::npos, why.c_str());
            QSKIP(why.c_str());
        }
        qInfo("prepared: %lld ms", static_cast<long long>(t.elapsed()));
        QCOMPARE(kept().size(), 1);
        QVERIFY(!gpu::startsSlowly());
        QVERIFY(!gpu::available());  // (its device was its own)
#else
        QVERIFY(!gpu::startsSlowly());
        t.start();
        if (!gpu::initialize(&why)) QSKIP(why.c_str());
        qInfo("the first start: %lld ms", static_cast<long long>(t.elapsed()));
        QVERIFY(!gpu::startedFromKeptShaders());
        if (kept().isEmpty()) QSKIP("this device does not give what it built");
        gpu::shutdown();
#endif
        t.start();
        QVERIFY2(gpu::initialize(&why), why.c_str());
        qInfo("a start from what was kept: %lld ms", static_cast<long long>(t.elapsed()));
        QVERIFY(gpu::startedFromKeptShaders());
        // Damaged, it is built again, and kept again.
        gpu::shutdown();
        QCOMPARE(kept().size(), 1);
        const QString file = dir.path() + "/shaders/" + kept().first();
        QVERIFY(QFile::resize(file, QFileInfo(file).size() / 2));
        QVERIFY2(gpu::initialize(&why), why.c_str());
        QVERIFY(!gpu::startedFromKeptShaders());
        QVERIFY(!shaderstore::read(file).isEmpty());
    }

    // Where there is a graphics device that could draw, it builds the compositor's shaders, the splats' and the network's:
    // "cannot build" is a failure here, not a reason to skip.
    void theDeviceBuildsTheShaders() {
        std::string why;
        if (!gpu::initialize(&why)) {
            QVERIFY2(why.find("cannot build") == std::string::npos, why.c_str());
            QSKIP(why.c_str());
        }
        qInfo("on %s", gpu::deviceName().c_str());
        // (CI's machines have no graphics card: what draws there says that it is the processor)
        const QString device = QString::fromStdString(gpu::deviceName());
        if (device.contains("llvmpipe") || device.contains("Basic Render")) QVERIFY(gpu::onProcessor());
        if (!gpu::takesSplats(&why)) QVERIFY2(why.find("cannot build") == std::string::npos, why.c_str());
        if (!gpu::runsNets(&why)) QSKIP(why.c_str());
        // A tiled linear layer, 8 outputs of each of 262152 rows of one input: 32769 tiles, one more than a row of
        // workgroups holds, so all but one of the second row's workgroups are past the last thread. They wait for each
        // other as the others do, and write nothing.
        const int rows = 262152, outs = 8;
        auto weights = std::make_shared<std::vector<float>>();
        for (int j = 0; j < outs; ++j) weights->push_back(0.5f + 0.25f * float(j));
        auto shift = std::make_shared<std::vector<float>>(outs, 2.0f);
        std::vector<float> in(rows), out(size_t(rows) * outs, -1.0f);
        for (int r = 0; r < rows; ++r) in[size_t(r)] = float(r % 1001) - 500.0f;
        gpu::NetProgram program;
        program.constants = {weights, shift};
        program.buffers = {in.size(), out.size()};
        gpu::NetStep step;
        step.op = 13, step.a = 2, step.b = 0, step.c = 1, step.out = 3;
        step.threads = size_t(rows) / 8 * 64;
        const auto whole = gpu::NetStep::whole;
        step.p[4] = whole(rows), step.p[5] = whole(1), step.p[6] = whole(outs), step.p[7] = whole(1);
        step.p[8] = whole(0), step.p[9] = whole(0), step.p[12] = whole(1);
        program.steps = {step};
        QVERIFY2(gpu::runNet(program, {{2, in.data()}}, {{3, out.data()}}, &why), why.c_str());
        // A step that reads one buffer in two places is refused, whether by its number or as the same weights twice:
        // Direct3D 11 reads nothing in one of the two, and the network's depths came out wrong on every Windows computer.
        gpu::NetProgram twice = program;
        twice.steps[0].b = 1;
        QVERIFY(!gpu::runNet(twice, {{2, in.data()}}, {{3, out.data()}}, &why));
        QVERIFY2(why.find("two bindings") != std::string::npos, why.c_str());
        twice = program;
        twice.constants[1] = weights;
        QVERIFY(!gpu::runNet(twice, {{2, in.data()}}, {{3, out.data()}}, &why));
        for (int r = 0; r < rows; ++r)
            for (int j = 0; j < outs; ++j) {
                const float want = in[size_t(r)] * (*weights)[size_t(j)] + 2.0f, got = out[size_t(r) * outs + size_t(j)];
                if (std::fabs(got - want) > 1e-3f) QFAIL(qPrintable(QString("row %1 output %2: %3, not %4").arg(r).arg(j).arg(got).arg(want)));
            }
        gpu::shutdown();
    }
};

QTEST_MAIN(TestGpuShaders)
#include "test_gpu_shaders.moc"
