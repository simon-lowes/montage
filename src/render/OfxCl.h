// Montage — OpenCL for OpenFX plug-ins that render with it (OpenFX 1.5's OpenCL Buffers render): the system's OpenCL
// library, loaded when first used, its first GPU device, and for each render a command queue and the buffers that
// hold the pictures the plug-in reads and writes. Where there is no OpenCL library or no GPU device, plug-ins render
// on the CPU as before.
#pragma once

#include <cstddef>
#include <memory>
#include <string>

namespace montage::ofx::cl {

struct Found;  // the library's calls, its GPU device and a context on it

// Whether a GPU device can be had through the OpenCL library (MONTAGE_OPENCL_LIBRARY names one to use instead of the
// system's: a loader installed elsewhere); why not when not. Looked for again when MONTAGE_OPENCL_LIBRARY changes.
bool available(std::string* why = nullptr);
std::string deviceName();  // the GPU device's name ("" without one)

// A command queue on the GPU device, for one render, and the buffers made on it. Buffers are cl_mem handles; the
// queue is a cl_command_queue, both given to the plug-in as pointers.
class Session {
public:
    Session() = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session();
    bool open(std::string* why = nullptr);
    void* queue() const { return queue_; }
    // A buffer of `bytes`, holding a copy of `data` when it is given; null where the device has no room.
    void* buffer(size_t bytes, const void* data = nullptr);
    // The buffer's contents into `to`, after all the queue holds now has run.
    bool read(void* buffer, void* to, size_t bytes);
    void release(void* buffer);

private:
    std::shared_ptr<const Found> found_;  // (as found when opened, while the library is looked for again)
    void* queue_ = nullptr;
};

}  // namespace montage::ofx::cl
