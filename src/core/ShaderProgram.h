// Montage — the shader-code node's language (core/CompositeGraph.h's "shader" node): a small fragment program in a
// subset of GLSL, read and checked here, then run on the CPU by the closures this file builds from it, and on the GPU
// as GLSL written from the same checked program (render/Compositor's graph), so both do the same arithmetic.
//
// What a program may hold:
//   uniform sampler2D name;          the node's inputs, in the order declared (at most kMaxShaderInputs); an input
//                                    with nothing linked reads transparent black
//   uniform float amount = 0.5;      parameters (float, int, bool, vec2, vec3, vec4), at most kMaxShaderParams, each
//                                    with a default (a constant) and, in a comment after it on its line, an optional
//                                    "range LOW HIGH" for the Inspector; a vec3 shows as a colour
//   const float k = 2.0;             constants (evaluated in order before main)
//   float f(float x) { ... }         functions (declared before they are called: no recursion), parameters "in" only
//   void main() { ... }              the program: it sets fragColor (vec4, premultiplied as Montage's pictures are)
// Types: float, int, bool, vec2, vec3, vec4, ivec2, ivec3, ivec4; an int is taken as a float where a float is wanted.
// Statements: declarations, assignments (=, +=, -=, *=, /=, ++, --, to a variable, a swizzle or a component), if/else,
// for, while, return, break, continue. A loop stops after 1024 turns, and a pixel's loops after 65536 in all.
// Expressions: arithmetic, comparisons, && || !, ?:, constructors, swizzles (.xyzw, .rgba), components ([i]) and the
// built-in functions radians, degrees, sin, cos, tan, asin, acos, atan, pow, exp, log, exp2, log2, sqrt, inversesqrt,
// abs, sign, floor, ceil, fract, trunc, round, mod, min, max, clamp, mix, step, smoothstep, length, distance, dot,
// cross, normalize, reflect, texture(input, uv) (bilinear between pixel centres, edges held), texelFetch(input, ivec2,
// 0) and textureSize(input, 0).
// Built-in values (read only): uv (vec2: the pixel's centre over the picture's size, 0,0 at the top left), pixel (vec2:
// its centre in pixels), resolution (vec2), time (seconds into the clip) and frame (its frame).
// Integer division by zero gives 0 (a remainder by zero, the number divided); a float made an int that is not a number
// gives 0; colours that are not numbers come out as 0.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace montage::shader {

constexpr int kMaxShaderInputs = 8;
constexpr int kMaxShaderParams = 15;  // (with the frame's facts, the 16 vec4s the GPU's block holds)
constexpr int kLoopTurns = 1024;      // one loop's
constexpr int kPixelTurns = 65536;    // every loop's, for one pixel
constexpr int kFrameTurnsPerPixel = kLoopTurns;  // every loop's for a whole picture on the CPU, on average a pixel

enum class Base { Void, Bool, Int, Float, Sampler };
struct Type {
    Base base = Base::Void;
    int n = 1;  // components (1 to 4)
    bool operator==(const Type&) const = default;
};
std::string typeName(const Type& t);

// A parameter, as the program declares it.
struct Param {
    std::string name;
    Type type;
    double def[4] = {0, 0, 0, 0};
    bool ranged = false;  // a "range LOW HIGH" comment was given
    double min = 0, max = 1;
};

struct Program;  // (the checked program, as closures)

struct Compiled {
    bool ok = false;
    std::string error;  // why it does not compile: "Line 3: ..."
    int line = 0;       // the line it names (1 is the first), 0 when none
    std::vector<std::string> inputs;
    std::vector<Param> params;
    std::shared_ptr<const Program> program;
    // The program as GLSL 4.40 for the GPU: declares `montageIn0`.. (one sampler2D per input, bindings 1 up), reads its
    // values from `montageValues[]` in a std140 block at binding 0, and writes `fragColor` (location 0).
    std::string glsl;
};
// The program read and checked (kept by its text: the same text gives the same object).
std::shared_ptr<const Compiled> compile(const std::string& source);

// The settings a node keeps a parameter's components in, in order: "u.<name>" for a float, int or bool; a vec2's or
// an ivec's ".x", ".y" (".z", ".w") after that; a vec3's (a colour's) ".r", ".g", ".b", and a vec4's with ".a".
std::vector<std::string> paramSettings(const Param& p);

// What a program is run with: each input's picture (premultiplied RGBA floats, row by row, the top row first; null
// for none), and its values: a vec4 a parameter in order (as valueSlot gives them), then one of the picture's width,
// height, the time in seconds and the frame (the same block the GPU reads).
struct Picture {
    const float* px = nullptr;
    int width = 0, height = 0;
};
// The values block for parameters `values` (each param's components in order) and the frame's facts.
std::vector<float> valueBlock(const Compiled& c, const std::vector<std::vector<double>>& paramValues, int width, int height, double seconds,
                              double frame);
// Runs the program on rows [y0, y1) of a width x height picture into `out` (RGBA, the whole picture's rows). False when
// it is not a compiled program, or when `cancel` is set (looked at after each pixel and every 1024 turns of its loops:
// a program whose loops take seconds a row stops within a pixel's work), the rows then only partly written. `turns`,
// shared by all the picture's runs and starting at 0, counts their loops' turns: past frameTurnLimit (a picture whose
// every pixel ran one whole loop, not the 64 a pixel may), each run stops after its pixel and returns false, so a
// program that would take minutes a frame on the CPU is given up within seconds (the caller passes its input on).
bool run(const Compiled& c, const std::vector<Picture>& inputs, const std::vector<float>& values, int width, int height, int y0, int y1,
         float* out, const std::atomic<bool>* cancel = nullptr, std::atomic<int64_t>* turns = nullptr);
inline int64_t frameTurnLimit(int width, int height) { return int64_t(width) * int64_t(height) * kFrameTurnsPerPixel; }

}  // namespace montage::shader
