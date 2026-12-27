#include "GpuCompositor.h"

#include <QImage>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <cstdlib>
#include <mutex>

#include "Processing.h"
#include "ShapeRaster.h"
#include "media/HwAccel.h"
#include "core/Folders.h"
#include "core/Preferences.h"
#include "core/StageTimes.h"

namespace montage::gpu {

namespace {

std::mutex gStatsMutex;
Stats gStats;
thread_local int tDevice = 0;  // (DeviceScope)
long gCopiesBefore = 0;  // (media/HwAccel's count of hardware frames copied back, at resetStats)

bool logFallbacks() {
    static const bool on = [] {
        const char* v = std::getenv("MONTAGE_GPU_LOG");
        return v && *v && std::string(v) != "0";
    }();
    return on;
}

}  // namespace

Stats stats() {
    std::lock_guard lock(gStatsMutex);
    Stats s = gStats;
    s.hwReadBacks = hwFrameCopies() - gCopiesBefore;
    return s;
}

void resetStats() {
    std::lock_guard lock(gStatsMutex);
    gStats = {};
    gCopiesBefore = hwFrameCopies();
}

void countFallback(const std::string& why) {
    {
        std::lock_guard lock(gStatsMutex);
        ++gStats.cpuFrames;
        gStats.lastFallback = why;
    }
    if (logFallbacks()) std::fprintf(stderr, "montage gpu: frame on the CPU: %s\n", why.c_str());
}

void countSplatsOnCpu(const std::string& why) {
    {
        std::lock_guard lock(gStatsMutex);
        gStats.lastSplatFallback = why;
    }
    if (logFallbacks()) std::fprintf(stderr, "montage gpu: splats drawn on the CPU: %s\n", why.c_str());
}

float NetStep::whole(int v) {
    float f;
    std::memcpy(&f, &v, sizeof f);
    return f;
}

DeviceScope::DeviceScope(int device) : previous_(tDevice) { tDevice = std::max(0, device); }
DeviceScope::~DeviceScope() { tDevice = previous_; }
int currentDevice() { return tDevice; }

void countLayer(bool onGpu, const std::string& how) {
    {
        std::lock_guard lock(gStatsMutex);
        ++(onGpu ? gStats.gpuLayers : gStats.cpuLayers);
        if (!onGpu) gStats.lastCpuLayer = how;
    }
    if (logFallbacks() && !how.empty()) std::fprintf(stderr, "montage gpu: layer on the %s: %s\n", onGpu ? "GPU" : "CPU", how.c_str());
}

}  // namespace montage::gpu

namespace montage::gpu {
namespace {
// Tests' stand-in for prepareShaders, with a GPU compositor and without.
std::mutex gStandMutex;
std::function<bool(const std::atomic<bool>&)> gStand;
std::atomic<bool> gStandDone{false};
std::function<bool(const std::atomic<bool>&)> standIn() {
    std::lock_guard lock(gStandMutex);
    return gStand;
}
bool standsIn(const std::function<bool(const std::atomic<bool>&)>& stand, const std::atomic<bool>& stop, std::string* why) {
    if (stand(stop)) return gStandDone = true;
    if (why) *why = "the graphics device cannot build the compositor's shaders";
    return false;
}
}  // namespace
void setPrepareForTesting(std::function<bool(const std::atomic<bool>&)> stand) {
    std::lock_guard lock(gStandMutex);
    gStand = std::move(stand);
    gStandDone = false;
}
static std::atomic<bool> gOnProcessor{false};
void setOnProcessorForTesting(bool on) { gOnProcessor = on; }
}  // namespace montage::gpu

#ifndef MONTAGE_WITH_GPU

namespace montage::gpu {

static const char* const kNoGpu = "this build has no GPU compositor (it needs Qt 6.6 or later)";

bool initialize(std::string* why) {
    if (why) *why = kNoGpu;
    return false;
}
bool settled() { return true; }
void readyForThread() {}
bool startsSlowly() { return standIn() && !gStandDone; }
bool prepareShaders(const std::atomic<bool>& stop, std::string* why) {
    if (const auto stand = standIn()) return standsIn(stand, stop, why);
    return initialize(why);
}
bool available(std::string* why) { return initialize(why); }
std::string deviceName() { return {}; }
int maxTextureSize() { return 0; }
bool takesPlanes() { return false; }
bool takesShaders(const std::string&) { return false; }
bool sharesOpenGl() { return false; }
bool takesSplats(std::string* why) {
    if (why) *why = kNoGpu;
    return false;
}
void setSplatsForTesting(bool) {}
size_t textureBudget() { return 0; }
void shutdown() {}
int openDevices(int, std::string* why) {
    if (why) *why = kNoGpu;
    return 0;
}
int deviceCount() { return 0; }
std::string deviceName(int) { return {}; }
bool runNet(const NetProgram&, const std::vector<std::pair<int, const float*>>&, const std::vector<std::pair<int, float*>>&, std::string* why, bool*) {
    if (why) *why = kNoGpu;
    return false;
}
bool runsNets(std::string* why) {
    if (why) *why = kNoGpu;
    return false;
}
bool onProcessor() { return gOnProcessor; }
size_t storageBufferLimit() { return 0; }
bool execute(const Frame&, Image*, QImage*, std::string*) { return false; }
std::string mappedHardware() { return {}; }
std::vector<HlslShader> hlslShadersForTesting() { return {}; }
void keepShadersForTesting(bool) {}
bool startedFromKeptShaders() { return false; }
void loseDeviceForTesting(bool) {}
void setStorageBufferLimitForTesting(size_t) {}
void setBufferRefusedForTesting(size_t) {}
void refuseHardwareFramesForTesting(bool) {}
void setTextureBudgetForTesting(size_t) {}
void setTextureLimitForTesting(size_t) {}
void setIdleReleaseForTesting(int) {}

}  // namespace montage::gpu

#else

#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <qfloat16.h>
#include <QThread>
// (A Qt built with Vulkan declares QVulkanInstance only where the Vulkan headers are found when Montage is built; Homebrew's
// Qt on macOS has Vulkan but no headers.)
#if QT_CONFIG(vulkan) && __has_include(<vulkan/vulkan.h>)
#define MONTAGE_GPU_VULKAN 1
#include <QVulkanFunctions>
#include <QVulkanInstance>
#endif
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <rhi/qrhi.h>
#include <shared_mutex>
#ifdef __APPLE__
#include <objc/message.h>
#endif
#ifdef MONTAGE_WITH_GPU_SHADERS
#include <rhi/qshaderbaker.h>
#endif
#include <thread>

#include "GpuHardware.h"
#include "OfxGl.h"
#include "ShaderStore.h"

namespace montage::gpu {

namespace {

#include "shaders/GpuShaders.inc"

std::atomic<bool> gRefuseHw{false};  // (tests: refuseHardwareFramesForTesting)
std::atomic<size_t> gStorageLimit{0};  // (tests: setStorageBufferLimitForTesting)
std::atomic<size_t> gRefusedOver{0};  // (tests: setBufferRefusedForTesting)
std::atomic<bool> gRefuseSplats{false};  // (tests: setSplatsForTesting)

// Set while this thread runs a texture step for the GPU's thread (Device::callBack), which waits for it: the thread
// holds the device (execute()'s lock) and must not ask the GPU for another frame meanwhile.
thread_local bool tServingDevice = false;

QShader shader(const unsigned char* data, size_t size) {
    return QShader::fromSerialized(QByteArray::fromRawData(reinterpret_cast<const char*>(data), qsizetype(size)));
}

constexpr int kUniformBytes = 16 * 16;  // vec4 p[16]

bool onGuiThread() { return qGuiApp && QThread::currentThread() == qGuiApp->thread(); }
bool switchedOff(const QByteArray& choice) { return choice == "off" || choice == "0" || choice == "none"; }  // (MONTAGE_GPU's)

// What a texture takes, by the compositor's count (its texels; the device may pad them).
size_t texelBytes(QRhiTexture::Format format) {
    using T = QRhiTexture;
    switch (format) {
        case T::RGBA32F: return 16;
        case T::RGBA16F: return 8;
        case T::R8: return 1;
        case T::RG8:
        case T::R16:
        case T::R16F: return 2;
        default: return 4;  // (RGBA8, RG16 and R32F)
    }
}
size_t bytesOf(const QRhiTexture* t) {
    const QSize size = t->pixelSize();
    return size_t(size.width()) * size_t(size.height()) * size_t(std::max(1, t->depth())) * texelBytes(t->format());
}

// A frame's shape, as far as the textures it needs go: the sizes of its pictures and of what its steps make.
size_t frameShape(const Frame& frame, bool eightBit) {
    size_t h = 1469598103934665603ull;
    auto mix = [&h](long long v) {
        for (int i = 0; i < 8; ++i) h = (h ^ size_t((v >> (8 * i)) & 0xff)) * 1099511628211ull;
    };
    auto ops = [&](const std::vector<ColorOp>& list) {
        mix(static_cast<long long>(list.size()));
        for (const ColorOp& op : list) {
            mix(op.kind), mix(op.slot), mix(op.out), mix(static_cast<long long>(op.table.size())), mix(static_cast<long long>(op.mask.size()));
            mix(static_cast<long long>(op.plate.size())), mix(op.params[10] != 0 || op.params[11] != 0), mix(op.prepare != nullptr);
            for (const ColorOp::FilterPass& fp : op.passes) {
                mix(fp.width), mix(fp.height), mix(fp.save), mix(fp.when), mix(fp.tableWidth);
                mix(static_cast<long long>(fp.sharedTable ? fp.sharedTable->size() : fp.table.size()));
            }
        }
    };
    std::function<void(const std::vector<Item>&)> items;
    auto layer = [&](const Layer* l) {
        mix(l != nullptr);
        if (!l) return;
        mix(l->items != nullptr);
        if (l->items) items(*l->items);
        mix(l->program != nullptr), mix(static_cast<long long>(l->programInputs.size()));
        for (const auto& in : l->programInputs) {
            mix(in != nullptr);
            if (in) items(*in);
        }
        mix(l->canvas), mix(l->frame ? l->frame->width : 0), mix(l->frame ? l->frame->height : 0);
        if (const YcbcrPlanes* yc = l->frame ? l->frame->planes.get() : nullptr) mix(yc->width), mix(yc->height), mix(yc->wide), mix(yc->hw != nullptr);
        mix(l->image.width), mix(l->image.height), mix(l->shapes ? l->shapes->width : 0), mix(l->shapes ? l->shapes->height : 0);
        mix(l->shapes ? static_cast<long long>(l->shapes->table.size()) : 0);
        mix(l->splats ? l->splats->width : 0), mix(l->splats ? l->splats->height : 0);
        mix(l->splats ? static_cast<long long>(l->splats->depths.size()) : 0), mix(l->splats && l->splats->points);
        mix(!l->through.empty());
        ops(l->ops);
    };
    items = [&](const std::vector<Item>& list) {
        mix(static_cast<long long>(list.size()));
        for (const Item& it : list) {
            layer(&it.a), layer(it.b ? &*it.b : nullptr), layer(it.matte ? &*it.matte : nullptr), layer(it.displaceMap ? &*it.displaceMap : nullptr);
            mix(it.transition), mix(it.transitionStep != nullptr), mix(static_cast<long long>(it.transitionTable.size())), mix(it.displace), mix(it.displaceSelf);
            mix(static_cast<long long>(it.displaceMask.size()));
            ops(it.displaceBlur);
        }
    };
    mix(frame.width), mix(frame.height), mix(eightBit);
    items(frame.items);
    return h ? h : 1;
}

// The GPU: one thread owns the RHI and does all its work, one frame at a time (the RHI is not thread safe, and
// frames are asked for from several render threads).
class Device {
public:
    ~Device() { stop(); }

    bool start(std::string* why);
    void readyForThread();  // (gpu::readyForThread)
    bool onOpenGl() const { return backend_ == QRhi::OpenGLES2; }
    // A further device (openDevices), numbered `number`: the first's backend, sharing nothing with decoders or plug-ins;
    // on Vulkan on a GPU the first is not on, while there is one.
    bool startFurther(const Device& first, int number, std::string* why);
    int number() const { return number_; }
    // Builds the shaders and keeps what came of them, for the devices after it (prepareShaders). This one draws nothing.
    bool prepare(const std::atomic<bool>& stop, std::string* why);
    bool fromKept() const { return fromKept_; }
    void stop();
    bool ready() const { return ready_; }
    const std::string& problem() const { return problem_; }
    const std::string& name() const { return name_; }
    int maxTextureSize() const { return maxTexture_; }
    bool takesPlanes() const { return planes_; }
    bool takesShaders(const std::string& key) const {
        if (!shaders_) return false;
        std::lock_guard lock(brokenMutex_);
        return !brokenPrograms_.count(key);
    }

    // fn run on the GPU's thread, waited for.
    template <typename F>
    auto run(F fn) -> decltype(fn()) {
        auto task = std::make_shared<std::packaged_task<decltype(fn())()>>(std::move(fn));
        auto result = task->get_future();
        {
            std::lock_guard lock(queueMutex_);
            queue_.push_back([task] { (*task)(); });
        }
        queueCv_.notify_one();
        return result.get();
    }

    // fn run on the GPU's thread, waited for by doing what it hands back to this thread meanwhile (callBack: the
    // frame's texture steps, which run with the scopes of the thread that asked for the frame).
    bool serve(const std::function<bool()>& fn);
    // Whether its OpenGL textures are the OpenFX plug-ins' context's too (texture steps can run).
    bool sharesOpenGl() const {
        std::lock_guard lock(brokenMutex_);
        return glContext_ && ofx::gl::sharesWith(glContext_);
    }

    bool draw(const Frame& frame, Image* out, QImage* out8);
    // A network's steps run (on the GPU's thread, between frames; `room` false where a buffer could not be made), and
    // whether it can.
    bool runNet(const NetProgram& program, const std::vector<std::pair<int, const float*>>& inputs,
                const std::vector<std::pair<int, float*>>& outputs, std::string& why, bool& room);
    bool runsNets() const {
        std::lock_guard lock(brokenMutex_);
        return computes_;
    }
    // Whether it is a renderer on the processor (which Direct3D's and OpenGL's say by their name alone).
    bool onProcessor() const {
        if (driver_.deviceType == QRhiDriverInfo::CpuDevice) return true;
        for (const char* name : {"llvmpipe", "softpipe", "SwiftShader", "Microsoft Basic Render"})
            if (driver_.deviceName.contains(name)) return true;
        return false;
    }
    long filterPasses = 0, mixPasses = 0;  // (the last frame's)
    long textureSteps = 0;                 // (texture steps run, the last frame)
    long pictureReadBacks = 0;             // (pictures read back for steps finished from them, the last frame)
    long texturesMade = 0;                 // (textures made, the last frame)
    long shaderBuilds = 0;                 // (shader steps built, the last frame)
    long shapeLayers = 0;                  // (Shape layers drawn, the last frame)
    long blurredLayers = 0, blurPlacements = 0;  // (layers drawn through their transform's shutter, the last frame)
    long splatLayers = 0, splatsDrawn = 0, splatBatches = 0;  // (splat layers sorted and blended, the last frame)
    // Whether it sorts and blends splats (it has compute, and their shaders were built), and why not.
    bool takesSplats(std::string* why) const {
        std::lock_guard lock(brokenMutex_);
        if (gRefuseSplats) {
            if (why) *why = "compute turned off for a test";
            return false;
        }
        if (!splats_ && why) *why = noSplats_;
        return splats_;
    }
    long hwMapped = 0, hwGpuCopies = 0;    // (its hardware frames: mapped, and copied on the GPU)
    long hwImports = 0;                    // (and imported or copied for this frame, not kept from an earlier draw)
    std::string hwFallback;                // (why the last of them that could not be mapped was copied back)
    std::atomic<bool> lose{false};         // (tests: the next frame finds the device lost)
    std::atomic<bool> loseForGood{false};  // (tests: and it cannot be set up again)
    std::atomic<size_t> budget{0};         // (tests: the bytes of textures kept that the last frame did not use; 0 for kBudget)
    // Texture memory, in bytes: what is held now, the most the last frame held at once, the filters' tables kept among
    // what is held, and why the last frame was not drawn where that was the budget.
    size_t heldBytes = 0, peakBytes = 0, tableBytes = 0;
    std::string overBudget;
    std::atomic<size_t> limit{0};          // (tests: the budget; 0 for the device's own)
    // How long no frame is drawn before the textures kept for later frames are let go (tests set it shorter).
    std::atomic<int> idleMs{kIdleReleaseMs};
    static constexpr int kIdleReleaseMs = 10000;
    // The budget: the most texture memory a frame may hold (0: none known).
    size_t textureBudget() const { return limit.load() ? limit.load() : ownBudget_.load(); }
    std::string mapped() const {
        std::lock_guard lock(brokenMutex_);
        return mappedNames_;
    }

    // The most bytes a shader may read of a buffer (0: not said), or what a test says in its place.
    size_t storageLimit() const { return gStorageLimit ? gStorageLimit.load() : storageLimit_; }

private:
    void loop();
    void letGoIdle();  // (on the GPU's thread, between jobs: the pool let go once nothing has been drawn for idleMs)
    bool launch();  // the instance or surface backend_ needs, the GPU's thread and its device
    void makeSurface();  // (OpenGL, on the GUI thread: the version there is, and the surface)
    bool create();  // on the GPU's thread
    void keepWhatIsBuilt();
    void announceMapped();
    void destroy();
#ifdef MONTAGE_GPU_VULKAN
    VkPhysicalDevice furtherGpu();  // (a further device's GPU: those no device is on first, then each in turn)
#endif

    struct Target {
        QRhiTexture* tex = nullptr;
        QRhiTextureRenderTarget* rt = nullptr;
        QRhiRenderPassDescriptor* rp = nullptr;
        // (drawn into again, what is there kept: the splats' later batches)
        QRhiTextureRenderTarget* keepRt = nullptr;
        QRhiRenderPassDescriptor* keepRp = nullptr;
    };
    QRhiTexture* texture(QRhiTexture::Format format, int w, int h, bool target);
    void dropPooled(size_t i);  // (pool_[i] let go, with its target)
    size_t held() const;        // the bytes of every texture the compositor holds
    size_t cardMemory() const;  // the card's memory, where the device says (0 otherwise)
    size_t storageBufferLimit() const;  // the most bytes a shader may read of a storage buffer, where the device says (0 otherwise)
    void countHeld();           // (heldBytes and tableBytes brought up to date, peakBytes raised)
    void release(QRhiTexture* tex);  // back to the pool, for later passes of the frame
    Target* target(QRhiTexture* tex);  // (null, and the frame failed, when the device cannot draw into it)
    QRhiTexture* lutTexture(const std::shared_ptr<const Lut3D>& lut, QRhiResourceUpdateBatch* u, QRhiTexture** table1d);
    QRhiTexture* sharedTable(const std::shared_ptr<const std::vector<float>>& rows, int width, QRhiResourceUpdateBatch* u);
    QRhiBuffer* uniforms(QRhiResourceUpdateBatch* u, const float (&p)[64]);
    void pass(QRhiGraphicsPipeline* ps, QRhiTexture* into, QRhiResourceUpdateBatch* u,
              const std::vector<std::pair<int, QRhiTexture*>>& textures, QRhiBuffer* ubuf, QRhiResourceUpdateBatch* after = nullptr);
    void drawPass(QRhiGraphicsPipeline* ps, QRhiTexture* into, QRhiResourceUpdateBatch* u, QRhiShaderResourceBindings* srb,
                  QRhiResourceUpdateBatch* after = nullptr);
    // A shader step compiled, with its textures uploaded (null, the frame failed, when it cannot be).
    struct Program {
        QRhiGraphicsPipeline* ps = nullptr;
        QRhiShaderResourceBindings* layout = nullptr;
        std::vector<std::pair<QRhiTexture*, bool>> textures;  // (and sampled between texels)
        long lastFrame = 0;
    };
    Program* program(const ShaderStep& step, QRhiResourceUpdateBatch* u);
    void dropProgram(Program& prog, bool later = false);
    QRhiTexture* layer(const Layer& l, QRhiResourceUpdateBatch*& u, QRhiTexture* canvas = nullptr);
    // Splats (Layer::splats): their pipelines, made where the device has compute; the buffers a layer's batches are
    // sorted and drawn from (kept between frames as textures are, counted against the budget); a layer drawn.
    bool makeSplatPipelines();
    struct SplatBuffers {
        size_t splats = 0, entries = 0;  // a batch's: its splats, and the keys sorted (a splat a tile it reaches)
        int width = 0, height = 0;       // (Gaussians: the picture, blended in its tiles; points 0)
        QRhiBuffer *keysA = nullptr, *keysB = nullptr, *hist = nullptr, *sums = nullptr, *rec = nullptr, *inst = nullptr;
        QRhiBuffer *ents = nullptr, *starts = nullptr, *state = nullptr;
        QRhiTexture* picture = nullptr;
        bool used = false;
        long lastFrame = 0;
        size_t bytes = 0;
        void free() {
            delete keysA, delete keysB, delete hist, delete sums, delete rec, delete inst, delete ents, delete starts, delete state, delete picture;
        }
    };
    static size_t splatSetBytes(size_t splats, size_t entries, int width, int height);
    void dropSplatSet(size_t i);
    // (making room for `bytes` more: textures and splat sets no pass of this frame uses let go; false where it would
    // still be past the budget)
    bool roomFor(size_t bytes);
    SplatBuffers* splatBuffers(size_t splats, size_t entries, int width, int height);
    QRhiTexture* splatLayer(const SplatLayer& s, QRhiResourceUpdateBatch*& u);
    QRhiTextureRenderTarget* keepTarget(QRhiTexture* tex);
    // A texture step run from `from` into `into` (false, the frame failed, when it could not be).
    bool external(const TextureStep* step, const std::vector<QRhiTexture*>& from, QRhiTexture* into, QRhiResourceUpdateBatch*& u);
    bool readPicture(QRhiTexture* from, QRhiResourceUpdateBatch*& u, Image& picture);
    void callBack(const std::function<void()>& fn);  // (on the GPU's thread: fn run by the thread waiting in serve())
    void endFrame(bool drawn);
    // The work recorded so far submitted and waited for, mid-frame (on FFmpeg's Vulkan device, holding its queues'
    // lock, as FFmpeg's decoders submit to the same queues).
    void finishWork();
    bool recover();  // (the device lost: everything made again, on FFmpeg's device again when shared, else on a new one)

    std::thread thread_;
    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<std::function<void()>> queue_;
    bool quit_ = false;
    // The thread waiting in serve() for the job the GPU's thread is doing, and what that job asks it to do meanwhile.
    struct Asker {
        std::mutex mutex;
        std::condition_variable wake;
        std::deque<std::function<void()>*> asks;
        bool done = false;
    };
    Asker* asker_ = nullptr;  // (the GPU's thread's, while it does a serve() job)

    QOffscreenSurface* fallback_ = nullptr;  // (OpenGL; made on the GUI thread)
#ifdef MONTAGE_GPU_VULKAN
    QVulkanInstance* vulkan_ = nullptr;      // (Vulkan)
#endif
    QSurfaceFormat glFormat_;                // (OpenGL 3.3: float and 3D textures; the surface may not say so)
    QRhi::Implementation backend_ = QRhi::OpenGLES2;
    bool software_ = false;
    const std::atomic<bool>* stop_ = nullptr;     // (prepare: given up between two shaders once it is set)
    bool fromKept_ = false;                       // (what an earlier device built was there)
    QString keptFile_;                            // (where what is built is kept, "" where it is not, and how much of it is)
    qsizetype keptBytes_ = 0;
    int number_ = 0;              // (0 the first device; further ones: openDevices)
    QRhiDriverInfo driver_;       // (the GPU it is on)
    QRhiDriverInfo firstDriver_;  // (a further device's: the first's)
    bool ready_ = false;
    std::string problem_, name_;
    int maxTexture_ = 0;
    bool planes_ = false;  // 8 and 16-bit one and two-channel textures, for Y′CbCr planes
    bool shaders_ = false;  // shaders compiled while running, with float textures sampled between texels
    bool shareVulkan_ = true, shareD3D11_ = true;  // (FFmpeg's device tried for the compositor's, until it fails)
#ifdef Q_OS_WIN
    QRhiD3D11NativeHandles d3d11Import_;
#endif

    QRhi* rhi_ = nullptr;
    QRhiCommandBuffer* cb_ = nullptr;
    // FFmpeg's device, when the compositor runs on it (render/GpuHardware: Vulkan, Direct3D 11), and what maps
    // decoders' hardware frames into the RHI.
    AVBufferRef* shared_ = nullptr;
#ifdef MONTAGE_GPU_VULKAN
    QRhiVulkanNativeHandles vulkanImport_;
#endif
    std::unique_ptr<hw::Mapper> mapper_;
    std::string mappedNames_;  // (brokenMutex_)
    // The RHI's OpenGL context while it shares, or may come to share, its textures with the OpenFX plug-ins' context
    // (render/OfxGl.h; brokenMutex_): null on other backends and with MONTAGE_GPU_SHARE=off.
    QOpenGLContext* glContext_ = nullptr;
    QRhiSampler* sampler_ = nullptr;
    QRhiSampler* linear_ = nullptr;  // (shader steps' textures sampled between texels)
    std::map<std::string, Program> programs_;
    std::map<std::string, std::string> brokenPrograms_;  // (why each could not be made; brokenMutex_)
    mutable std::mutex brokenMutex_;
    std::vector<std::string> programsNew_;  // made this frame (dropped with their uploads when it fails)
    QRhiTexture *dummy2d_ = nullptr, *dummy3d_ = nullptr, *dummy16_ = nullptr, *dummyR_ = nullptr;
    QRhiShaderResourceBindings* layout_ = nullptr;
    QRhiGraphicsPipeline *colorPs_ = nullptr, *compositePs_ = nullptr, *outputPs_ = nullptr, *output8Ps_ = nullptr;
    QRhiGraphicsPipeline *filterPs_ = nullptr, *mixPs_ = nullptr;
    QRhiGraphicsPipeline* effectsPs_ = nullptr;  // (gpueffects.frag: the filter modes from 73)
    // (while a frame is drawn: a layer's own items drawn into a picture of their own, Layer::items)
    std::function<QRhiTexture*(const std::vector<Item>&)> nested_;
    QSize frameSize_;  // (the frame being drawn's: what nested_ and a whole program make)
    bool splats_ = false;  // (brokenMutex_)
    std::string noSplats_;  // (why not; brokenMutex_)
    QRhiBuffer* splatDummy_ = nullptr;
    QRhiTexture* splatDummyPicture_ = nullptr;
    QRhiShaderResourceBindings *sortLayout_ = nullptr, *splatLayout_ = nullptr;
    QRhiComputePipeline* sortPs_ = nullptr;
    // The network steps' pipeline (made when first asked for), the constants uploaded (by the program's vectors, kept
    // while they live) and the uniform buffers the steps take; the largest storage buffer a step may bind, where the
    // device says (0: as large as a buffer can be).
    bool computes_ = false;  // (brokenMutex_)
    size_t storageLimit_ = 0;
    QRhiComputePipeline* netPs_ = nullptr;
    QRhiShaderResourceBindings* netLayout_ = nullptr;
    QRhiBuffer* netDummy_[4] = {};  // (what a step's unused bindings hold: each its own, see runNet)
    struct NetConstant {
        std::weak_ptr<const std::vector<float>> values;
        QRhiBuffer* buf = nullptr;
    };
    std::map<const std::vector<float>*, NetConstant> netConstants_;
    std::vector<QRhiBuffer*> netUniforms_;
    QRhiGraphicsPipeline* splatPointPs_ = nullptr;
    std::vector<SplatBuffers> splatSets_;
    QRhiRenderPassDescriptor *rpFloat_ = nullptr, *rp8_ = nullptr;
    QRhiTexture *rpFloatTex_ = nullptr, *rp8Tex_ = nullptr;  // (the small targets they were made from)
    // Textures kept between frames (by format and size), lent out within one. Only let go between frames: a pass
    // recorded earlier in a frame may still read one given back.
    struct Pooled {
        QRhiTexture* tex;
        bool target, used;
        long lastFrame;
        size_t bytes;
    };
    std::vector<Pooled> pool_;
    long frameNo_ = 0;
    std::chrono::steady_clock::time_point lastDrawn_{};  // (when the last frame ended)
    bool idleLetGo_ = true;                               // (nothing kept since, or let go already)
    bool failed_ = false;  // a pass of this frame could not be drawn
    std::atomic<size_t> ownBudget_{0};  // (half the card's memory, or MONTAGE_GPU_MEMORY's; 0: not known)
    // The frame last refused for the budget, and the budget it was refused under: one like it is not tried again.
    size_t refused_ = 0, refusedUnder_ = 0;
    long refusedAt_ = 0;
    std::map<QRhiTexture*, Target> targets_;
    std::vector<QRhiBuffer*> ubufs_;
    size_t ubufUsed_ = 0;
    std::vector<QRhiShaderResourceBindings*> frameSrbs_;
    // LUTs uploaded, by the LUT (kept while it lives).
    struct LutTex {
        std::weak_ptr<const Lut3D> lut;
        QRhiTexture* tex;
        bool is1D;
        long lastFrame = 0;
    };
    std::map<const Lut3D*, LutTex> luts_;
    // Those first uploaded in this frame: forgotten if it fails, as their uploads may not have been submitted.
    std::vector<const Lut3D*> lutsNew_;
    // Filters' shared tables uploaded (Aperture Glare's spectra and twiddles), by the table, kept while it lives and
    // frames are drawn with it (the CPU keeps a kernel long after its effect has gone); and those uploaded in this frame.
    struct SharedTex {
        std::weak_ptr<const std::vector<float>> rows;
        QRhiTexture* tex;
        long lastFrame = 0;
    };
    std::map<const std::vector<float>*, SharedTex> sharedTables_;
    std::vector<const std::vector<float>*> sharedTablesNew_;
};

// The backend MONTAGE_GPU's `choice` names, else the system's own.
QRhi::Implementation backendFor(const QByteArray& choice) {
    if (choice == "opengl" || choice == "gl") return QRhi::OpenGLES2;
    if (choice == "metal") return QRhi::Metal;
    if (choice == "d3d11") return QRhi::D3D11;
    if (choice == "d3d12") return QRhi::D3D12;
    if (choice == "vulkan") return QRhi::Vulkan;
#if defined(Q_OS_MACOS)
    return QRhi::Metal;
#elif defined(Q_OS_WIN)
    return QRhi::D3D11;
#else
    return QRhi::OpenGLES2;
#endif
}

// Whether what the graphics system builds of the shaders is kept (render/ShaderStore.h): Direct3D's, whose compiler takes
// seconds; the other systems' drivers keep their own.
std::atomic<bool> gKeepEverywhere{false};
bool keepsShaders(QRhi::Implementation backend) { return backend == QRhi::D3D11 || backend == QRhi::D3D12 || gKeepEverywhere; }
QString keptShaders(QRhi::Implementation backend) {
    QByteArray all;
    auto add = [&all](const unsigned char* data, size_t size) { all.append(reinterpret_cast<const char*>(data), qsizetype(size)); };
    add(kQuadVertQsb, sizeof kQuadVertQsb);
    add(kSplatVertQsb, sizeof kSplatVertQsb);
    add(kColorFragQsb, sizeof kColorFragQsb);
    add(kCompositeFragQsb, sizeof kCompositeFragQsb);
    add(kOutputFragQsb, sizeof kOutputFragQsb);
    add(kFilterFragQsb, sizeof kFilterFragQsb);
    add(kEffectsFragQsb, sizeof kEffectsFragQsb);
    add(kMixFragQsb, sizeof kMixFragQsb);
    add(kSplatFragQsb, sizeof kSplatFragQsb);
    add(kSplatsortCompQsb, sizeof kSplatsortCompQsb);
    add(kNetCompQsb, sizeof kNetCompQsb);
    return shaderstore::fileFor(cacheFolder(), QString::fromLatin1(QRhi::backendName(backend)), all);
}

// What was built here and could not be written there: kept while Montage runs.
std::mutex gBuiltMutex;
std::pair<QString, QByteArray> gBuilt;
QByteArray builtBefore(const QString& file) {
    QByteArray kept = shaderstore::read(file);
    std::lock_guard lock(gBuiltMutex);
    return kept.isEmpty() && gBuilt.first == file ? gBuilt.second : kept;
}
void keepBuilt(const QString& file, const QByteArray& built) {
    if (shaderstore::write(file, built)) return;
    if (logFallbacks()) std::fprintf(stderr, "montage gpu: the shaders built could not be kept in %s\n", qPrintable(file));
    std::lock_guard lock(gBuiltMutex);
    gBuilt = {file, built};
}

bool Device::start(std::string* why) {
    if (ready_) return true;
    if (!problem_.empty()) {
        if (why) *why = problem_;
        return false;
    }
    const QByteArray choice = qgetenv("MONTAGE_GPU").toLower();
    if (switchedOff(choice)) {
        problem_ = "switched off (MONTAGE_GPU=off)";
        if (why) *why = problem_;
        return false;
    }
    backend_ = backendFor(choice);
    software_ = choice == "software";
    // Chosen automatically on Linux: OpenGL, else Vulkan (where OpenGL cannot be set up, or off the GUI thread).
    bool vulkanAfter = false;
#if defined(MONTAGE_GPU_VULKAN) && !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
    vulkanAfter = backend_ == QRhi::OpenGLES2 && (choice.isEmpty() || choice == "auto");
#endif
    if (backend_ == QRhi::OpenGLES2 && !onGuiThread() && !fallback_) {  // (its surface not made ahead: readyForThread)
        if (!vulkanAfter || !qGuiApp) {
            if (why) *why = "not set up (OpenGL is set up from the GUI thread)";
            return false;  // (not remembered: initialize() from the GUI thread can still)
        }
        backend_ = QRhi::Vulkan;  // (OpenGL needs the GUI thread; Vulkan doesn't)
        if (!launch()) {
            if (why) *why = problem_;
            problem_.clear();  // (as above)
            return false;
        }
        ready_ = true;
        return true;
    }
    bool ok = launch();
    if (!ok && vulkanAfter) {
        const std::string gl = problem_;
        problem_.clear();
        backend_ = QRhi::Vulkan;
        ok = launch();
        if (!ok) problem_ = "OpenGL: " + gl + "; Vulkan: " + problem_;
    }
    ready_ = ok;
    if (why && !ok) *why = problem_;
    return ok;
}

void Device::readyForThread() {
    const QByteArray choice = qgetenv("MONTAGE_GPU").toLower();
    if (ready_ || !problem_.empty() || fallback_ || switchedOff(choice)) return;
    backend_ = backendFor(choice);
    if (backend_ == QRhi::OpenGLES2) makeSurface();
}

bool Device::prepare(const std::atomic<bool>& stop, std::string* why) {
    stop_ = &stop;
    number_ = -1;  // (none of the open ones: nothing of the decoders' or plug-ins' shared with it)
    shareVulkan_ = shareD3D11_ = false;
    return start(why);
}

bool Device::startFurther(const Device& first, int number, std::string* why) {
    number_ = number;
    backend_ = first.backend_;
    software_ = first.software_;
    firstDriver_ = first.driver_;
    shareVulkan_ = shareD3D11_ = false;
    if (backend_ == QRhi::OpenGLES2 && (!qGuiApp || QThread::currentThread() != qGuiApp->thread())) {
        if (why) *why = "a further OpenGL device is opened from the GUI thread";
        return false;
    }
    ready_ = launch();
    if (why && !ready_) *why = problem_;
    return ready_;
}

#ifdef MONTAGE_GPU_VULKAN
VkPhysicalDevice Device::furtherGpu() {
    QVulkanFunctions* f = vulkan_ ? vulkan_->functions() : nullptr;
    uint32_t n = 0;
    if (!f || f->vkEnumeratePhysicalDevices(vulkan_->vkInstance(), &n, nullptr) != VK_SUCCESS || n == 0) return VK_NULL_HANDLE;
    std::vector<VkPhysicalDevice> all(n);
    if (f->vkEnumeratePhysicalDevices(vulkan_->vkInstance(), &n, all.data()) < 0 || n == 0) return VK_NULL_HANDLE;
    all.resize(n);
    // (the GPUs the first device is not on first, then its own; one each in turn)
    std::vector<VkPhysicalDevice> others, its;
    for (VkPhysicalDevice pd : all) {
        VkPhysicalDeviceProperties props;
        f->vkGetPhysicalDeviceProperties(pd, &props);
        const bool same = props.vendorID == firstDriver_.vendorId && props.deviceID == firstDriver_.deviceId &&
                          QByteArray(props.deviceName) == firstDriver_.deviceName;
        (same ? its : others).push_back(pd);
    }
    others.insert(others.end(), its.begin(), its.end());
    return others[size_t(std::max(0, number_ - 1)) % others.size()];
}
#endif

bool Device::launch() {
    if (backend_ == QRhi::Vulkan) {
#ifdef MONTAGE_GPU_VULKAN
        // The instance (the window system's Vulkan) made here, on the thread asking, as Qt makes it.
        if (!qGuiApp) {
            problem_ = "no Vulkan (no GUI application to make its instance)";
            return false;
        }
        vulkan_ = new QVulkanInstance;
        // On FFmpeg's own device where there is one, so that decoders' Vulkan frames are on it (render/GpuHardware);
        // its instance is FFmpeg's (of Vulkan 1.3).
        void* instance = nullptr;
        if (shareVulkan_ && (shared_ = hw::sharedVulkanDevice(&instance, &vulkanImport_))) {
            vulkan_->setVkInstance(VkInstance(instance));
            vulkan_->setApiVersion(std::min(vulkan_->supportedApiVersion(), QVersionNumber(1, 3)));
        } else {
            vulkan_->setExtensions(QRhiVulkanInitParams::preferredInstanceExtensions());
            vulkan_->setApiVersion(vulkan_->supportedApiVersion());
        }
        if (!vulkan_->create()) {
            delete vulkan_;
            vulkan_ = nullptr;
            problem_ = "no Vulkan (the instance could not be made)";
            return false;
        }
#else
        problem_ = "this build has no Vulkan (Qt without it, or no Vulkan headers)";
        return false;
#endif
    }
    if (backend_ == QRhi::OpenGLES2 && !fallback_) makeSurface();
    thread_ = std::thread([this] { loop(); });
    const bool ok = run([this] { return create(); });
    if (!ok) {
        const bool shared = shared_ && backend_ == QRhi::Vulkan;
        stop();
        if (shared) {  // (FFmpeg's device would not do: one of the compositor's own, as before)
            shareVulkan_ = false;
            problem_.clear();
            return launch();
        }
        if (problem_.empty()) problem_ = "no graphics device";
    }
    return ok;
}

void Device::makeSurface() {
    QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    format.setProfile(QSurfaceFormat::CoreProfile);
    // OpenGL 4.3 where the driver has it (compute shaders: splats are sorted there), else 3.3. (Qt's OpenGL
    // backend goes by the version the context was made for, not the driver's own.)
    format.setVersion(4, 3);
    if (QOpenGLContext probe; probe.setFormat(format), !probe.create() || probe.format().version() < qMakePair(4, 3))
        format.setVersion(3, 3);
    glFormat_ = format;
    fallback_ = QRhiGles2InitParams::newFallbackSurface(format);
}

void Device::stop() {
    if (thread_.joinable()) {
        run([this] {
            destroy();
            return 0;
        });
        {
            std::lock_guard lock(queueMutex_);
            quit_ = true;
        }
        queueCv_.notify_one();
        thread_.join();
        quit_ = false;
    }
    // (The surface goes on the thread it was made on, the GUI's, where the start that failed was on another.)
    if (fallback_ && fallback_->thread() != QThread::currentThread()) fallback_->deleteLater();
    else delete fallback_;
    fallback_ = nullptr;
#ifdef MONTAGE_GPU_VULKAN
    delete vulkan_;
    vulkan_ = nullptr;
#endif
    av_buffer_unref(&shared_);
    ready_ = false;
}

void Device::loop() {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock lock(queueMutex_);
            // (woken now and then while idle, to let go of what the last frames kept)
            const auto every = std::chrono::milliseconds(std::clamp(idleMs.load() / 2, 10, 1000));
            if (!queueCv_.wait_for(lock, every, [this] { return quit_ || !queue_.empty(); })) {
                lock.unlock();
                letGoIdle();
                continue;
            }
            if (queue_.empty()) return;
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        job();
    }
}

void Device::letGoIdle() {
    // While frames are drawn, a frame keeps the textures the last one used however much they are (a 4K layer through
    // Lens Blur (Depth) uses over a gigabyte). When nothing has been drawn for a while (playback stopped, the window
    // left alone), they are let go: the next frame makes them again, once.
    if (idleLetGo_ || !rhi_ || std::chrono::steady_clock::now() - lastDrawn_ < std::chrono::milliseconds(idleMs.load())) return;
    idleLetGo_ = true;
    // On FFmpeg's own device its decoders submit to the same queues (Vulkan) or use the same context (D3D11) from their
    // own threads: the empty frame below submits, and the textures go, holding the lock a drawn frame holds.
    std::unique_lock<std::recursive_mutex> queues;
    if (shared_ && backend_ == QRhi::Vulkan) queues = std::unique_lock(vulkanQueueMutex());
    struct D3D11Turn {
        bool on;
        explicit D3D11Turn(bool on) : on(on) {
            if (on) hw::lockSharedD3D11(true);
        }
        ~D3D11Turn() {
            if (on) hw::lockSharedD3D11(false);
        }
    } turn(shared_ && backend_ == QRhi::D3D11);
    while (!pool_.empty()) dropPooled(pool_.size() - 1);
    while (!splatSets_.empty()) dropSplatSet(splatSets_.size() - 1);
    // So too the LUTs and the filters' shared tables (Aperture Glare's spectra), uploaded again from what the CPU holds
    // when next used; the shader programs stay (building them again takes longer than the frame).
    for (auto& [key, lut] : luts_) delete lut.tex;
    luts_.clear();
    for (auto& [key, table] : sharedTables_) delete table.tex;
    sharedTables_.clear();
    // (an empty frame, after which the API frees what was let go: it holds a texture until a frame has ended past it)
    QRhiCommandBuffer* cb = nullptr;
    if (rhi_->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess) rhi_->endOffscreenFrame();
    countHeld();
    if (queues.owns_lock()) queues.unlock();
    std::lock_guard statsLock(gStatsMutex);
    gStats.textureBytes = heldBytes, gStats.tableBytes = tableBytes;
    if (logFallbacks()) std::fprintf(stderr, "montage gpu: textures kept for later frames let go, none drawn for %d s\n", idleMs.load() / 1000);
}

bool Device::serve(const std::function<bool()>& fn) {
    // Neither side leaves early: the job ends (and says so) whatever it threw, and what it handed back stays here.
    Asker asker;
    bool result = false;
    {
        std::lock_guard lock(queueMutex_);
        queue_.push_back([&] {
            asker_ = &asker;
            try {
                result = fn();
            } catch (...) {
                result = false;
            }
            asker_ = nullptr;
            std::lock_guard done(asker.mutex);
            asker.done = true;
            asker.wake.notify_all();
        });
    }
    queueCv_.notify_one();
    std::unique_lock lock(asker.mutex);
    for (;;) {
        asker.wake.wait(lock, [&] { return asker.done || !asker.asks.empty(); });
        if (asker.asks.empty()) break;
        std::function<void()>* ask = asker.asks.front();
        lock.unlock();
        const bool serving = tServingDevice;
        tServingDevice = true;
        try {
            (*ask)();
        } catch (...) {
        }
        tServingDevice = serving;
        lock.lock();
        asker.asks.pop_front();
        asker.wake.notify_all();
    }
    return result;
}

void Device::callBack(const std::function<void()>& fn) {
    Asker* a = asker_;
    if (!a) {
        fn();
        return;
    }
    std::function<void()> ask = fn;
    std::unique_lock lock(a->mutex);
    a->asks.push_back(&ask);
    a->wake.notify_all();
    a->wake.wait(lock, [&] { return std::find(a->asks.begin(), a->asks.end(), &ask) == a->asks.end(); });
}

bool Device::create() {
    QRhi::Flags flags = software_ ? QRhi::PreferSoftwareRenderer : QRhi::Flags();
    const bool keep = keepsShaders(backend_);
    if (keep) flags |= QRhi::EnablePipelineCacheDataSave;
    switch (backend_) {
        case QRhi::OpenGLES2: {
            QRhiGles2InitParams params;
            params.fallbackSurface = fallback_;
            params.format = glFormat_;
            // Its textures shared with the OpenFX plug-ins' context (render/OfxGl.h): made sharing with that one where
            // it exists already (on its own, as before, where the two cannot share), and offered to it otherwise.
            const bool share = number_ == 0 && prefs::toggle(QStringLiteral("playback/gpuShare"));
            params.shareContext = share ? ofx::gl::context() : nullptr;
            rhi_ = QRhi::create(QRhi::OpenGLES2, &params, flags);
            if (!rhi_ && params.shareContext) {
                params.shareContext = nullptr;
                rhi_ = QRhi::create(QRhi::OpenGLES2, &params, flags);
            }
            if (const auto* native = rhi_ && share ? static_cast<const QRhiGles2NativeHandles*>(rhi_->nativeHandles()) : nullptr;
                native && native->context) {
                {
                    std::lock_guard lock(brokenMutex_);
                    glContext_ = native->context;
                }
                ofx::gl::shareWith(native->context);
            }
            break;
        }
#ifdef MONTAGE_GPU_VULKAN
        case QRhi::Vulkan: {
            QRhiVulkanInitParams params;
            params.inst = vulkan_;
            // (a further device on the GPU chosen for it: its physical device alone imported, its device made here)
            QRhiVulkanNativeHandles further;
            if (!shared_ && number_ > 0) further.physDev = furtherGpu();
            rhi_ = QRhi::create(QRhi::Vulkan, &params, flags, shared_ ? &vulkanImport_ : further.physDev ? &further : nullptr);
            break;
        }
#endif
#if defined(Q_OS_MACOS) || defined(Q_OS_IOS)
        case QRhi::Metal: {
            QRhiMetalInitParams params;
            rhi_ = QRhi::create(QRhi::Metal, &params, flags);
            break;
        }
#endif
#if defined(Q_OS_WIN)
        case QRhi::D3D11: {
            QRhiD3D11InitParams params;
            // On FFmpeg's D3D11VA device where it can be, so decoders' textures are on it (render/GpuHardware).
            if (!shared_ && shareD3D11_) shared_ = hw::sharedD3D11Device(&d3d11Import_);
            if (shared_) rhi_ = QRhi::create(QRhi::D3D11, &params, flags, &d3d11Import_);
            if (!rhi_) {
                av_buffer_unref(&shared_);
                shareD3D11_ = false;
                rhi_ = QRhi::create(QRhi::D3D11, &params, flags);
            }
            break;
        }
        case QRhi::D3D12: {
            QRhiD3D12InitParams params;
            rhi_ = QRhi::create(QRhi::D3D12, &params, flags);
            break;
        }
#endif
        default: break;
    }
    if (!rhi_) {
        problem_ = "no graphics device for the GPU compositor";
        return false;
    }
    const QString kept = keep && rhi_->isFeatureSupported(QRhi::PipelineCacheDataLoadSave) ? keptShaders(backend_) : QString();
    const QByteArray before = kept.isEmpty() ? QByteArray() : builtBefore(kept);
    if (!before.isEmpty()) rhi_->setPipelineCacheData(before);
    fromKept_ = !before.isEmpty();
    using T = QRhiTexture;
    if (!rhi_->isTextureFormatSupported(T::RGBA32F, T::RenderTarget) || !rhi_->isTextureFormatSupported(T::RG16) ||
        !rhi_->isTextureFormatSupported(T::R32F) ||
        !rhi_->isFeatureSupported(QRhi::ThreeDimensionalTextures)) {
        problem_ = "the graphics device lacks float render targets, 16-bit textures or 3D textures";
        return false;
    }
    planes_ = rhi_->isTextureFormatSupported(T::R8) && rhi_->isTextureFormatSupported(T::RG8) && rhi_->isTextureFormatSupported(T::R16) &&
              rhi_->isTextureFormatSupported(T::RG16);
    name_ = std::string(rhi_->backendName()) + ", " + rhi_->driverInfo().deviceName.toStdString();
    driver_ = rhi_->driverInfo();
    sampler_ = rhi_->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None, QRhiSampler::ClampToEdge,
                                QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    sampler_->create();
    linear_ = rhi_->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None, QRhiSampler::ClampToEdge,
                               QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    linear_->create();
#ifdef MONTAGE_WITH_GPU_SHADERS
    // (Metal: half floats, as Apple's GPUs filter 32-bit floats only on some devices and systems.)
    shaders_ = backend_ == QRhi::Metal ? rhi_->isTextureFormatSupported(T::RGBA16F) && rhi_->isTextureFormatSupported(T::R16F)
                                       : rhi_->isTextureFormatSupported(T::RGBA32F) && rhi_->isTextureFormatSupported(T::R32F);
#endif
    dummy2d_ = rhi_->newTexture(T::RGBA32F, QSize(1, 1));
    dummy3d_ = rhi_->newTexture(T::RGBA32F, 2, 2, 2, 1, T::ThreeDimensional);
    dummy16_ = rhi_->newTexture(T::RG16, QSize(2, 1));
    dummyR_ = rhi_->newTexture(T::R32F, QSize(1, 1));
    if (!dummy2d_->create() || !dummy3d_->create() || !dummy16_->create() || !dummyR_->create()) {
        problem_ = "the graphics device cannot make the compositor's textures";
        return false;
    }
    // One layout for every pipeline: uniforms at 0, textures at 1 to 5 (gpucolor.frag uses them all).
    using B = QRhiShaderResourceBinding;
    layout_ = rhi_->newShaderResourceBindings();
    QRhiBuffer* ub = rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kUniformBytes);
    ub->create();
    ubufs_.push_back(ub);
    layout_->setBindings({B::uniformBuffer(0, B::FragmentStage, ub), B::sampledTexture(1, B::FragmentStage, dummy2d_, sampler_),
                          B::sampledTexture(2, B::FragmentStage, dummy16_, sampler_), B::sampledTexture(3, B::FragmentStage, dummy3d_, sampler_),
                          B::sampledTexture(4, B::FragmentStage, dummy2d_, sampler_), B::sampledTexture(5, B::FragmentStage, dummyR_, sampler_)});
    layout_->create();
    // Render pass descriptors for float and 8-bit targets, from small targets of each.
    rpFloatTex_ = rhi_->newTexture(T::RGBA32F, QSize(1, 1), 1, T::RenderTarget);
    rp8Tex_ = rhi_->newTexture(T::RGBA8, QSize(1, 1), 1, T::RenderTarget);
    const Target* f = rpFloatTex_->create() ? target(rpFloatTex_) : nullptr;
    const Target* b = rp8Tex_->create() ? target(rp8Tex_) : nullptr;
    if (!f || !b) {
        problem_ = "the graphics device cannot draw into float textures";
        return false;
    }
    rpFloat_ = f->rp;
    rp8_ = b->rp;
    maxTexture_ = rhi_->resourceLimit(QRhi::TextureSizeMax);
    const QShader vert = shader(kQuadVertQsb, sizeof kQuadVertQsb);
    auto pipeline = [&](const unsigned char* frag, size_t size, QRhiRenderPassDescriptor* rp) -> QRhiGraphicsPipeline* {
        if (stop_ && *stop_) return nullptr;
        QRhiGraphicsPipeline* ps = rhi_->newGraphicsPipeline();
        ps->setTopology(QRhiGraphicsPipeline::Triangles);
        ps->setShaderStages({{QRhiShaderStage::Vertex, vert}, {QRhiShaderStage::Fragment, shader(frag, size)}});
        ps->setVertexInputLayout({});
        ps->setShaderResourceBindings(layout_);
        ps->setRenderPassDescriptor(rp);
        return ps->create() ? ps : (delete ps, nullptr);
    };
    colorPs_ = pipeline(kColorFragQsb, sizeof kColorFragQsb, rpFloat_);
    compositePs_ = pipeline(kCompositeFragQsb, sizeof kCompositeFragQsb, rpFloat_);
    outputPs_ = pipeline(kOutputFragQsb, sizeof kOutputFragQsb, rpFloat_);
    output8Ps_ = pipeline(kOutputFragQsb, sizeof kOutputFragQsb, rp8_);
    filterPs_ = pipeline(kFilterFragQsb, sizeof kFilterFragQsb, rpFloat_);
    effectsPs_ = pipeline(kEffectsFragQsb, sizeof kEffectsFragQsb, rpFloat_);
    mixPs_ = pipeline(kMixFragQsb, sizeof kMixFragQsb, rpFloat_);
    if (!colorPs_ || !compositePs_ || !outputPs_ || !output8Ps_ || !filterPs_ || !effectsPs_ || !mixPs_) {
        problem_ = stop_ && *stop_ ? "stopped" : "the graphics device cannot build the compositor's shaders";
        return false;
    }
    // Splats are sorted in compute passes and drawn as instances; without those the CPU draws them.
    {
        std::string noSplats;
        if (!rhi_->isFeatureSupported(QRhi::Compute)) noSplats = "the graphics device has no compute shaders (OpenGL below 4.3, or OpenGL ES below 3.1)";
        else if (!rhi_->isFeatureSupported(QRhi::Instancing)) noSplats = "the graphics device cannot draw instances";
        else if (!rhi_->isTextureFormatSupported(T::RGBA32F, T::RenderTarget)) noSplats = "the graphics device cannot blend into float textures";
        else if (!makeSplatPipelines()) noSplats = "the graphics device cannot build the splats' shaders";
        std::lock_guard lock(brokenMutex_);
        splats_ = noSplats.empty();
        noSplats_ = noSplats;
        computes_ = rhi_->isFeatureSupported(QRhi::Compute);
    }
    keptFile_ = kept, keptBytes_ = before.size();
    keepWhatIsBuilt();
    storageLimit_ = storageBufferLimit();
    // The texture budget: the Texture budget setting's megabytes (MONTAGE_GPU_MEMORY's when set), or half the card's
    // memory where the device tells it (the rest is the decoders', the display's and other programs'), never under 256 MB.
    {
        const int megabytes = prefs::whole(QStringLiteral("playback/gpuMemoryMb"));
        const bool set = megabytes > 0;
        const size_t card = set && megabytes > 0 ? 0 : cardMemory();
        ownBudget_ = set && megabytes > 0 ? size_t(megabytes) << 20 : card > 0 ? std::max(size_t(256) << 20, card / 2) : 0;
        if (logFallbacks()) {
            if (ownBudget_ == 0) std::fprintf(stderr, "montage gpu: no texture budget (the device does not say how much memory it has)\n");
            else if (card > 0)
                std::fprintf(stderr, "montage gpu: texture budget %zu MB (half the device's %zu MB)\n", size_t(ownBudget_ >> 20), card >> 20);
            else std::fprintf(stderr, "montage gpu: texture budget %zu MB (set)\n", size_t(ownBudget_ >> 20));
        }
    }
    if (stop_) return true;  // (prepare: it draws nothing)
    // Hardware frames: the decoders of the devices whose frames map into this one keep them in the device's memory.
    mapper_ = planes_ ? hw::Mapper::make(rhi_, shared_) : nullptr;
    announceMapped();
    return true;
}

// Keeps what the backend built, where that is more than is kept already (what it holds comes in no fixed order: as long as
// what was read, it is the same).
void Device::keepWhatIsBuilt() {
    if (keptFile_.isEmpty() || (stop_ && *stop_)) return;
    const QByteArray built = rhi_->pipelineCacheData();
    if (built.size() == keptBytes_) return;
    keptBytes_ = built.size();
    keepBuilt(keptFile_, built);
}

// Tells the decoders which devices' frames this one takes as they are (again after a frame that could not be mapped:
// a mapper may have given a kind up).
void Device::announceMapped() {
    const std::vector<AVHWDeviceType> types = mapper_ ? mapper_->types() : std::vector<AVHWDeviceType>{};
    std::string names;
    for (AVHWDeviceType t : types)
        if (const char* n = av_hwdevice_get_type_name(t)) names += (names.empty() ? "" : ", ") + std::string(n);
    {
        std::lock_guard lock(brokenMutex_);
        if (mappedNames_ == names && !names.empty()) return;
        mappedNames_ = names;
    }
    setHwFramesMapped(types);
}

bool Device::recover() {
    destroy();
    failed_ = false;
    if (!loseForGood.exchange(false) && create()) return true;
    destroy();  // (nothing half made left to draw with: frames go to the CPU)
    problem_ = "the graphics device was lost and could not be set up again";
    return false;
}

void Device::destroy() {
    if (mapper_) mapper_->endFrame();
    mapper_.reset();
    if (rhi_) setHwFramesMapped({});
    {
        std::lock_guard lock(brokenMutex_);
        mappedNames_.clear();
    }
    for (auto& [key, prog] : programs_) dropProgram(prog);
    programs_.clear();
    delete linear_, linear_ = nullptr;
    for (auto& [lut, t] : luts_) delete t.tex;
    luts_.clear();
    lutsNew_.clear();
    for (auto& [rows, t] : sharedTables_) delete t.tex;
    sharedTables_.clear();
    sharedTablesNew_.clear();
    for (auto& [tex, t] : targets_) delete t.rt, delete t.rp, delete t.keepRt, delete t.keepRp;
    targets_.clear();
    for (Pooled& p : pool_) delete p.tex;
    pool_.clear();
    heldBytes = peakBytes = tableBytes = 0;
    refused_ = 0;
    for (QRhiBuffer* b : ubufs_) delete b;
    ubufs_.clear();
    while (!splatSets_.empty()) dropSplatSet(splatSets_.size() - 1);
    delete netPs_, delete netLayout_;
    for (QRhiBuffer*& b : netDummy_) delete b, b = nullptr;
    netPs_ = nullptr, netLayout_ = nullptr;
    for (auto& [key, k] : netConstants_) delete k.buf;
    netConstants_.clear();
    for (QRhiBuffer* b : netUniforms_) delete b;
    netUniforms_.clear();
    delete sortPs_, delete splatPointPs_, delete sortLayout_, delete splatLayout_, delete splatDummy_, delete splatDummyPicture_;
    sortPs_ = nullptr, splatPointPs_ = nullptr, sortLayout_ = splatLayout_ = nullptr, splatDummy_ = nullptr, splatDummyPicture_ = nullptr;
    {
        std::lock_guard lock(brokenMutex_);
        splats_ = false;
        computes_ = false;  // (no device to run a network on until one is set up again)
    }
    delete colorPs_, delete compositePs_, delete outputPs_, delete output8Ps_, delete filterPs_, delete effectsPs_, delete mixPs_;
    colorPs_ = compositePs_ = outputPs_ = output8Ps_ = filterPs_ = effectsPs_ = mixPs_ = nullptr;
    rpFloat_ = rp8_ = nullptr;  // (the targets' own)
    delete layout_, layout_ = nullptr;
    delete dummy2d_, delete dummy3d_, delete dummy16_, delete dummyR_, delete rpFloatTex_, delete rp8Tex_;
    dummy2d_ = dummy3d_ = dummy16_ = dummyR_ = rpFloatTex_ = rp8Tex_ = nullptr;
    delete sampler_, sampler_ = nullptr;
    {
        // (The plug-ins' context is not made sharing with one that is going.)
        std::unique_lock lock(brokenMutex_);
        const bool offered = glContext_ != nullptr;
        glContext_ = nullptr;
        lock.unlock();
        if (offered) ofx::gl::shareWith(nullptr);
    }
    {
        // (On a shared device its queues are FFmpeg's too.)
        std::unique_lock<std::recursive_mutex> queues;
        if (shared_ && backend_ == QRhi::Vulkan) queues = std::unique_lock(vulkanQueueMutex());
        const bool d3d11 = shared_ && backend_ == QRhi::D3D11;
        if (d3d11) hw::lockSharedD3D11(true);
        delete rhi_, rhi_ = nullptr;
        if (d3d11) hw::lockSharedD3D11(false);
    }
}

QRhiTexture* Device::texture(QRhiTexture::Format format, int w, int h, bool isTarget) {
    for (Pooled& p : pool_)
        if (!p.used && p.target == isTarget && p.tex->format() == format && p.tex->pixelSize() == QSize(w, h)) {
            p.used = true;
            p.lastFrame = frameNo_;
            return p.tex;
        }
    const size_t bytes = size_t(w) * size_t(h) * texelBytes(format);
    if (const size_t most = textureBudget(); most > 0) {
        // Past the budget: the splats' buffers and textures kept from earlier frames that this one has not used go first
        // (no pass of this frame reads them), then the frame is given up, for the CPU.
        size_t now = held();
        for (size_t i = 0; now + bytes > most && i < splatSets_.size();)
            if (splatSets_[i].used) ++i;
            else now -= splatSets_[i].bytes, dropSplatSet(i);
        for (size_t i = 0; now + bytes > most && i < pool_.size();) {
            if (pool_[i].used || pool_[i].lastFrame >= frameNo_) {
                ++i;
                continue;
            }
            now -= pool_[i].bytes;
            dropPooled(i);
        }
        if (now + bytes > most) {
            overBudget = "it would hold " + std::to_string((now + bytes + (size_t(1) << 20) - 1) >> 20) + " MB of textures, over the budget of " +
                         std::to_string(most >> 20) + " MB";
            failed_ = true;
            return nullptr;
        }
    }
    QRhiTexture* t = rhi_->newTexture(format, QSize(w, h), 1, isTarget ? QRhiTexture::RenderTarget : QRhiTexture::Flags());
    if (!t->create()) {
        delete t;
        failed_ = true;
        return nullptr;
    }
    ++texturesMade;
    pool_.push_back({t, isTarget, true, frameNo_, bytes});
    countHeld();
    return t;
}

void Device::dropPooled(size_t i) {
    if (auto tg = targets_.find(pool_[i].tex); tg != targets_.end()) {
        delete tg->second.rt, delete tg->second.rp, delete tg->second.keepRt, delete tg->second.keepRp;
        targets_.erase(tg);
    }
    delete pool_[i].tex;
    pool_.erase(pool_.begin() + std::ptrdiff_t(i));
}

size_t Device::held() const {
    size_t bytes = 0;
    for (const Pooled& p : pool_) bytes += p.bytes;
    for (const auto& [lut, t] : luts_) bytes += bytesOf(t.tex);
    for (const auto& [rows, t] : sharedTables_) bytes += bytesOf(t.tex);
    for (const auto& [key, prog] : programs_)
        for (const auto& [tex, linear] : prog.textures) bytes += bytesOf(tex);
    for (const SplatBuffers& b : splatSets_) bytes += b.bytes;
    return bytes;  // (the one-texel stand-ins aside)
}

void Device::countHeld() {
    heldBytes = held();
    peakBytes = std::max(peakBytes, heldBytes);
    tableBytes = 0;
    for (const auto& [rows, t] : sharedTables_) tableBytes += bytesOf(t.tex);
}

size_t Device::cardMemory() const {
#ifdef MONTAGE_GPU_VULKAN
    if (backend_ == QRhi::Vulkan) {
        // (the heaps on the device itself; an integrated GPU's is its share of the computer's memory)
        const auto* native = static_cast<const QRhiVulkanNativeHandles*>(rhi_->nativeHandles());
        if (!native || !native->physDev || !vulkan_ || !vulkan_->functions()) return 0;
        VkPhysicalDeviceMemoryProperties props{};
        vulkan_->functions()->vkGetPhysicalDeviceMemoryProperties(native->physDev, &props);
        size_t local = 0;
        for (uint32_t i = 0; i < props.memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; ++i)
            if (props.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) local += size_t(props.memoryHeaps[i].size);
        return local;
    }
#endif
    if (backend_ == QRhi::OpenGLES2) {
        // (kilobytes: the card's memory in all, or the texture pool's free memory where only that is told; not asked of
        // a renderer on the CPU, which has none of its own: llvmpipe answers with a value it never set, hundreds of
        // gigabytes that change from run to run)
        if (onProcessor()) return 0;
        if (!rhi_->makeThreadLocalNativeContextCurrent()) return 0;
        QOpenGLContext* current = QOpenGLContext::currentContext();
        if (!current) return 0;
        GLint kb[4] = {};
        if (current->hasExtension(QByteArrayLiteral("GL_NVX_gpu_memory_info"))) current->functions()->glGetIntegerv(0x9048, kb);
        else if (current->hasExtension(QByteArrayLiteral("GL_ATI_meminfo"))) current->functions()->glGetIntegerv(0x87FC, kb);
        return kb[0] > 0 ? size_t(kb[0]) << 10 : 0;
    }
    return 0;
}

size_t Device::storageBufferLimit() const {
#ifdef MONTAGE_GPU_VULKAN
    if (backend_ == QRhi::Vulkan) {
        const auto* native = static_cast<const QRhiVulkanNativeHandles*>(rhi_->nativeHandles());
        if (!native || !native->physDev || !vulkan_ || !vulkan_->functions()) return 0;
        VkPhysicalDeviceProperties props{};
        vulkan_->functions()->vkGetPhysicalDeviceProperties(native->physDev, &props);
        return size_t(props.limits.maxStorageBufferRange);
    }
#endif
    if (backend_ == QRhi::OpenGLES2) {
        // (GL_MAX_SHADER_STORAGE_BLOCK_SIZE: at least 128 MB where there are compute shaders)
        if (!rhi_->isFeatureSupported(QRhi::Compute) || !rhi_->makeThreadLocalNativeContextCurrent()) return 0;
        QOpenGLContext* current = QOpenGLContext::currentContext();
        if (!current) return 0;
        GLint most = 0;
        current->functions()->glGetIntegerv(0x90DE, &most);
        return most > 0 ? size_t(most) : 0;
    }
#ifdef __APPLE__
    if (backend_ == QRhi::Metal) {
        // (a buffer may be read whole: what the device lets one hold, 256 MB at the least)
        const auto* native = static_cast<const QRhiMetalNativeHandles*>(rhi_->nativeHandles());
        if (!native || !native->dev) return 0;
        using Asked = unsigned long (*)(id, SEL);
        return size_t(reinterpret_cast<Asked>(objc_msgSend)(reinterpret_cast<id>(native->dev), sel_registerName("maxBufferLength")));
    }
#endif
#ifdef _WIN32
    // (Direct3D: a buffer read as bytes is seen through a view of at most 2^27 words, however large it could be made. What
    // the device makes may be less, Direct3D 11's down to 128 MB where the card has little memory of its own, but no more
    // than what is sure to be made is told: runNet says when one is not.)
    if (backend_ == QRhi::D3D11 || backend_ == QRhi::D3D12) return size_t(1) << 29;
#endif
    return 0;
}

void Device::release(QRhiTexture* tex) {
    for (Pooled& p : pool_)
        if (p.tex == tex) p.used = false;
}

Device::Target* Device::target(QRhiTexture* tex) {
    Target& t = targets_[tex];
    if (!t.rt) {
        t.tex = tex;
        t.rt = rhi_->newTextureRenderTarget({QRhiColorAttachment(tex)});
        t.rp = t.rt->newCompatibleRenderPassDescriptor();
        t.rt->setRenderPassDescriptor(t.rp);
        if (!t.rt->create()) {
            delete t.rt, delete t.rp;
            targets_.erase(tex);
            failed_ = true;
            return nullptr;
        }
    }
    return &t;
}

QRhiTexture* Device::lutTexture(const std::shared_ptr<const Lut3D>& lut, QRhiResourceUpdateBatch* u, QRhiTexture** table1d) {
    *table1d = dummy2d_;
    if (!lut || lut->size < 2) return dummy3d_;
    // Forget LUTs that are gone.
    for (auto it = luts_.begin(); it != luts_.end();)
        if (it->second.lut.expired()) {
            delete it->second.tex;
            it = luts_.erase(it);
        } else {
            ++it;
        }
    auto it = luts_.find(lut.get());
    if (it == luts_.end()) {
        const int n = lut->size;
        const size_t texels = lut->is1D ? size_t(n) : size_t(n) * n * n;
        std::vector<float> rgba(texels * 4, 1.0f);
        for (size_t i = 0; i < texels && i * 3 + 2 < lut->data.size(); ++i)
            for (int c = 0; c < 3; ++c) rgba[i * 4 + size_t(c)] = lut->data[i * 3 + size_t(c)];
        QRhiTexture* t = lut->is1D ? rhi_->newTexture(QRhiTexture::RGBA32F, QSize(n, 1))
                                   : rhi_->newTexture(QRhiTexture::RGBA32F, n, n, n, 1, QRhiTexture::ThreeDimensional);
        if (!t->create()) {
            delete t;
            return nullptr;
        }
        QVarLengthArray<QRhiTextureUploadEntry, 1> entries;
        const quint32 slice = quint32(size_t(n) * (lut->is1D ? 1 : size_t(n)) * 16);
        for (int z = 0; z < (lut->is1D ? 1 : n); ++z) {
            QRhiTextureSubresourceUploadDescription d(rgba.data() + size_t(z) * slice / 4, slice);
            entries.append(QRhiTextureUploadEntry(z, 0, d));
        }
        QRhiTextureUploadDescription desc;
        desc.setEntries(entries.cbegin(), entries.cend());
        u->uploadTexture(t, desc);
        it = luts_.emplace(lut.get(), LutTex{lut, t, lut->is1D}).first;
        lutsNew_.push_back(lut.get());
        countHeld();
    }
    it->second.lastFrame = frameNo_;
    if (it->second.is1D) {
        *table1d = it->second.tex;
        return dummy3d_;
    }
    return it->second.tex;
}

QRhiTexture* Device::sharedTable(const std::shared_ptr<const std::vector<float>>& rows, int width, QRhiResourceUpdateBatch* u) {
    for (auto it = sharedTables_.begin(); it != sharedTables_.end();)
        if (it->second.rows.expired()) {
            delete it->second.tex;
            it = sharedTables_.erase(it);
        } else {
            ++it;
        }
    if (auto it = sharedTables_.find(rows.get()); it != sharedTables_.end() && it->second.tex->pixelSize().width() == width) {
        it->second.lastFrame = frameNo_;
        return it->second.tex;
    }
    const int h = std::max(1, int(rows->size() / (size_t(width) * 4)));
    QRhiTexture* t = rhi_->newTexture(QRhiTexture::RGBA32F, QSize(width, h));
    if (!t->create()) {
        delete t;
        return nullptr;
    }
    QRhiTextureSubresourceUploadDescription d(rows->data(), quint32(size_t(width) * size_t(h) * 16));
    u->uploadTexture(t, QRhiTextureUploadEntry(0, 0, d));
    if (auto it = sharedTables_.find(rows.get()); it != sharedTables_.end()) delete it->second.tex, sharedTables_.erase(it);
    sharedTables_.emplace(rows.get(), SharedTex{rows, t, frameNo_});
    sharedTablesNew_.push_back(rows.get());
    countHeld();
    return t;
}

QRhiBuffer* Device::uniforms(QRhiResourceUpdateBatch* u, const float (&p)[64]) {
    if (ubufUsed_ >= ubufs_.size()) {
        QRhiBuffer* b = rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kUniformBytes);
        b->create();
        ubufs_.push_back(b);
    }
    QRhiBuffer* b = ubufs_[ubufUsed_++];
    u->updateDynamicBuffer(b, 0, kUniformBytes, p);
    return b;
}

void Device::pass(QRhiGraphicsPipeline* ps, QRhiTexture* into, QRhiResourceUpdateBatch* u,
                  const std::vector<std::pair<int, QRhiTexture*>>& textures, QRhiBuffer* ubuf, QRhiResourceUpdateBatch* after) {
    using B = QRhiShaderResourceBinding;
    QRhiTexture* bound[6] = {nullptr, dummy2d_, dummy16_, dummy3d_, dummy2d_, dummyR_};
    for (const auto& [binding, tex] : textures) bound[binding] = tex;
    QRhiShaderResourceBindings* srb = rhi_->newShaderResourceBindings();
    srb->setBindings({B::uniformBuffer(0, B::FragmentStage, ubuf), B::sampledTexture(1, B::FragmentStage, bound[1], sampler_),
                      B::sampledTexture(2, B::FragmentStage, bound[2], sampler_), B::sampledTexture(3, B::FragmentStage, bound[3], sampler_),
                      B::sampledTexture(4, B::FragmentStage, bound[4], sampler_), B::sampledTexture(5, B::FragmentStage, bound[5], sampler_)});
    srb->create();
    drawPass(ps, into, u, srb, after);
}

void Device::drawPass(QRhiGraphicsPipeline* ps, QRhiTexture* into, QRhiResourceUpdateBatch* u, QRhiShaderResourceBindings* srb,
                      QRhiResourceUpdateBatch* after) {
    frameSrbs_.push_back(srb);
    const Target* t = target(into);
    if (!t) {
        u->release();
        if (after) after->release();
        return;
    }
    cb_->beginPass(t->rt, Qt::transparent, {1.0f, 0}, u);
    cb_->setGraphicsPipeline(ps);
    const QSize size = into->pixelSize();
    cb_->setViewport({0, 0, float(size.width()), float(size.height())});
    cb_->setShaderResources(srb);
    cb_->draw(3);
    cb_->endPass(after);
}

void Device::dropProgram(Program& prog, bool later) {
    // (Later: mid-frame, where uploads to its textures may be waiting.)
    auto drop = [later](QRhiResource* r) {
        if (!r) return;
        if (later) r->deleteLater();
        else delete r;
    };
    drop(prog.ps);
    drop(prog.layout);
    for (auto& [tex, linear] : prog.textures) drop(tex);
    prog = {};
}

Device::Program* Device::program(const ShaderStep& step, QRhiResourceUpdateBatch* u) {
    if (auto it = programs_.find(step.key); it != programs_.end()) {
        it->second.lastFrame = frameNo_;
        return &it->second;
    }
    if (!takesShaders(step.key)) {
        failed_ = true;
        return nullptr;
    }
    auto broken = [&](const std::string& why) {
        {
            std::lock_guard lock(brokenMutex_);
            brokenPrograms_[step.key] = why;
        }
        if (logFallbacks()) std::fprintf(stderr, "montage gpu: shader %s: %s\n", step.key.c_str(), why.c_str());
        failed_ = true;
        return nullptr;
    };
#ifdef MONTAGE_WITH_GPU_SHADERS
    // The step's function on the picture's straight colour, premultiplied again (pixels without alpha left alone); or a
    // whole program as it is.
    const std::string source = step.whole ? "#version 440\n" + step.source : "#version 440\n"
                               "layout(location = 0) out vec4 fragColor;\n"
                               "layout(std140, binding = 0) uniform Params { vec4 montageValues[16]; };\n"
                               "layout(binding = 1) uniform sampler2D srcTex;\n" +
                               step.source +
                               "\nvoid main() {\n"
                               "    const vec4 px = texelFetch(srcTex, ivec2(gl_FragCoord.xy), 0);\n"
                               "    if (px.a <= 0.0) { fragColor = px; return; }\n"
                               "    const vec4 c = " + step.function + "(vec4(px.rgb * (1.0 / px.a), px.a));\n"
                               "    fragColor = vec4(c.rgb * px.a, px.a);\n"
                               "}\n";
    QShaderBaker baker;
    QList<QShaderBaker::GeneratedShader> targets;
    switch (backend_) {
        case QRhi::OpenGLES2: targets = {{QShader::GlslShader, QShaderVersion(330)}, {QShader::GlslShader, QShaderVersion(300, QShaderVersion::GlslEs)}}; break;
        case QRhi::Metal: targets = {{QShader::MslShader, QShaderVersion(12)}}; break;
        case QRhi::D3D11:
        case QRhi::D3D12: targets = {{QShader::HlslShader, QShaderVersion(50)}}; break;
        default: targets = {{QShader::SpirvShader, QShaderVersion(100)}}; break;
    }
    baker.setGeneratedShaders(targets);
    baker.setGeneratedShaderVariants({QShader::StandardShader});
    baker.setSourceString(QByteArray::fromStdString(source), QShader::FragmentStage);
    const QShader frag = baker.bake();
    ++shaderBuilds;
    if (!frag.isValid()) return broken("it does not compile: " + baker.errorMessage().toStdString());
    using T = QRhiTexture;
    using B = QRhiShaderResourceBinding;
    Program prog;
    prog.lastFrame = frameNo_;
    QVarLengthArray<QRhiShaderResourceBinding, 8> bindings = {B::uniformBuffer(0, B::FragmentStage, ubufs_.front())};
    for (int k = 0; k < (step.whole ? step.inputs : 1); ++k) bindings.append(B::sampledTexture(1 + k, B::FragmentStage, dummy2d_, sampler_));
    for (const ShaderStep::Texture& t : step.whole ? std::vector<ShaderStep::Texture>() : step.textures) {
        // (Metal: half floats for a table the device filters, as Apple's GPUs filter 32-bit floats only on some devices
        // and systems; tables the shader reads texel by texel, as OCIO's, keep 32-bit floats.)
        const bool half = backend_ == QRhi::Metal && t.linear;
        const bool threeD = t.depth > 0;
        const bool red = t.channels == 1 && !threeD;
        const T::Format format = red ? (half ? T::R16F : T::R32F) : half ? T::RGBA16F : T::RGBA32F;
        QRhiTexture* tex = threeD ? rhi_->newTexture(format, t.width, t.height, t.depth, 1, T::ThreeDimensional)
                                  : rhi_->newTexture(format, QSize(t.width, t.height));
        const size_t texels = size_t(t.width) * size_t(t.height) * size_t(threeD ? t.depth : 1);
        if (!tex->create() || t.values.size() < texels * size_t(t.channels)) {
            delete tex;
            dropProgram(prog, true);
            return broken("its textures cannot be made");
        }
        prog.textures.push_back({tex, t.linear});
        std::vector<float> texelsOut(red ? t.values : std::vector<float>(texels * 4, 1.0f));
        if (!red)
            for (size_t i = 0; i < texels; ++i)
                for (int c = 0; c < 3; ++c) texelsOut[i * 4 + size_t(c)] = t.values[i * size_t(t.channels) + size_t(t.channels == 1 ? 0 : c)];
        std::vector<qfloat16> halves(half ? texelsOut.size() : 0);
        if (half) qFloatToFloat16(halves.data(), texelsOut.data(), qsizetype(texelsOut.size()));
        const char* data = half ? reinterpret_cast<const char*>(halves.data()) : reinterpret_cast<const char*>(texelsOut.data());
        const quint32 bytes = quint32(texelsOut.size() * (half ? sizeof(qfloat16) : sizeof(float)));
        QVarLengthArray<QRhiTextureUploadEntry, 1> entries;
        const int slices = threeD ? t.depth : 1;
        for (int z = 0; z < slices; ++z) {
            QRhiTextureSubresourceUploadDescription d(data + size_t(z) * (bytes / quint32(slices)), bytes / quint32(slices));
            entries.append(QRhiTextureUploadEntry(z, 0, d));
        }
        QRhiTextureUploadDescription desc;
        desc.setEntries(entries.cbegin(), entries.cend());
        u->uploadTexture(tex, desc);
        bindings.append(B::sampledTexture(int(bindings.size()), B::FragmentStage, tex, t.linear ? linear_ : sampler_));
    }
    prog.layout = rhi_->newShaderResourceBindings();
    prog.layout->setBindings(bindings.cbegin(), bindings.cend());
    prog.ps = rhi_->newGraphicsPipeline();
    prog.ps->setTopology(QRhiGraphicsPipeline::Triangles);
    prog.ps->setShaderStages({{QRhiShaderStage::Vertex, shader(kQuadVertQsb, sizeof kQuadVertQsb)}, {QRhiShaderStage::Fragment, frag}});
    prog.ps->setVertexInputLayout({});
    prog.ps->setShaderResourceBindings(prog.layout);
    prog.ps->setRenderPassDescriptor(rpFloat_);
    if (!prog.layout->create() || !prog.ps->create()) {
        dropProgram(prog, true);
        return broken("its pipeline cannot be made");
    }
    programsNew_.push_back(step.key);
    return &(programs_[step.key] = prog);
#else
    (void)u;
    return broken("this build compiles no shaders");
#endif
}

// A layer's picture at its source size, through its colour steps (null when it could not be made). An adjustment
// layer's starts from `canvas`, which is never let go here.
QRhiTexture* Device::layer(const Layer& l, QRhiResourceUpdateBatch*& u, QRhiTexture* canvas) {
    using T = QRhiTexture;
    QRhiTexture* cur = nullptr;
    QRhiTexture* const pinned = l.canvas ? canvas : nullptr;
    float p[64] = {};
    // The input transform's LUT, for the steps that take a decoded frame in (gpucolor.frag's 0, 24 and 26).
    auto inputLut = [&](float* q, std::vector<std::pair<int, QRhiTexture*>>& textures) {
        QRhiTexture* table = nullptr;
        QRhiTexture* lut = lutTexture(l.input, u, &table);
        if (!lut) return false;
        if (l.input) {
            q[1] = float(l.input->size), q[2] = l.input->is1D ? 1 : 0, q[3] = 1;  // (clamped first, as convertColor does)
            for (int i = 0; i < 3; ++i) q[4 + i] = l.input->domainMin[i], q[8 + i] = l.input->domainMax[i];
            q[12] = 1, q[13] = 1;
        }
        textures.push_back({3, lut});
        if (l.input && l.input->is1D) textures.push_back({4, table});
        return true;
    };
    // The frame's source stage (gpucolor.frag's 27) on its straight colour `from`, w by h (or, `raw`, on mode 0's 16-bit
    // RGBA): what it makes, straight, or null.
    auto sourceStage = [&](QRhiTexture* from, bool raw, int w, int h) -> QRhiTexture* {
        QRhiTexture* to = texture(T::RGBA32F, w, h, true);
        if (!to) return nullptr;
        float q[64] = {};
        std::copy_n(l.sourceUniforms->data(), std::min<size_t>(64, l.sourceUniforms->size()), q);
        q[0] = 27, q[4] = raw ? 1 : 0;
        pass(colorPs_, to, u, {{raw ? 2 : 1, from}}, uniforms(u, q));
        u = rhi_->nextResourceUpdateBatch();
        return to;
    };
    if (l.canvas) {
        if (!canvas) return nullptr;
        cur = canvas;
    } else if (l.items) {
        // (its items drawn onto a picture of their own first: a compositing graph's node)
        cur = nested_ ? nested_(*l.items) : nullptr;
        if (!cur) return nullptr;
    } else if (l.program) {
        // (its program run over its inputs, each drawn onto a picture of its own first: a compositing graph's shader node)
        static const std::vector<Item> none;
        std::vector<QRhiTexture*> inputs;
        auto letGo = [&] {
            for (QRhiTexture* in : inputs) release(in);
        };
        for (const auto& list : l.programInputs) {
            QRhiTexture* in = nested_ ? nested_(list ? *list : none) : nullptr;
            if (!in) {
                letGo();
                return nullptr;
            }
            inputs.push_back(in);
        }
        Program* prog = program(*l.program, u);
        cur = prog ? texture(T::RGBA32F, frameSize_.width(), frameSize_.height(), true) : nullptr;
        if (!cur || int(inputs.size()) != l.program->inputs) {
            if (cur) release(cur);
            letGo();
            return nullptr;
        }
        using B = QRhiShaderResourceBinding;
        std::fill(p, p + 64, 0.0f);
        std::copy_n(l.programValues.begin(), std::min<size_t>(64, l.programValues.size()), p);
        QVarLengthArray<QRhiShaderResourceBinding, 9> bindings = {B::uniformBuffer(0, B::FragmentStage, uniforms(u, p))};
        for (size_t k = 0; k < inputs.size(); ++k) bindings.append(B::sampledTexture(int(1 + k), B::FragmentStage, inputs[k], sampler_));
        QRhiShaderResourceBindings* srb = rhi_->newShaderResourceBindings();
        srb->setBindings(bindings.cbegin(), bindings.cend());
        srb->create();
        drawPass(prog->ps, cur, u, srb);
        u = rhi_->nextResourceUpdateBatch();
        letGo();
    } else if (l.frame && l.frame->planes) {
        // Y′CbCr as decoded: each plane uploaded as it is (or, a hardware frame's, mapped from the decoding device's
        // memory: render/GpuHardware), converted (24), resampled to the frame's size where that differs (25 along
        // rows, then columns) and taken in as a decoded frame (24 itself, or 26).
        const YcbcrPlanes* inMemory = l.frame->planes.get();
        hw::Planes mapped;
        if (inMemory->hw) {
            std::string why;
            if (gRefuseHw) why = "refused (for testing)";
            else if (!mapper_) why = "this device maps no hardware frames";
            if (why.empty() && mapper_->map(*inMemory, cb_, mapped, &why)) {
                ++hwMapped;
                if (mapped.copied) ++hwGpuCopies;
                if (mapped.imported) ++hwImports;
                if (logFallbacks()) std::fprintf(stderr, "montage gpu: hardware frame %s\n", mapped.how.c_str());
            } else {
                // Copied back, as before (and counted there: media/HwAccel). (What a mapping made before it failed
                // is the mapper's, let go with the frame.)
                mapped = {};
                hwFallback = std::string("a hardware frame of ") + inMemory->hwType + " copied back: " + (why.empty() ? "it could not be mapped" : why);
                if (logFallbacks()) std::fprintf(stderr, "montage gpu: %s\n", hwFallback.c_str());
                if (mapper_) announceMapped();
                if (!(inMemory = planesInMemory(*inMemory))) return nullptr;
            }
        }
        const YcbcrPlanes& yc = *inMemory;
        const int W = l.frame->width, H = l.frame->height, cw = yc.chromaWidth(), ch = yc.chromaHeight();
        const T::Format one = yc.wide ? T::R16 : T::R8, two = yc.wide ? T::RG16 : T::RG8;
        const int sample = yc.wide ? 2 : 1;
        QRhiTexture* planes[3] = {};
        if (mapped.tex[0]) {
            std::copy(mapped.tex, mapped.tex + 3, planes);
        } else {
            planes[0] = texture(one, yc.width, yc.height, false);
            planes[1] = texture(yc.interleaved ? two : one, cw, ch, false);
            planes[2] = yc.interleaved ? nullptr : texture(one, cw, ch, false);
        }
        if (!planes[0] || !planes[1] || (!yc.interleaved && !planes[2])) return nullptr;
        for (int i = 0; i < 3 && !mapped.tex[0]; ++i) {
            if (!planes[i]) continue;
            const int pw = i ? cw : yc.width, ph = i ? ch : yc.height;
            const quint32 row = quint32(pw * sample * (i == 1 && yc.interleaved ? 2 : 1));
            QRhiTextureSubresourceUploadDescription d(yc.data[i], quint32(yc.stride[i]) * quint32(ph - 1) + row);
            d.setDataStride(quint32(yc.stride[i]));
            u->uploadTexture(planes[i], QRhiTextureUploadEntry(0, 0, d));
        }
        // (A 1D input transform's table would take the chroma's binding: it goes through 26.)
        // (Nor a source stage, which comes between.)
        const bool sized = W == yc.width && H == yc.height && !(l.input && l.input->is1D) && !l.sourceUniforms;
        QRhiTexture* made = texture(T::RGBA32F, yc.width, yc.height, true);
        if (!made) return nullptr;
        p[0] = 24;
        p[16] = float(yc.width), p[17] = float(yc.height), p[18] = float(cw), p[19] = float(ch);
        p[20] = float(1 << yc.log2ChromaW), p[21] = float(1 << yc.log2ChromaH), p[22] = yc.chromaX, p[23] = yc.chromaY;
        p[24] = yc.wide ? 65535.0f : 255.0f, p[25] = float(1 << yc.shift), p[26] = yc.interleaved ? 1 : 0, p[27] = float(yc.bits);
        const float top = float((1 << yc.bits) - 1), unit = float(1 << (yc.bits - 8));
        p[28] = yc.fullRange ? 0.0f : 16 * unit, p[29] = yc.fullRange ? top : 219 * unit;
        p[30] = yc.fullRange ? float(1 << (yc.bits - 1)) : 128 * unit, p[31] = yc.fullRange ? top : 224 * unit;
        p[32] = yc.kr, p[33] = yc.kb, p[34] = sized ? 1 : 0;
        std::vector<std::pair<int, QRhiTexture*>> textures = {{1, planes[0]}, {4, planes[1]}};
        if (planes[2]) textures.push_back({5, planes[2]});
        if (sized && !inputLut(p, textures)) return nullptr;
        pass(colorPs_, made, u, textures, uniforms(u, p));
        u = rhi_->nextResourceUpdateBatch();
        for (QRhiTexture* t : planes)
            if (t && !mapped.tex[0]) release(t);  // (mapped ones are the mapper's, until the frame ends)
        if (sized) {
            cur = made;
        } else {
            auto resample = [&](QRhiTexture* from, int n, int m, bool row) -> QRhiTexture* {
                const QSize size = from->pixelSize();
                QRhiTexture* to = texture(T::RGBA32F, row ? m : size.width(), row ? size.height() : m, true);
                if (!to) return nullptr;
                float q[64] = {};
                q[0] = 25, q[16] = float(n), q[17] = float(m), q[18] = row ? 1 : 0;
                pass(colorPs_, to, u, {{1, from}}, uniforms(u, q));
                u = rhi_->nextResourceUpdateBatch();
                release(from);
                return to;
            };
            if (W != yc.width && !(made = resample(made, yc.width, W, true))) return nullptr;
            if (H != yc.height && !(made = resample(made, yc.height, H, false))) return nullptr;
            if (l.sourceUniforms) {
                QRhiTexture* staged = sourceStage(made, false, W, H);
                release(made);
                if (!(made = staged)) return nullptr;
            }
            cur = texture(T::RGBA32F, W, H, true);
            if (!cur) return nullptr;
            std::fill(p, p + 64, 0.0f);
            p[0] = 26;
            textures = {{1, made}};
            if (!inputLut(p, textures)) return nullptr;
            pass(colorPs_, cur, u, textures, uniforms(u, p));
            u = rhi_->nextResourceUpdateBatch();
            release(made);
        }
    } else if (l.frame) {
        const int w = l.frame->width, h = l.frame->height;
        QRhiTexture* raw = texture(T::RG16, w * 2, h, false);
        cur = texture(T::RGBA32F, w, h, true);
        if (!raw || !cur) return nullptr;
        QRhiTextureSubresourceUploadDescription d(l.frame->px.data(), quint32(size_t(w) * h * 8));
        d.setDataStride(quint32(w) * 8);
        u->uploadTexture(raw, QRhiTextureUploadEntry(0, 0, d));
        // (through its source stage first, if any: unpacked straight by it, then taken in as 24's are, 26)
        QRhiTexture* staged = l.sourceUniforms ? sourceStage(raw, true, w, h) : nullptr;
        if (l.sourceUniforms && !staged) return nullptr;
        p[0] = staged ? 26 : 0;  // unpack
        std::vector<std::pair<int, QRhiTexture*>> textures = {{staged ? 1 : 2, staged ? staged : raw}};
        if (!inputLut(p, textures)) return nullptr;
        QRhiBuffer* ub = uniforms(u, p);
        pass(colorPs_, cur, u, textures, ub);
        u = rhi_->nextResourceUpdateBatch();
        release(raw);
        if (staged) release(staged);
    } else if (l.shapes) {
        // A Shape layer's paints, each pixel from its tile's commands in the table (render/ShapeRaster).
        const ShapeRaster& sr = *l.shapes;
        const int rows = int(sr.table.size() / (size_t(kShapeTableWidth) * 4));
        cur = texture(T::RGBA32F, sr.width, sr.height, true);
        QRhiTexture* table = rows > 0 ? texture(T::RGBA32F, kShapeTableWidth, rows, false) : nullptr;
        if (!cur || !table) {
            if (cur) release(cur);
            if (table) release(table);
            return nullptr;
        }
        QRhiTextureSubresourceUploadDescription d(sr.table.data(), quint32(sr.table.size() * sizeof(float)));
        u->uploadTexture(table, QRhiTextureUploadEntry(0, 0, d));
        p[0] = 56, p[4] = float(sr.tilesX);
        pass(filterPs_, cur, u, {{5, table}}, uniforms(u, p));
        u = rhi_->nextResourceUpdateBatch();
        release(table);
        ++filterPasses;
        ++shapeLayers;
    } else if (l.splats) {
        cur = splatLayer(*l.splats, u);
        if (!cur) return nullptr;
    } else {
        const int w = l.image.width, h = l.image.height;
        if (w <= 0 || h <= 0) return nullptr;
        cur = texture(T::RGBA32F, w, h, true);
        if (!cur) return nullptr;
        QRhiTextureSubresourceUploadDescription d(l.image.px.data(), quint32(size_t(w) * h * 16));
        u->uploadTexture(cur, QRhiTextureUploadEntry(0, 0, d));
    }
    std::vector<QRhiTexture*> marked;  // pictures kept for a Mix
    // A grade graph's slots, each let go after the last step that reads it.
    std::vector<QRhiTexture*> kept;
    std::vector<int> lastUse;
    for (size_t i = 0; i < l.ops.size(); ++i) {
        const ColorOp& op = l.ops[i];
        auto use = [&](int s, bool read) {
            if (s < 0) return;
            if (size_t(s) >= kept.size()) kept.resize(size_t(s) + 1, nullptr), lastUse.resize(size_t(s) + 1, -1);
            if (read) lastUse[size_t(s)] = int(i);
        };
        if (op.kind == ColorOp::Store) use(op.slot, false);
        if (op.kind == ColorOp::Load) use(op.slot, true);
        if (op.kind == ColorOp::Pass) {
            for (int k : op.in) use(k, true);
            use(op.out, false);
        }
    }
    auto keep = [&](QRhiTexture* t) {
        return t == pinned || std::find(marked.begin(), marked.end(), t) != marked.end() ||
               std::find(kept.begin(), kept.end(), t) != kept.end();
    };
    auto sweep = [&](size_t i) {
        for (size_t k = 0; k < kept.size(); ++k)
            if (kept[k] && lastUse[k] <= int(i)) {
                QRhiTexture* t = kept[k];
                kept[k] = nullptr;
                if (t != cur && !keep(t)) release(t);
            }
    };
    const QSize base = cur->pixelSize();
    ColorOp finished;  // (a step completed from the picture: ColorOp::prepare)
    for (size_t i = 0; i < l.ops.size(); ++i) {
        const ColorOp* step = &l.ops[i];
        if (step->prepare) {
            // The picture the step's mask or plate belongs to, read back now (the work so far waited for) and given
            // to the step's own code on the thread that asked for the frame.
            QRhiTexture* from = cur;
            if (step->kind == ColorOp::Mix) {
                if (marked.empty()) return nullptr;
                from = marked.back();
            }
            Image picture;
            if (!readPicture(from, u, picture)) return nullptr;
            finished = *step;
            finished.prepare = nullptr;
            bool ok = false;
            callBack([&] { ok = step->prepare(picture, finished); });
            if (!ok) {
                failed_ = true;
                return nullptr;
            }
            ++pictureReadBacks;
            step = &finished;
        }
        const ColorOp& op = *step;
        if (op.kind == ColorOp::Mark) {
            marked.push_back(cur);
            continue;
        }
        if (op.kind == ColorOp::Store || op.kind == ColorOp::Load) {
            if (op.kind == ColorOp::Store) {
                kept[size_t(op.slot)] = cur;
            } else {
                QRhiTexture* t = kept[size_t(op.slot)];
                if (!t) return nullptr;
                if (!keep(cur)) release(cur);
                cur = t;
            }
            sweep(i);
            continue;
        }
        if (op.kind == ColorOp::Pass) {
            QRhiTexture* made = texture(T::RGBA32F, base.width(), base.height(), true);
            if (!made) return nullptr;
            std::fill(p, p + 64, 0.0f);
            p[0] = float(op.passMode);
            std::copy(op.params, op.params + 32, p + 4);
            std::vector<std::pair<int, QRhiTexture*>> textures;
            const int binding[3] = {1, 4, 5};
            for (int k = 0; k < 3; ++k)
                if (op.in[k] >= 0) {
                    if (!kept[size_t(op.in[k])]) return nullptr;
                    textures.push_back({binding[k], kept[size_t(op.in[k])]});
                }
            QRhiTexture* m = nullptr;  // (a node's drawn shape)
            if (op.masked) {
                std::copy(op.maskParams, op.maskParams + 12, p + 52);
                if (!op.mask.empty() && op.in[2] < 0) {
                    if (op.mask.size() != size_t(base.width()) * size_t(base.height())) return nullptr;
                    m = texture(T::R32F, base.width(), base.height(), false);
                    if (!m) return nullptr;
                    QRhiTextureSubresourceUploadDescription d(op.mask.data(), quint32(op.mask.size() * sizeof(float)));
                    u->uploadTexture(m, QRhiTextureUploadEntry(0, 0, d));
                    textures.push_back({5, m});
                }
            }
            QRhiBuffer* ub = uniforms(u, p);
            pass(colorPs_, made, u, textures, ub);
            u = rhi_->nextResourceUpdateBatch();
            if (m) release(m);
            kept[size_t(op.out)] = made;
            sweep(i);
            continue;
        }
        const QSize size = cur->pixelSize();
        if (op.kind == ColorOp::Texture) {
            QRhiTexture* made = texture(T::RGBA32F, size.width(), size.height(), true);
            if (!made) return nullptr;
            if (!external(op.textureStep.get(), {cur}, made, u)) {
                release(made);
                return nullptr;
            }
            if (!keep(cur)) release(cur);
            cur = made;
            continue;
        }
        if (op.kind == ColorOp::Filter) {
            // Each pass on what the one before made, beside the picture the filter began with (and what earlier passes
            // kept in the filter's slots).
            QRhiTexture* at = cur;
            std::vector<QRhiTexture*> saved;
            auto slotted = [&](QRhiTexture* t) { return std::find(saved.begin(), saved.end(), t) != saved.end(); };
            auto letGo = [&](QRhiTexture* t) {
                if (t && t != cur && !slotted(t)) release(t);
            };
            auto slotAt = [&](int i) { return i >= 0 && size_t(i) < saved.size() ? saved[size_t(i)] : nullptr; };
            bool failed = false;
            std::vector<float> flags;  // (read back from a pass that makes them)
            for (const ColorOp::FilterPass& fp : op.passes) {
                if (fp.when >= 0 && size_t(fp.when) < flags.size() && flags[size_t(fp.when)] == 0) continue;
                QRhiTexture* made = texture(T::RGBA32F, fp.width > 0 ? fp.width : size.width(), fp.height > 0 ? fp.height : size.height(), true);
                if (!made) {
                    failed = true;
                    break;
                }
                std::fill(p, p + 64, 0.0f);
                p[0] = float(fp.mode);
                std::copy(fp.params, fp.params + 60, p + 4);
                QRhiTexture* table = nullptr;
                QRhiTexture* kept = nullptr;  // (a shared table, held on the GPU)
                const std::vector<float>& rowsOf = fp.sharedTable ? *fp.sharedTable : fp.table;
                if (fp.sharedTable && fp.tableWidth > 0 && !rowsOf.empty()) {
                    kept = sharedTable(fp.sharedTable, fp.tableWidth, u);
                    if (!kept) {
                        release(made);
                        failed = true;
                        break;
                    }
                } else if (fp.tableWidth > 0 && !rowsOf.empty()) {
                    const int rows = int(rowsOf.size() / (size_t(fp.tableWidth) * 4));
                    table = texture(T::RGBA32F, fp.tableWidth, std::max(1, rows), false);
                    if (!table) {
                        release(made);
                        failed = true;
                        break;
                    }
                    QRhiTextureSubresourceUploadDescription d(rowsOf.data(), quint32(rowsOf.size() * sizeof(float)));
                    u->uploadTexture(table, QRhiTextureUploadEntry(0, 0, d));
                }
                std::vector<std::pair<int, QRhiTexture*>> bound = {{1, at}, {4, cur}};
                if (QRhiTexture* t = slotAt(fp.extra)) bound.push_back({2, t});
                if (QRhiTexture* t = table ? table : kept ? kept : slotAt(fp.tableSlot)) bound.push_back({5, t});
                pass(fp.mode >= 73 ? effectsPs_ : filterPs_, made, u, bound, uniforms(u, p));
                u = rhi_->nextResourceUpdateBatch();
                if (table) release(table);
                ++filterPasses;
                if (fp.flags) {
                    // (read back now, the work so far waited for: a small texture)
                    QRhiReadbackResult read;
                    QRhiResourceUpdateBatch* rb = rhi_->nextResourceUpdateBatch();
                    rb->readBackTexture({made}, &read);
                    cb_->resourceUpdate(rb);
                    finishWork();
                    const size_t n = size_t(made->pixelSize().width()) * size_t(made->pixelSize().height());
                    flags.clear();
                    if (size_t(read.data.size()) >= n * 16) {
                        flags.resize(n);
                        for (size_t i = 0; i < n; ++i) std::memcpy(&flags[i], read.data.constData() + i * 16, sizeof(float));
                    }
                }
                if (fp.save >= 0) {
                    if (saved.size() <= size_t(fp.save)) saved.resize(size_t(fp.save) + 1, nullptr);
                    QRhiTexture* old = saved[size_t(fp.save)];
                    saved[size_t(fp.save)] = made;
                    if (old != at) letGo(old);
                }
                letGo(at);
                at = made;
            }
            for (QRhiTexture*& t : saved)
                if (t != at) {
                    QRhiTexture* s = t;
                    t = nullptr;
                    letGo(s);
                }
            if (failed) {
                letGo(at);
                return nullptr;
            }
            if (at != cur) {
                if (!keep(cur)) release(cur);
                cur = at;
            }
            continue;
        }
        QRhiTexture* next = texture(T::RGBA32F, size.width(), size.height(), true);
        if (!next) return nullptr;
        if (op.kind == ColorOp::Shader) {
            Program* prog = op.shader ? program(*op.shader, u) : nullptr;
            if (!prog) return nullptr;
            using B = QRhiShaderResourceBinding;
            std::fill(p, p + 64, 0.0f);
            std::copy_n(op.values.begin(), std::min<size_t>(64, op.values.size()), p);  // (its dynamic properties)
            QVarLengthArray<QRhiShaderResourceBinding, 8> bindings = {B::uniformBuffer(0, B::FragmentStage, uniforms(u, p)),
                                                                      B::sampledTexture(1, B::FragmentStage, cur, sampler_)};
            for (const auto& [tex, linear] : prog->textures)
                bindings.append(B::sampledTexture(int(bindings.size()), B::FragmentStage, tex, linear ? linear_ : sampler_));
            QRhiShaderResourceBindings* srb = rhi_->newShaderResourceBindings();
            srb->setBindings(bindings.cbegin(), bindings.cend());
            srb->create();
            drawPass(prog->ps, next, u, srb);
            u = rhi_->nextResourceUpdateBatch();
            if (!keep(cur)) release(cur);
            cur = next;
            continue;
        }
        std::fill(p, p + 64, 0.0f);
        std::vector<std::pair<int, QRhiTexture*>> textures = {{1, cur}};
        QRhiTexture* input = nullptr;  // (a Mix's: the picture marked)
        if (op.kind == ColorOp::Mix) {
            if (marked.empty()) return nullptr;
            input = marked.back();
            marked.pop_back();
            p[0] = 10;
            textures = {{1, input}, {4, cur}};
        } else if (op.kind == ColorOp::Lut) {
            QRhiTexture* table = nullptr;
            QRhiTexture* lut = lutTexture(op.lut, u, &table);
            if (!lut || !op.lut) return nullptr;
            p[0] = 1, p[1] = float(op.lut->size), p[2] = op.lut->is1D ? 1 : 0, p[3] = op.clampFirst ? 1 : 0;
            for (int i = 0; i < 3; ++i) p[4 + i] = op.lut->domainMin[i], p[8 + i] = op.lut->domainMax[i];
            p[12] = op.strength;
            textures.push_back({3, lut});
            textures.push_back({4, table});
        } else if (op.kind != ColorOp::Mix) {
            // (gpucolor.frag's modes: Color Correct 2 ... Levels 9; the keyers 18 to 20; a cut by the mask 28)
            p[0] = op.kind == ColorOp::Cut         ? 28.0f
                   : op.kind >= ColorOp::ChromaKey ? float(18 + int(op.kind) - int(ColorOp::ChromaKey))
                                                   : float(int(op.kind) + 1);
            std::copy(op.params, op.params + 32, p + 4);  // from p[1]
            const int rows = op.tableWidth > 0 ? int(op.table.size() / (size_t(op.tableWidth) * 4)) : 0;
            if (rows > 0) {
                QRhiTexture* table = texture(T::RGBA32F, op.tableWidth, rows, false);
                if (!table) return nullptr;
                QRhiTextureSubresourceUploadDescription d(op.table.data(), quint32(op.table.size() * sizeof(float)));
                u->uploadTexture(table, QRhiTextureUploadEntry(0, 0, d));
                textures.push_back({4, table});
            }
        }
        QRhiTexture* plate = nullptr;  // (a ScreenKey's clean plate, read as src16)
        if (op.kind == ColorOp::ScreenKey && !op.plate.empty()) {
            if (op.plate.size() != size_t(size.width()) * size_t(size.height()) * 4) return nullptr;
            plate = texture(T::RGBA32F, size.width(), size.height(), false);
            if (!plate) return nullptr;
            QRhiTextureSubresourceUploadDescription d(op.plate.data(), quint32(op.plate.size() * sizeof(float)));
            u->uploadTexture(plate, QRhiTextureUploadEntry(0, 0, d));
            textures.push_back({2, plate});
        }
        if (op.kind == ColorOp::ScreenKey && (op.params[10] != 0 || op.params[11] != 0)) {
            // Its matte first, shrunk or grown and softened as render/Processing's screenKey does (gpucolor.frag's
            // 21 to 23), then read from the table.
            QRhiTexture* matte = texture(T::RGBA32F, size.width(), size.height(), true);
            if (!matte) return nullptr;
            float q[64] = {};
            std::copy(p, p + 64, q);
            q[0] = 21;
            if (plate) pass(colorPs_, matte, u, {{1, cur}, {2, plate}}, uniforms(u, q));
            else pass(colorPs_, matte, u, {{1, cur}}, uniforms(u, q));
            u = rhi_->nextResourceUpdateBatch();
            auto step = [&](int mode, int radius, bool maximum, bool column) {
                QRhiTexture* made = texture(T::RGBA32F, size.width(), size.height(), true);
                if (!made) return false;
                std::fill(q, q + 64, 0.0f);
                q[0] = float(mode), q[4] = float(radius), q[5] = maximum ? 1 : 0, q[6] = column ? 1 : 0;
                pass(colorPs_, made, u, {{1, matte}}, uniforms(u, q));
                u = rhi_->nextResourceUpdateBatch();
                release(matte);
                matte = made;
                return true;
            };
            const int shrink = int(op.params[10]), blur = int(op.params[11]);
            bool made = true;
            if (shrink != 0) made = step(22, std::abs(shrink), shrink < 0, false) && step(22, std::abs(shrink), shrink < 0, true);
            for (int k = 0; made && blur > 0 && k < 3; ++k) made = step(23, blur, false, false) && step(23, blur, false, true);
            if (!made) {
                release(matte);
                return nullptr;
            }
            textures.push_back({4, matte});  // (let go after the pass, as tables are)
        }
        if (op.masked) {
            p[48] = 1;  // p[12].x
            std::copy(op.maskParams, op.maskParams + 12, p + 52);
            if (!op.mask.empty()) {
                if (op.mask.size() != size_t(size.width()) * size_t(size.height())) return nullptr;
                QRhiTexture* m = texture(T::R32F, size.width(), size.height(), false);
                if (!m) return nullptr;
                QRhiTextureSubresourceUploadDescription d(op.mask.data(), quint32(op.mask.size() * sizeof(float)));
                u->uploadTexture(m, QRhiTextureUploadEntry(0, 0, d));
                textures.push_back({5, m});
            }
        }
        QRhiBuffer* ub = uniforms(u, p);
        pass(colorPs_, next, u, textures, ub);
        u = rhi_->nextResourceUpdateBatch();
        if (!keep(cur)) release(cur);
        if (input && !keep(input)) release(input);
        for (const auto& [binding, tex] : textures)
            if ((binding == 4 && op.kind != ColorOp::Lut && op.kind != ColorOp::Mix) || binding == 5 || tex == plate) release(tex);
        cur = next;
    }
    for (QRhiTexture* t : kept)
        if (t && t != cur && t != pinned) release(t);
    return cur;
}

// A texture of the frame's read back as a picture, what is recorded so far run first.
bool Device::makeSplatPipelines() {
    using B = QRhiShaderResourceBinding;
    splatDummy_ = rhi_->newBuffer(QRhiBuffer::Static, QRhiBuffer::StorageBuffer, 256);
    if (!splatDummy_->create()) return false;
    QRhiBuffer* d = splatDummy_;
    splatDummyPicture_ = rhi_->newTexture(QRhiTexture::RGBA32F, QSize(1, 1), 1, QRhiTexture::UsedWithLoadStore);
    if (!splatDummyPicture_->create()) return false;
    const auto C = B::ComputeStage;
    sortLayout_ = rhi_->newShaderResourceBindings();
    sortLayout_->setBindings({B::uniformBuffer(0, C, ubufs_[0]), B::bufferLoad(1, C, d), B::bufferStore(2, C, d), B::bufferLoadStore(3, C, d),
                              B::bufferLoadStore(4, C, d), B::bufferLoad(5, C, d), B::bufferLoadStore(6, C, d), B::bufferLoad(7, C, d),
                              B::imageStore(8, C, splatDummyPicture_, 0)});
    if (!sortLayout_->create()) return false;
    sortPs_ = rhi_->newComputePipeline();
    sortPs_->setShaderStage({QRhiShaderStage::Compute, shader(kSplatsortCompQsb, sizeof kSplatsortCompQsb)});
    sortPs_->setShaderResourceBindings(sortLayout_);
    if (!sortPs_->create()) return false;
    splatLayout_ = rhi_->newShaderResourceBindings();
    splatLayout_->setBindings({B::uniformBuffer(0, B::VertexStage | B::FragmentStage, ubufs_[0])});
    if (!splatLayout_->create()) return false;
    // (each splat an instance: its 3 texels of 16 bytes)
    QRhiVertexInputLayout input;
    input.setBindings({QRhiVertexInputBinding(48, QRhiVertexInputBinding::PerInstance)});
    input.setAttributes({QRhiVertexInputAttribute(0, 0, QRhiVertexInputAttribute::Float4, 0), QRhiVertexInputAttribute(0, 2, QRhiVertexInputAttribute::Float4, 32)});
    QRhiGraphicsPipeline* ps = rhi_->newGraphicsPipeline();
    ps->setTopology(QRhiGraphicsPipeline::Triangles);
    ps->setShaderStages({{QRhiShaderStage::Vertex, shader(kSplatVertQsb, sizeof kSplatVertQsb)},
                         {QRhiShaderStage::Fragment, shader(kSplatFragQsb, sizeof kSplatFragQsb)}});
    ps->setVertexInputLayout(input);
    ps->setShaderResourceBindings(splatLayout_);
    ps->setRenderPassDescriptor(rpFloat_);
    if (!ps->create()) {
        delete ps;
        return false;
    }
    splatPointPs_ = ps;
    return true;
}

bool Device::runNet(const NetProgram& program, const std::vector<std::pair<int, const float*>>& inputs,
                    const std::vector<std::pair<int, float*>>& outputs, std::string& why, bool& room) {
    using B = QRhiShaderResourceBinding;
    const auto C = B::ComputeStage;
    // A device lost (between frames, or for a test) is set up again first, as a frame does; one that could not be
    // has nothing to run on.
    if (rhi_ && (lose.exchange(false) || rhi_->isDeviceLost())) recover();
    if (!rhi_) {
        why = problem_.empty() ? "the graphics device was lost" : problem_;
        return false;
    }
    if (!runsNets()) {
        why = "the graphics device has no compute shaders (OpenGL below 4.3, or OpenGL ES below 3.1)";
        return false;
    }
    if (!netPs_) {
        // (one for each binding: Direct3D 11 writes to a buffer through one binding at a time, and Qt binds even those a
        // shader only reads for writing, so a buffer in two of them reads as nothing in one)
        for (QRhiBuffer*& b : netDummy_) {
            if (b) continue;
            b = rhi_->newBuffer(QRhiBuffer::Static, QRhiBuffer::StorageBuffer, 256);
            if (!b->create()) {
                delete b, b = nullptr;
                why = "the graphics device could not make a buffer";
                return false;
            }
        }
        if (ubufs_.empty()) {
            QRhiBuffer* b = rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kUniformBytes);
            b->create();
            ubufs_.push_back(b);
        }
        netLayout_ = rhi_->newShaderResourceBindings();
        netLayout_->setBindings({B::uniformBuffer(0, C, ubufs_[0]), B::bufferLoad(1, C, netDummy_[0]), B::bufferLoad(2, C, netDummy_[1]),
                                 B::bufferLoad(3, C, netDummy_[2]), B::bufferStore(4, C, netDummy_[3])});
        netPs_ = rhi_->newComputePipeline();
        netPs_->setShaderStage({QRhiShaderStage::Compute, shader(kNetCompQsb, sizeof kNetCompQsb)});
        netPs_->setShaderResourceBindings(netLayout_);
        if (!netLayout_->create() || !netPs_->create()) {
            delete netPs_, delete netLayout_;
            netPs_ = nullptr, netLayout_ = nullptr;
            why = "the graphics device cannot build the network's shader";
            return false;
        }
        keepWhatIsBuilt();  // (built at the first network, not as the device started: kept for the next start all the same)
    }
    const size_t constants = program.constants.size(), count = constants + program.buffers.size();
    for (const NetStep& st : program.steps) {
        bool fits = st.out >= int(constants) && st.out < int(count);
        for (int k : {st.a, st.b, st.c}) fits = fits && k >= -1 && k < int(count) && k != st.out;
        if (!fits) {
            why = "a step names a buffer the program does not have, or reads the one it writes";
            return false;
        }
        // (nor one buffer twice, which Direct3D 11 would read as nothing in one of the two; the same constant listed
        // twice is one buffer)
        auto same = [&](int j, int k) {
            return j >= 0 && k >= 0 && (j == k || (j < int(constants) && k < int(constants) && program.constants[size_t(j)] == program.constants[size_t(k)]));
        };
        if (same(st.a, st.b) || same(st.a, st.c) || same(st.b, st.c)) {
            why = "a step reads one buffer through two bindings";
            return false;
        }
    }
    for (const auto& [k, p] : inputs)
        if (k < int(constants) || k >= int(count) || !p) {
            why = "an input names a buffer the program does not have";
            return false;
        }
    for (const auto& [k, p] : outputs)
        if (k < int(constants) || k >= int(count) || !p) {
            why = "an output names a buffer the program does not have";
            return false;
        }
    // The constants on the device: kept from an earlier run while their vectors live, else uploaded now.
    for (auto it = netConstants_.begin(); it != netConstants_.end();)
        if (it->second.values.expired()) {
            delete it->second.buf;
            it = netConstants_.erase(it);
        } else {
            ++it;
        }
    // A buffer a step binds is no larger than the device lets a shader read (past it, what the shader reads is not
    // the buffer's): a network that needs a larger one is not run here.
    const size_t limit = storageLimit();
    size_t overLimit = 0;
    std::vector<QRhiBuffer*> bufs(count, nullptr), made;
    std::vector<std::pair<QRhiBuffer*, const std::vector<float>*>> uploads;
    // (constants uploaded for the first time: kept for later runs only once this one has run, as until then nothing
    // says their numbers reached the device)
    std::vector<std::pair<const std::vector<float>*, NetConstant>> fresh;
    auto newBuffer = [&](size_t floats) -> QRhiBuffer* {
        const size_t bytes = std::max<size_t>(16, (floats * 4 + 15) / 16 * 16);
        if (bytes > size_t(std::numeric_limits<quint32>::max()) || (limit > 0 && floats * 4 > limit)) {
            overLimit = floats * 4;
            room = false;
            return nullptr;
        }
        QRhiBuffer* b = rhi_->newBuffer(QRhiBuffer::Static, QRhiBuffer::StorageBuffer, quint32(bytes));
        if ((gRefusedOver > 0 && bytes > gRefusedOver) || !b->create()) {
            delete b;
            room = false;
            return nullptr;
        }
        return b;
    };
    auto cleanup = [&] {
        for (QRhiBuffer* b : made) delete b;
        for (QRhiShaderResourceBindings* srb : frameSrbs_) delete srb;
        frameSrbs_.clear();
        ubufUsed_ = 0;
    };
    auto failed = [&](const char* what) {
        cleanup();
        for (auto& [key, k] : fresh) delete k.buf;
        why = what;
        if (overLimit > 0) {
            auto size = [](size_t bytes) { return bytes >= (1 << 20) ? std::to_string(bytes >> 20) + " MB" : std::to_string(bytes >> 10) + " KB"; };
            why = "a buffer of the network (" + size(overLimit) + ") is larger than the graphics device lets a shader read (" +
                  (limit > 0 ? size(limit) : std::string("4 GB")) + ")";
        }
        return false;
    };
    for (size_t k = 0; k < constants; ++k) {
        const auto& v = program.constants[k];
        if (!v) return failed("a constant of the program is missing");
        auto it = netConstants_.find(v.get());
        if (it != netConstants_.end() && it->second.values.lock() == v) {
            bufs[k] = it->second.buf;
            continue;
        }
        if (it != netConstants_.end()) delete it->second.buf, netConstants_.erase(it);
        const auto twice = std::find_if(fresh.begin(), fresh.end(), [&](const auto& f) { return f.first == v.get(); });
        if (twice != fresh.end()) {
            bufs[k] = twice->second.buf;
            continue;
        }
        QRhiBuffer* b = newBuffer(v->size());
        if (!b) return failed("the graphics device could not hold the network's weights");
        fresh.push_back({v.get(), {v, b}});
        bufs[k] = b;
        if (!v->empty()) uploads.push_back({b, v.get()});
    }
    for (size_t k = constants; k < count; ++k) {
        QRhiBuffer* b = newBuffer(program.buffers[k - constants]);
        if (!b) return failed("the graphics device could not hold the network's working buffers");
        made.push_back(b);
        bufs[k] = b;
    }
    QRhi::FrameOpResult begun = rhi_->beginOffscreenFrame(&cb_);
    if (begun != QRhi::FrameOpSuccess) return failed("the graphics device could not begin work");
    QRhiResourceUpdateBatch* u = rhi_->nextResourceUpdateBatch();
    for (const auto& [b, v] : uploads) u->uploadStaticBuffer(b, 0, quint32(v->size() * 4), v->data());
    for (const auto& [k, p] : inputs) u->uploadStaticBuffer(bufs[size_t(k)], 0, quint32(program.buffers[size_t(k) - constants] * 4), p);
    // (a pass each step: a buffer is read or written within a pass, not both)
    for (const NetStep& st : program.steps) {
        if (st.threads == 0) continue;
        float q[64];
        std::copy(std::begin(st.p), std::end(st.p), q);
        const size_t groups = (st.threads + 63) / 64;
        const int gx = int(std::min<size_t>(groups, 32768)), gy = int((groups + size_t(gx) - 1) / size_t(gx));
        q[0] = NetStep::whole(st.op), q[1] = NetStep::whole(int(st.threads)), q[2] = NetStep::whole(gx * 64);
        QRhiBuffer* ub = uniforms(u, q);
        auto in = [&](int k, int slot) { return k >= 0 ? bufs[size_t(k)] : netDummy_[slot]; };
        QRhiShaderResourceBindings* srb = rhi_->newShaderResourceBindings();
        srb->setBindings({B::uniformBuffer(0, C, ub), B::bufferLoad(1, C, in(st.a, 0)), B::bufferLoad(2, C, in(st.b, 1)),
                          B::bufferLoad(3, C, in(st.c, 2)), B::bufferStore(4, C, bufs[size_t(st.out)])});
        srb->create();
        frameSrbs_.push_back(srb);
        cb_->beginComputePass(u);
        cb_->setComputePipeline(netPs_);
        cb_->setShaderResources(srb);
        cb_->dispatch(gx, gy, 1);
        cb_->endComputePass();
        u = rhi_->nextResourceUpdateBatch();
    }
    std::vector<QRhiReadbackResult> reads(outputs.size());
    for (size_t k = 0; k < outputs.size(); ++k) {
        const size_t floats = program.buffers[size_t(outputs[k].first) - constants];
        u->readBackBuffer(bufs[size_t(outputs[k].first)], 0, quint32(floats * 4), &reads[k]);
    }
    cb_->resourceUpdate(u);
    const bool ended = rhi_->endOffscreenFrame() == QRhi::FrameOpSuccess;  // (an offscreen frame waits for the GPU)
    if (!ended) return failed("the graphics device failed running the network");
    cleanup();
    for (auto& [key, k] : fresh) netConstants_[key] = std::move(k);
    for (size_t k = 0; k < outputs.size(); ++k) {
        const size_t floats = program.buffers[size_t(outputs[k].first) - constants];
        if (size_t(reads[k].data.size()) < floats * 4) {
            why = "the network's output could not be read back";
            return false;
        }
        std::memcpy(outputs[k].second, reads[k].data.constData(), floats * 4);
    }
    return true;
}

size_t Device::splatSetBytes(size_t splats, size_t entries, int width, int height) {
    const size_t blocks = (entries + 255) / 256, digits = blocks * 16, tiles = size_t((width + 15) / 16) * size_t((height + 15) / 16);
    // (the keys twice and their entries, the splats as uploaded and as drawn, the digits' counts and their scan's sums;
    // for Gaussians each tile's start, and the blend's state and picture)
    return blocks * 256 * 24 + splats * 96 + digits * 4 + std::max<size_t>(1, (digits + 1023) / 1024) * 4 +
           (width > 0 ? (tiles + 1) * 4 + size_t(width) * size_t(height) * 32 : 0);
}

void Device::dropSplatSet(size_t i) {
    splatSets_[i].free();
    splatSets_.erase(splatSets_.begin() + std::ptrdiff_t(i));
}

bool Device::roomFor(size_t bytes) {
    const size_t most = textureBudget();
    if (most == 0) return true;
    size_t now = held();
    for (size_t i = 0; now + bytes > most && i < splatSets_.size();)
        if (splatSets_[i].used) ++i;
        else now -= splatSets_[i].bytes, dropSplatSet(i);
    for (size_t i = 0; now + bytes > most && i < pool_.size();)
        if (pool_[i].used || pool_[i].lastFrame >= frameNo_) ++i;
        else now -= pool_[i].bytes, dropPooled(i);
    return now + bytes <= most;
}

Device::SplatBuffers* Device::splatBuffers(size_t splats, size_t entries, int width, int height) {
    // A set kept from an earlier frame (or made by an earlier layer of this one) that holds a batch ...
    for (SplatBuffers& b : splatSets_)
        if (!b.used && b.splats >= splats && b.entries >= entries && b.width == width && b.height == height) {
            b.used = true;
            b.lastFrame = frameNo_;
            return &b;
        }
    // ... or a new one (the caller has made room for it).
    SplatBuffers b;
    b.splats = splats, b.entries = entries, b.width = width, b.height = height;
    const size_t blocks = (entries + 255) / 256, digits = blocks * 16;
    auto storage = [&](size_t bytes, bool vertex = false) {
        QRhiBuffer* buf = rhi_->newBuffer(QRhiBuffer::Static, vertex ? QRhiBuffer::VertexBuffer | QRhiBuffer::StorageBuffer : QRhiBuffer::StorageBuffer,
                                          quint32(std::max<size_t>(16, bytes)));
        if (!buf->create()) {
            delete buf;
            return static_cast<QRhiBuffer*>(nullptr);
        }
        return buf;
    };
    b.keysA = storage(blocks * 256 * 8), b.keysB = storage(blocks * 256 * 8), b.hist = storage(digits * 4);
    b.sums = storage(std::max<size_t>(1, (digits + 1023) / 1024) * 4), b.rec = storage(splats * 48), b.inst = storage(splats * 48, true);
    bool ok = b.keysA && b.keysB && b.hist && b.sums && b.rec && b.inst;
    if (width > 0 && height > 0) {
        const size_t tiles = size_t((width + 15) / 16) * size_t((height + 15) / 16);
        b.ents = storage(blocks * 256 * 8), b.starts = storage((tiles + 1) * 4), b.state = storage(size_t(width) * size_t(height) * 16);
        b.picture = rhi_->newTexture(QRhiTexture::RGBA32F, QSize(width, height), 1, QRhiTexture::UsedWithLoadStore);
        if (!b.picture->create()) delete b.picture, b.picture = nullptr;
        ok = ok && b.ents && b.starts && b.state && b.picture;
    }
    b.used = true, b.lastFrame = frameNo_, b.bytes = splatSetBytes(splats, entries, width, height);
    if (!ok) {
        b.free();
        failed_ = true;
        return nullptr;
    }
    splatSets_.push_back(b);
    countHeld();
    return &splatSets_.back();
}

QRhiTextureRenderTarget* Device::keepTarget(QRhiTexture* tex) {
    Target* t = target(tex);
    if (!t) return nullptr;
    if (!t->keepRt) {
        t->keepRt = rhi_->newTextureRenderTarget({QRhiColorAttachment(tex)}, QRhiTextureRenderTarget::PreserveColorContents);
        t->keepRp = t->keepRt->newCompatibleRenderPassDescriptor();
        t->keepRt->setRenderPassDescriptor(t->keepRp);
        if (!t->keepRt->create()) {
            delete t->keepRt, delete t->keepRp;
            t->keepRt = nullptr, t->keepRp = nullptr;
            failed_ = true;
            return nullptr;
        }
    }
    return t->keepRt;
}

QRhiTexture* Device::splatLayer(const SplatLayer& s, QRhiResourceUpdateBatch*& u) {
    using T = QRhiTexture;
    using B = QRhiShaderResourceBinding;
    const int w = s.width, h = s.height;
    const size_t n = std::min(s.depths.size(), s.records.size() / 12);
    if (w <= 0 || h <= 0 || !splats_ || (!s.points && s.tiles.size() < n * 4)) {
        failed_ = true;
        return nullptr;
    }
    ++splatLayers;
    if (n == 0) {  // (none to draw: transparent)
        QRhiTexture* none = texture(T::RGBA32F, w, h, true);
        const Target* t = none ? target(none) : nullptr;
        if (!t) {
            if (none) release(none);
            return nullptr;
        }
        cb_->beginPass(t->rt, Qt::transparent, {1.0f, 0}, u);
        cb_->endPass();
        u = rhi_->nextResourceUpdateBatch();
        return none;
    }
    // A key a splat: its depth's bits, flipped so that they order as the depths do (the padding, all ones, last).
    auto keyOf = [](float depth) {
        uint32_t bits;
        std::memcpy(&bits, &depth, 4);
        return bits & 0x80000000u ? ~bits : bits | 0x80000000u;
    };
    // Gaussians are blended a 16-pixel tile at a time, as the CPU blends them: a key for each tile a splat reaches.
    const int tilesX = (w + 15) / 16, tilesY = (h + 15) / 16;
    const size_t tiles = size_t(tilesX) * size_t(tilesY);
    const int pw = s.points ? 0 : w, ph = s.points ? 0 : h;
    auto reach = [&](size_t i) -> size_t {
        if (s.points) return 1;
        const int32_t* t = s.tiles.data() + i * 4;
        return size_t(std::max(0, t[2] - t[0] + 1)) * size_t(std::max(0, t[3] - t[1] + 1));
    };
    // Over the budget, in batches by depth: the splats in each, nearest first, are those between two keys (with their
    // indices, so that equal depths keep the cloud's order across batches too), each batch's in the cloud's order.
    constexpr size_t kMostBatch = size_t(1) << 20;    // (splats: each buffer at most 48 MB, drivers' own limits)
    constexpr size_t kMostEntries = size_t(1) << 24;  // (the keys of a batch, as far as the digits' two-level scan reaches)
    size_t batch = std::min(n, kMostBatch), mostEntries = 0;
    std::vector<uint32_t> order;
    std::vector<size_t> starts;
    auto band = [&] {
        order.clear(), starts.assign(1, 0);
        const size_t batches = (n + batch - 1) / batch;
        if (batches > 1) {
            std::vector<uint64_t> key(n);
            for (size_t i = 0; i < n; ++i) key[i] = uint64_t(keyOf(s.depths[i])) << 32 | uint64_t(i);
            std::vector<uint64_t> sorted = key, bounds;
            for (size_t k = 1; k < batches; ++k) {
                std::nth_element(sorted.begin() + std::ptrdiff_t((k - 1) * batch), sorted.begin() + std::ptrdiff_t(k * batch), sorted.end());
                bounds.push_back(sorted[k * batch]);
            }
            std::vector<std::vector<uint32_t>> parts(batches);
            for (size_t i = 0; i < n; ++i) parts[size_t(std::upper_bound(bounds.begin(), bounds.end(), key[i]) - bounds.begin())].push_back(uint32_t(i));
            for (const std::vector<uint32_t>& part : parts) {
                order.insert(order.end(), part.begin(), part.end());
                starts.push_back(order.size());
            }
        } else {
            starts.push_back(n);
        }
        mostEntries = 0;
        for (size_t k = 0; k + 1 < starts.size(); ++k) {
            size_t e = 0;
            for (size_t j = starts[k]; j < starts[k + 1]; ++j) e += reach(batches > 1 ? order[j] : j);
            mostEntries = std::max(mostEntries, e);
        }
    };
    auto reusable = [&] {
        for (const SplatBuffers& b : splatSets_)
            if (!b.used && b.splats >= batch && b.entries >= mostEntries && b.width == pw && b.height == ph) return true;
        return false;
    };
    // (room kept too for the picture the layer is drawn into, taken after the set, and for the frame's own targets that
    // follow it: the set is held until the frame is done)
    const size_t picture = size_t(w) * size_t(h) * 16 * 4;
    QRhiBuffer* keptKeys = nullptr;  // (a kept set claimed, known by its keys' buffer: making room may move it)
    for (;;) {
        band();
        if (mostEntries <= kMostEntries) {
            // (a kept set is claimed first, so that making room for the picture does not let it go)
            SplatBuffers* kept = reusable() ? splatBuffers(batch, mostEntries, pw, ph) : nullptr;
            keptKeys = kept ? kept->keysA : nullptr;
            if (roomFor((kept ? 0 : splatSetBytes(batch, mostEntries, pw, ph)) + picture)) break;
            for (SplatBuffers& b : splatSets_)
                if (keptKeys && b.keysA == keptKeys) b.used = false;
            keptKeys = nullptr;
        }
        if (batch <= 1024) {
            overBudget = mostEntries > kMostEntries ? "its splats reach too many tiles to be sorted"
                                                    : "its splats would hold " + std::to_string((held() + splatSetBytes(batch, mostEntries, pw, ph) + picture + (size_t(1) << 20) - 1) >> 20) +
                                                          " MB of textures and buffers, over the budget of " + std::to_string(textureBudget() >> 20) + " MB";
            failed_ = true;
            return nullptr;
        }
        batch = std::max<size_t>(1024, batch / 2 / 256 * 256);
    }
    SplatBuffers* set = nullptr;
    for (SplatBuffers& b : splatSets_)
        if (keptKeys && b.keysA == keptKeys) set = &b;
    if (!set) set = splatBuffers(batch, mostEntries, pw, ph);
    if (!set) return nullptr;
    const size_t batches = starts.size() - 1;
    // Points are drawn as quads, a pixel each, into a target (the farthest batch first, each drawn last to first, so
    // that the nearest is drawn last).
    QRhiTexture* acc = nullptr;
    const Target* first = nullptr;
    if (s.points) {
        acc = texture(T::RGBA32F, w, h, true);
        first = acc ? target(acc) : nullptr;
        if (!first) {
            if (acc) release(acc);
            return nullptr;
        }
    }
    const bool flip = rhi_->isYUpInNDC() != rhi_->isYUpInFramebuffer();
    for (size_t k = 0; k < batches; ++k) {
        // (each batch's uploads go into the buffers the one before read: that one's work is waited for first, as a
        // backend may copy an upload into a buffer when it is recorded, Metal's among them)
        if (k > 0) finishWork();
        const size_t part = s.points ? batches - 1 - k : k;
        const size_t from = starts[part], nb = starts[part + 1] - from;
        size_t E = 0;
        for (size_t j = 0; j < nb; ++j) E += reach(batches > 1 ? order[from + j] : j);
        const size_t blocks = (E + 255) / 256, digits = blocks * 16, scans = (digits + 1023) / 1024;
        std::vector<uint32_t> keys(blocks * 256 * 2, 0xffffffffu), ents;
        std::vector<uint32_t> tileStarts;
        std::vector<float> rec(nb * 12);
        if (!s.points) ents.assign(blocks * 256 * 2, 0), tileStarts.assign(tiles + 1, 0);
        size_t e = 0;
        for (size_t j = 0; j < nb; ++j) {
            const size_t i = batches > 1 ? order[from + j] : j;
            std::memcpy(rec.data() + j * 12, s.records.data() + i * 12, 48);
            const uint32_t key = keyOf(s.depths[i]);
            if (s.points) {
                keys[e * 2] = key, keys[e * 2 + 1] = uint32_t(j), ++e;
                continue;
            }
            const int32_t* t = s.tiles.data() + i * 4;
            for (int ty = t[1]; ty <= t[3]; ++ty)
                for (int tx = t[0]; tx <= t[2]; ++tx) {
                    const uint32_t tile = uint32_t(ty * tilesX + tx);
                    keys[e * 2] = key, keys[e * 2 + 1] = uint32_t(e);
                    ents[e * 2] = tile, ents[e * 2 + 1] = uint32_t(j);
                    ++tileStarts[tile + 1], ++e;
                }
        }
        for (size_t t = 1; t < tileStarts.size(); ++t) tileStarts[t] += tileStarts[t - 1];
        u->uploadStaticBuffer(set->keysA, 0, quint32(keys.size() * 4), keys.data());
        u->uploadStaticBuffer(set->rec, 0, quint32(rec.size() * 4), rec.data());
        if (!s.points) {
            u->uploadStaticBuffer(set->ents, 0, quint32(ents.size() * 4), ents.data());
            u->uploadStaticBuffer(set->starts, 0, quint32(tileStarts.size() * 4), tileStarts.data());
        }
        // The sort's dispatches, each with its settings: eight passes of four bits by depth (from A into B and back),
        // then the copy for points; for Gaussians the keys made their entries' tiles, passes by those, then the blend.
        struct Dispatch {
            QRhiShaderResourceBindings* srb;
            int groupsX, groupsY;
            bool fromA;
        };
        std::vector<Dispatch> dispatches;
        auto dispatch = [&](float mode, float shift, float count, int groupsX, bool fromA, std::initializer_list<float> more = {}, int groupsY = 1) {
            float q[64] = {};
            q[0] = mode, q[1] = shift, q[2] = float(blocks), q[3] = count;
            std::copy(more.begin(), more.end(), q + 4);
            QRhiBuffer* ub = uniforms(u, q);
            QRhiBuffer* in = fromA ? set->keysA : set->keysB;
            QRhiBuffer* out = fromA ? set->keysB : set->keysA;
            const auto C = B::ComputeStage;
            QRhiShaderResourceBindings* srb = rhi_->newShaderResourceBindings();
            // (the blend, 7, takes the tiles' starts where the sort has its counts; each buffer in one place only)
            srb->setBindings({B::uniformBuffer(0, C, ub), B::bufferLoad(1, C, in), B::bufferStore(2, C, out),
                              B::bufferLoadStore(3, C, mode == 7 ? set->starts : set->hist), B::bufferLoadStore(4, C, set->sums),
                              B::bufferLoad(5, C, set->rec), B::bufferLoadStore(6, C, s.points ? set->inst : set->state),
                              B::bufferLoad(7, C, s.points ? splatDummy_ : set->ents),
                              B::imageStore(8, C, s.points ? splatDummyPicture_ : set->picture, 0)});
            srb->create();
            frameSrbs_.push_back(srb);
            dispatches.push_back({srb, groupsX, groupsY, fromA});
        };
        auto sortBy = [&](int passes, bool fromA) {
            for (int pass = 0; pass < passes; ++pass, fromA = !fromA) {
                const float shift = float(pass * 4);
                dispatch(0, shift, 0, int(blocks), fromA);
                dispatch(1, shift, float(digits), int(scans), fromA);
                dispatch(2, shift, float(scans), 1, fromA);
                dispatch(3, shift, float(digits), int((digits + 255) / 256), fromA);
                dispatch(4, shift, 0, int(blocks), fromA);
            }
            return fromA;  // (where the keys are now)
        };
        sortBy(8, true);
        if (s.points) {
            dispatch(5, 0, float(nb), int(blocks), true, {1});
        } else {
            dispatch(6, 0, 0, int(blocks), true);
            int passes = 1;  // (enough for every tile, below the padding's)
            while ((size_t(1) << (4 * passes)) <= tiles) ++passes;
            const bool inA = sortBy(passes, false);
            dispatch(7, 0, 0, tilesX, inA, {float(tilesX), float(w), float(h), k == 0 ? 1.0f : 0.0f, k + 1 == batches ? 1.0f : 0.0f}, tilesY);
        }
        // (a compute pass for each way the keys go: a buffer is read or written within a pass, not both)
        for (size_t d = 0; d < dispatches.size();) {
            cb_->beginComputePass(d == 0 ? u : nullptr);
            cb_->setComputePipeline(sortPs_);
            const bool fromA = dispatches[d].fromA;
            for (; d < dispatches.size() && dispatches[d].fromA == fromA; ++d) {
                cb_->setShaderResources(dispatches[d].srb);
                cb_->dispatch(dispatches[d].groupsX, dispatches[d].groupsY, 1);
            }
            cb_->endComputePass();
        }
        u = rhi_->nextResourceUpdateBatch();
        ++splatBatches;
        if (!s.points) continue;
        // Points drawn: the first batch onto a cleared target, the others under what is there.
        float q[64] = {};
        q[0] = float(w), q[1] = float(h), q[2] = flip ? 1 : 0, q[3] = 1;
        QRhiShaderResourceBindings* srb = rhi_->newShaderResourceBindings();
        srb->setBindings({B::uniformBuffer(0, B::VertexStage | B::FragmentStage, uniforms(u, q))});
        srb->create();
        frameSrbs_.push_back(srb);
        QRhiTextureRenderTarget* rt = k == 0 ? first->rt : keepTarget(acc);
        if (!rt) {
            u->release();
            u = rhi_->nextResourceUpdateBatch();
            release(acc);
            return nullptr;
        }
        cb_->beginPass(rt, Qt::transparent, {1.0f, 0}, u);
        cb_->setGraphicsPipeline(splatPointPs_);
        cb_->setViewport({0, 0, float(w), float(h)});
        cb_->setShaderResources(srb);
        const QRhiCommandBuffer::VertexInput input(set->inst, 0);
        cb_->setVertexInput(0, 1, &input);
        cb_->draw(6, quint32(nb));
        cb_->endPass();
        u = rhi_->nextResourceUpdateBatch();
    }
    splatsDrawn += long(n);
    if (s.points) return acc;
    // Finished: a linear cloud's colour to display values under its coverage, and the layer's opacity.
    QRhiTexture* out = texture(T::RGBA32F, w, h, true);
    if (!out) return nullptr;
    float q[64] = {};
    q[0] = 72, q[4] = s.linearColor ? 1 : 0, q[5] = std::clamp(s.opacity, 0.0f, 1.0f);
    pass(filterPs_, out, u, {{1, set->picture}}, uniforms(u, q));
    u = rhi_->nextResourceUpdateBatch();
    ++filterPasses;
    return out;
}

bool Device::readPicture(QRhiTexture* from, QRhiResourceUpdateBatch*& u, Image& picture) {
    const QSize size = from->pixelSize();
    QRhiReadbackResult read;
    u->readBackTexture({from}, &read);
    cb_->resourceUpdate(u);
    u = rhi_->nextResourceUpdateBatch();
    finishWork();
    const size_t n = size_t(size.width()) * size_t(size.height());
    picture.width = size.width(), picture.height = size.height();
    picture.px.resize(n * 4);
    if (read.format == QRhiTexture::RGBA32F && size_t(read.data.size()) >= n * 16) {
        std::memcpy(picture.px.data(), read.data.constData(), n * 16);
    } else if (read.format == QRhiTexture::RGBA16F && size_t(read.data.size()) >= n * 8) {
        qFloatFromFloat16(picture.px.data(), reinterpret_cast<const qfloat16*>(read.data.constData()), qsizetype(n * 4));
    } else {
        failed_ = true;
        return false;
    }
    return true;
}

bool Device::external(const TextureStep* step, const std::vector<QRhiTexture*>& from, QRhiTexture* into, QRhiResourceUpdateBatch*& u) {
    auto fail = [&](const std::string& why) {
        if (logFallbacks()) std::fprintf(stderr, "montage gpu: %s: %s\n", step ? step->name.c_str() : "a texture step", why.c_str());
        failed_ = true;
        return false;
    };
    if (!step || !step->run) return fail("nothing to run");
    if (backend_ != QRhi::OpenGLES2 || !sharesOpenGl()) return fail("the compositor's textures are not shared with it");
    // What is recorded so far (uploads and passes) is run and finished in the RHI's context, so that the other context
    // reads the pictures as drawn; what the RHI remembers of that context's state is forgotten afterwards, so the texture
    // drawn into is bound again when it is next read.
    cb_->resourceUpdate(u);
    u = nullptr;
    cb_->beginExternal();
    std::vector<unsigned> names;
    for (QRhiTexture* t : from) names.push_back(unsigned(t->nativeTexture().object));
    const unsigned to = unsigned(into->nativeTexture().object);
    const QSize size = into->pixelSize();
    QOpenGLContext* current = QOpenGLContext::currentContext();
    bool ok = current != nullptr && to != 0 && std::find(names.begin(), names.end(), 0u) == names.end();
    std::string why = ok ? std::string() : "its textures have no OpenGL names";
    if (ok) {
        current->functions()->glFinish();
        ok = false;
        callBack([&] { ok = step->run(names.data(), int(names.size()), to, size.width(), size.height(), &why); });
    }
    cb_->endExternal();
    u = rhi_->nextResourceUpdateBatch();
    if (!ok) return fail(why.empty() ? "it could not be drawn" : why);
    ++textureSteps;
    if (logFallbacks()) std::fprintf(stderr, "montage gpu: %s drawn from and into the compositor's textures\n", step->name.c_str());
    return true;
}

void Device::finishWork() {
    std::unique_lock<std::recursive_mutex> queues;
    if (shared_ && backend_ == QRhi::Vulkan) queues = std::unique_lock(vulkanQueueMutex());
    rhi_->finish();
}

void Device::endFrame(bool drawn) {
    for (QRhiShaderResourceBindings* s : frameSrbs_) delete s;
    frameSrbs_.clear();
    for (Pooled& p : pool_) p.used = false;
    for (SplatBuffers& b : splatSets_) b.used = false;
    ubufUsed_ = 0;
    // The frame is finished (offscreen frames wait for the GPU), so textures can go now: those not used for a few
    // frames, then the least recently used while the pool holds more than its budget. What this frame used stays
    // however much it is (a 4K layer through Lens Blur (Depth) uses over a gigabyte): the next frame would make the
    // same textures again, each frame, and the device held them a moment ago. A frame that could not be drawn keeps
    // nothing past the budget.
    constexpr long kIdleFrames = 8;
    constexpr size_t kBudget = size_t(768) << 20;
    countHeld();  // (the most this frame held)
    // (Kept between frames: 768 MB of what the last frame did not use, or the whole budget if that is less.)
    const size_t whole = textureBudget();
    const size_t most = budget.load() ? budget.load() : whole > 0 ? std::min(kBudget, whole) : kBudget;
    for (size_t i = 0; i < pool_.size();)
        if (frameNo_ - pool_[i].lastFrame > kIdleFrames) dropPooled(i);
        else ++i;
    for (size_t i = 0; i < splatSets_.size();)
        if (frameNo_ - splatSets_[i].lastFrame > kIdleFrames) dropSplatSet(i);
        else ++i;
    // So too the LUTs and the filters' tables no frame has been drawn with for as long, and those whose owner has gone
    // (an effect taken off: its tables are not held for the CPU's own cache of them to let go).
    for (auto it = luts_.begin(); it != luts_.end();)
        if (it->second.lut.expired() || frameNo_ - it->second.lastFrame > kIdleFrames) {
            delete it->second.tex;
            it = luts_.erase(it);
        } else {
            ++it;
        }
    for (auto it = sharedTables_.begin(); it != sharedTables_.end();)
        if (it->second.rows.expired() || frameNo_ - it->second.lastFrame > kIdleFrames) {
            delete it->second.tex;
            it = sharedTables_.erase(it);
        } else {
            ++it;
        }
    size_t bytes = 0;
    for (const Pooled& p : pool_) bytes += p.bytes;
    while (bytes > most) {
        size_t oldest = pool_.size();
        for (size_t i = 0; i < pool_.size(); ++i)
            if ((!drawn || pool_[i].lastFrame < frameNo_) && (oldest == pool_.size() || pool_[i].lastFrame < pool_[oldest].lastFrame)) oldest = i;
        if (oldest == pool_.size()) break;
        bytes -= pool_[oldest].bytes;
        dropPooled(oldest);
    }
    while (programs_.size() > 16) {
        auto oldest = std::min_element(programs_.begin(), programs_.end(),
                                       [](const auto& a, const auto& b) { return a.second.lastFrame < b.second.lastFrame; });
        dropProgram(oldest->second);
        programs_.erase(oldest);
    }
    ++frameNo_;
    failed_ = false;
    lastDrawn_ = std::chrono::steady_clock::now();
    idleLetGo_ = pool_.empty() && splatSets_.empty() && luts_.empty() && sharedTables_.empty();
    const size_t peak = peakBytes;
    countHeld();
    peakBytes = peak;
}

bool Device::draw(const Frame& frame, Image* out, QImage* out8) {
    using T = QRhiTexture;
    filterPasses = mixPasses = shaderBuilds = shapeLayers = textureSteps = texturesMade = pictureReadBacks = 0;
    splatLayers = splatsDrawn = splatBatches = 0;
    blurredLayers = blurPlacements = 0;
    hwMapped = hwGpuCopies = hwImports = 0;
    hwFallback.clear();
    overBudget.clear();
    peakBytes = heldBytes;
    if (!rhi_) return false;  // (lost, and not set up again)
    // A device lost (or, for tests, said to be): set up again on the same device, with what the frame cache holds still to
    // draw from.
    if ((lose.exchange(false) || rhi_->isDeviceLost()) && !recover()) return false;
    const int W = frame.width, H = frame.height;
    const int maxSize = maxTexture_;
    if (W <= 0 || H <= 0 || W > maxSize || H > maxSize) return false;
    // A frame like the one last refused for the budget is not tried again while the budget stands (for a while: what
    // else is held may have gone since).
    const size_t most = textureBudget();
    const size_t shape = most > 0 ? frameShape(frame, out8 != nullptr) : 0;
    if (most > 0 && shape == refused_ && most == refusedUnder_ && frameNo_ - refusedAt_ <= 64) {
        overBudget = "a frame like it would hold more textures than the budget of " + std::to_string(most >> 20) + " MB";
        return false;
    }
    for (const Item& it : frame.items)
        for (const Layer* l : {&it.a, it.b ? &*it.b : nullptr})
            if (l && ((l->frame && (l->frame->planes ? std::max(l->frame->planes->width, l->frame->width) : l->frame->width * 2) > maxSize) ||
                      (l->frame && l->frame->planes && l->frame->planes->height > maxSize) || l->image.width > maxSize || l->image.height > maxSize))
                return false;
    // (On FFmpeg's D3D11 device its decoders wait while a frame is drawn: they share its context.)
    struct D3D11Turn {
        bool on;
        explicit D3D11Turn(bool on) : on(on) {
            if (on) hw::lockSharedD3D11(true);
        }
        ~D3D11Turn() {
            if (on) hw::lockSharedD3D11(false);
        }
    } turn(shared_ && backend_ == QRhi::D3D11);
    QRhi::FrameOpResult begun = rhi_->beginOffscreenFrame(&cb_);
    if (begun == QRhi::FrameOpDeviceLost && recover()) begun = rhi_->beginOffscreenFrame(&cb_);
    if (begun == QRhi::FrameOpDeviceLost) {
        // (Lost again at once: FFmpeg's shared device, say, which stays lost. Frames go to the CPU from now on.)
        destroy();
        problem_ = "the graphics device was lost and could not be set up again";
    }
    if (begun != QRhi::FrameOpSuccess) return false;
    bool ok = true;
    QRhiResourceUpdateBatch* u = rhi_->nextResourceUpdateBatch();
    QRhiTexture* canvas = nullptr;
    float p[64] = {};
    auto placeAt = [&](float* q, const Placement& g) {
        q[0] = g.full ? (g.opacity < 1 ? 3 : 1) : 2, q[1] = g.scale, q[2] = g.opacity, q[3] = g.axis ? 1 : 0;
        q[4] = g.cx, q[5] = g.cy, q[6] = g.cosr, q[7] = g.sinr;
        q[8] = g.sx, q[9] = g.sy, q[10] = g.au, q[11] = g.av;
        q[12] = g.u0, q[13] = g.u1, q[14] = g.v0, q[15] = g.v1;
        q[16] = g.kx, q[17] = g.ky, q[18] = g.px, q[19] = g.py;
    };
    auto place = [&](float* q, const Layer* l, QRhiTexture* tex) {
        if (!l || !tex) return;  // (kind 0: nothing)
        if (!l->through.empty()) {  // (its mean through the shutter, the canvas's size already: see layerOf)
            q[0] = 1;
            return;
        }
        placeAt(q, l->place);
    };
    // A layer's picture as the frame takes it: with its transform's motion blur, placed at each time through the
    // shutter and the mean kept (a mean of k + 1 being the mean of k mixed with the next at 1 / (k + 1)), the canvas's
    // size.
    auto layerOf = [&](const Layer& l, QRhiTexture* cv = nullptr) -> QRhiTexture* {
        QRhiTexture* tex = layer(l, u, cv);
        if (!tex || l.through.empty()) return tex;
        QRhiTexture* mean = nullptr;
        for (size_t k = 0; k < l.through.size(); ++k) {
            QRhiTexture* to = texture(T::RGBA32F, W, H, true);
            if (!to) {
                if (mean) release(mean);
                mean = nullptr;
                break;
            }
            float q[64] = {};
            q[1] = 1;  // (replacing what is there)
            q[3] = k == 0 ? -1.0f : 1.0f / float(k + 1);
            if (k == 0) {
                placeAt(q + 4, l.through[0]);
            } else {
                q[4] = 1;  // (the mean so far, the canvas's size)
                placeAt(q + 24, l.through[k]);
            }
            pass(compositePs_, to, u, {{1, dummy2d_}, {2, k == 0 ? tex : mean}, {3, k == 0 ? dummy2d_ : tex}}, uniforms(u, q));
            u = rhi_->nextResourceUpdateBatch();
            if (mean) release(mean);
            mean = to;
        }
        if (tex != cv) release(tex);
        if (mean) ++blurredLayers, blurPlacements += long(l.through.size());
        return mean;
    };
    // A layer placed alone on a transparent canvas (a transition's or a matte's, before they are mixed).
    auto placed = [&](const Layer* l, QRhiTexture* tex) -> QRhiTexture* {
        QRhiTexture* to = texture(T::RGBA32F, W, H, true);
        if (!to) return nullptr;
        float q[64] = {};
        q[1] = 1, q[3] = -1;
        place(q + 4, l, tex);
        pass(compositePs_, to, u, {{1, dummy2d_}, {2, tex ? tex : dummy2d_}, {3, dummy2d_}}, uniforms(u, q));
        u = rhi_->nextResourceUpdateBatch();
        return to;
    };
    auto mixed = [&](QRhiTexture* a, QRhiTexture* b, const float* params, int n, const std::vector<float>* rows = nullptr,
                     int rowWidth = 0) -> QRhiTexture* {
        QRhiTexture* to = a && b ? texture(T::RGBA32F, W, H, true) : nullptr;
        if (!to) {
            if (a) release(a);
            if (b) release(b);
            return nullptr;
        }
        float q[64] = {};
        std::copy(params, params + n, q);
        QRhiTexture* table = nullptr;  // (Smooth Cut's flow, Displace by Layer's mask)
        if (rows && rowWidth > 0 && !rows->empty()) {
            table = texture(T::RGBA32F, rowWidth, int(rows->size() / (size_t(rowWidth) * 4)), false);
            if (!table) {
                release(to);
                return nullptr;
            }
            QRhiTextureSubresourceUploadDescription d(rows->data(), quint32(rows->size() * sizeof(float)));
            u->uploadTexture(table, QRhiTextureUploadEntry(0, 0, d));
        }
        std::vector<std::pair<int, QRhiTexture*>> bound = {{1, a}, {4, b}};
        if (table) bound.push_back({5, table});
        pass(mixPs_, to, u, bound, uniforms(u, q));
        u = rhi_->nextResourceUpdateBatch();
        ++mixPasses;
        release(a), release(b);
        if (table) release(table);
        return to;
    };
    // (Nothing to draw, transparent: no picture, or an adjustment layer over nothing.)
    auto absent = [&](const Layer& l, QRhiTexture* canvas) {
        return l.canvas ? !canvas : !l.frame && l.image.empty() && !l.shapes && !l.splats && !l.items && !l.program;
    };
    Layer full;  // (a picture the canvas's size already)
    full.place.full = true;
    // Items blended in turn onto a canvas (the frame's, or a picture's of its own drawn first, Layer::items): the canvas
    // that comes of them (null when nothing was drawn), or `fine` false when one could not be drawn.
    std::function<QRhiTexture*(const std::vector<Item>&, bool&)> drawItems = [&](const std::vector<Item>& list, bool& fine) -> QRhiTexture* {
        QRhiTexture* canvas = nullptr;
        for (const Item& it : list) {
            if (!it.b && it.a.canvas && !canvas) continue;  // (an adjustment layer over nothing shows nothing)
            QRhiTexture* a = layerOf(it.a, canvas);
            QRhiTexture* b = it.b ? layerOf(*it.b, canvas) : nullptr;
            if ((!a && !absent(it.a, canvas)) || (it.b && !b && !absent(*it.b, canvas))) {
                fine = false;
                break;
            }
            const Layer* la = &it.a;
            const bool stepped = it.b && it.transitionStep && (a || b);  // (a transition drawn by a texture step, of something)
            if ((it.b && it.transition >= 0) || stepped || it.matte || it.displace) {
                // Placed on the canvas, then mixed: a transition, then a displacement, then a track matte.
                QRhiTexture* m = placed(&it.a, a);
                QRhiTexture* self = it.displace && it.displaceSelf ? placed(&it.a, a) : nullptr;  // (its own map, as it was)
                if (a && a != canvas) release(a);
                if (m && stepped) {
                    QRhiTexture* mb = placed(&*it.b, b);
                    if (b && b != canvas) release(b);
                    b = nullptr;
                    QRhiTexture* to = mb ? texture(T::RGBA32F, W, H, true) : nullptr;
                    const bool run = to && external(it.transitionStep.get(), {m, mb}, to, u);
                    release(m);
                    if (mb) release(mb);
                    if (to && !run) release(to);
                    m = run ? to : nullptr;
                } else if (m && it.b && it.transition >= 0) {
                    QRhiTexture* mb = placed(&*it.b, b);
                    if (b && b != canvas) release(b);
                    b = nullptr;
                    m = mixed(m, mb, it.transitionParams, 44, &it.transitionTable, it.transitionTableWidth);
                }
                if (m && it.displace) {
                    QRhiTexture* map = self;
                    if (!it.displaceSelf) {
                        QRhiTexture* mt = it.displaceMap ? layerOf(*it.displaceMap) : nullptr;
                        if (!mt && it.displaceMap && !absent(*it.displaceMap, canvas)) {
                            release(m);
                            fine = false;
                            break;
                        }
                        map = placed(it.displaceMap ? &*it.displaceMap : nullptr, mt);
                        if (mt) release(mt);
                    }
                    if (map && !it.displaceBlur.empty()) {
                        // (its blur run over it at the canvas's size, as an adjustment layer's filters are)
                        Layer blur;
                        blur.canvas = true;
                        blur.ops = it.displaceBlur;
                        QRhiTexture* blurred = layer(blur, u, map);
                        if (blurred != map) release(map);
                        map = blurred;
                    }
                    m = mixed(m, map, it.displaceParams, 25, &it.displaceMask, it.displaceMaskWidth);  // (both let go, whatever comes of it)
                } else if (self) {
                    release(self);
                }
                if (m && it.matte) {
                    QRhiTexture* matte = layerOf(*it.matte);
                    if (!matte && !absent(*it.matte, canvas)) {
                        fine = false;
                        break;
                    }
                    QRhiTexture* mm = placed(&*it.matte, matte);
                    if (matte) release(matte);
                    const float q[4] = {30, it.matteLuma ? 1.0f : 0.0f, it.matteReverse ? 1.0f : 0.0f, it.matteClamped ? 1.0f : 0.0f};
                    m = mixed(m, mm, q, 4);
                }
                if (!m) {
                    fine = false;
                    break;
                }
                a = m;
                la = &full;
            }
            QRhiTexture* next = texture(T::RGBA32F, W, H, true);
            if (!next) {
                fine = false;
                break;
            }
            std::fill(p, p + 64, 0.0f);
            p[0] = canvas ? 1 : 0;
            p[1] = !canvas && it.blendMode == 0 ? 1 : 0;  // the first normal layer is the canvas (as the CPU moves it in)
            p[2] = float(it.blendMode);
            p[3] = it.b && la == &it.a ? it.dissolve : -1;  // (a cross dissolve, mixed as the two are placed)
            place(p + 4, la, a);
            if (la == &it.a && it.b) place(p + 24, &*it.b, b);
            QRhiBuffer* ub = uniforms(u, p);
            pass(compositePs_, next, u, {{1, canvas ? canvas : dummy2d_}, {2, a ? a : dummy2d_}, {3, b ? b : dummy2d_}}, ub);
            u = rhi_->nextResourceUpdateBatch();
            for (QRhiTexture* t : {canvas, a, b})
                if (t) release(t);
            canvas = next;
        }
        return canvas;
    };
    // A layer's own items (render/Compositor's gpuGraphLayer), drawn when Device::layer comes to it: a transparent
    // picture when they draw nothing.
    frameSize_ = QSize(W, H);
    nested_ = [&](const std::vector<Item>& list) -> QRhiTexture* {
        bool fine = true;
        QRhiTexture* made = drawItems(list, fine);
        if (!fine) {
            if (made) release(made);
            return nullptr;
        }
        if (made) return made;
        made = texture(T::RGBA32F, W, H, true);
        if (!made) return nullptr;
        float q[64] = {};
        q[1] = 1;  // (nothing, replacing what is there)
        pass(compositePs_, made, u, {{1, dummy2d_}, {2, dummy2d_}, {3, dummy2d_}}, uniforms(u, q));
        u = rhi_->nextResourceUpdateBatch();
        return made;
    };
    canvas = drawItems(frame.items, ok);
    nested_ = nullptr;
    QRhiReadbackResult result;
    if (ok) {
        QRhiTexture* final = texture(out8 ? T::RGBA8 : T::RGBA32F, W, H, true);
        QRhiTexture* table = nullptr;
        QRhiTexture* lut = final ? lutTexture(frame.display, u, &table) : nullptr;
        if (!final || !lut) {
            ok = false;
        } else {
            std::fill(p, p + 64, 0.0f);
            p[0] = frame.flatten ? 1 : 0, p[1] = frame.display ? 1 : 0, p[2] = out8 ? 1 : 0, p[3] = frame.display ? float(frame.display->size) : 0;
            p[4] = canvas ? 1 : 0;  // (nothing drawn: transparent)
            QRhiBuffer* ub = uniforms(u, p);
            QRhiResourceUpdateBatch* rb = rhi_->nextResourceUpdateBatch();
            rb->readBackTexture({final}, &result);
            pass(out8 ? output8Ps_ : outputPs_, final, u, {{1, canvas ? canvas : dummy2d_}, {3, lut}}, ub, rb);
            u = nullptr;
        }
    }
    if (u) u->release();
    {
        std::unique_lock<std::recursive_mutex> queues;  // (on FFmpeg's Vulkan device, its queues are shared)
        if (shared_ && backend_ == QRhi::Vulkan) queues = std::unique_lock(vulkanQueueMutex());
        if (rhi_->endOffscreenFrame() != QRhi::FrameOpSuccess || failed_) ok = false;
    }
    if (mapper_) mapper_->endFrame();  // (the frame has finished on the GPU: its hardware frames given back)
    if (!ok)
        for (const Lut3D* l : lutsNew_)
            if (auto it = luts_.find(l); it != luts_.end()) {
                delete it->second.tex;
                luts_.erase(it);
            }
    lutsNew_.clear();
    if (!ok)
        for (const std::vector<float>* rows : sharedTablesNew_)
            if (auto it = sharedTables_.find(rows); it != sharedTables_.end()) {
                delete it->second.tex;
                sharedTables_.erase(it);
            }
    sharedTablesNew_.clear();
    if (!ok)
        for (const std::string& key : programsNew_)
            if (auto it = programs_.find(key); it != programs_.end()) {
                dropProgram(it->second);
                programs_.erase(it);
            }
    programsNew_.clear();
    if (!ok && !overBudget.empty()) refused_ = shape, refusedUnder_ = most, refusedAt_ = frameNo_;
    else if (ok && shape == refused_) refused_ = 0;
    endFrame(ok);
    if (!ok) return false;
    const size_t bytes = size_t(W) * H * (out8 ? 4 : 16);
    if (size_t(result.data.size()) < bytes) return false;
    if (out8) {
        *out8 = QImage(W, H, QImage::Format_RGBA8888);
        for (int y = 0; y < H; ++y) std::memcpy(out8->scanLine(y), result.data.constData() + size_t(y) * W * 4, size_t(W) * 4);
    } else {
        *out = Image(W, H, Image::Uninitialized{});
        std::memcpy(out->px.data(), result.data.constData(), bytes);
    }
    return true;
}

// Frames hold it shared while they draw, so shutdown() waits for them.
std::shared_mutex gDeviceMutex;
std::unique_ptr<Device> gDevice;
std::vector<std::unique_ptr<Device>> gFurther;  // (devices 1 and on: openDevices)

// The device this thread's DeviceScope names, where it is open; else the first. (gDeviceMutex held.)
Device* scoped() {
    const int k = tDevice;
    if (k > 0 && size_t(k - 1) < gFurther.size() && gFurther[size_t(k - 1)]->ready()) return gFurther[size_t(k - 1)].get();
    return gDevice.get();
}

// The device held shared. (A thread running a texture step for the GPU's thread holds it already, in execute(): what it
// asks meanwhile does not wait for the lock a second time, behind a shutdown that waits for the frame.)
struct DeviceLock {
    std::shared_lock<std::shared_mutex> lock;
    DeviceLock() {
        if (!tServingDevice) lock = std::shared_lock(gDeviceMutex);
    }
};

// Whether asking the GPU for a frame from this thread now could leave it waiting for itself: the GPU's thread waits for
// this thread (a texture step), or the plug-ins' OpenGL thread does (a plug-in's render asked this thread for a
// picture) while a texture step of another frame may be waiting for that thread in turn.
bool waitedFor(const Device& d) { return tServingDevice || (ofx::gl::servingOpenGl() && d.sharesOpenGl()); }

}  // namespace

// The first device, made (not started) where there is none. (gDeviceMutex held, not shared.)
static Device& firstDevice() {
    if (!gDevice) {
        gDevice = std::make_unique<Device>();
        // Gone before the application is (an OpenGL context outliving it crashes at exit).
        static bool once = [] {
            qAddPostRoutine(shutdown);
            return true;
        }();
        (void)once;
    }
    return *gDevice;
}

bool settled() {
    if (switchedOff(qgetenv("MONTAGE_GPU").toLower())) return true;
    DeviceLock lock;
    return gDevice && (gDevice->ready() || !gDevice->problem().empty());
}

void readyForThread() {
    std::unique_lock lock(gDeviceMutex);
    firstDevice().readyForThread();
}

bool initialize(std::string* why) {
    bool ok, opensFurther;
    {
        std::unique_lock lock(gDeviceMutex);
        ok = firstDevice().start(why);
        opensFurther = ok && (!gDevice->onOpenGl() || onGuiThread());  // (OpenGL's are opened from the GUI thread)
    }
    // (and the further devices the setting asks for, once)
    static std::atomic<bool> furtherOpened{false};
    if (opensFurther && !furtherOpened.exchange(true)) {
        const int wanted = prefs::whole(QStringLiteral("playback/gpuDevices"));
        if (wanted > 1) {
            std::string whyNot;
            if (openDevices(wanted, &whyNot) < wanted && logFallbacks())
                std::fprintf(stderr, "montage gpu: %d devices asked for, %d open: %s\n", wanted, deviceCount(), whyNot.c_str());
        }
    }
    return ok;
}

int openDevices(int count, std::string* why) {
    std::unique_lock lock(gDeviceMutex);
    if (!gDevice || !gDevice->ready()) {
        if (why) *why = gDevice && !gDevice->problem().empty() ? gDevice->problem() : "not set up";
        return 0;
    }
    count = std::clamp(count, 1, 16);
    while (int(gFurther.size()) + 1 > count) gFurther.pop_back();
    while (int(gFurther.size()) + 1 < count) {
        auto d = std::make_unique<Device>();
        if (!d->startFurther(*gDevice, int(gFurther.size()) + 1, why)) break;
        gFurther.push_back(std::move(d));
    }
    return 1 + int(gFurther.size());
}

int deviceCount() {
    DeviceLock lock;
    return gDevice && gDevice->ready() ? 1 + int(gFurther.size()) : 0;
}

std::string deviceName(int device) {
    DeviceLock lock;
    if (!gDevice || !gDevice->ready() || device < 0 || size_t(device) > gFurther.size()) return {};
    return device == 0 ? gDevice->name() : gFurther[size_t(device - 1)]->name();
}

bool available(std::string* why) {
    DeviceLock lock;
    Device* d = scoped();
    if (d && d->ready()) {
        if (!waitedFor(*d)) return true;
        if (why) *why = "busy with the frame this picture is for";
        return false;
    }
    if (why) *why = d && !d->problem().empty() ? d->problem() : "not set up";
    return false;
}

std::string deviceName() {
    DeviceLock lock;
    Device* d = scoped();
    return d && d->ready() ? d->name() : std::string();
}

int maxTextureSize() {
    DeviceLock lock;
    Device* d = scoped();
    return d && d->ready() ? d->maxTextureSize() : 0;
}

bool takesPlanes() {
    DeviceLock lock;
    Device* d = scoped();
    return d && d->ready() && d->takesPlanes();
}

bool takesShaders(const std::string& key) {
    DeviceLock lock;
    Device* d = scoped();
    return d && d->ready() && d->takesShaders(key);
}

bool sharesOpenGl() {
    DeviceLock lock;
    Device* d = scoped();
    return d && d->ready() && d->sharesOpenGl();
}

bool takesSplats(std::string* why) {
    DeviceLock lock;
    Device* d = scoped();
    if (!d || !d->ready()) {
        if (why) *why = d && !d->problem().empty() ? d->problem() : "no GPU compositor";
        return false;
    }
    return d->takesSplats(why);
}

void setSplatsForTesting(bool take) { gRefuseSplats = !take; }

bool runsNets(std::string* why) {
    DeviceLock lock;
    Device* d = scoped();
    if (!d || !d->ready()) {
        if (why) *why = d && !d->problem().empty() ? d->problem() : "no GPU compositor";
        return false;
    }
    if (gRefuseSplats) {
        if (why) *why = "compute turned off for a test";
        return false;
    }
    // (a device lost and not set up again says so)
    if (!d->runsNets() && why)
        *why = !d->problem().empty() ? d->problem() : "the graphics device has no compute shaders (OpenGL below 4.3, or OpenGL ES below 3.1)";
    return d->runsNets();
}

bool onProcessor() {
    if (gOnProcessor) return true;
    DeviceLock lock;
    Device* d = scoped();
    return d && d->ready() && d->onProcessor();
}

size_t storageBufferLimit() {
    DeviceLock lock;
    Device* d = scoped();
    return d && d->ready() && d->runsNets() ? d->storageLimit() : 0;
}

bool runNet(const NetProgram& program, const std::vector<std::pair<int, const float*>>& inputs,
            const std::vector<std::pair<int, float*>>& outputs, std::string* why, bool* noRoom) {
    if (noRoom) *noRoom = false;
    DeviceLock lock;
    Device* d = scoped();
    if (!d || !d->ready() || waitedFor(*d)) {
        if (why) *why = d && d->ready() ? "busy with a frame" : d && !d->problem().empty() ? d->problem() : "no GPU compositor";
        return false;
    }
    if (gRefuseSplats) {
        if (why) *why = "compute turned off for a test";
        return false;
    }
    std::string whyNot;
    bool room = true;
    const bool ok = d->serve([&] { return d->runNet(program, inputs, outputs, whyNot, room); });
    if (noRoom) *noRoom = !room;
    if (!ok && why) *why = whyNot.empty() ? "the graphics device failed running the network" : whyNot;
    if (ok) {
        double loads = 0;
        for (const NetStep& st : program.steps) {
            auto w = [&](int k) {
                int v;
                std::memcpy(&v, &st.p[k], sizeof v);
                return double(v);
            };
            const double threads = double(st.threads);
            if (st.op == 0) loads += threads * w(4) * w(8) * w(8) * 2;  // (Cin k² inputs and weights an output)
            else if (st.op == 3) loads += threads * w(5) * 2;           // (In inputs and weights an output)
            else if (st.op == 13) loads += threads / 64 * std::ceil(w(5) / 16) * 256;  // (8 x 16 of each a tile, In / 16 times)
            else if (st.op == 14) loads += threads / 64 * w(4) * ((w(8) + 7) * (w(8) + 7) + w(8) * w(8));  // (a tile's inputs and weights, Cin times)
        }
        std::lock_guard statsLock(gStatsMutex);
        ++gStats.netRuns, gStats.netSteps += long(program.steps.size());
        gStats.netLoads += loads;
    }
    return ok;
}

size_t textureBudget() {
    DeviceLock lock;
    Device* d = scoped();
    return d && d->ready() ? d->textureBudget() : 0;
}

void shutdown() {
    std::unique_lock lock(gDeviceMutex);
    gFurther.clear();
    gDevice.reset();
}

bool startsSlowly() {
    if (standIn()) return !gStandDone;
    const QByteArray choice = qgetenv("MONTAGE_GPU").toLower();
    if (switchedOff(choice)) return false;
    const QRhi::Implementation backend = backendFor(choice);
    if (backend != QRhi::D3D11 && backend != QRhi::D3D12) return false;
    {
        DeviceLock lock;
        if (gDevice && gDevice->ready()) return false;
    }
    return builtBefore(keptShaders(backend)).isEmpty();
}

bool prepareShaders(const std::atomic<bool>& stop, std::string* why) {
    if (const auto stand = standIn()) return standsIn(stand, stop, why);
    Device d;
    return d.prepare(stop, why);
}

void keepShadersForTesting(bool everywhere) { gKeepEverywhere = everywhere; }
bool startedFromKeptShaders() {
    DeviceLock lock;
    return gDevice && gDevice->ready() && gDevice->fromKept();
}

bool execute(const Frame& frame, Image* out, QImage* out8, std::string* why) {
    const stages::Scope stage("gpu");  // (core/StageTimes.h: the GPU's part of the frame, waited for)
    DeviceLock lock;
    Device* d = scoped();
    if (!d || !d->ready() || waitedFor(*d)) return false;
    long filters = 0, mixes = 0, mapped = 0, copied = 0, imported = 0, builds = 0, shapes = 0, steps = 0, made = 0, readBacks = 0;
    long splatLayers = 0, splats = 0, splatBatches = 0, blurred = 0, placements = 0;
    size_t held = 0, peak = 0, tables = 0;
    std::string hwFallback, overBudget;
    const bool ok = d->serve([&] {
        const bool drawn = d->draw(frame, out, out8);
        filters = d->filterPasses, mixes = d->mixPasses, builds = d->shaderBuilds, shapes = d->shapeLayers;
        splatLayers = d->splatLayers, splats = d->splatsDrawn, splatBatches = d->splatBatches;
        blurred = d->blurredLayers, placements = d->blurPlacements;
        mapped = d->hwMapped, copied = d->hwGpuCopies, imported = d->hwImports, hwFallback = d->hwFallback, steps = d->textureSteps, readBacks = d->pictureReadBacks;
        made = d->texturesMade;
        held = d->heldBytes, peak = d->peakBytes, tables = d->tableBytes, overBudget = d->overBudget;
        return drawn;
    });
    if (!ok && !overBudget.empty()) {
        if (why) *why = overBudget;
        if (logFallbacks()) std::fprintf(stderr, "montage gpu: a frame not drawn: %s\n", overBudget.c_str());
    }
    std::lock_guard statsLock(gStatsMutex);
    gStats.textureBytes = held, gStats.tableBytes = tables, gStats.textureBudget = d->textureBudget();
    gStats.textureBytesPeak = std::max(gStats.textureBytesPeak, peak);
    if (!ok && !overBudget.empty()) ++gStats.overBudget;
    if (ok) {
        if (!frame.part) {
            ++gStats.gpuFrames;
            if (gStats.deviceFrames.size() <= size_t(d->number())) gStats.deviceFrames.resize(size_t(d->number()) + 1);
            ++gStats.deviceFrames[size_t(d->number())];
        }
        gStats.filterPasses += filters;
        gStats.mixPasses += mixes;
        gStats.shapeLayers += shapes;
        gStats.splatLayers += splatLayers, gStats.splatsDrawn += splats, gStats.splatBatches += splatBatches;
        gStats.blurredLayers += blurred, gStats.blurPlacements += placements;
        gStats.textureSteps += steps;
        gStats.pictureReadBacks += readBacks;
    }
    gStats.shaderBuilds += builds;
    gStats.texturesMade += made;
    gStats.hwMapped += mapped;
    gStats.hwGpuCopies += copied;
    gStats.hwImports += imported;
    if (!hwFallback.empty()) gStats.lastHwFallback = hwFallback;
    return ok;
}

std::string mappedHardware() {
    DeviceLock lock;
    Device* d = scoped();
    return d && d->ready() ? d->mapped() : std::string();
}

void loseDeviceForTesting(bool forGood) {
    DeviceLock lock;
    if (!gDevice) return;
    gDevice->loseForGood = forGood;
    gDevice->lose = true;
}

std::vector<HlslShader> hlslShadersForTesting() {
    std::vector<HlslShader> out;
    auto add = [&](const char* name, const char* profile, const unsigned char* data, size_t size) {
        const QShaderCode code = shader(data, size).shader(QShaderKey(QShader::HlslShader, QShaderVersion(50)));
        out.push_back({name, code.entryPoint().toStdString(), profile, code.shader().toStdString()});
    };
    add("gpuquad.vert", "vs_5_0", kQuadVertQsb, sizeof kQuadVertQsb);
    add("gpusplat.vert", "vs_5_0", kSplatVertQsb, sizeof kSplatVertQsb);
    add("gpucolor.frag", "ps_5_0", kColorFragQsb, sizeof kColorFragQsb);
    add("gpucomposite.frag", "ps_5_0", kCompositeFragQsb, sizeof kCompositeFragQsb);
    add("gpuoutput.frag", "ps_5_0", kOutputFragQsb, sizeof kOutputFragQsb);
    add("gpufilter.frag", "ps_5_0", kFilterFragQsb, sizeof kFilterFragQsb);
    add("gpueffects.frag", "ps_5_0", kEffectsFragQsb, sizeof kEffectsFragQsb);
    add("gpumix.frag", "ps_5_0", kMixFragQsb, sizeof kMixFragQsb);
    add("gpusplat.frag", "ps_5_0", kSplatFragQsb, sizeof kSplatFragQsb);
    add("gpusplatsort.comp", "cs_5_0", kSplatsortCompQsb, sizeof kSplatsortCompQsb);
    add("gpunet.comp", "cs_5_0", kNetCompQsb, sizeof kNetCompQsb);
    return out;
}

void setStorageBufferLimitForTesting(size_t bytes) { gStorageLimit = bytes; }
void setBufferRefusedForTesting(size_t bytes) { gRefusedOver = bytes; }

void refuseHardwareFramesForTesting(bool refuse) { gRefuseHw = refuse; }

void setTextureBudgetForTesting(size_t bytes) {
    DeviceLock lock;
    if (gDevice) gDevice->budget = bytes;
}

void setTextureLimitForTesting(size_t bytes) {
    DeviceLock lock;
    if (gDevice) gDevice->limit = bytes;
}

void setIdleReleaseForTesting(int ms) {
    DeviceLock lock;
    if (gDevice) gDevice->idleMs = ms > 0 ? ms : Device::kIdleReleaseMs;
}

}  // namespace montage::gpu

#endif
