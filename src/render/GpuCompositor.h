#pragma once

// The GPU compositor (Phase 6): a frame's layers drawn on the GPU through Qt's RHI (Metal on macOS, Direct3D 11 on
// Windows, OpenGL elsewhere, or Vulkan where OpenGL can't start), with the same arithmetic as the CPU renderer
// (render/Compositor, render/Processing), so a frame comes out the same within float rounding either way.
// render/Compositor builds a Frame (what to draw) and falls back to the CPU for whatever the GPU cannot draw; this runs
// it.
//
// Built where Qt is 6.6 or later (MONTAGE_WITH_GPU); elsewhere available() says why not. MONTAGE_GPU in the
// environment picks the backend (auto, off, opengl, vulkan, metal, d3d11, d3d12; software for WARP or lavapipe),
// MONTAGE_GPU_LOG=1 prints why frames fall back and how each layer was drawn. Where it draws with OpenGL its context
// shares its textures with the OpenFX plug-ins' (render/OfxGl.h), so that a plug-in rendering with OpenGL draws from
// and into the compositor's own textures (TextureStep); MONTAGE_GPU_SHARE=off keeps the two apart.
//
// Texture memory: every texture the compositor makes is counted (Stats::textureBytes) against a budget, half the
// card's memory where the device says how much it has (Vulkan's device-local heaps; OpenGL's memory-info extensions),
// or MONTAGE_GPU_MEMORY megabytes. A frame that would hold more than the budget is not drawn on the GPU (and not tried
// again while nothing about it changes); where no budget is known, nothing is refused. Between frames it keeps the
// textures the last frame used, and of the others up to 768 MB (or the budget, if less) for a few frames; when no frame
// has been drawn for 10 s, it lets them go.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "media/Image.h"

class QImage;

namespace montage {

struct Lut3D;
struct ShapeRaster;

namespace gpu {

// Sets the GPU up (the GUI thread, once: OpenGL needs a surface made there). False, with why, when there is none.
bool initialize(std::string* why = nullptr);
// Whether initialize() answers at once: the device is set up already, was found not to start, or is switched off.
bool settled();
// What the first start needs of the GUI thread (OpenGL's surface, and which version there is), made there ahead, so that
// the initialize() after it may be called on another thread and the window goes on meanwhile. Nothing where none is needed.
void readyForThread();
// Whether initialize() would first build the compositor's shaders for seconds: Direct3D's compiler does, once for each
// version of them (what it made is kept: render/ShaderStore.h). prepareShaders builds and keeps them on a device of its own,
// let go after, on any thread; true once they are kept. It gives up between two shaders when `stop` is set.
bool startsSlowly();
bool prepareShaders(const std::atomic<bool>& stop, std::string* why = nullptr);
bool available(std::string* why = nullptr);
std::string deviceName();  // e.g. "OpenGL 4.5, llvmpipe (LLVM 20.1.2, 256 bits)"
int maxTextureSize();      // the widest picture it takes (0 without a GPU)
bool takesPlanes();        // it converts decoded Y′CbCr planes itself (Frame16::planes)
bool takesShaders(const std::string& key = {});  // it compiles shader steps (ShaderStep) while running (that one, too)
bool sharesOpenGl();       // it runs texture steps (TextureStep): its OpenGL textures are the OpenFX plug-ins' context's too
bool takesSplats(std::string* why = nullptr);  // it sorts and blends Gaussian splats (Layer::splats): it has compute
size_t textureBudget();    // the most texture memory a frame may hold, bytes (0: no budget known, nothing is refused)
void shutdown();           // (before the application goes; initialize() again is allowed)

// Several devices drawing at once (render/FrameSpread.h: an export's frames made on each in turn). The first is
// initialize()'s, which opens as many more as the playback/gpuDevices setting asks; openDevices opens or closes them to
// `count` in all: on Vulkan each on a GPU of its own while there is one no device is on yet, then further devices on
// each in turn; elsewhere further devices on the same GPU (one context more, on OpenGL opened from the GUI thread). The
// further ones share nothing with decoders or plug-ins: hardware frames are copied to them and plug-ins that draw with
// OpenGL draw their frames on the CPU there. Returns how many are open (0 without a GPU compositor).
int openDevices(int count, std::string* why = nullptr);
int deviceCount();
std::string deviceName(int device);
// What this thread asks of the GPU (frames, and what it can take) goes to `device` while this lives (0 the first; one
// not open: the first).
class DeviceScope {
public:
    explicit DeviceScope(int device);
    ~DeviceScope();
    DeviceScope(const DeviceScope&) = delete;
    DeviceScope& operator=(const DeviceScope&) = delete;

private:
    int previous_;
};
int currentDevice();

// A colour step written in GLSL at run time (render/Ocio's OpenColorIO transforms, from OCIO's own GPU shaders):
// GLSL 4.40 declaring its textures from binding 2 up, in `textures`' order, and `vec4 function(vec4)` on straight
// colour. Compiled once a key.
struct ShaderStep {
    std::string key;
    std::string source, function;
    struct Texture {
        int width = 0, height = 1, depth = 0;  // (depth: a 3D texture's)
        int channels = 3;                      // 1 (red) or 3, `values` holding that many a texel
        bool linear = true;                    // sampled between texels
        std::vector<float> values;
    };
    std::vector<Texture> textures;
    // Values set while it runs (OCIO's dynamic properties): floats each `uniforms[i]` names, the source reading them as
    // montageValues[i / 4][i % 4] (the Params block), given by the ColorOp drawing it (ColorOp::values).
    std::vector<std::string> uniforms;
    // Or (`whole`) a fragment program of its own after the #version line (a compositing graph's shader node:
    // core/ShaderProgram's GLSL), writing fragColor at location 0, reading the Params block at binding 0 and `inputs`
    // pictures as sampler2Ds at bindings 1 up (`function` and `textures` unused). Drawn by Layer::program.
    bool whole = false;
    int inputs = 0;
};

// A step drawn by something else that shares the compositor's textures (an OpenFX plug-in rendering with OpenGL:
// render/Ofx.h's applyEffectTexture and applyTransitionTexture). `run` is given the OpenGL names of the textures it
// reads (`count` of them: a layer's picture, or a transition's two sides) and of the one it draws into, all `width` x
// `height`, RGBA 32-bit float, premultiplied, the picture's top row first; what the compositor drew into the ones it
// reads is finished by then. It is called on the thread that asked for the frame (execute()'s caller), which holds what
// `run` captured, while the compositor's own thread waits. False (with why): the frame is not drawn on the GPU.
struct TextureStep {
    std::string name;  // (what MONTAGE_GPU_LOG calls it)
    std::function<bool(const unsigned* from, int count, unsigned to, int width, int height, std::string* why)> run;
};

// One colour step on a layer at its source size (render/Processing's colour effects, as they run there).
struct ColorOp {
    // (Mark keeps the picture as it is, for a Mix later to mix what the steps between made with it, through its mask:
    // a grade node's mask and mix. A grade graph's other nodes keep pictures and keys in numbered slots: Store keeps
    // the picture in `slot`, Load takes it up again, and Pass draws gpucolor.frag's `passMode` from the slots `in`
    // (its source, table and mask; -1 for none) into the slot `out`, leaving the picture as it is.)
    // (ChromaKey, LumaKey and ScreenKey change the alpha too: render/Processing's keyers, gpucolor.frag's 18 to 20;
    // a ScreenKey whose params[10] or [11] are set has its matte shrunk or grown and blurred by passes of its own, and
    // one with a clean plate, made on the CPU, reads it from `plate`.)
    // (Shader runs `shader` on the picture, without a mask; Texture runs `textureStep` from the picture into the next.
    // Cut keeps the picture only within its mask, the picture times the mask: a compositing graph's mask node.)
    // (Filter runs gpufilter.frag's `passes` in turn, each on the picture the one before made, with the picture the
    // filter began with beside it: the blurs, Sharpen, Glow and the other effects that read beyond their own pixel. A
    // filter with a mask is marked before and mixed after, as a grade node is.)
    enum Kind { Lut, ColorCorrect, Curves, HueCurves, Cdl, Invert, BlackWhite, HueSat, Levels, Mark, Mix, Store, Load, Pass, ChromaKey, LumaKey, ScreenKey, Shader, Filter, Texture, Cut } kind = Lut;
    struct FilterPass {
        int mode = 0;           // gpufilter.frag's
        float params[60] = {};  // its p[1..15]
        std::vector<float> table;  // RGBA rows of tableWidth (its `table`, as the mode says), or none
        std::shared_ptr<const std::vector<float>> sharedTable;  // (or kept elsewhere, not copied: read in `table`'s place)
        int tableWidth = 0;
        int width = 0, height = 0;  // what it makes (0: the layer's size)
        int save = -1;              // the filter's slot it keeps what it makes in, for a later pass
        int extra = -1, tableSlot = -1;  // slots read as gpufilter.frag's `extra`, and as its `table` instead of `table` above
        // What it makes read back as flags (each texel's red, 0 or not), and a pass left out where flag `when` is 0
        // (Aperture Glare's tiles with no light). (A sharedTable stays on the GPU while it lives, for later frames.)
        bool flags = false;
        int when = -1;
    };
    std::vector<FilterPass> passes;  // Filter
    std::shared_ptr<const ShaderStep> shader;  // Shader
    std::vector<float> values;                 // Shader: its uniforms' values
    std::shared_ptr<const TextureStep> textureStep;  // Texture
    int slot = 0;                // Store, Load
    int passMode = 0;            // Pass
    int in[3] = {-1, -1, -1};    // Pass
    int out = -1;                // Pass
    std::shared_ptr<const Lut3D> lut;  // Lut
    bool clampFirst = false;           // Lut: the colour clamped to 0..1 first (a LUT baked into another space)
    float strength = 1;                // Lut
    float params[32] = {};             // ColorCorrect: see gpucolor.frag; Curves and HueCurves: [0] mix
    std::vector<float> table;          // RGBA rows of tableWidth (curves one a channel; Color Correct's tone in red)
    int tableWidth = 0;
    // Through the effect's mask: its drawn shape (the layer's size; empty for none) and gpucolor.frag's p[13..15]
    // (shape, qualifier, inverted, opacity; hue centre, half width, softness; saturation and luma ranges).
    bool masked = false;
    std::vector<float> mask;
    float maskParams[12] = {};
    std::vector<float> plate;  // ScreenKey: its clean plate (RGBA, the layer's size), or none
    // A step finished from the picture as it is when the step runs (a mask's edge settled on the picture's own, a
    // Keyer's plate made from the picture itself): the picture is read back (premultiplied float, the layer's size;
    // a Mix's is the picture marked) and given to `prepare` with a copy of this step to complete (its mask, its
    // plate), on the thread that asked for the frame. False: the frame is not drawn on the GPU.
    std::function<bool(const Image& picture, ColorOp& op)> prepare;
};

// A splat clip's capture, worked out for blending on the CPU (render/SplatRender's splatsForBlending, whose arithmetic
// it is): an entry for each 16-pixel tile a splat reaches, sorted by depth on the GPU by a stable radix sort in compute
// passes (equal depths in the cloud's order) and then by tile, each tile's pixels blended front to back through its
// entries in a compute pass as the CPU blends them; or with `points`, each pixel the nearest centre's colour. Its
// buffers are counted against the texture budget: a capture they would take past it is drawn in batches of splats,
// nearest first, the blend carried from batch to batch.
struct SplatLayer {
    int width = 0, height = 0;
    std::vector<float> records;  // 12 floats a splat, as splatsForBlending makes them
    std::vector<float> depths;   // a float a splat
    std::vector<int32_t> tiles;  // (Gaussians) 4 a splat: the 16-pixel tiles it reaches, as splatsForBlending gives them
    bool points = false;
    bool linearColor = false;    // (its blend brought to display values under its coverage)
    float opacity = 1;
};

// Where a layer goes on the canvas (render/Compositor's Geometry, worked out on the CPU).
struct Placement {
    bool full = false;  // the picture is the canvas's size already, drawn as it is (faded by `opacity` below 1)
    float scale = 1, opacity = 1;
    bool axis = true;
    float cx = 0, cy = 0, cosr = 1, sinr = 0;  // centre (sequence pixels), rotation
    float sx = 1, sy = 1, au = 0, av = 0;      // scale; the media point at the centre
    float u0 = 0, u1 = 0, v0 = 0, v1 = 0;      // crop (media pixels)
    float kx = 1, ky = 1, px = 1, py = 1;      // image pixels per media pixel; output pixels per media pixel
};

struct Item;

struct Layer {
    bool canvas = false;                 // an adjustment layer's: the canvas as drawn so far, at the canvas's size ...
    Frame16Ptr frame;                    // or a decoded frame, RGBA or Y′CbCr planes (premultiplied on the GPU) ...
    std::shared_ptr<const Lut3D> input;  // ... and its input transform, if any
    // ... and its source stage before it (Film Negative, Faded Colour Restore) on the frame's straight code values: the
    // 64 uniforms of gpucolor.frag's 27 (render/FilmScan's sourceStageUniforms); or none
    std::shared_ptr<const std::vector<float>> sourceUniforms;
    Image image;                         // or a picture made on the CPU (premultiplied, working space)
    std::shared_ptr<const ShapeRaster> shapes;  // or a Shape layer's paints, drawn here (gpufilter.frag's 56) at their size
    std::shared_ptr<const SplatLayer> splats;   // or a splat clip's capture, sorted and blended here at its size
    // ... or a picture drawn here first from items of its own, blended in turn onto a transparent canvas the frame's
    // size as the frame's items are (a compositing graph's node: render/Compositor's gpuGraphLayer)
    std::shared_ptr<const std::vector<Item>> items;
    // ... or a picture the frame's size made by a whole program (`program`, ShaderStep::whole: a compositing graph's
    // shader node) from `programInputs` (each drawn first as `items` are, a transparent picture for none) with
    // `programValues` as its Params block
    std::shared_ptr<const ShaderStep> program;
    std::vector<std::shared_ptr<const std::vector<Item>>> programInputs;
    std::vector<float> programValues;
    std::vector<ColorOp> ops;
    Placement place;
    // Its transform's motion blur: the picture placed at each of these (times through the shutter) and the mean
    // kept, as the CPU's finishClipLayer keeps it (empty: placed once, at `place`).
    std::vector<Placement> through;
};

struct Item {
    Layer a;
    std::optional<Layer> b;  // a transition's second clip
    float dissolve = -1;     // its position 0..1 (negative: one layer)
    // A transition other than a cross dissolve: gpumix.frag's kind and its settings (render/Processing's
    // gpuTransitionParams), both clips placed on the canvas first. (-1: a cross dissolve, mixed as they are placed.)
    int transition = -1;
    float transitionParams[44] = {};
    // (Smooth Cut, 18: its flow, a grid of moves in RGBA rows of transitionTableWidth, read as gpumix.frag's table)
    std::vector<float> transitionTable;
    int transitionTableWidth = 0;
    // Or a transition drawn by a texture step (an OpenFX transition): both clips placed on the canvas first, then given
    // to it as its two textures.
    std::shared_ptr<const TextureStep> transitionStep;
    // A track matte: the clip seen through another track's picture (placed at the canvas's size), by its alpha or
    // luma, or the reverse (render/Compositor's applyTrackMatte).
    std::optional<Layer> matte;
    bool matteLuma = false, matteReverse = false;
    bool matteClamped = false;  // (its alpha taken within 0..1: a compositing graph's mask node, render/CompositeRender)
    // Displace by Layer (render/PaintFx's displaceByMap, before the track matte): the clip, placed on the canvas, moved
    // by the channels of a map, another track's picture (displaceMap, placed at the canvas's size) or its own
    // (displaceSelf), through displaceBlur's filters first; gpumix.frag's 31 with displaceParams. Through the effect's
    // mask (displaceParams[24] 1), moved within it as it was outside: the mask on the canvas, four of its values to an
    // RGBA texel, in rows displaceMaskWidth texels wide.
    bool displace = false, displaceSelf = false;
    std::optional<Layer> displaceMap;
    std::vector<ColorOp> displaceBlur;
    float displaceParams[25] = {};
    std::vector<float> displaceMask;
    int displaceMaskWidth = 0;
    int blendMode = 0;       // render/Processing's blendModeIndex
};

struct Frame {
    int width = 0, height = 0;
    std::vector<Item> items;  // bottom first
    bool flatten = true;      // over black
    bool part = false;        // the canvas so far, read back part way through a frame (not counted as a frame)
    std::shared_ptr<const Lut3D> display;  // the display transform, if any
};

// Draws the frame into `out` (premultiplied float) or `out8` (8-bit RGBA, as toRgba8 gives). False when the GPU
// could not (`why`, where it knows: the texture budget), so the caller renders on the CPU.
bool execute(const Frame& frame, Image* out, QImage* out8 = nullptr, std::string* why = nullptr);

// A network's layers on the GPU (render/VideoDepthGpu: the video depth network), on the device in scope: steps on flat
// buffers of floats (render/shaders/gpunet.comp says each), run in order and waited for. Buffers 0 to constants - 1 are
// the program's constants (its weights: uploaded once and kept on the device while the program's vectors live), the
// rest its working buffers, made for the run; `inputs` go into working buffers before the first step, `outputs` are read
// back after the last. False, with why, where the device has no compute or a buffer could not be made.
struct NetStep {
    int op = 0;
    int a = -1, b = -1, c = -1, out = -1;  // the buffers it reads (-1: none) and the one it writes
    size_t threads = 0;
    float p[64] = {};                      // (its settings; whole numbers as ints' bits: NetStep::whole)
    static float whole(int v);
};
struct NetProgram {
    std::vector<std::shared_ptr<const std::vector<float>>> constants;
    std::vector<size_t> buffers;  // the working buffers' sizes, in floats
    std::vector<NetStep> steps;
};
// `noRoom` tells that last apart: a buffer larger than the device lets a shader read, or one it would not make (a
// device's limit for one resource can be lower, and is not always told: Direct3D 11's is a share of the card's memory),
// so a run with smaller buffers may do.
bool runNet(const NetProgram& program, const std::vector<std::pair<int, const float*>>& inputs,
            const std::vector<std::pair<int, float*>>& outputs, std::string* why = nullptr, bool* noRoom = nullptr);
// Whether the device in scope runs them (it has compute).
bool runsNets(std::string* why = nullptr);
// Whether the device in scope is no GPU but a renderer on the computer's processor (Windows' own where there is no
// graphics card, Mesa's), where a network runs many times slower than ONNX Runtime does on the same processor.
bool onProcessor();
void setOnProcessorForTesting(bool on);  // (any device, or none, taken for one)
// The most bytes a shader may read of one buffer on the device in scope (a network with a larger one is not run there):
// 0 with no device, or without compute.
size_t storageBufferLimit();

struct Stats {
    long gpuFrames = 0, cpuFrames = 0;  // frames asked of the GPU path: drawn there, or fallen back
    std::vector<long> deviceFrames;     // of those drawn there, how many each device drew (by its number: openDevices)
    long gpuLayers = 0, cpuLayers = 0;  // their layers: drawn from the source, or made on the CPU and uploaded
    long filterPasses = 0, mixPasses = 0;  // passes of filters (gpufilter.frag) and of transitions and mattes (gpumix.frag)
    long shaderBuilds = 0;                 // shader steps built (ShaderStep, once a key), since resetStats
    long shapeLayers = 0;                  // Shape layers drawn on the GPU (Layer::shapes)
    long blurredLayers = 0, blurPlacements = 0;  // layers drawn with their transform's motion blur, and their placements
    long textureSteps = 0;                 // texture steps run (TextureStep: plug-ins drawing into the compositor's textures)
    long netRuns = 0, netSteps = 0;        // networks run (runNet) and their steps, since resetStats
    // Values their convolutions and linear layers read from the device's memory, by each kernel's own reads (a plain
    // step's every input and weight for every output; a tiled step's once a tile), since resetStats.
    double netLoads = 0;
    // Splat layers sorted and blended on the GPU (Layer::splats), their splats, and the batches they took (one a
    // layer within the budget); and why the last splat clip was drawn on the CPU instead (countSplatsOnCpu).
    long splatLayers = 0, splatsDrawn = 0, splatBatches = 0;
    std::string lastSplatFallback;
    long pictureReadBacks = 0;             // pictures read back part way through a layer, for steps finished from them (ColorOp::prepare)
    long texturesMade = 0;                 // textures made for frames, since resetStats (one kept from an earlier frame and lent again is not made)
    // Texture memory by the compositor's own count, in bytes: every texture it holds after the last frame (those lent
    // to frames and kept for later ones, LUTs, filters' tables kept on the GPU, shader steps' tables; not decoders'
    // frames mapped or copied by render/GpuHardware, which the frame cache's cap on kept frames bounds), the most a
    // frame held at once since resetStats, the filters' tables among them (Aperture Glare's spectra and twiddles: gone
    // a few frames after the last frame drawn with them), and the budget (0: none known).
    size_t textureBytes = 0, textureBytesPeak = 0, tableBytes = 0, textureBudget = 0;
    long overBudget = 0;  // frames not drawn because they would have held more than the budget, since resetStats
    std::string lastFallback;
    std::string lastCpuLayer;  // the last layer made on the CPU, and why (as MONTAGE_GPU_LOG says it)
    // Hardware-decoded frames (render/GpuHardware): drawn from the decoding device's memory (hwGpuCopies of them
    // copied plane by plane on the GPU first, a device copy, no read-back), and copied back to memory (media/HwAccel's
    // hwFrameCopies: after decoding, for the CPU, or as the GPU could not map them), since resetStats.
    long hwMapped = 0, hwGpuCopies = 0, hwReadBacks = 0;
    // Of those drawn from the device's memory, how many had to be imported into the compositor's API or copied on the
    // GPU for that draw: once for a frame the frame cache keeps, however often it is drawn (what was made stays with
    // the frame); a frame sampled where it is needs neither.
    long hwImports = 0;
    std::string lastHwFallback;  // why the last hardware frame the GPU could not map was copied back
};
Stats stats();
void resetStats();
// The decoding devices whose frames the GPU takes as they are ("vulkan, vaapi"; empty for none).
std::string mappedHardware();
// Tests: the device lost (simulated: the next frame, or network run, finds it so and sets it up again; forGood: and
// cannot, as when the device is gone, until shutdown() and initialize()), and hardware frames refused (each copied
// back, as a mapping that fails is).
void loseDeviceForTesting(bool forGood = false);
// Tests: the compositor's own shaders as Direct3D is given them (HLSL, from what scripts/bake-gpu-shaders.sh made), each
// with its entry point and the kind Direct3D's compiler calls it ("vs_5_0", "ps_5_0", "cs_5_0"). None in a build without
// the GPU compositor.
struct HlslShader {
    std::string name, entry, profile, source;
};
std::vector<HlslShader> hlslShadersForTesting();
// Tests: what the graphics system built kept on every backend that can give it (Direct3D's alone otherwise), and whether the
// device that is open was given what an earlier one built; and a stand-in for prepareShaders, which makes startsSlowly
// true until it has returned true (an empty one: none).
void keepShadersForTesting(bool everywhere);
bool startedFromKeptShaders();
void setPrepareForTesting(std::function<bool(const std::atomic<bool>& stop)> stand);
// Tests: the most bytes of a storage buffer a network's step may bind, as though the device said so (0: what it says).
void setStorageBufferLimitForTesting(size_t bytes);
// Tests: the most bytes of a network's buffer the device makes, without its saying so (0: what it makes).
void setBufferRefusedForTesting(size_t bytes);
void refuseHardwareFramesForTesting(bool refuse);
// Tests: how many bytes of textures the last frame did not use are kept for later ones (0: the compositor's own
// budget).
void setTextureBudgetForTesting(size_t bytes);
// Tests: the budget itself (0: the device's own again).
void setTextureLimitForTesting(size_t bytes);
// Tests: how long no frame is drawn before the textures kept for later frames are let go, ms (0: 10 s again).
void setIdleReleaseForTesting(int ms);
void countFallback(const std::string& why);  // (render/Compositor's bookkeeping)
void countSplatsOnCpu(const std::string& why);  // (a splat clip drawn on the CPU, and why: logged with MONTAGE_GPU_LOG)
// Tests: compute refused as on a device without it (false: splats drawn on the CPU, networks run elsewhere), or taken again.
void setSplatsForTesting(bool take);
void countLayer(bool onGpu, const std::string& how = {});  // (and with MONTAGE_GPU_LOG, says how it was drawn)

}  // namespace gpu
}  // namespace montage
