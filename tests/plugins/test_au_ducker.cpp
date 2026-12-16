// An Audio Unit for Montage's tests with a key input, registered in the test's own process (macOS only): "aufx:mtdk:Mtge"
// turns its main input (bus 0) down by what arrives on its second input bus (the key), sample for sample:
// out = in * (1 - min(1, |key|)), as the CLAP, VST3 and LV2 test plug-ins do. With nothing connected to the key bus,
// or silence there, the sound passes unchanged. It is an AUv2 unit written against the AudioComponent plug-in
// interface, so AudioComponentFindNext and AudioComponentInstanceNew find and make it as they would an installed one.
#include <AudioToolbox/AudioToolbox.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

struct Ducker {
    AudioComponentPlugInInterface iface;  // (first: the instance is reached through a pointer to it)
    AudioStreamBasicDescription format[3]{};  // input bus 0, input bus 1 (the key), output bus 0
    AURenderCallbackStruct pull[2]{};
    UInt32 maxFrames = 1156;
    bool initialized = false;
    std::vector<float> in, key;
    std::vector<char> abl;
};

AudioStreamBasicDescription stereoFloat(double rate) {
    AudioStreamBasicDescription f{};
    f.mSampleRate = rate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved;
    f.mBytesPerPacket = f.mBytesPerFrame = 4;
    f.mFramesPerPacket = 1;
    f.mChannelsPerFrame = 2;
    f.mBitsPerChannel = 32;
    return f;
}

// Which of `format` a scope and element name; -1 none.
int slot(AudioUnitScope scope, AudioUnitElement element) {
    if (scope == kAudioUnitScope_Input && element < 2) return int(element);
    if (scope == kAudioUnitScope_Output && element == 0) return 2;
    return -1;
}

OSStatus initialize(void* self) {
    auto* d = static_cast<Ducker*>(self);
    d->in.assign(size_t(d->format[0].mChannelsPerFrame) * d->maxFrames, 0.0f);
    d->key.assign(size_t(d->format[1].mChannelsPerFrame) * d->maxFrames, 0.0f);
    d->abl.assign(sizeof(AudioBufferList) + 2 * sizeof(AudioBuffer), 0);
    d->initialized = true;
    return noErr;
}

OSStatus uninitialize(void* self) {
    static_cast<Ducker*>(self)->initialized = false;
    return noErr;
}

OSStatus getPropertyInfo(void*, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element, UInt32* size, Boolean* writable) {
    UInt32 sz = 0;
    Boolean w = false;
    switch (id) {
        case kAudioUnitProperty_StreamFormat:
            if (slot(scope, element) < 0) return kAudioUnitErr_InvalidElement;
            sz = sizeof(AudioStreamBasicDescription);
            w = true;
            break;
        case kAudioUnitProperty_ElementCount: sz = sizeof(UInt32); break;
        case kAudioUnitProperty_MaximumFramesPerSlice: sz = sizeof(UInt32); w = true; break;
        case kAudioUnitProperty_Latency:
        case kAudioUnitProperty_TailTime: sz = sizeof(Float64); break;
        case kAudioUnitProperty_ParameterList: sz = 0; break;
        case kAudioUnitProperty_SetRenderCallback: sz = sizeof(AURenderCallbackStruct); w = true; break;
        default: return kAudioUnitErr_InvalidProperty;
    }
    if (size) *size = sz;
    if (writable) *writable = w;
    return noErr;
}

OSStatus getProperty(void* self, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element, void* data, UInt32* size) {
    auto* d = static_cast<Ducker*>(self);
    switch (id) {
        case kAudioUnitProperty_StreamFormat: {
            const int s = slot(scope, element);
            if (s < 0) return kAudioUnitErr_InvalidElement;
            if (*size < sizeof(AudioStreamBasicDescription)) return kAudioUnitErr_InvalidPropertyValue;
            std::memcpy(data, &d->format[s], sizeof(AudioStreamBasicDescription));
            *size = sizeof(AudioStreamBasicDescription);
            return noErr;
        }
        case kAudioUnitProperty_ElementCount: {
            const UInt32 n = scope == kAudioUnitScope_Input ? 2 : 1;
            std::memcpy(data, &n, sizeof n);
            *size = sizeof n;
            return noErr;
        }
        case kAudioUnitProperty_MaximumFramesPerSlice:
            std::memcpy(data, &d->maxFrames, sizeof(UInt32));
            *size = sizeof(UInt32);
            return noErr;
        case kAudioUnitProperty_Latency:
        case kAudioUnitProperty_TailTime: {
            const Float64 none = 0;
            std::memcpy(data, &none, sizeof none);
            *size = sizeof none;
            return noErr;
        }
        case kAudioUnitProperty_ParameterList: *size = 0; return noErr;
        default: return kAudioUnitErr_InvalidProperty;
    }
}

OSStatus setProperty(void* self, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element, const void* data, UInt32 size) {
    auto* d = static_cast<Ducker*>(self);
    switch (id) {
        case kAudioUnitProperty_StreamFormat: {
            const int s = slot(scope, element);
            if (s < 0) return kAudioUnitErr_InvalidElement;
            if (size < sizeof(AudioStreamBasicDescription) || d->initialized) return kAudioUnitErr_PropertyNotWritable;
            AudioStreamBasicDescription f;
            std::memcpy(&f, data, sizeof f);
            if (f.mFormatID != kAudioFormatLinearPCM || !(f.mFormatFlags & kAudioFormatFlagIsFloat) ||
                !(f.mFormatFlags & kAudioFormatFlagIsNonInterleaved) || f.mBitsPerChannel != 32 || f.mChannelsPerFrame < 1 ||
                f.mChannelsPerFrame > 2)
                return kAudioUnitErr_FormatNotSupported;
            d->format[s] = f;
            return noErr;
        }
        case kAudioUnitProperty_MaximumFramesPerSlice:
            if (size < sizeof(UInt32)) return kAudioUnitErr_InvalidPropertyValue;
            std::memcpy(&d->maxFrames, data, sizeof(UInt32));
            return noErr;
        case kAudioUnitProperty_SetRenderCallback:
            if (scope != kAudioUnitScope_Input || element > 1) return kAudioUnitErr_InvalidElement;
            if (size < sizeof(AURenderCallbackStruct)) return kAudioUnitErr_InvalidPropertyValue;
            std::memcpy(&d->pull[element], data, sizeof(AURenderCallbackStruct));
            return noErr;
        default: return kAudioUnitErr_InvalidProperty;
    }
}

OSStatus getParameter(void*, AudioUnitParameterID, AudioUnitScope, AudioUnitElement, AudioUnitParameterValue*) {
    return kAudioUnitErr_InvalidParameter;
}
OSStatus setParameter(void*, AudioUnitParameterID, AudioUnitScope, AudioUnitElement, AudioUnitParameterValue, UInt32) {
    return kAudioUnitErr_InvalidParameter;
}
OSStatus reset(void*, AudioUnitScope, AudioUnitElement) { return noErr; }
OSStatus listener(void*, AudioUnitPropertyID, AudioUnitPropertyListenerProc, void*) { return noErr; }
OSStatus notify(void*, AURenderCallback, void*) { return noErr; }

// Pulls `frames` of a bus through what the host connected to it into `into` (channel after channel); the buffers the
// host handed back, which may be its own.
OSStatus pullBus(Ducker* d, int bus, AudioUnitRenderActionFlags* flags, const AudioTimeStamp* ts, UInt32 frames, std::vector<float>& into,
                 const float* (&got)[2]) {
    const UInt32 channels = d->format[bus].mChannelsPerFrame;
    auto* abl = reinterpret_cast<AudioBufferList*>(d->abl.data());
    abl->mNumberBuffers = channels;
    for (UInt32 c = 0; c < channels; ++c) {
        abl->mBuffers[c].mNumberChannels = 1;
        abl->mBuffers[c].mDataByteSize = frames * 4;
        abl->mBuffers[c].mData = &into[size_t(c) * d->maxFrames];
    }
    const OSStatus rc = d->pull[bus].inputProc(d->pull[bus].inputProcRefCon, flags, ts, UInt32(bus), frames, abl);
    if (rc != noErr) return rc;
    for (UInt32 c = 0; c < 2; ++c) got[c] = static_cast<const float*>(abl->mBuffers[std::min(c, channels - 1)].mData);
    return noErr;
}

OSStatus render(void* self, AudioUnitRenderActionFlags* flags, const AudioTimeStamp* ts, UInt32 bus, UInt32 frames, AudioBufferList* io) {
    auto* d = static_cast<Ducker*>(self);
    if (!d->initialized) return kAudioUnitErr_Uninitialized;
    if (bus != 0) return kAudioUnitErr_InvalidElement;
    if (frames > d->maxFrames) return kAudioUnitErr_TooManyFramesToProcess;
    if (!d->pull[0].inputProc) return kAudioUnitErr_NoConnection;
    const float* in[2] = {};
    const float* key[2] = {};
    if (OSStatus rc = pullBus(d, 0, flags, ts, frames, d->in, in); rc != noErr) return rc;
    const bool keyed = d->pull[1].inputProc && pullBus(d, 1, flags, ts, frames, d->key, key) == noErr;
    for (UInt32 c = 0; c < io->mNumberBuffers; ++c) {
        if (!io->mBuffers[c].mData) io->mBuffers[c].mData = &d->in[size_t(std::min<UInt32>(c, d->format[0].mChannelsPerFrame - 1)) * d->maxFrames];
        auto* out = static_cast<float*>(io->mBuffers[c].mData);
        const float* src = in[std::min<UInt32>(c, 1)];
        const float* k = keyed ? key[std::min<UInt32>(c, 1)] : nullptr;
        for (UInt32 i = 0; i < frames; ++i) out[i] = src[i] * (k ? 1.0f - std::fmin(1.0f, std::fabs(k[i])) : 1.0f);
        io->mBuffers[c].mDataByteSize = frames * 4;
    }
    return noErr;
}

AudioComponentMethod lookup(SInt16 selector) {
    switch (selector) {
        case kAudioUnitInitializeSelect: return reinterpret_cast<AudioComponentMethod>(initialize);
        case kAudioUnitUninitializeSelect: return reinterpret_cast<AudioComponentMethod>(uninitialize);
        case kAudioUnitGetPropertyInfoSelect: return reinterpret_cast<AudioComponentMethod>(getPropertyInfo);
        case kAudioUnitGetPropertySelect: return reinterpret_cast<AudioComponentMethod>(getProperty);
        case kAudioUnitSetPropertySelect: return reinterpret_cast<AudioComponentMethod>(setProperty);
        case kAudioUnitGetParameterSelect: return reinterpret_cast<AudioComponentMethod>(getParameter);
        case kAudioUnitSetParameterSelect: return reinterpret_cast<AudioComponentMethod>(setParameter);
        case kAudioUnitResetSelect: return reinterpret_cast<AudioComponentMethod>(reset);
        case kAudioUnitRenderSelect: return reinterpret_cast<AudioComponentMethod>(render);
        case kAudioUnitAddPropertyListenerSelect:
        case kAudioUnitRemovePropertyListenerSelect:
        case kAudioUnitRemovePropertyListenerWithUserDataSelect: return reinterpret_cast<AudioComponentMethod>(listener);
        case kAudioUnitAddRenderNotifySelect:
        case kAudioUnitRemoveRenderNotifySelect: return reinterpret_cast<AudioComponentMethod>(notify);
        default: return nullptr;
    }
}

OSStatus duckerOpen(void*, AudioComponentInstance) { return noErr; }
OSStatus duckerClose(void* self) {
    delete static_cast<Ducker*>(self);
    return noErr;
}

AudioComponentPlugInInterface* factory(const AudioComponentDescription*) {
    auto* d = new Ducker;
    d->iface = AudioComponentPlugInInterface{duckerOpen, duckerClose, lookup, nullptr};
    d->format[0] = d->format[1] = d->format[2] = stereoFloat(48000);
    return &d->iface;
}

}  // namespace

// Registers the unit in this process (once); its id as Montage names Audio Units.
const char* registerTestAuDucker() {
    static const bool registered = [] {
        AudioComponentDescription desc{};
        desc.componentType = kAudioUnitType_Effect;
        desc.componentSubType = 'mtdk';
        desc.componentManufacturer = 'Mtge';
        return AudioComponentRegister(&desc, CFSTR("Montage: Test AU Ducker"), 0x00010000, factory) != nullptr;
    }();
    return registered ? "aufx:mtdk:Mtge" : nullptr;
}
