#include "ShaderProgram.h"

#include <atomic>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>

namespace montage::shader {

std::string typeName(const Type& t) {
    switch (t.base) {
        case Base::Void: return "void";
        case Base::Sampler: return "sampler2D";
        case Base::Bool: return t.n == 1 ? "bool" : "bvec" + std::to_string(t.n);
        case Base::Int: return t.n == 1 ? "int" : "ivec" + std::to_string(t.n);
        case Base::Float: return t.n == 1 ? "float" : "vec" + std::to_string(t.n);
    }
    return "?";
}

// A value as the CPU holds it: floats for float types, integers for int and bool ones.
struct Value {
    float f[4] = {0, 0, 0, 0};
    int32_t i[4] = {0, 0, 0, 0};
};

namespace {

const Type kVoid{Base::Void, 1}, kBool{Base::Bool, 1}, kInt{Base::Int, 1}, kFloat{Base::Float, 1}, kSampler{Base::Sampler, 1};
Type fl(int n) { return Type{Base::Float, n}; }
Type in(int n) { return Type{Base::Int, n}; }

// ---- Reading ------------------------------------------------------------------------------------------------------

struct Token {
    enum Kind { End, Name, IntNum, FloatNum, Punct } kind = End;
    std::string text;
    int line = 1;
    double number = 0;
};

struct Fail {
    int line;
    std::string why;
};

std::vector<Token> tokenize(const std::string& src, std::map<int, std::string>& comments) {
    std::vector<Token> out;
    int line = 1;
    size_t i = 0;
    const size_t n = src.size();
    static const char* const kTwo[] = {"==", "!=", "<=", ">=", "&&", "||", "++", "--", "+=", "-=", "*=", "/="};
    while (i < n) {
        const char ch = src[i];
        if (ch == '\n') {
            ++line, ++i;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(ch))) {
            ++i;
            continue;
        }
        if (ch == '/' && i + 1 < n && src[i + 1] == '/') {
            const size_t end = src.find('\n', i);
            comments[line] += src.substr(i + 2, (end == std::string::npos ? n : end) - i - 2) + " ";
            i = end == std::string::npos ? n : end;
            continue;
        }
        if (ch == '/' && i + 1 < n && src[i + 1] == '*') {
            const size_t end = src.find("*/", i + 2);
            if (end == std::string::npos) throw Fail{line, "A comment is not closed"};
            line += int(std::count(src.begin() + std::ptrdiff_t(i), src.begin() + std::ptrdiff_t(end), '\n'));
            i = end + 2;
            continue;
        }
        if (ch == '#') {  // (#version and the like: left to Montage)
            const size_t end = src.find('\n', i);
            i = end == std::string::npos ? n : end;
            continue;
        }
        Token t;
        t.line = line;
        if (std::isalpha(static_cast<unsigned char>(ch)) || ch == '_') {
            size_t j = i;
            while (j < n && (std::isalnum(static_cast<unsigned char>(src[j])) || src[j] == '_')) ++j;
            t.kind = Token::Name;
            t.text = src.substr(i, j - i);
            i = j;
        } else if (std::isdigit(static_cast<unsigned char>(ch)) || (ch == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(src[i + 1])))) {
            size_t j = i;
            bool isFloat = false;
            while (j < n && std::isdigit(static_cast<unsigned char>(src[j]))) ++j;
            if (j < n && src[j] == '.') {
                isFloat = true;
                ++j;
                while (j < n && std::isdigit(static_cast<unsigned char>(src[j]))) ++j;
            }
            if (j < n && (src[j] == 'e' || src[j] == 'E')) {
                size_t k = j + 1;
                if (k < n && (src[k] == '+' || src[k] == '-')) ++k;
                if (k < n && std::isdigit(static_cast<unsigned char>(src[k]))) {
                    isFloat = true;
                    j = k;
                    while (j < n && std::isdigit(static_cast<unsigned char>(src[j]))) ++j;
                }
            }
            t.text = src.substr(i, j - i);
            if (j < n && (src[j] == 'f' || src[j] == 'F')) isFloat = true, ++j;
            if (j < n && (std::isalnum(static_cast<unsigned char>(src[j])) || src[j] == '_')) throw Fail{line, "\"" + t.text + src[j] + "\" is not a number"};
            t.kind = isFloat ? Token::FloatNum : Token::IntNum;
            t.number = std::strtod(t.text.c_str(), nullptr);
            if (!isFloat && t.number > 2147483647.0) throw Fail{line, "The number " + t.text + " is too large for an int"};
            i = j;
        } else {
            t.kind = Token::Punct;
            t.text = std::string(1, ch);
            for (const char* two : kTwo)
                if (i + 1 < n && ch == two[0] && src[i + 1] == two[1]) t.text = two;
            static const std::string kOne = "+-*/%<>=!?:;,.(){}[]";
            if (t.text.size() == 1 && kOne.find(ch) == std::string::npos) throw Fail{line, std::string("Unexpected character '") + ch + "'"};
            i += t.text.size();
        }
        out.push_back(std::move(t));
    }
    Token end;
    end.line = line;
    out.push_back(end);
    return out;
}

// ---- The checked program ------------------------------------------------------------------------------------------

struct Context;
using Eval = std::function<Value(Context&)>;
using Exec = std::function<int(Context&)>;  // 0 on, 1 break, 2 continue, 3 return
enum Flow { kNext = 0, kBreak = 1, kContinue = 2, kReturn = 3 };

}  // namespace

struct Program {
    int globals = 0;   // slots
    int frameSlots = 0;  // every function's locals, each at its own place (no recursion)
    std::vector<Exec> init;  // the globals' starting values, in order
    Exec main;
    // Where things are among the globals.
    int fragColor = 0, uv = 0, pixel = 0, resolution = 0, time = 0, frame = 0;
    std::vector<int> paramSlots;  // each parameter's
    std::vector<Type> paramTypes;
};

namespace {

struct Context {
    Value* globals = nullptr;
    Value* frame = nullptr;  // all functions' locals
    const std::vector<Picture>* inputs = nullptr;
    int budget = kPixelTurns;
    const std::atomic<bool>* cancel = nullptr;  // (looked at every 1024 turns: set, the pixel's loops end)
    Value ret;
};

// One more turn of a loop: false when the loop's own turns or the pixel's are used up, or the run is cancelled.
inline bool takeTurn(Context& c, int turns) {
    if (turns >= kLoopTurns || c.budget <= 0) return false;
    if (c.cancel && (c.budget & 1023) == 0 && c.cancel->load(std::memory_order_relaxed)) {
        c.budget = 0;
        return false;
    }
    --c.budget;
    return true;
}

float sane(float v) { return std::isfinite(v) ? v : 0.0f; }
int32_t toInt(float v) {
    if (!std::isfinite(v)) return 0;
    return int32_t(std::clamp(v, -2147483648.0f, 2147483520.0f));
}
int32_t wrapAdd(int32_t a, int32_t b) { return int32_t(uint32_t(a) + uint32_t(b)); }
int32_t wrapSub(int32_t a, int32_t b) { return int32_t(uint32_t(a) - uint32_t(b)); }
int32_t wrapMul(int32_t a, int32_t b) { return int32_t(uint32_t(a) * uint32_t(b)); }
int32_t idiv(int32_t a, int32_t b) {
    if (b == 0) return 0;
    if (b == -1) return wrapSub(0, a);
    return a / b;
}
int32_t imod(int32_t a, int32_t b) { return wrapSub(a, wrapMul(b, idiv(a, b))); }

// A typed expression: its value on the CPU, its text as GLSL, and whether it is an assignable place.
struct Expr {
    Type type;
    Eval eval;
    std::string glsl;
    bool constant = false;  // made of numbers alone (a parameter's default)
    // An assignable place: how to store into it (the value as its own type).
    std::function<void(Context&, const Value&)> store;
};

struct Symbol {
    Type type;
    bool global = false, readOnly = false, input = false;
    int slot = 0;  // a global's or a local's (in the frame), or an input's index
    std::string glsl;
};

struct Function {
    std::string name;
    Type ret;
    std::vector<Type> params;
    std::vector<int> paramSlots;
    int frameBase = 0, slots = 0;
    Exec body;
    std::string glsl;  // its name in GLSL
    int weight = 0;    // how deep its body runs: the most nesting and joined operations it reads (its calls' counted in)
};

bool numeric(const Type& t) { return t.base == Base::Int || t.base == Base::Float; }

// `e` as type `to` where GLSL takes it so (the same type; an int as a float), or false.
bool convertible(const Type& from, const Type& to) {
    return from == to || (from.base == Base::Int && to.base == Base::Float && from.n == to.n);
}
Expr converted(Expr e, const Type& to) {
    if (e.type == to) return e;
    // int -> float, component by component
    Eval inner = e.eval;
    const int n = to.n;
    e.eval = [inner, n](Context& c) {
        Value v = inner(c);
        for (int k = 0; k < n; ++k) v.f[k] = float(v.i[k]);
        return v;
    };
    e.glsl = typeName(to) + "(" + e.glsl + ")";
    e.type = to;
    e.store = nullptr;
    return e;
}

class Checker {
public:
    explicit Checker(const std::string& source) : source_(source) {}

    Compiled run() {
        Compiled out;
        try {
            tokens_ = tokenize(source_, comments_);
            top();
            out.ok = true;
            out.inputs = inputs_;
            out.params = params_;
            out.glsl = glsl();
            out.program = program_;
        } catch (const Fail& f) {
            out.ok = false;
            out.line = f.line;
            out.error = (f.line > 0 ? "Line " + std::to_string(f.line) + ": " : std::string()) + f.why;
        }
        return out;
    }

private:
    const std::string& source_;
    std::vector<Token> tokens_;
    size_t at_ = 0;
    std::map<int, std::string> comments_;
    std::vector<std::string> inputs_;
    std::vector<Param> params_;
    std::shared_ptr<Program> program_ = std::make_shared<Program>();
    std::vector<std::map<std::string, Symbol>> scopes_;
    std::map<std::string, Function> functions_;
    std::vector<std::string> functionOrder_;
    Function* current_ = nullptr;  // the function being read
    int loops_ = 0;
    std::string globalsGlsl_, functionsGlsl_, initGlsl_;
    int frameTop_ = 0;
    // How deep statements and expressions are within each other, and how many operators the expression being read
    // joins: both limited, since each is a step deeper both in reading the program and in running it for a pixel.
    static constexpr int kMaxNesting = 64, kMaxJoins = 512;
    int nesting_ = 0, expressionDepth_ = 0;
    mutable int joins_ = 0;
    class Nested {
    public:
        Nested(Checker& c, int line, bool expression) : c_(c), expression_(expression) {
            if (expression_ && c_.expressionDepth_++ == 0) c_.joins_ = 0;
            if (++c_.nesting_ > kMaxNesting) c_.fail("The program nests more than " + std::to_string(kMaxNesting) + " deep", line);
            c_.weigh();
        }
        ~Nested() {
            --c_.nesting_;
            if (expression_) --c_.expressionDepth_;
        }
        Nested(const Nested&) = delete;
        Nested& operator=(const Nested&) = delete;

    private:
        Checker& c_;
        bool expression_;
    };
    // An operation joined to the expression being read (a call counting as all its function runs).
    void joined(int line, int count = 1) const {
        joins_ += count;
        if (joins_ > kMaxJoins) fail("An expression joins more than " + std::to_string(kMaxJoins) + " operations (counting the functions it calls): split it up", line);
        weigh();
    }
    void weigh() const {
        if (current_) current_->weight = std::max(current_->weight, joins_ + nesting_);
    }

    // -- tokens
    const Token& peek(size_t ahead = 0) const { return tokens_[std::min(at_ + ahead, tokens_.size() - 1)]; }
    const Token& next() {
        const Token& t = tokens_[at_];
        if (at_ + 1 < tokens_.size()) ++at_;
        return t;
    }
    bool is(const std::string& p, size_t ahead = 0) const {
        const Token& t = peek(ahead);
        return (t.kind == Token::Punct || t.kind == Token::Name) && t.text == p;
    }
    bool accept(const std::string& p) {
        if (!is(p)) return false;
        next();
        return true;
    }
    [[noreturn]] void fail(const std::string& why, int line = 0) const { throw Fail{line ? line : peek().line, why}; }
    void expect(const std::string& p) {
        if (!accept(p)) {
            const Token& t = peek();
            // (a missing ";" is the line it should end, not the next one's)
            fail("Expected \"" + p + "\"" + (t.kind == Token::End ? " before the end" : " before \"" + t.text + "\""),
                 p == ";" && at_ > 0 ? tokens_[at_ - 1].line : 0);
        }
    }
    std::string name(const char* what) {
        const Token& t = peek();
        if (t.kind != Token::Name) fail(std::string("Expected ") + what);
        next();
        return t.text;
    }

    static bool typeWord(const std::string& w, Type& t) {
        static const std::map<std::string, Type> kTypes = {
            {"void", kVoid},   {"bool", kBool},    {"int", kInt},      {"float", kFloat},  {"vec2", fl(2)},       {"vec3", fl(3)},
            {"vec4", fl(4)},   {"ivec2", in(2)},   {"ivec3", in(3)},   {"ivec4", in(4)},   {"sampler2D", kSampler}};
        auto it = kTypes.find(w);
        if (it == kTypes.end()) return false;
        t = it->second;
        return true;
    }
    static const std::set<std::string>& builtinFunctions() {
        static const std::set<std::string> f = {"radians", "degrees", "sin",   "cos",       "tan",      "asin",       "acos",      "atan",
                                                "pow",     "exp",     "log",   "exp2",      "log2",     "sqrt",       "inversesqrt", "abs",
                                                "sign",    "floor",   "ceil",  "fract",     "trunc",    "round",      "mod",       "min",
                                                "max",     "clamp",   "mix",   "step",      "smoothstep", "length",   "distance",  "dot",
                                                "cross",   "normalize", "reflect", "texture", "texelFetch", "textureSize"};
        return f;
    }
    void checkNewName(const std::string& n, int line) const {
        static const std::set<std::string> kReserved = {
            "uniform", "const", "in", "out", "inout", "if", "else", "for", "while", "do", "return", "break", "continue", "discard",
            "true", "false", "struct", "switch", "case", "default", "main", "precision", "highp", "mediump", "lowp", "attribute",
            "varying", "layout", "uv", "pixel", "resolution", "time", "frame", "fragColor", "mat2", "mat3", "mat4", "uint", "double",
            "sampler", "texture2D", "input", "output", "filter", "common", "partition", "active", "sample", "flat", "smooth"};
        Type t;
        if (kReserved.count(n) || typeWord(n, t) || builtinFunctions().count(n) || n.rfind("gl_", 0) == 0 || n.rfind("montage", 0) == 0 ||
            n.find("__") != std::string::npos)
            fail("\"" + n + "\" is a name Montage keeps for itself", line);
    }

    // -- names in scope
    const Symbol* find(const std::string& n) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it)
            if (auto s = it->find(n); s != it->end()) return &s->second;
        return nullptr;
    }
    Symbol& declareGlobal(const std::string& n, const Type& t, bool readOnly, int line, const std::string& glsl = {}) {
        checkNewName(n, line);
        if (scopes_.front().count(n) || functions_.count(n)) fail("\"" + n + "\" is declared twice", line);
        Symbol s;
        s.type = t, s.global = true, s.readOnly = readOnly, s.slot = program_->globals++;
        s.glsl = glsl.empty() ? "u_" + n : glsl;
        return scopes_.front()[n] = s;
    }
    Symbol& declareLocal(const std::string& n, const Type& t, int line) {
        checkNewName(n, line);
        if (scopes_.back().count(n)) fail("\"" + n + "\" is declared twice in the same block", line);
        if (functions_.count(n)) fail("\"" + n + "\" is the name of a function", line);
        Symbol s;
        s.type = t, s.slot = current_->frameBase + current_->slots++;
        s.glsl = "u_" + n;
        return scopes_.back()[n] = s;
    }

    // -- the program
    void top() {
        scopes_.emplace_back();
        // The built-in values, then fragColor.
        auto builtin = [&](const char* n, const Type& t, const char* glsl, bool readOnly = true) {
            Symbol s;
            s.type = t, s.global = true, s.readOnly = readOnly, s.slot = program_->globals++, s.glsl = glsl;
            scopes_.front()[n] = s;
            return s.slot;
        };
        program_->uv = builtin("uv", fl(2), "montageUv");
        program_->pixel = builtin("pixel", fl(2), "montagePixel");
        program_->resolution = builtin("resolution", fl(2), "montageResolution");
        program_->time = builtin("time", kFloat, "montageTime");
        program_->frame = builtin("frame", kFloat, "montageFrame");
        program_->fragColor = builtin("fragColor", fl(4), "montageColor", false);
        while (peek().kind != Token::End) {
            const int line = peek().line;
            if (accept(";")) continue;
            if (accept("precision")) {  // (precision highp float; means nothing here)
                while (!accept(";")) {
                    if (peek().kind == Token::End) fail("Expected \";\"");
                    next();
                }
                continue;
            }
            if (accept("layout")) {  // (layout(...) before a declaration: Montage places things itself)
                expect("(");
                while (!accept(")")) {
                    if (peek().kind == Token::End) fail("Expected \")\"");
                    next();
                }
                continue;
            }
            if (accept("uniform")) {
                uniform(line);
                continue;
            }
            if (is("out")) {  // (out vec4 fragColor; is how GLSL says it: fragColor is there already)
                next();
                Type t;
                if (!typeWord(name("a type"), t) || !(t == fl(4))) fail("Montage's program writes one vec4, fragColor", line);
                if (name("a name") != "fragColor") fail("Montage's program writes fragColor", line);
                expect(";");
                continue;
            }
            const bool isConst = accept("const");
            Type t;
            const std::string tw = name("a declaration");
            if (!typeWord(tw, t)) fail("\"" + tw + "\" is not a type", line);
            const int nameLine = peek().line;
            const std::string n = name("a name");
            if (is("(")) {
                if (isConst) fail("A function cannot be const", line);
                function(t, n, nameLine);
                continue;
            }
            if (!isConst) fail("A variable outside a function must be a uniform or const", line);
            if (t.base == Base::Void || t.base == Base::Sampler) fail("A constant cannot be " + typeName(t), line);
            constant(t, n, nameLine);
        }
        if (!functions_.count("main")) fail("The program has no main()", peek().line);
    }

    void uniform(int line) {
        Type t;
        const std::string tw = name("a type");
        if (!typeWord(tw, t) || t.base == Base::Void) fail("\"" + tw + "\" is not a type a uniform can have", line);
        const std::string n = name("a name");
        if (t.base == Base::Sampler) {
            if (int(inputs_.size()) >= kMaxShaderInputs) fail("A program takes at most " + std::to_string(kMaxShaderInputs) + " inputs", line);
            checkNewName(n, line);
            if (scopes_.front().count(n)) fail("\"" + n + "\" is declared twice", line);
            Symbol s;
            s.type = kSampler, s.global = true, s.readOnly = true, s.input = true, s.slot = int(inputs_.size());
            s.glsl = "montageIn" + std::to_string(inputs_.size());
            scopes_.front()[n] = s;
            inputs_.push_back(n);
            expect(";");
            return;
        }
        if (int(params_.size()) >= kMaxShaderParams) fail("A program takes at most " + std::to_string(kMaxShaderParams) + " parameters", line);
        Param p;
        p.name = n;
        p.type = t;
        if (accept("=")) {
            const Expr e = expression();
            if (!e.constant) fail("A uniform's default must be a number, not worked out from others", line);
            if (!convertible(e.type, t)) fail("The default of " + n + " is " + typeName(e.type) + ", not " + typeName(t), line);
            Context ctx;
            const Value v = converted(e, t).eval(ctx);
            for (int k = 0; k < t.n; ++k) p.def[k] = t.base == Base::Float ? double(v.f[k]) : double(v.i[k]);
        }
        expect(";");
        // "range LOW HIGH" in a comment on its line.
        if (auto c = comments_.find(line); c != comments_.end()) {
            std::istringstream words(c->second);
            std::string w;
            while (words >> w)
                if (w == "range") {
                    double lo = 0, hi = 0;
                    if (words >> lo >> hi && hi > lo) p.ranged = true, p.min = lo, p.max = hi;
                    break;
                }
        }
        const int index = int(params_.size());
        // Read from the values block: a vec4 for each parameter.
        const std::string slot = "montageValues[" + std::to_string(index) + "]";
        std::string glsl;
        if (t.base == Base::Float) glsl = t.n == 1 ? slot + ".x" : t.n == 4 ? slot : slot + "." + std::string("xyzw").substr(0, size_t(t.n));
        else if (t.base == Base::Int) glsl = typeName(t) + "(" + (t.n == 1 ? slot + ".x" : slot + "." + std::string("xyzw").substr(0, size_t(t.n))) + ")";
        else glsl = "(" + slot + ".x > 0.5)";
        Symbol& s = declareGlobal(n, t, true, line, "(" + glsl + ")");
        program_->paramSlots.push_back(s.slot);
        program_->paramTypes.push_back(t);
        params_.push_back(p);
    }

    void constant(const Type& t, const std::string& n, int line) {
        expect("=");
        Expr e = expression();
        if (!convertible(e.type, t)) fail(n + " is " + typeName(t) + ", given " + typeName(e.type), line);
        e = converted(e, t);
        expect(";");
        const Symbol& s = declareGlobal(n, t, true, line);
        const int slot = s.slot;
        Eval ev = e.eval;
        program_->init.push_back([ev, slot](Context& c) {
            c.globals[slot] = ev(c);
            return int(kNext);
        });
        globalsGlsl_ += typeName(t) + " " + s.glsl + ";\n";
        initGlsl_ += "    " + s.glsl + " = " + e.glsl + ";\n";
    }

    void function(const Type& ret, const std::string& n, int line) {
        if (n != "main") checkNewName(n, line);
        if (functions_.count(n) || scopes_.front().count(n)) fail("\"" + n + "\" is declared twice", line);
        if (ret.base == Base::Sampler) fail("A function cannot give a sampler2D", line);
        Function f;
        f.name = n;
        f.ret = ret;
        f.glsl = n == "main" ? "montageMain" : "u_" + n;
        f.frameBase = frameTop_;
        expect("(");
        scopes_.emplace_back();
        current_ = &f;
        std::string params;
        if (!is(")") && !(is("void") && is(")", 1))) {
            do {
                accept("in");
                if (is("out") || is("inout")) fail("Montage's programs pass parameters in only");
                Type pt;
                const std::string tw = name("a parameter's type");
                if (!typeWord(tw, pt) || pt.base == Base::Void) fail("\"" + tw + "\" is not a type a parameter can have");
                if (pt.base == Base::Sampler) fail("Pass an input's picture by its name, not as a parameter");
                const int pl = peek().line;
                const std::string pn = name("a parameter's name");
                const Symbol& s = declareLocal(pn, pt, pl);
                f.params.push_back(pt);
                f.paramSlots.push_back(s.slot);
                params += (params.empty() ? "" : ", ") + typeName(pt) + " " + s.glsl;
            } while (accept(","));
        } else {
            accept("void");
        }
        expect(")");
        if (n == "main" && (ret.base != Base::Void || !f.params.empty())) fail("main takes nothing and gives nothing: void main()", line);
        // (Known only after its body, so a call to itself is refused.)
        if (!is("{")) fail("Expected \"{\"");
        std::string body;
        f.body = block(body, false);
        scopes_.pop_back();
        current_ = nullptr;
        frameTop_ = f.frameBase + f.slots;
        program_->frameSlots = std::max(program_->frameSlots, frameTop_);
        // (a function that reaches its end without a return gives zero, on both)
        std::string zero = ret.base == Base::Void ? "" : "    return " + typeName(ret) + "(0);\n";
        functionsGlsl_ += typeName(ret) + " " + f.glsl + "(" + params + ") {\n" + body + zero + "}\n";
        functions_[n] = f;
        functionOrder_.push_back(n);
        if (n == "main") program_->main = functions_[n].body;
    }

    // -- statements: each gives its CPU form and appends its GLSL to `out`, indented.
    Exec block(std::string& out, bool scoped = true, int indent = 1) {
        expect("{");
        if (scoped) scopes_.emplace_back();
        std::vector<Exec> list;
        std::string inner;
        while (!is("}")) {
            if (peek().kind == Token::End) fail("A block is not closed (\"}\" missing)");
            list.push_back(statement(inner, indent + (scoped ? 1 : 0)));
        }
        expect("}");
        if (scoped) scopes_.pop_back();
        const std::string pad(size_t(indent) * 4, ' ');
        if (scoped) out += pad + "{\n" + inner + pad + "}\n";
        else out += inner;
        return [list](Context& c) {
            for (const Exec& s : list)
                if (const int f = s(c); f != kNext) return f;
            return int(kNext);
        };
    }

    Exec statement(std::string& out, int indent) {
        const std::string pad(size_t(indent) * 4, ' ');
        const int line = peek().line;
        const Nested nested(*this, line, false);
        if (is("{")) return block(out, true, indent);
        if (accept(";")) return [](Context&) { return int(kNext); };
        if (accept("if")) {
            // An if and the ifs its else is ("else if"), read one after the other at this depth rather than each inside
            // the one before: a long chain of them is not deep, and runs each test in turn.
            std::vector<std::pair<Eval, Exec>> arms;
            Exec otherwise;
            for (int at = line;;) {
                expect("(");
                Expr cond = expression();
                if (!(cond.type == kBool)) fail("An if needs a bool, given " + typeName(cond.type), at);
                expect(")");
                std::string then;
                const Exec a = branch(then, indent);
                out += pad + (arms.empty() ? "if (" : "else if (") + cond.glsl + ")\n" + then;
                arms.emplace_back(cond.eval, a);
                if (!accept("else")) break;
                at = peek().line;
                if (accept("if")) continue;
                std::string last;
                otherwise = branch(last, indent);
                out += pad + "else\n" + last;
                break;
            }
            return [arms, otherwise](Context& c) {
                for (const auto& [ce, a] : arms)
                    if (ce(c).i[0]) return a(c);
                return otherwise ? otherwise(c) : int(kNext);
            };
        }
        if (accept("for")) {
            expect("(");
            scopes_.emplace_back();
            std::string init;
            Exec first;
            if (!is(";")) first = simple(init, true);
            expect(";");
            Expr cond;
            bool hasCond = false;
            if (!is(";")) {
                cond = expression();
                if (!(cond.type == kBool)) fail("A for loop's test must be a bool", line);
                hasCond = true;
            }
            expect(";");
            std::string step;
            Exec after;
            if (!is(")")) after = simple(step, false);
            expect(")");
            ++loops_;
            std::string body;
            const Exec inner = branch(body, indent + 1);
            --loops_;
            scopes_.pop_back();
            const std::string pad1 = pad + "    ";
            out += pad + "{\n" + (init.empty() ? std::string() : pad1 + init + ";\n") + pad1 + "int montageTurns = 0;\n" + pad1 + "for (; " + (hasCond ? "(" + cond.glsl + ") && " : "") +
                   "montageTurn(montageTurns); " + step + ")\n" + body + pad + "}\n";
            const Eval ce = hasCond ? cond.eval : Eval();
            return [first, ce, after, inner](Context& c) {
                if (first) first(c);
                for (int turns = 0;; ++turns) {
                    if (ce && !ce(c).i[0]) break;
                    if (!takeTurn(c, turns)) break;
                    const int f = inner(c);
                    if (f == kBreak) break;
                    if (f == kReturn) return f;
                    if (after) after(c);
                }
                return int(kNext);
            };
        }
        if (accept("while")) {
            expect("(");
            Expr cond = expression();
            if (!(cond.type == kBool)) fail("A while loop's test must be a bool", line);
            expect(")");
            ++loops_;
            std::string body;
            const Exec inner = branch(body, indent + 1);
            --loops_;
            out += pad + "{\n" + pad + "    int montageTurns = 0;\n" + pad + "    while ((" + cond.glsl + ") && montageTurn(montageTurns))\n" + body + pad +
                   "}\n";
            const Eval ce = cond.eval;
            return [ce, inner](Context& c) {
                for (int turns = 0;; ++turns) {
                    if (!ce(c).i[0]) break;
                    if (!takeTurn(c, turns)) break;
                    const int f = inner(c);
                    if (f == kBreak) break;
                    if (f == kReturn) return f;
                }
                return int(kNext);
            };
        }
        if (accept("return")) {
            if (is(";")) {
                if (current_->ret.base != Base::Void) fail(current_->name + " must give a " + typeName(current_->ret), line);
                next();
                out += pad + "return;\n";
                return [](Context&) { return int(kReturn); };
            }
            Expr e = expression();
            if (current_->ret.base == Base::Void) fail(current_->name + " gives nothing", line);
            if (!convertible(e.type, current_->ret)) fail(current_->name + " gives " + typeName(current_->ret) + ", not " + typeName(e.type), line);
            e = converted(e, current_->ret);
            expect(";");
            out += pad + "return " + e.glsl + ";\n";
            const Eval ev = e.eval;
            return [ev](Context& c) {
                c.ret = ev(c);
                return int(kReturn);
            };
        }
        if (accept("break")) {
            if (!loops_) fail("break is outside a loop", line);
            expect(";");
            out += pad + "break;\n";
            return [](Context&) { return int(kBreak); };
        }
        if (accept("continue")) {
            if (!loops_) fail("continue is outside a loop", line);
            expect(";");
            out += pad + "continue;\n";
            return [](Context&) { return int(kContinue); };
        }
        if (is("discard")) fail("discard is not taken: set fragColor to vec4(0.0) and return", line);
        std::string text;
        const Exec s = simple(text, true);
        expect(";");
        out += pad + text + ";\n";
        return s;
    }

    // The body of an if, else or loop: a block, or one statement in a scope of its own (its GLSL in braces).
    Exec branch(std::string& out, int indent) {
        if (is("{")) return block(out, true, indent);
        scopes_.emplace_back();
        std::string inner;
        const Exec s = statement(inner, indent + 1);
        scopes_.pop_back();
        const std::string pad(size_t(indent) * 4, ' ');
        out += pad + "{\n" + inner + pad + "}\n";
        return s;
    }

    // A declaration (where allowed) or an expression used for what it does: its GLSL in `out` without the semicolon.
    Exec simple(std::string& out, bool declarations) {
        const int line = peek().line;
        Type t;
        const bool isConst = declarations && accept("const");
        if (declarations && peek().kind == Token::Name && typeWord(peek().text, t) && !is("(", 1)) {
            next();
            if (t.base == Base::Void || t.base == Base::Sampler) fail("A variable cannot be " + typeName(t), line);
            std::vector<Exec> parts;
            std::string text;
            do {
                const int nl = peek().line;
                const std::string n = name("a name");
                Expr init;
                bool given = false;
                if (accept("=")) {
                    init = expression();
                    if (!convertible(init.type, t)) fail(n + " is " + typeName(t) + ", given " + typeName(init.type), nl);
                    init = converted(init, t);
                    given = true;
                } else if (isConst) {
                    fail("A const needs a value", nl);
                }
                Symbol& s = declareLocal(n, t, nl);
                s.readOnly = isConst;
                const int slot = s.slot;
                text += (text.empty() ? "" : ", ") + s.glsl + " = " + (given ? init.glsl : typeName(t) + "(0)");
                if (given) {
                    const Eval ev = init.eval;
                    parts.push_back([ev, slot](Context& c) {
                        c.frame[slot] = ev(c);
                        return int(kNext);
                    });
                } else {
                    parts.push_back([slot](Context& c) {
                        c.frame[slot] = Value();
                        return int(kNext);
                    });
                }
            } while (accept(","));
            out += typeName(t) + " " + text;
            return [parts](Context& c) {
                for (const Exec& p : parts) p(c);
                return int(kNext);
            };
        }
        if (isConst) fail("Expected a type after const", line);
        const Expr e = expression();
        out += e.glsl;
        const Eval ev = e.eval;
        return [ev](Context& c) {
            ev(c);
            return int(kNext);
        };
    }

    // -- expressions, lowest precedence first
    Expr expression() { return assignment(); }

    Expr assignment() {
        const int line = peek().line;
        const Nested nested(*this, line, true);
        Expr left = conditional();
        static const std::vector<std::string> kOps = {"=", "+=", "-=", "*=", "/="};
        for (const std::string& op : kOps)
            if (is(op)) {
                next();
                if (!left.store) fail("Only a variable (or part of one) can be assigned to, not a constant or input", line);
                Expr right = assignment();
                if (op != "=") right = arithmetic(op.substr(0, 1), left, right, line);
                if (!convertible(right.type, left.type)) fail("Cannot put a " + typeName(right.type) + " in a " + typeName(left.type), line);
                right = converted(right, left.type);
                Expr out;
                out.type = left.type;
                out.glsl = "(" + left.glsl + " = " + right.glsl + ")";
                const Eval rv = right.eval;
                const auto st = left.store;
                out.eval = [rv, st](Context& c) {
                    const Value v = rv(c);
                    st(c, v);
                    return v;
                };
                return out;
            }
        return left;
    }

    Expr conditional() {
        const int line = peek().line;
        Expr cond = logicalOr();
        if (!accept("?")) return cond;
        if (!(cond.type == kBool)) fail("?: needs a bool before it", line);
        Expr a = assignment();
        expect(":");
        Expr b = assignment();
        const Type t = unify(a.type, b.type, line, "?:");
        if (t.base == Base::Sampler || t.base == Base::Void) fail("?: cannot choose a " + typeName(t), line);
        a = converted(a, t), b = converted(b, t);
        Expr out;
        out.type = t;
        out.constant = cond.constant && a.constant && b.constant;
        out.glsl = "(" + cond.glsl + " ? " + a.glsl + " : " + b.glsl + ")";
        const Eval c0 = cond.eval, ea = a.eval, eb = b.eval;
        out.eval = [c0, ea, eb](Context& c) { return c0(c).i[0] ? ea(c) : eb(c); };
        return out;
    }

    Type unify(const Type& a, const Type& b, int line, const std::string& what) const {
        if (a == b) return a;
        if (convertible(a, b)) return b;
        if (convertible(b, a)) return a;
        fail(what + " joins a " + typeName(a) + " and a " + typeName(b), line);
    }

    Expr logical(const std::string& op, Expr a, Expr b, int line) const {
        joined(line);
        if (!(a.type == kBool) || !(b.type == kBool)) fail(op + " needs bools", line);
        Expr out;
        out.type = kBool;
        out.constant = a.constant && b.constant;
        out.glsl = "(" + a.glsl + " " + op + " " + b.glsl + ")";
        const Eval ea = a.eval, eb = b.eval;
        if (op == "&&")
            out.eval = [ea, eb](Context& c) {
                Value v;
                v.i[0] = ea(c).i[0] && eb(c).i[0];
                return v;
            };
        else
            out.eval = [ea, eb](Context& c) {
                Value v;
                v.i[0] = ea(c).i[0] || eb(c).i[0];
                return v;
            };
        return out;
    }
    Expr logicalOr() {
        Expr e = logicalAnd();
        while (is("||")) {
            const int line = next().line;
            e = logical("||", e, logicalAnd(), line);
        }
        return e;
    }
    Expr logicalAnd() {
        Expr e = equality();
        while (is("&&")) {
            const int line = next().line;
            e = logical("&&", e, equality(), line);
        }
        return e;
    }
    Expr compare(const std::string& op, Expr a, Expr b, int line) const {
        joined(line);
        Type t = unify(a.type, b.type, line, op);
        const bool order = op != "==" && op != "!=";
        if (order && (!numeric(t) || t.n != 1)) fail(op + " compares two numbers, not " + typeName(t), line);
        if (t.base == Base::Sampler || t.base == Base::Void) fail(op + " cannot compare " + typeName(t), line);
        a = converted(a, t), b = converted(b, t);
        Expr out;
        out.type = kBool;
        out.constant = a.constant && b.constant;
        const bool isFloat = t.base == Base::Float;
        const int n = t.n;
        const Eval ea = a.eval, eb = b.eval;
        if (order) {
            out.glsl = "(" + a.glsl + " " + op + " " + b.glsl + ")";
            const int which = op == "<" ? 0 : op == ">" ? 1 : op == "<=" ? 2 : 3;
            out.eval = [ea, eb, isFloat, which](Context& c) {
                const Value x = ea(c), y = eb(c);
                Value v;
                const double p = isFloat ? double(x.f[0]) : double(x.i[0]), q = isFloat ? double(y.f[0]) : double(y.i[0]);
                v.i[0] = which == 0 ? p < q : which == 1 ? p > q : which == 2 ? p <= q : p >= q;
                return v;
            };
        } else {
            out.glsl = "(" + a.glsl + " " + op + " " + b.glsl + ")";
            const bool equal = op == "==";
            out.eval = [ea, eb, isFloat, n, equal](Context& c) {
                const Value x = ea(c), y = eb(c);
                bool same = true;
                for (int k = 0; k < n; ++k) same = same && (isFloat ? x.f[k] == y.f[k] : x.i[k] == y.i[k]);
                Value v;
                v.i[0] = same == equal;
                return v;
            };
        }
        return out;
    }
    Expr equality() {
        Expr e = relational();
        while (is("==") || is("!=")) {
            const Token t = next();
            e = compare(t.text, e, relational(), t.line);
        }
        return e;
    }
    Expr relational() {
        Expr e = additive();
        while (is("<") || is(">") || is("<=") || is(">=")) {
            const Token t = next();
            e = compare(t.text, e, additive(), t.line);
        }
        return e;
    }

    // + - * / %: numbers of one kind (an int taken as a float beside a float), component by component, a scalar
    // standing for each component of a vector.
    Expr arithmetic(const std::string& op, Expr a, Expr b, int line) const {
        joined(line);
        if (!numeric(a.type) || !numeric(b.type)) fail(op + " needs numbers, given " + typeName(a.type) + " and " + typeName(b.type), line);
        const Base base = a.type.base == Base::Float || b.type.base == Base::Float ? Base::Float : Base::Int;
        if (a.type.n != b.type.n && a.type.n != 1 && b.type.n != 1)
            fail(op + " joins a " + typeName(a.type) + " and a " + typeName(b.type), line);
        if (op == "%" && base != Base::Int) fail("% is for ints: use mod() for floats", line);
        a = converted(a, Type{base, a.type.n});
        b = converted(b, Type{base, b.type.n});
        const int n = std::max(a.type.n, b.type.n), na = a.type.n, nb = b.type.n;
        Expr out;
        out.type = Type{base, n};
        out.constant = a.constant && b.constant;
        const Eval ea = a.eval, eb = b.eval;
        const char o = op[0];
        if (base == Base::Float) {
            out.glsl = "(" + a.glsl + " " + op + " " + b.glsl + ")";
            out.eval = [ea, eb, n, na, nb, o](Context& c) {
                const Value x = ea(c), y = eb(c);
                Value v;
                for (int k = 0; k < n; ++k) {
                    const float p = x.f[na == 1 ? 0 : k], q = y.f[nb == 1 ? 0 : k];
                    v.f[k] = o == '+' ? p + q : o == '-' ? p - q : o == '*' ? p * q : p / q;
                }
                return v;
            };
        } else {
            // (integer division and remainder through Montage's own, so a zero divisor gives 0 on both)
            const std::string t = typeName(out.type);
            if (o == '/' || o == '%')
                out.glsl = std::string(o == '/' ? "montageDiv" : "montageMod") + "(" + t + "(" + a.glsl + "), " + t + "(" + b.glsl + "))";
            else
                out.glsl = "(" + a.glsl + " " + op + " " + b.glsl + ")";
            out.eval = [ea, eb, n, na, nb, o](Context& c) {
                const Value x = ea(c), y = eb(c);
                Value v;
                for (int k = 0; k < n; ++k) {
                    const int32_t p = x.i[na == 1 ? 0 : k], q = y.i[nb == 1 ? 0 : k];
                    v.i[k] = o == '+' ? wrapAdd(p, q) : o == '-' ? wrapSub(p, q) : o == '*' ? wrapMul(p, q) : o == '/' ? idiv(p, q) : imod(p, q);
                }
                return v;
            };
        }
        return out;
    }
    Expr additive() {
        Expr e = multiplicative();
        while (is("+") || is("-")) {
            const Token t = next();
            e = arithmetic(t.text, e, multiplicative(), t.line);
        }
        return e;
    }
    Expr multiplicative() {
        Expr e = unary();
        while (is("*") || is("/") || is("%")) {
            const Token t = next();
            e = arithmetic(t.text, e, unary(), t.line);
        }
        return e;
    }

    // ++ and -- (before or after): a number variable changed by one.
    Expr step(Expr place, bool up, bool before, int line) const {
        if (!place.store || !numeric(place.type)) fail(std::string(up ? "++" : "--") + " needs a number variable", line);
        Expr out;
        out.type = place.type;
        out.glsl = before ? "(" + std::string(up ? "++" : "--") + place.glsl + ")" : "(" + place.glsl + (up ? "++" : "--") + ")";
        const Eval ev = place.eval;
        const auto st = place.store;
        const bool isFloat = place.type.base == Base::Float;
        const int n = place.type.n;
        out.eval = [ev, st, isFloat, n, up, before](Context& c) {
            const Value old = ev(c);
            Value v = old;
            for (int k = 0; k < n; ++k) {
                if (isFloat) v.f[k] += up ? 1.0f : -1.0f;
                else v.i[k] = up ? wrapAdd(v.i[k], 1) : wrapSub(v.i[k], 1);
            }
            st(c, v);
            return before ? v : old;
        };
        return out;
    }

    Expr unary() {
        const int line = peek().line;
        // (a sign before a sign before... is a step deeper each; a bracket is counted as the expression in it)
        std::optional<Nested> nested;
        if (is("-") || is("+") || is("!") || is("++") || is("--")) nested.emplace(*this, line, false);
        if (accept("-")) {
            Expr e = unary();
            if (!numeric(e.type)) fail("- needs a number, given " + typeName(e.type), line);
            Expr out;
            out.type = e.type;
            out.constant = e.constant;
            out.glsl = "(-" + e.glsl + ")";
            const Eval ev = e.eval;
            const bool isFloat = e.type.base == Base::Float;
            const int n = e.type.n;
            out.eval = [ev, isFloat, n](Context& c) {
                Value v = ev(c);
                for (int k = 0; k < n; ++k) {
                    if (isFloat) v.f[k] = -v.f[k];
                    else v.i[k] = wrapSub(0, v.i[k]);
                }
                return v;
            };
            return out;
        }
        if (accept("+")) {
            Expr e = unary();
            if (!numeric(e.type)) fail("+ needs a number", line);
            e.store = nullptr;
            return e;
        }
        if (accept("!")) {
            Expr e = unary();
            if (!(e.type == kBool)) fail("! needs a bool", line);
            Expr out;
            out.type = kBool;
            out.constant = e.constant;
            out.glsl = "(!" + e.glsl + ")";
            const Eval ev = e.eval;
            out.eval = [ev](Context& c) {
                Value v = ev(c);
                v.i[0] = !v.i[0];
                return v;
            };
            return out;
        }
        if (is("++") || is("--")) {
            const bool up = next().text == "++";
            return step(unary(), up, true, line);
        }
        return postfix();
    }

    Expr postfix() {
        Expr e = primary();
        for (;;) {
            const int line = peek().line;
            if (is(".") || is("[") || is("++") || is("--")) joined(line);
            if (accept(".")) {
                const std::string sw = name("components after \".\"");
                e = swizzle(e, sw, line);
            } else if (accept("[")) {
                Expr index = expression();
                expect("]");
                e = component(e, index, line);
            } else if (is("++") || is("--")) {
                const bool up = next().text == "++";
                e = step(e, up, false, line);
            } else {
                return e;
            }
        }
    }

    Expr swizzle(const Expr& e, const std::string& sw, int line) const {
        if (e.type.base == Base::Sampler || e.type.base == Base::Void || e.type.n < 2)
            fail("." + sw + " needs a vector, given " + typeName(e.type), line);
        if (sw.empty() || sw.size() > 4) fail("." + sw + " takes 1 to 4 components", line);
        int idx[4] = {0, 0, 0, 0};
        int set = -1;
        static const char* const kSets[] = {"xyzw", "rgba", "stpq"};
        for (size_t k = 0; k < sw.size(); ++k) {
            int found = -1, which = -1;
            for (int s = 0; s < 3 && found < 0; ++s)
                if (const char* p = std::strchr(kSets[s], sw[k]); p && *p) found = int(p - kSets[s]), which = s;
            if (found < 0 || found >= e.type.n) fail("." + sw + ": a " + typeName(e.type) + " has no component " + sw[k], line);
            if (set >= 0 && which != set) fail("." + sw + " mixes component names", line);
            set = which;
            idx[k] = found;
        }
        const int n = int(sw.size());
        bool repeated = false;
        for (int a = 0; a < n; ++a)
            for (int b = a + 1; b < n; ++b) repeated = repeated || idx[a] == idx[b];
        Expr out;
        out.type = Type{e.type.base, n};
        out.constant = e.constant;
        out.glsl = e.glsl + "." + sw;
        const Eval ev = e.eval;
        const std::array<int, 4> ix{idx[0], idx[1], idx[2], idx[3]};
        out.eval = [ev, ix, n](Context& c) {
            const Value v = ev(c);
            Value r;
            for (int k = 0; k < n; ++k) r.f[k] = v.f[ix[size_t(k)]], r.i[k] = v.i[ix[size_t(k)]];
            return r;
        };
        if (e.store && !repeated) {
            const auto st = e.store;
            out.store = [ev, st, ix, n](Context& c, const Value& v) {
                Value whole = ev(c);
                for (int k = 0; k < n; ++k) whole.f[ix[size_t(k)]] = v.f[k], whole.i[ix[size_t(k)]] = v.i[k];
                st(c, whole);
            };
        }
        return out;
    }

    Expr component(const Expr& e, Expr index, int line) const {
        if (e.type.base == Base::Sampler || e.type.base == Base::Void || e.type.n < 2) fail("[ ] needs a vector, given " + typeName(e.type), line);
        if (!(index.type == kInt)) fail("A component's index must be an int", line);
        const int n = e.type.n;
        Expr out;
        out.type = Type{e.type.base, 1};
        out.constant = e.constant && index.constant;
        // (an index past the end held to the last, on both)
        out.glsl = e.glsl + "[clamp(" + index.glsl + ", 0, " + std::to_string(n - 1) + ")]";
        const Eval ev = e.eval, ie = index.eval;
        out.eval = [ev, ie, n](Context& c) {
            const Value v = ev(c);
            const int k = std::clamp(ie(c).i[0], 0, n - 1);
            Value r;
            r.f[0] = v.f[k], r.i[0] = v.i[k];
            return r;
        };
        if (e.store) {
            const auto st = e.store;
            out.store = [ev, ie, st, n](Context& c, const Value& v) {
                Value whole = ev(c);
                const int k = std::clamp(ie(c).i[0], 0, n - 1);
                whole.f[k] = v.f[0], whole.i[k] = v.i[0];
                st(c, whole);
            };
        }
        return out;
    }

    Expr primary() {
        const Token t = next();
        if (t.kind == Token::IntNum || t.kind == Token::FloatNum) {
            Expr e;
            e.constant = true;
            if (t.kind == Token::IntNum) {
                e.type = kInt;
                const int32_t v = int32_t(t.number);
                e.glsl = std::to_string(v);
                e.eval = [v](Context&) {
                    Value r;
                    r.i[0] = v;
                    return r;
                };
            } else {
                e.type = kFloat;
                const float v = float(t.number);
                if (!std::isfinite(v)) fail("The number " + t.text + " is too large for a float", t.line);
                char buf[64];
                std::snprintf(buf, sizeof buf, "%.9g", double(v));
                std::string s = buf;
                if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
                e.glsl = s;
                e.eval = [v](Context&) {
                    Value r;
                    r.f[0] = v;
                    return r;
                };
            }
            return e;
        }
        if (t.kind == Token::Punct && t.text == "(") {
            Expr e = expression();
            expect(")");
            e.glsl = "(" + e.glsl + ")";
            return e;
        }
        if (t.kind != Token::Name) fail(t.kind == Token::End ? "The program ends too early" : "Unexpected \"" + t.text + "\"", t.line);
        if (t.text == "true" || t.text == "false") {
            Expr e;
            e.type = kBool;
            e.constant = true;
            e.glsl = t.text;
            const int32_t v = t.text == "true";
            e.eval = [v](Context&) {
                Value r;
                r.i[0] = v;
                return r;
            };
            return e;
        }
        Type ct;
        if (typeWord(t.text, ct) && is("(")) return construct(ct, t.line);
        if (is("(")) return call(t.text, t.line);
        const Symbol* s = find(t.text);
        if (!s) {
            if (t.text == "gl_FragCoord") fail("Use pixel for the pixel's place (gl_FragCoord is not taken)", t.line);
            fail("\"" + t.text + "\" is not declared", t.line);
        }
        Expr e;
        e.type = s->type;
        e.glsl = s->glsl;
        const int slot = s->slot;
        if (s->input) {
            e.eval = [slot](Context&) {
                Value v;
                v.i[0] = slot;
                return v;
            };
            return e;
        }
        if (s->global) {
            e.eval = [slot](Context& c) { return c.globals[slot]; };
            if (!s->readOnly) e.store = [slot](Context& c, const Value& v) { c.globals[slot] = v; };
        } else {
            e.eval = [slot](Context& c) { return c.frame[slot]; };
            if (!s->readOnly) e.store = [slot](Context& c, const Value& v) { c.frame[slot] = v; };
        }
        return e;
    }

    std::vector<Expr> arguments() {
        std::vector<Expr> args;
        expect("(");
        if (!is(")")) do {
                args.push_back(expression());
            } while (accept(","));
        expect(")");
        return args;
    }

    // A constructor: float(x), ivec2(...), vec4(...) and so on.
    Expr construct(const Type& t, int line) {
        if (t.base == Base::Void || t.base == Base::Sampler) fail("Cannot make a " + typeName(t), line);
        std::vector<Expr> args = arguments();
        if (args.empty()) fail(typeName(t) + "() needs values", line);
        int total = 0;
        bool constant = true;
        std::string glsl;
        for (const Expr& a : args) {
            if (a.type.base == Base::Sampler || a.type.base == Base::Void) fail(typeName(t) + "() cannot take a " + typeName(a.type), line);
            total += a.type.n;
            constant = constant && a.constant;
            glsl += (glsl.empty() ? "" : ", ") + a.glsl;
        }
        const bool broadcast = args.size() == 1 && args[0].type.n == 1;
        if (args.size() == 1 && !broadcast && total < t.n) fail(typeName(t) + "() needs " + std::to_string(t.n) + " components, given " + std::to_string(total), line);
        if (args.size() > 1 && total != t.n) fail(typeName(t) + "() takes " + std::to_string(t.n) + " components, given " + std::to_string(total), line);
        struct Part {
            Eval eval;
            Base base;
            int n;
        };
        std::vector<Part> parts;
        for (const Expr& a : args) parts.push_back({a.eval, a.type.base, a.type.n});
        Expr out;
        out.type = t;
        out.constant = constant;
        out.glsl = typeName(t) + "(" + glsl + ")";
        if (t.base == Base::Int) {
            // (a float made an int through Montage's own, so one that is not a number gives 0 on both)
            std::string conv;
            for (const Expr& a : args) conv += (conv.empty() ? "" : ", ") + (a.type.base == Base::Float ? "montageInt(" + a.glsl + ")" : a.glsl);
            out.glsl = typeName(t) + "(" + conv + ")";
        }
        const Base to = t.base;
        const int n = t.n;
        out.eval = [parts, to, n, broadcast](Context& c) {
            Value r;
            int k = 0;
            for (const Part& p : parts) {
                const Value v = p.eval(c);
                for (int j = 0; j < p.n && k < n; ++j, ++k) {
                    const float f = p.base == Base::Float ? v.f[j] : float(v.i[j]);
                    const int32_t i = p.base == Base::Float ? toInt(v.f[j]) : v.i[j];
                    if (to == Base::Float) r.f[k] = f;
                    else if (to == Base::Int) r.i[k] = p.base == Base::Bool ? (v.i[j] ? 1 : 0) : i;
                    else r.i[k] = p.base == Base::Float ? v.f[j] != 0.0f : v.i[j] != 0;
                }
            }
            if (broadcast)
                for (int j = 1; j < n; ++j) r.f[j] = r.f[0], r.i[j] = r.i[0];
            return r;
        };
        return out;
    }

    // A call: a built-in function, or one of the program's own declared before.
    Expr call(const std::string& n, int line) {
        if (builtinFunctions().count(n)) return builtin(n, arguments(), line);
        auto it = functions_.find(n);
        if (it == functions_.end()) {
            if (current_ && current_->name == n) fail(n + " calls itself (programs cannot recurse)", line);
            fail("\"" + n + "\" is not a function declared before here", line);
        }
        const Function& f = it->second;
        joined(line, f.weight + 1);
        std::vector<Expr> args = arguments();
        if (args.size() != f.params.size())
            fail(n + " takes " + std::to_string(f.params.size()) + " values, given " + std::to_string(args.size()), line);
        std::vector<Eval> evals;
        std::string glsl;
        for (size_t k = 0; k < args.size(); ++k) {
            if (!convertible(args[k].type, f.params[k]))
                fail(n + "'s value " + std::to_string(k + 1) + " is a " + typeName(f.params[k]) + ", given " + typeName(args[k].type), line);
            const Expr a = converted(args[k], f.params[k]);
            evals.push_back(a.eval);
            glsl += (glsl.empty() ? "" : ", ") + a.glsl;
        }
        Expr out;
        out.type = f.ret;
        out.glsl = f.glsl + "(" + glsl + ")";
        const std::vector<int> slots = f.paramSlots;
        const Exec body = f.body;
        out.eval = [evals, slots, body](Context& c) {
            Value args[16];
            const size_t count = std::min<size_t>(evals.size(), 16);
            for (size_t k = 0; k < count; ++k) args[k] = evals[k](c);
            for (size_t k = 0; k < count; ++k) c.frame[slots[k]] = args[k];
            // (its end reached without a return: zero)
            return body(c) == kReturn ? c.ret : Value();
        };
        if (f.params.size() > 16) fail("A function takes at most 16 values", line);
        return out;
    }

    // The built-in functions, by their arguments' types.
    Expr builtin(const std::string& n, std::vector<Expr> args, int line) {
        auto count = [&](size_t k) {
            if (args.size() != k) fail(n + " takes " + std::to_string(k) + " value" + (k == 1 ? "" : "s") + ", given " + std::to_string(args.size()), line);
        };
        Expr out;
        // Textures.
        if (n == "texture" || n == "texelFetch" || n == "textureSize") {
            count(n == "texture" ? 2 : 2 + (n == "texelFetch"));
            if (!(args[0].type == kSampler)) fail(n + " reads an input (a uniform sampler2D)", line);
            const Eval input = args[0].eval;
            if (n == "textureSize") {
                if (!(args[1].type == kInt)) fail("textureSize's second value is the level, an int (0)", line);
                out.type = in(2);
                out.glsl = "textureSize(" + args[0].glsl + ", 0)";
                out.eval = [input](Context& c) {
                    const int k = input(c).i[0];
                    Value v;
                    if (c.inputs && k >= 0 && size_t(k) < c.inputs->size()) v.i[0] = (*c.inputs)[size_t(k)].width, v.i[1] = (*c.inputs)[size_t(k)].height;
                    return v;
                };
                return out;
            }
            if (n == "texture") {
                if (!convertible(args[1].type, fl(2))) fail("texture's second value is where, a vec2 (uv)", line);
                const Expr at = converted(args[1], fl(2));
                out.type = fl(4);
                out.glsl = "montageTexture(" + args[0].glsl + ", " + at.glsl + ")";
                const Eval where = at.eval;
                out.eval = [input, where](Context& c) {
                    const int k = input(c).i[0];
                    const Value uv = where(c);
                    Value v;
                    if (!c.inputs || k < 0 || size_t(k) >= c.inputs->size()) return v;
                    const Picture& p = (*c.inputs)[size_t(k)];
                    if (!p.px || p.width <= 0 || p.height <= 0) return v;
                    // As the GPU's montageTexture: bilinear between pixel centres, edges held (a place that is not a
                    // number: the first pixel).
                    auto held = [](float f, int size) { return f >= 0.0f ? std::min(f, float(size - 1)) : 0.0f; };
                    const float fx = held(uv.f[0] * float(p.width) - 0.5f, p.width), fy = held(uv.f[1] * float(p.height) - 0.5f, p.height);
                    const float bx = std::floor(fx), by = std::floor(fy);
                    const float ax = fx - bx, ay = fy - by;
                    const int x0 = int(bx), y0 = int(by);
                    auto at = [&](int x, int y) {
                        x = std::clamp(x, 0, p.width - 1), y = std::clamp(y, 0, p.height - 1);
                        return p.px + (size_t(y) * size_t(p.width) + size_t(x)) * 4;
                    };
                    const float *c00 = at(x0, y0), *c10 = at(x0 + 1, y0), *c01 = at(x0, y0 + 1), *c11 = at(x0 + 1, y0 + 1);
                    for (int j = 0; j < 4; ++j) {
                        const float top = c00[j] * (1 - ax) + c10[j] * ax, bottom = c01[j] * (1 - ax) + c11[j] * ax;
                        v.f[j] = top * (1 - ay) + bottom * ay;
                    }
                    return v;
                };
                return out;
            }
            if (!(args[1].type == in(2))) fail("texelFetch's second value is the pixel, an ivec2", line);
            if (!(args[2].type == kInt)) fail("texelFetch's third value is the level, an int (0)", line);
            out.type = fl(4);
            out.glsl = "montageFetch(" + args[0].glsl + ", " + args[1].glsl + ")";
            const Eval where = args[1].eval;
            out.eval = [input, where](Context& c) {
                const int k = input(c).i[0];
                const Value at = where(c);
                Value v;
                if (!c.inputs || k < 0 || size_t(k) >= c.inputs->size()) return v;
                const Picture& p = (*c.inputs)[size_t(k)];
                if (!p.px || p.width <= 0 || p.height <= 0) return v;
                const int x = std::clamp(at.i[0], 0, p.width - 1), y = std::clamp(at.i[1], 0, p.height - 1);
                const float* q = p.px + (size_t(y) * size_t(p.width) + size_t(x)) * 4;
                for (int j = 0; j < 4; ++j) v.f[j] = q[j];
                return v;
            };
            return out;
        }
        for (const Expr& a : args)
            if (!numeric(a.type)) fail(n + " takes numbers, given " + typeName(a.type), line);
        // Integer forms: abs, sign, min, max and clamp of ints.
        const bool allInt = std::all_of(args.begin(), args.end(), [](const Expr& a) { return a.type.base == Base::Int; });
        if (allInt && (n == "abs" || n == "sign" || n == "min" || n == "max" || n == "clamp")) {
            count(n == "clamp" ? 3 : n == "min" || n == "max" ? 2 : 1);
            const int len = args[0].type.n;
            for (size_t k = 1; k < args.size(); ++k)
                if (args[k].type.n != len && args[k].type.n != 1) fail(n + " joins a " + typeName(args[0].type) + " and a " + typeName(args[k].type), line);
            std::vector<Eval> ev;
            std::vector<int> lens;
            std::string glsl;
            for (const Expr& a : args) ev.push_back(a.eval), lens.push_back(a.type.n), glsl += (glsl.empty() ? "" : ", ") + a.glsl;
            out.type = in(len);
            out.constant = std::all_of(args.begin(), args.end(), [](const Expr& a) { return a.constant; });
            // (abs of the lowest int is itself, as two's complement wraps on both)
            out.glsl = n == "abs" ? "montageAbs(" + glsl + ")" : n + "(" + glsl + ")";
            const int which = n == "abs" ? 0 : n == "sign" ? 1 : n == "min" ? 2 : n == "max" ? 3 : 4;
            out.eval = [ev, lens, len, which](Context& c) {
                Value a[3];
                for (size_t k = 0; k < ev.size(); ++k) a[k] = ev[k](c);
                Value r;
                for (int j = 0; j < len; ++j) {
                    auto get = [&](int k) { return a[k].i[lens[size_t(k)] == 1 ? 0 : j]; };
                    const int32_t x = get(0);
                    r.i[j] = which == 0 ? (x < 0 ? wrapSub(0, x) : x)
                             : which == 1 ? (x > 0) - (x < 0)
                             : which == 2 ? std::min(x, get(1))
                             : which == 3 ? std::max(x, get(1))
                                          : std::min(std::max(x, get(1)), get(2));
                }
                return r;
            };
            return out;
        }
        // Float forms: every value taken as floats.
        for (Expr& a : args) a = converted(a, fl(a.type.n));
        const int len = args.empty() ? 1 : args[0].type.n;
        std::vector<Eval> ev;
        std::vector<int> lens;
        for (const Expr& a : args) ev.push_back(a.eval), lens.push_back(a.type.n);
        out.constant = std::all_of(args.begin(), args.end(), [](const Expr& a) { return a.constant; });
        auto glslOf = [&](const std::string& f) {
            std::string s;
            for (const Expr& a : args) s += (s.empty() ? "" : ", ") + a.glsl;
            return f + "(" + s + ")";
        };
        // Same-length or scalar values, component by component.
        auto perComponent = [&](size_t k, const std::string& glslName, std::function<float(const float*)> f, std::vector<int> scalarOk = {}) {
            count(k);
            for (size_t j = 1; j < args.size(); ++j) {
                const bool scalar = std::find(scalarOk.begin(), scalarOk.end(), int(j)) != scalarOk.end();
                if (args[j].type.n != len && !(scalar && args[j].type.n == 1))
                    fail(n + " joins a " + typeName(args[0].type) + " and a " + typeName(args[j].type), line);
            }
            out.type = fl(len);
            out.glsl = glslOf(glslName);
            out.eval = [ev, lens, len, f](Context& c) {
                Value a[3];
                for (size_t k2 = 0; k2 < ev.size(); ++k2) a[k2] = ev[k2](c);
                Value r;
                for (int j = 0; j < len; ++j) {
                    float x[3];
                    for (size_t k2 = 0; k2 < ev.size(); ++k2) x[k2] = a[k2].f[lens[k2] == 1 ? 0 : j];
                    r.f[j] = f(x);
                }
                return r;
            };
            return out;
        };
        constexpr float kDeg = 3.14159265358979323846f / 180.0f;
        if (n == "radians") return perComponent(1, "radians", [kDeg](const float* x) { return x[0] * kDeg; });
        if (n == "degrees") return perComponent(1, "degrees", [kDeg](const float* x) { return x[0] / kDeg; });
        if (n == "sin") return perComponent(1, "sin", [](const float* x) { return std::sin(x[0]); });
        if (n == "cos") return perComponent(1, "cos", [](const float* x) { return std::cos(x[0]); });
        if (n == "tan") return perComponent(1, "tan", [](const float* x) { return std::tan(x[0]); });
        if (n == "asin") return perComponent(1, "asin", [](const float* x) { return std::asin(x[0]); });
        if (n == "acos") return perComponent(1, "acos", [](const float* x) { return std::acos(x[0]); });
        if (n == "atan") {
            if (args.size() == 1) return perComponent(1, "atan", [](const float* x) { return std::atan(x[0]); });
            return perComponent(2, "atan", [](const float* x) { return std::atan2(x[0], x[1]); });
        }
        // (a negative number to a whole power as arithmetic has it, to any other 0: GLSL leaves both undefined)
        if (n == "pow")
            return perComponent(2, "montagePow", [](const float* x) {
                if (x[0] >= 0) return std::pow(x[0], x[1]);
                if (x[1] != std::floor(x[1])) return 0.0f;
                const float m = std::pow(-x[0], x[1]);
                return std::fmod(x[1], 2.0f) == 0 ? m : -m;
            });
        if (n == "exp") return perComponent(1, "exp", [](const float* x) { return std::exp(x[0]); });
        if (n == "log") return perComponent(1, "log", [](const float* x) { return std::log(x[0]); });
        if (n == "exp2") return perComponent(1, "exp2", [](const float* x) { return std::exp2(x[0]); });
        if (n == "log2") return perComponent(1, "log2", [](const float* x) { return std::log2(x[0]); });
        if (n == "sqrt") return perComponent(1, "sqrt", [](const float* x) { return std::sqrt(x[0]); });
        if (n == "inversesqrt") return perComponent(1, "montageInverseSqrt", [](const float* x) { return 1.0f / std::sqrt(x[0]); });
        if (n == "abs") return perComponent(1, "abs", [](const float* x) { return std::fabs(x[0]); });
        if (n == "sign") return perComponent(1, "sign", [](const float* x) { return float((x[0] > 0) - (x[0] < 0)); });
        if (n == "floor") return perComponent(1, "floor", [](const float* x) { return std::floor(x[0]); });
        if (n == "ceil") return perComponent(1, "ceil", [](const float* x) { return std::ceil(x[0]); });
        if (n == "fract") return perComponent(1, "montageFract", [](const float* x) { return x[0] - std::floor(x[0]); });
        if (n == "trunc") return perComponent(1, "trunc", [](const float* x) { return std::trunc(x[0]); });
        if (n == "round") return perComponent(1, "montageRound", [](const float* x) { return std::floor(x[0] + 0.5f); });
        if (n == "mod") return perComponent(2, "montageModF", [](const float* x) { return x[0] - x[1] * std::floor(x[0] / x[1]); }, {1});
        if (n == "min") return perComponent(2, "min", [](const float* x) { return std::min(x[0], x[1]); }, {1});
        if (n == "max") return perComponent(2, "max", [](const float* x) { return std::max(x[0], x[1]); }, {1});
        if (n == "clamp") return perComponent(3, "montageClamp", [](const float* x) { return std::min(std::max(x[0], x[1]), x[2]); }, {1, 2});
        if (n == "mix") return perComponent(3, "montageMix", [](const float* x) { return x[0] * (1 - x[2]) + x[1] * x[2]; }, {2});
        if (n == "step") {
            count(2);
            // (step(edge, x): the edge may be a float for a vector x)
            if (args[0].type.n != args[1].type.n && args[0].type.n != 1) fail("step joins a " + typeName(args[0].type) + " and a " + typeName(args[1].type), line);
            const int m = args[1].type.n;
            out.type = fl(m);
            out.glsl = glslOf("montageStep");
            out.eval = [ev, lens, m](Context& c) {
                const Value e = ev[0](c), x = ev[1](c);
                Value r;
                for (int j = 0; j < m; ++j) r.f[j] = x.f[j] < e.f[lens[0] == 1 ? 0 : j] ? 0.0f : 1.0f;
                return r;
            };
            return out;
        }
        if (n == "smoothstep") {
            count(3);
            const int m = args[2].type.n;
            for (int k = 0; k < 2; ++k)
                if (args[size_t(k)].type.n != m && args[size_t(k)].type.n != 1) fail("smoothstep's edges must be floats or the same size as its value", line);
            out.type = fl(m);
            out.glsl = glslOf("montageSmoothstep");
            out.eval = [ev, lens, m](Context& c) {
                const Value e0 = ev[0](c), e1 = ev[1](c), x = ev[2](c);
                Value r;
                for (int j = 0; j < m; ++j) {
                    const float a = e0.f[lens[0] == 1 ? 0 : j], b = e1.f[lens[1] == 1 ? 0 : j];
                    const float t = std::min(std::max((x.f[j] - a) / (b - a), 0.0f), 1.0f);
                    r.f[j] = t * t * (3.0f - 2.0f * t);
                }
                return r;
            };
            return out;
        }
        auto sameLength = [&](size_t k) {
            count(k);
            for (size_t j = 1; j < args.size(); ++j)
                if (args[j].type.n != len) fail(n + " joins a " + typeName(args[0].type) + " and a " + typeName(args[j].type), line);
        };
        auto dotOf = [](const Value& a, const Value& b, int m) {
            float s = 0;
            for (int j = 0; j < m; ++j) s += a.f[j] * b.f[j];
            return s;
        };
        if (n == "length" || n == "distance" || n == "dot") {
            sameLength(n == "length" ? 1 : 2);
            out.type = kFloat;
            out.glsl = glslOf(n == "length" ? "montageLength" : n == "distance" ? "montageDistance" : "montageDot");
            const int which = n == "length" ? 0 : n == "distance" ? 1 : 2;
            out.eval = [ev, len, which, dotOf](Context& c) {
                Value a = ev[0](c), r;
                if (which == 0) r.f[0] = std::sqrt(dotOf(a, a, len));
                else {
                    const Value b = ev[1](c);
                    if (which == 2) r.f[0] = dotOf(a, b, len);
                    else {
                        for (int j = 0; j < len; ++j) a.f[j] -= b.f[j];
                        r.f[0] = std::sqrt(dotOf(a, a, len));
                    }
                }
                return r;
            };
            return out;
        }
        if (n == "normalize") {
            sameLength(1);
            out.type = fl(len);
            out.glsl = glslOf("montageNormalize");
            out.eval = [ev, len, dotOf](Context& c) {
                Value a = ev[0](c);
                const float l = std::sqrt(dotOf(a, a, len));
                for (int j = 0; j < len; ++j) a.f[j] = a.f[j] / l;
                return a;
            };
            return out;
        }
        if (n == "reflect") {
            sameLength(2);
            out.type = fl(len);
            out.glsl = glslOf("montageReflect");
            out.eval = [ev, len, dotOf](Context& c) {
                Value i = ev[0](c);
                const Value nn = ev[1](c);
                const float d = 2.0f * dotOf(nn, i, len);
                for (int j = 0; j < len; ++j) i.f[j] = i.f[j] - d * nn.f[j];
                return i;
            };
            return out;
        }
        if (n == "cross") {
            sameLength(2);
            if (len != 3) fail("cross takes two vec3s", line);
            out.type = fl(3);
            out.glsl = glslOf("montageCross");
            out.eval = [ev](Context& c) {
                const Value a = ev[0](c), b = ev[1](c);
                Value r;
                r.f[0] = a.f[1] * b.f[2] - b.f[1] * a.f[2];
                r.f[1] = a.f[2] * b.f[0] - b.f[2] * a.f[0];
                r.f[2] = a.f[0] * b.f[1] - b.f[0] * a.f[1];
                return r;
            };
            return out;
        }
        fail("\"" + n + "\" is not taken here", line);
    }

    // -- the GLSL program around the checked one
    std::string glsl() const {
        std::string s = "layout(location = 0) out vec4 fragColor;\n"
                        "layout(std140, binding = 0) uniform Params { vec4 montageValues[16]; };\n";
        for (size_t k = 0; k < inputs_.size(); ++k)
            s += "layout(binding = " + std::to_string(k + 1) + ") uniform sampler2D montageIn" + std::to_string(k) + ";\n";
        const std::string facts = "montageValues[" + std::to_string(params_.size()) + "]";
        s += "vec2 montageUv, montagePixel, montageResolution;\n"
             "float montageTime, montageFrame;\n"
             "vec4 montageColor;\n"
             "int montageBudget;\n"
             "bool montageTurn(inout int turns) {\n"
             "    if (turns >= " + std::to_string(kLoopTurns) + " || montageBudget <= 0) return false;\n"
             "    turns++;\n"
             "    montageBudget--;\n"
             "    return true;\n"
             "}\n"
             "int montageInt(float x) { return isnan(x) || isinf(x) ? 0 : int(clamp(x, -2147483648.0, 2147483520.0)); }\n"
             "ivec2 montageInt(vec2 x) { return ivec2(montageInt(x.x), montageInt(x.y)); }\n"
             "ivec3 montageInt(vec3 x) { return ivec3(montageInt(x.x), montageInt(x.y), montageInt(x.z)); }\n"
             "ivec4 montageInt(vec4 x) { return ivec4(montageInt(x.x), montageInt(x.y), montageInt(x.z), montageInt(x.w)); }\n"
             "int montageDiv(int a, int b) { return b == 0 ? 0 : b == -1 ? -a : a / b; }\n"
             "int montageMod(int a, int b) { return a - b * montageDiv(a, b); }\n"
             "int montageAbs(int a) { return a < 0 ? -a : a; }\n"
             "vec3 montageCross(vec3 a, vec3 b) { return vec3(a.y * b.z - b.y * a.z, a.z * b.x - b.z * a.x, a.x * b.y - b.x * a.y); }\n";
        static const char* const kXyzw[] = {"x", "y", "z", "w"};
        for (int n = 2; n <= 4; ++n) {
            const std::string t = "ivec" + std::to_string(n);
            std::string d, a;
            for (int k = 0; k < n; ++k) {
                const std::string c = kXyzw[k];
                d += std::string(k ? ", " : "") + "montageDiv(a." + c + ", b." + c + ")";
                a += std::string(k ? ", " : "") + "montageAbs(a." + c + ")";
            }
            s += t + " montageDiv(" + t + " a, " + t + " b) { return " + t + "(" + d + "); }\n";
            s += t + " montageMod(" + t + " a, " + t + " b) { return a - b * montageDiv(a, b); }\n";
            s += t + " montageAbs(" + t + " a) { return " + t + "(" + a + "); }\n";
        }
        // The float forms written out as the CPU works them.
        for (int n = 1; n <= 4; ++n) {
            const std::string t = n == 1 ? "float" : "vec" + std::to_string(n);
            const std::string one = t + "(1.0)", zero = t + "(0.0)";
            s += t + " montageFract(" + t + " x) { return x - floor(x); }\n";
            s += t + " montageRound(" + t + " x) { return floor(x + 0.5); }\n";
            s += t + " montageInverseSqrt(" + t + " x) { return 1.0 / sqrt(x); }\n";
            s += t + " montageModF(" + t + " x, " + t + " y) { return x - y * floor(x / y); }\n";
            if (n == 1) {
                s += "float montagePow(float x, float y) { if (x >= 0.0) return pow(x, y); if (y != floor(y)) return 0.0; "
                     "float m = pow(-x, y); return mod(y, 2.0) == 0.0 ? m : -m; }\n";
            } else {
                std::string each;
                for (int k = 0; k < n; ++k) each += std::string(k ? ", " : "") + "montagePow(x." + kXyzw[k] + ", y." + kXyzw[k] + ")";
                s += t + " montagePow(" + t + " x, " + t + " y) { return " + t + "(" + each + "); }\n";
            }
            s += t + " montageClamp(" + t + " x, " + t + " a, " + t + " b) { return min(max(x, a), b); }\n";
            s += t + " montageMix(" + t + " x, " + t + " y, " + t + " a) { return x * (1.0 - a) + y * a; }\n";
            // (step: 0 where x < e, as the CPU has it)
            s += t + " montageStep(" + t + " e, " + t + " x) { return " +
                 (n == 1 ? std::string("x < e ? 0.0 : 1.0") : one + " - " + t + "(lessThan(x, e))") + "; }\n";
            s += t + " montageSmoothstep(" + t + " a, " + t + " b, " + t + " x) { " + t + " t = min(max((x - a) / (b - a), " + zero + "), " + one +
                 "); return t * t * (3.0 - 2.0 * t); }\n";
            std::string dot;
            for (int k = 0; k < n; ++k) dot += std::string(k ? " + " : "") + (n == 1 ? "a * b" : std::string("a.") + kXyzw[k] + " * b." + kXyzw[k]);
            s += "float montageDot(" + t + " a, " + t + " b) { return " + dot + "; }\n";
            s += "float montageLength(" + t + " a) { return sqrt(montageDot(a, a)); }\n";
            s += "float montageDistance(" + t + " a, " + t + " b) { return montageLength(a - b); }\n";
            s += t + " montageNormalize(" + t + " a) { return a / montageLength(a); }\n";
            s += t + " montageReflect(" + t + " i, " + t + " n) { return i - 2.0 * montageDot(n, i) * n; }\n";
            if (n > 1) {
                // (a float for a vector's divisor, bounds, amount or edges)
                s += t + " montageModF(" + t + " x, float y) { return montageModF(x, " + t + "(y)); }\n";
                s += t + " montageClamp(" + t + " x, float a, float b) { return montageClamp(x, " + t + "(a), " + t + "(b)); }\n";
                s += t + " montageMix(" + t + " x, " + t + " y, float a) { return montageMix(x, y, " + t + "(a)); }\n";
                s += t + " montageStep(float e, " + t + " x) { return montageStep(" + t + "(e), x); }\n";
                s += t + " montageSmoothstep(float a, float b, " + t + " x) { return montageSmoothstep(" + t + "(a), " + t + "(b), x); }\n";
            }
        }
    s += "vec4 montageFetch(sampler2D s, ivec2 p) {\n"
             "    ivec2 size = textureSize(s, 0);\n"
             "    return texelFetch(s, clamp(p, ivec2(0), size - 1), 0);\n"
             "}\n"
             "vec4 montageTexture(sampler2D s, vec2 uv) {\n"
             "    ivec2 size = textureSize(s, 0);\n"
             "    vec2 f = uv * vec2(size) - 0.5;\n"
             "    f.x = f.x >= 0.0 ? min(f.x, float(size.x - 1)) : 0.0;\n"
             "    f.y = f.y >= 0.0 ? min(f.y, float(size.y - 1)) : 0.0;\n"
             "    vec2 b = floor(f);\n"
             "    vec2 a = f - b;\n"
             "    ivec2 i0 = ivec2(b), hi = size - 1;\n"
             "    vec4 c00 = texelFetch(s, clamp(i0, ivec2(0), hi), 0);\n"
             "    vec4 c10 = texelFetch(s, clamp(i0 + ivec2(1, 0), ivec2(0), hi), 0);\n"
             "    vec4 c01 = texelFetch(s, clamp(i0 + ivec2(0, 1), ivec2(0), hi), 0);\n"
             "    vec4 c11 = texelFetch(s, clamp(i0 + ivec2(1, 1), ivec2(0), hi), 0);\n"
             "    vec4 top = c00 * (1.0 - a.x) + c10 * a.x, bottom = c01 * (1.0 - a.x) + c11 * a.x;\n"
             "    return top * (1.0 - a.y) + bottom * a.y;\n"
             "}\n";
        s += globalsGlsl_;
        s += functionsGlsl_;
        s += "void main() {\n"
             "    montagePixel = floor(gl_FragCoord.xy) + 0.5;\n"
             "    montageResolution = " + facts + ".xy;\n"
             "    montageUv = montagePixel / montageResolution;\n"
             "    montageTime = " + facts + ".z;\n"
             "    montageFrame = " + facts + ".w;\n"
             "    montageColor = vec4(0.0);\n"
             "    montageBudget = " + std::to_string(kPixelTurns) + ";\n" +
             initGlsl_ +
             "    montageMain();\n"
             "    vec4 c = montageColor;\n"
             "    for (int k = 0; k < 4; ++k) c[k] = isnan(c[k]) || isinf(c[k]) ? 0.0 : c[k];\n"
             "    fragColor = c;\n"
             "}\n";
        return s;
    }
};

}  // namespace

std::shared_ptr<const Compiled> compile(const std::string& source) {
    static std::mutex m;
    static std::map<std::string, std::shared_ptr<const Compiled>> kept;
    {
        std::lock_guard lock(m);
        if (auto it = kept.find(source); it != kept.end()) return it->second;
    }
    // (read and checked with the lock let go: a long program read for one node does not hold up every other node's
    // render, each asking for its own program here)
    auto made = std::make_shared<const Compiled>(Checker(source).run());
    std::lock_guard lock(m);
    if (auto it = kept.find(source); it != kept.end()) return it->second;  // (read meanwhile by another)
    if (kept.size() > 64) kept.clear();
    return kept[source] = made;
}

std::vector<std::string> paramSettings(const Param& p) {
    const std::string stem = "u." + p.name;
    if (p.type.n == 1) return {stem};
    static const char* const kVector[] = {".x", ".y", ".z", ".w"}, *const kColour[] = {".r", ".g", ".b", ".a"};
    const bool colour = p.type.base == Base::Float && p.type.n >= 3;
    std::vector<std::string> out;
    for (int k = 0; k < p.type.n; ++k) out.push_back(stem + (colour ? kColour[k] : kVector[k]));
    return out;
}

std::vector<float> valueBlock(const Compiled& c, const std::vector<std::vector<double>>& paramValues, int width, int height, double seconds,
                              double frame) {
    std::vector<float> v(64, 0.0f);
    for (size_t k = 0; k < c.params.size() && k < 15; ++k)
        for (int j = 0; j < 4; ++j) {
            const double x = k < paramValues.size() && size_t(j) < paramValues[k].size() ? paramValues[k][size_t(j)] : c.params[k].def[j];
            v[k * 4 + size_t(j)] = float(x);
        }
    const size_t f = std::min<size_t>(c.params.size(), 15) * 4;
    v[f] = float(width), v[f + 1] = float(height), v[f + 2] = float(seconds), v[f + 3] = float(frame);
    return v;
}

bool run(const Compiled& c, const std::vector<Picture>& inputs, const std::vector<float>& values, int width, int height, int y0, int y1,
         float* out, const std::atomic<bool>* cancel, std::atomic<int64_t>* turns) {
    if (!c.ok || !c.program || !c.program->main || width <= 0 || height <= 0 || values.size() < 64) return false;
    const Program& p = *c.program;
    std::vector<Value> globals(size_t(p.globals));
    std::vector<Value> frame(size_t(std::max(1, p.frameSlots)));
    Context ctx;
    ctx.globals = globals.data();
    ctx.frame = frame.data();
    ctx.inputs = &inputs;
    ctx.cancel = cancel;
    // The parameters as the GPU reads them from the block (an int through montageInt, a bool above a half).
    for (size_t k = 0; k < p.paramSlots.size(); ++k) {
        Value v;
        const Type& t = p.paramTypes[k];
        for (int j = 0; j < t.n; ++j) {
            const float x = values[k * 4 + size_t(j)];
            if (t.base == Base::Float) v.f[j] = x;
            else if (t.base == Base::Int) v.i[j] = toInt(x);
            else v.i[j] = x > 0.5f;
        }
        globals[size_t(p.paramSlots[k])] = v;
    }
    const size_t f = p.paramSlots.size() * 4;
    Value res, tm, fr;
    res.f[0] = values[f], res.f[1] = values[f + 1];
    tm.f[0] = values[f + 2];
    fr.f[0] = values[f + 3];
    globals[size_t(p.resolution)] = res;
    globals[size_t(p.time)] = tm;
    globals[size_t(p.frame)] = fr;
    for (int y = std::max(0, y0); y < std::min(height, y1); ++y)
        for (int x = 0; x < width; ++x) {
            Value px, uv;
            px.f[0] = float(x) + 0.5f, px.f[1] = float(y) + 0.5f;
            uv.f[0] = px.f[0] / res.f[0], uv.f[1] = px.f[1] / res.f[1];
            globals[size_t(p.pixel)] = px;
            globals[size_t(p.uv)] = uv;
            globals[size_t(p.fragColor)] = Value();
            ctx.budget = kPixelTurns;
            for (const Exec& init : p.init) init(ctx);
            p.main(ctx);
            if (cancel && cancel->load(std::memory_order_relaxed)) return false;
            if (turns && turns->fetch_add(kPixelTurns - ctx.budget, std::memory_order_relaxed) + (kPixelTurns - ctx.budget) >
                             frameTurnLimit(width, height))
                return false;
            const Value& col = globals[size_t(p.fragColor)];
            float* q = out + (size_t(y) * size_t(width) + size_t(x)) * 4;
            for (int k = 0; k < 4; ++k) q[k] = sane(col.f[k]);
        }
    return true;
}

}  // namespace montage::shader
