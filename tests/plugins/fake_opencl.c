/* A stand-in for an OpenCL library with one GPU device, for the tests of OpenFX plug-ins' OpenCL Buffers render: the
   calls Montage and the test plug-in make, with buffers kept in memory (a write or read copies at once, so a queue has
   nothing left to wait for). fake_opencl_live_buffers says how many buffers are made and not yet released. Only the
   open standard's calls and values, declared here as its specification gives them. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define FAKE_EXPORT __declspec(dllexport)
#define FAKE_CALL __stdcall
#else
#define FAKE_EXPORT __attribute__((visibility("default")))
#define FAKE_CALL
#endif

typedef int32_t cl_int;
typedef uint32_t cl_uint;
typedef uint64_t cl_ulong;

enum {
    kSuccess = 0,
    kDeviceNotFound = -1,
    kInvalidValue = -30,
    kInvalidContext = -34,
    kInvalidCommandQueue = -36,
    kInvalidMemObject = -38,
    kInvalidBufferSize = -61
};
static const cl_ulong kDeviceTypeGpu = 1 << 2, kMemCopyHostPtr = 1 << 5;
static const cl_uint kDeviceAvailable = 0x1027, kDeviceName = 0x102B, kDeviceType = 0x1000;

/* The one platform and device are these two bytes; contexts, queues and buffers are made as asked for. */
static char gPlatform, gDevice;
typedef struct {
    unsigned magic;
} Context;
typedef struct {
    unsigned magic;
    Context* context;
} Queue;
typedef struct {
    unsigned magic;
    size_t size;
    unsigned char* data;
} Buffer;
enum { kContextMagic = 0x6374784e, kQueueMagic = 0x7175654e, kBufferMagic = 0x6275664e };

static int gLiveBuffers;

FAKE_EXPORT int fake_opencl_live_buffers(void) {
    return gLiveBuffers;
}

FAKE_EXPORT cl_int FAKE_CALL clGetPlatformIDs(cl_uint n, void** platforms, cl_uint* count) {
    if ((n == 0) != (platforms == NULL)) return kInvalidValue;
    if (platforms) platforms[0] = &gPlatform;
    if (count) *count = 1;
    return kSuccess;
}

FAKE_EXPORT cl_int FAKE_CALL clGetDeviceIDs(void* platform, cl_ulong type, cl_uint n, void** devices, cl_uint* count) {
    if (platform != &gPlatform || (n == 0) != (devices == NULL)) return kInvalidValue;
    if (!(type & kDeviceTypeGpu)) return kDeviceNotFound;
    if (devices) devices[0] = &gDevice;
    if (count) *count = 1;
    return kSuccess;
}

FAKE_EXPORT cl_int FAKE_CALL clGetDeviceInfo(void* device, cl_uint what, size_t size, void* value, size_t* got) {
    if (device != &gDevice) return kInvalidValue;
    if (what == kDeviceName) {
        static const char name[] = "Montage stand-in GPU";
        if (got) *got = sizeof name;
        if (value) {
            if (size < sizeof name) return kInvalidValue;
            memcpy(value, name, sizeof name);
        }
        return kSuccess;
    }
    if (what == kDeviceAvailable) {
        if (got) *got = sizeof(cl_uint);
        if (value) {
            if (size < sizeof(cl_uint)) return kInvalidValue;
            *(cl_uint*)value = 1;
        }
        return kSuccess;
    }
    if (what == kDeviceType) {
        if (got) *got = sizeof(cl_ulong);
        if (value) {
            if (size < sizeof(cl_ulong)) return kInvalidValue;
            *(cl_ulong*)value = kDeviceTypeGpu;
        }
        return kSuccess;
    }
    return kInvalidValue;
}

FAKE_EXPORT void* FAKE_CALL clCreateContext(const intptr_t* props, cl_uint n, void* const* devices, void* notify, void* user, cl_int* err) {
    (void)props, (void)notify, (void)user;
    if (n != 1 || !devices || devices[0] != &gDevice) {
        if (err) *err = kInvalidValue;
        return NULL;
    }
    Context* c = (Context*)calloc(1, sizeof(Context));
    c->magic = kContextMagic;
    if (err) *err = kSuccess;
    return c;
}

FAKE_EXPORT cl_int FAKE_CALL clReleaseContext(void* context) {
    Context* c = (Context*)context;
    if (!c || c->magic != kContextMagic) return kInvalidContext;
    c->magic = 0;
    free(c);
    return kSuccess;
}

FAKE_EXPORT void* FAKE_CALL clCreateCommandQueue(void* context, void* device, cl_ulong props, cl_int* err) {
    (void)props;
    Context* c = (Context*)context;
    if (!c || c->magic != kContextMagic || device != &gDevice) {
        if (err) *err = !c || c->magic != kContextMagic ? kInvalidContext : kInvalidValue;
        return NULL;
    }
    Queue* q = (Queue*)calloc(1, sizeof(Queue));
    q->magic = kQueueMagic;
    q->context = c;
    if (err) *err = kSuccess;
    return q;
}

FAKE_EXPORT cl_int FAKE_CALL clReleaseCommandQueue(void* queue) {
    Queue* q = (Queue*)queue;
    if (!q || q->magic != kQueueMagic) return kInvalidCommandQueue;
    q->magic = 0;
    free(q);
    return kSuccess;
}

FAKE_EXPORT cl_int FAKE_CALL clFinish(void* queue) {
    const Queue* q = (const Queue*)queue;
    return q && q->magic == kQueueMagic ? kSuccess : kInvalidCommandQueue;
}

FAKE_EXPORT void* FAKE_CALL clCreateBuffer(void* context, cl_ulong flags, size_t size, void* host, cl_int* err) {
    const Context* c = (const Context*)context;
    if (!c || c->magic != kContextMagic) {
        if (err) *err = kInvalidContext;
        return NULL;
    }
    if (size == 0 || ((flags & kMemCopyHostPtr) != 0) != (host != NULL)) {
        if (err) *err = size == 0 ? kInvalidBufferSize : kInvalidValue;
        return NULL;
    }
    Buffer* b = (Buffer*)calloc(1, sizeof(Buffer));
    b->data = (unsigned char*)calloc(1, size);
    if (!b->data) {
        free(b);
        if (err) *err = kInvalidBufferSize;
        return NULL;
    }
    b->magic = kBufferMagic;
    b->size = size;
    if (host) memcpy(b->data, host, size);
    ++gLiveBuffers;
    if (err) *err = kSuccess;
    return b;
}

FAKE_EXPORT cl_int FAKE_CALL clReleaseMemObject(void* mem) {
    Buffer* b = (Buffer*)mem;
    if (!b || b->magic != kBufferMagic) return kInvalidMemObject;
    b->magic = 0;
    free(b->data);
    free(b);
    --gLiveBuffers;
    return kSuccess;
}

static cl_int check(void* queue, void* mem, size_t offset, size_t size, const void* host) {
    const Queue* q = (const Queue*)queue;
    const Buffer* b = (const Buffer*)mem;
    if (!q || q->magic != kQueueMagic) return kInvalidCommandQueue;
    if (!b || b->magic != kBufferMagic) return kInvalidMemObject;
    if (!host || offset > b->size || size > b->size - offset) return kInvalidValue;
    return kSuccess;
}

FAKE_EXPORT cl_int FAKE_CALL clEnqueueReadBuffer(void* queue, void* mem, cl_uint blocking, size_t offset, size_t size, void* to, cl_uint waits,
                                                 const void* waitList, void** event) {
    (void)blocking, (void)waits, (void)waitList;
    const cl_int err = check(queue, mem, offset, size, to);
    if (err != kSuccess) return err;
    memcpy(to, ((Buffer*)mem)->data + offset, size);
    if (event) *event = NULL;
    return kSuccess;
}

FAKE_EXPORT cl_int FAKE_CALL clEnqueueWriteBuffer(void* queue, void* mem, cl_uint blocking, size_t offset, size_t size, const void* from,
                                                  cl_uint waits, const void* waitList, void** event) {
    (void)blocking, (void)waits, (void)waitList;
    const cl_int err = check(queue, mem, offset, size, from);
    if (err != kSuccess) return err;
    memcpy(((Buffer*)mem)->data + offset, from, size);
    if (event) *event = NULL;
    return kSuccess;
}
