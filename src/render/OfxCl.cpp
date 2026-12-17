// Montage — OpenCL for OpenFX plug-ins: the open standard's calls, declared here as the specification gives them (no
// OpenCL headers or library are needed to build), and found in the system's OpenCL library when first used.
#include "OfxCl.h"

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

#include "audio/DynLib.h"

#if defined(_WIN32)
#define MONTAGE_CL_CALL __stdcall
#else
#define MONTAGE_CL_CALL
#endif

namespace montage::ofx::cl {

namespace {

using cl_int = int32_t;
using cl_uint = uint32_t;
using cl_ulong = uint64_t;
using cl_bool = cl_uint;
using Handle = void*;  // cl_platform_id, cl_device_id, cl_context, cl_command_queue, cl_mem, cl_event

constexpr cl_int kSuccess = 0;
constexpr cl_ulong kDeviceTypeGpu = 1 << 2;
constexpr cl_uint kDeviceAvailable = 0x1027, kDeviceName = 0x102B;
constexpr cl_ulong kMemReadWrite = 1 << 0, kMemCopyHostPtr = 1 << 5;
constexpr cl_bool kTrue = 1;
constexpr intptr_t kContextPlatform = 0x1084;

struct Api {
    cl_int(MONTAGE_CL_CALL* getPlatformIDs)(cl_uint, Handle*, cl_uint*) = nullptr;
    cl_int(MONTAGE_CL_CALL* getDeviceIDs)(Handle, cl_ulong, cl_uint, Handle*, cl_uint*) = nullptr;
    cl_int(MONTAGE_CL_CALL* getDeviceInfo)(Handle, cl_uint, size_t, void*, size_t*) = nullptr;
    Handle(MONTAGE_CL_CALL* createContext)(const intptr_t*, cl_uint, const Handle*, void(MONTAGE_CL_CALL*)(const char*, const void*, size_t, void*),
                                           void*, cl_int*) = nullptr;
    Handle(MONTAGE_CL_CALL* createCommandQueue)(Handle, Handle, cl_ulong, cl_int*) = nullptr;
    Handle(MONTAGE_CL_CALL* createBuffer)(Handle, cl_ulong, size_t, void*, cl_int*) = nullptr;
    cl_int(MONTAGE_CL_CALL* enqueueReadBuffer)(Handle, Handle, cl_bool, size_t, size_t, void*, cl_uint, const Handle*, Handle*) = nullptr;
    cl_int(MONTAGE_CL_CALL* finish)(Handle) = nullptr;
    cl_int(MONTAGE_CL_CALL* releaseMemObject)(Handle) = nullptr;
    cl_int(MONTAGE_CL_CALL* releaseCommandQueue)(Handle) = nullptr;
};

}  // namespace

struct Found {
    Api api;
    Handle context = nullptr, device = nullptr;
    std::string name;
};

namespace {

struct State {
    std::mutex m;
    bool tried = false;
    std::string triedWith;  // MONTAGE_OPENCL_LIBRARY when it was last looked for
    std::vector<std::unique_ptr<plugins::DynLib>> libraries;  // (never closed: buffers and queues may still use one)
    std::shared_ptr<const Found> found;  // null without a GPU device
    std::string why;
};

State& state() {
    static State s;
    return s;
}

std::vector<std::string> libraryCandidates(const std::string& chosen) {
    if (!chosen.empty()) return {chosen};
#if defined(_WIN32)
    return {"OpenCL.dll"};
#elif defined(__APPLE__)
    return {"/System/Library/Frameworks/OpenCL.framework/OpenCL"};
#else
    return {"libOpenCL.so.1", "libOpenCL.so"};
#endif
}

// Looks for the library and its first available GPU device (with the state's mutex held).
void find(State& s, const std::string& chosen) {
    s.found = nullptr;
    auto lib = std::make_unique<plugins::DynLib>();
    std::string last;
    for (const std::string& path : libraryCandidates(chosen))
        if (lib->open(path, &last)) break;
    if (!lib->isOpen()) {
        s.why = "there is no OpenCL library here";
        return;
    }
    auto f = std::make_shared<Found>();
    Api& a = f->api;
    auto get = [&](auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(lib->symbol(name));
        return fn != nullptr;
    };
    const bool all = get(a.getPlatformIDs, "clGetPlatformIDs") && get(a.getDeviceIDs, "clGetDeviceIDs") &&
                     get(a.getDeviceInfo, "clGetDeviceInfo") && get(a.createContext, "clCreateContext") &&
                     get(a.createCommandQueue, "clCreateCommandQueue") && get(a.createBuffer, "clCreateBuffer") &&
                     get(a.enqueueReadBuffer, "clEnqueueReadBuffer") && get(a.finish, "clFinish") &&
                     get(a.releaseMemObject, "clReleaseMemObject") && get(a.releaseCommandQueue, "clReleaseCommandQueue");
    s.libraries.push_back(std::move(lib));
    if (!all) {
        s.why = "the OpenCL library here lacks calls Montage uses";
        return;
    }
    cl_uint platforms = 0;
    std::vector<Handle> ids;
    if (a.getPlatformIDs(0, nullptr, &platforms) == kSuccess && platforms > 0) {
        ids.resize(platforms);
        if (a.getPlatformIDs(platforms, ids.data(), nullptr) != kSuccess) ids.clear();
    }
    if (ids.empty()) {
        s.why = "OpenCL has no platform here";
        return;
    }
    for (Handle platform : ids) {
        cl_uint n = 0;
        if (a.getDeviceIDs(platform, kDeviceTypeGpu, 0, nullptr, &n) != kSuccess || n == 0) continue;
        std::vector<Handle> devices(n);
        if (a.getDeviceIDs(platform, kDeviceTypeGpu, n, devices.data(), nullptr) != kSuccess) continue;
        for (Handle device : devices) {
            cl_bool up = 0;
            if (a.getDeviceInfo(device, kDeviceAvailable, sizeof up, &up, nullptr) != kSuccess || !up) continue;
            cl_int err = 0;
            const intptr_t props[] = {kContextPlatform, reinterpret_cast<intptr_t>(platform), 0};
            Handle context = a.createContext(props, 1, &device, nullptr, nullptr, &err);
            if (!context || err != kSuccess) continue;
            f->context = context;  // (kept for the process's life, as the library is)
            f->device = device;
            char name[256] = {};
            if (a.getDeviceInfo(device, kDeviceName, sizeof name - 1, name, nullptr) == kSuccess) f->name = name;
            s.found = std::move(f);
            s.why.clear();
            return;
        }
    }
    s.why = "OpenCL has no GPU device here";
}

// What was found (null without a GPU device, with why), looked for once and again when MONTAGE_OPENCL_LIBRARY changes.
std::shared_ptr<const Found> found(std::string* why = nullptr) {
    State& s = state();
    std::lock_guard<std::mutex> lock(s.m);
    const char* env = std::getenv("MONTAGE_OPENCL_LIBRARY");
    const std::string chosen = env ? env : "";
    if (!s.tried || chosen != s.triedWith) {
        s.tried = true;
        s.triedWith = chosen;
        find(s, chosen);
    }
    if (!s.found && why) *why = s.why;
    return s.found;
}

}  // namespace

bool available(std::string* why) { return found(why) != nullptr; }

std::string deviceName() {
    const auto f = found();
    return f ? f->name : std::string();
}

Session::~Session() {
    if (!queue_) return;
    found_->api.finish(queue_);
    found_->api.releaseCommandQueue(queue_);
}

bool Session::open(std::string* why) {
    if (queue_) return true;
    found_ = found(why);
    if (!found_) return false;
    cl_int err = 0;
    // (in order: a buffer read waits for what the plug-in queued before it)
    queue_ = found_->api.createCommandQueue(found_->context, found_->device, 0, &err);
    if (!queue_ || err != kSuccess) {
        queue_ = nullptr;
        if (why) *why = "OpenCL could not make a command queue";
        return false;
    }
    return true;
}

void* Session::buffer(size_t bytes, const void* data) {
    if (!queue_ || bytes == 0) return nullptr;
    cl_int err = 0;
    Handle mem = found_->api.createBuffer(found_->context, kMemReadWrite | (data ? kMemCopyHostPtr : 0), bytes, const_cast<void*>(data), &err);
    if (err != kSuccess) {
        if (mem) found_->api.releaseMemObject(mem);
        return nullptr;
    }
    return mem;
}

bool Session::read(void* buffer, void* to, size_t bytes) {
    if (!queue_ || !buffer) return false;
    return found_->api.enqueueReadBuffer(queue_, buffer, kTrue, 0, bytes, to, 0, nullptr, nullptr) == kSuccess;
}

void Session::release(void* buffer) {
    if (buffer && found_) found_->api.releaseMemObject(buffer);
}

}  // namespace montage::ofx::cl
