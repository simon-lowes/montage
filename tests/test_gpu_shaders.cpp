// Montage tests: the GPU compositor's shaders (src/render/shaders). Direct3D's compiler is stricter than the others and runs only on
// Windows, when Montage starts there: a shader it refuses leaves every Windows computer without the GPU compositor, and
// the tests that draw with it skipped for want of one. So here the rules it holds shaders to are checked in their source,
// on every system; it compiles every one of them on Windows; and a device that is there must build them.
#include <QElapsedTimer>
#include <QFile>
#include <QRegularExpression>
#include <QtTest>

#include <cmath>
#include <set>

#include "Direct3DCompile.h"
#include "render/GpuCompositor.h"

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
        if (name.endsWith(".comp")) QVERIFY(source.contains("barrier()"));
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

    // Where there is a graphics device that could draw, it builds the compositor's shaders, the splats' and the network's:
    // "cannot build" is a failure here, not a reason to skip.
    void theDeviceBuildsTheShaders() {
        std::string why;
        if (!gpu::initialize(&why)) {
            QVERIFY2(why.find("cannot build") == std::string::npos, why.c_str());
            QSKIP(why.c_str());
        }
        qInfo("on %s", gpu::deviceName().c_str());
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
