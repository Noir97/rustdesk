// Offline lab device. One fixed-rate duplex endpoint, mono Float32.
// Only virtual output is looped to input. This plug-in has no hardware or network access.
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CFPlugInCOM.h>
#include <mach/mach_time.h>
#include <math.h>
#include <stdatomic.h>
#include <string.h>
#include <pthread.h>

typedef AudioServerPlugInDriverRef Driver;
typedef AudioObjectID Id;
typedef AudioObjectPropertyAddress Address;
typedef AudioServerPlugInIOCycleInfo Cycle;
enum {
    plugin = kAudioObjectPlugInObject,
    device = 2,
    input = 3,
    output = 4,
    rate = 48000,
    period = 16384,
    offset = 512
};
#define UID CFSTR("local.rdmic.lab.mono48")
#define NAME CFSTR("RD Mic Lab")
#define BAD kAudioHardwareIllegalOperationError
#define UNKNOWN kAudioHardwareUnknownPropertyError
#define SIZE_ERROR kAudioHardwareBadPropertySizeError

static AudioServerPlugInDriverInterface api;
static AudioServerPlugInDriverInterface *iface = &api;
static _Atomic unsigned refs = 1, starts, activeIn = 1, activeOut = 1;
static _Atomic uint64_t epoch, seed;
// A single atomic holds both the sample and its time tag. Avoid locks and heap work in IO.
_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2, "lock-free 64-bit atomics required");
static _Atomic uint64_t ring[period];
static pthread_mutex_t state = PTHREAD_MUTEX_INITIALIZER;
static double ticksPerFrame;
static AudioServerPlugInHostRef host;
static ULONG retain(void *p) { return ++refs; }
static ULONG release(void *p) {
    unsigned old = refs;
    while (old > 1 && !atomic_compare_exchange_weak(&refs, &old, old - 1)) {
    }
    return old > 1 ? old - 1 : 1;
}
static HRESULT query(void *p, REFIID iid, LPVOID *out) {
    if (!out)
        return E_POINTER;
    *out = NULL;
    CFUUIDRef uuid = CFUUIDCreateFromUUIDBytes(NULL, iid);
    bool ok = CFEqual(uuid, IUnknownUUID) || CFEqual(uuid, kAudioServerPlugInDriverInterfaceUUID);
    CFRelease(uuid);
    if (!ok)
        return E_NOINTERFACE;
    *out = &iface;
    retain(p);
    return S_OK;
}
__attribute__((visibility("default"))) void *RDMicFactory(CFAllocatorRef alloc, CFUUIDRef type) {
    if (!type || !CFEqual(type, kAudioServerPlugInTypeUUID))
        return NULL;
    retain(&iface);
    return &iface;
}
static OSStatus init(Driver d, AudioServerPlugInHostRef h) {
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    ticksPerFrame = 1e9 * tb.denom / tb.numer / rate;
    host = h;
    epoch = mach_absolute_time();
    return noErr;
}
static OSStatus create(Driver d, CFDictionaryRef dict, const AudioServerPlugInClientInfo *i, Id *id) {
    return kAudioHardwareUnsupportedOperationError;
}
static OSStatus destroy(Driver d, Id id) { return kAudioHardwareUnsupportedOperationError; }
static OSStatus client(Driver d, Id id, const AudioServerPlugInClientInfo *c) {
    return id == device ? noErr : kAudioHardwareBadObjectError;
}
static OSStatus change(Driver d, Id id, UInt64 action, void *info) {
    return kAudioHardwareUnsupportedOperationError;
}
static const AudioStreamBasicDescription pcm = {.mSampleRate = rate,
                                                .mFormatID = kAudioFormatLinearPCM,
                                                .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
                                                .mBytesPerPacket = 4,
                                                .mFramesPerPacket = 1,
                                                .mBytesPerFrame = 4,
                                                .mChannelsPerFrame = 1,
                                                .mBitsPerChannel = 32};
static OSStatus deliver(UInt32 count, const void *value, UInt32 cap, UInt32 *size, void *out) {
    *size = count;
    if (out && count) {
        if (cap < count)
            return SIZE_ERROR;
        memcpy(out, value, count);
    }
    return noErr;
}
#define DATA(v) return deliver(sizeof(v), &(v), cap, size, out)
#define NUM(v)                                                                                          \
    do {                                                                                                \
        UInt32 n = (v);                                                                                 \
        DATA(n);                                                                                        \
    } while (0)
#define STR(v)                                                                                          \
    do {                                                                                                \
        CFStringRef str = (v);                                                                          \
        if (out && cap >= sizeof(str))                                                                  \
            CFRetain(str);                                                                              \
        DATA(str);                                                                                      \
    } while (0)
#define EMPTY return deliver(0, NULL, cap, size, out)

static OSStatus get(Driver d, Id id, pid_t pid, const Address *a, UInt32 qsize, const void *qual,
                    UInt32 cap, UInt32 *size, void *out) {
    if (id < plugin || id > output)
        return kAudioHardwareBadObjectError;
    if (!a || !size)
        return BAD;
    const UInt32 prop = a->mSelector, scope = a->mScope;
    const AudioValueRange range = {rate, rate};
    const AudioStreamRangedDescription format = {pcm, range};
    const Float64 hz = rate;
    const Id streams[2] = {input, output};
    switch (prop) {
    case kAudioObjectPropertyBaseClass:
        NUM(kAudioObjectClassID);
    case kAudioObjectPropertyClass:
        NUM(id == plugin   ? kAudioPlugInClassID
            : id == device ? kAudioDeviceClassID
                           : kAudioStreamClassID);
    case kAudioObjectPropertyOwner:
        NUM(id == plugin ? kAudioObjectUnknown : id == device ? plugin : device);
    case kAudioObjectPropertyName:
        STR(id == input ? CFSTR("Remote microphone") : id == output ? CFSTR("Remote feed") : NAME);
    case kAudioObjectPropertyManufacturer:
        STR(CFSTR("Local Audio Lab"));
    case kAudioObjectPropertyOwnedObjects:
        if (id == plugin)
            NUM(device);
        if (id != device)
            EMPTY;
        break;
    }
    if (id == plugin) {
        switch (prop) {
        case kAudioPlugInPropertyBundleID:
            STR(CFSTR("local.rdmic.lab.driver"));
        case kAudioPlugInPropertyResourceBundle:
            STR(CFSTR(""));
        case kAudioPlugInPropertyDeviceList:
            NUM(device);
        case kAudioPlugInPropertyTranslateUIDToDevice: {
            if (!out)
                NUM(kAudioObjectUnknown);
            if (!qual || qsize != sizeof(CFStringRef))
                return SIZE_ERROR;
            CFStringRef uid = *(CFStringRef const *)qual;
            NUM(uid && CFEqual(uid, UID) ? device : kAudioObjectUnknown);
        }
        case kAudioPlugInPropertyBoxList:
        case kAudioPlugInPropertyClockDeviceList:
            EMPTY;
        case kAudioPlugInPropertyTranslateUIDToBox:
        case kAudioPlugInPropertyTranslateUIDToClockDevice:
            NUM(kAudioObjectUnknown);
        }
    } else if (id == device) {
        switch (prop) {
        case kAudioObjectPropertyModelName:
            STR(NAME);
        case kAudioDevicePropertyDeviceUID:
            STR(UID);
        case kAudioDevicePropertyModelUID:
            STR(CFSTR("local.rdmic.lab.v1"));
        case kAudioDevicePropertyTransportType:
            NUM(kAudioDeviceTransportTypeVirtual);
        case kAudioDevicePropertyRelatedDevices:
            NUM(device);
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
            NUM(0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
            NUM(scope == kAudioObjectPropertyScopeInput);
        case kAudioDevicePropertyClockIsStable:
        case kAudioDevicePropertyDeviceIsAlive:
            NUM(1);
        case kAudioDevicePropertyDeviceIsRunning:
            NUM(starts > 0);
        case kAudioDevicePropertyLatency:
            NUM(scope == kAudioObjectPropertyScopeInput ? offset : 0);
        case kAudioObjectPropertyControlList:
            EMPTY;
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
            if (scope == kAudioObjectPropertyScopeInput)
                NUM(input);
            if (scope == kAudioObjectPropertyScopeOutput)
                NUM(output);
            if (scope == kAudioObjectPropertyScopeGlobal)
                DATA(streams);
            EMPTY;
        case kAudioDevicePropertyNominalSampleRate:
            DATA(hz);
        case kAudioDevicePropertyAvailableNominalSampleRates:
            DATA(range);
        case kAudioDevicePropertyZeroTimeStampPeriod:
            NUM(period);
        }
    } else {
        switch (prop) {
        case kAudioStreamPropertyIsActive:
            NUM(id == input ? activeIn : activeOut);
        case kAudioStreamPropertyDirection:
            NUM(id == input);
        case kAudioStreamPropertyTerminalType:
            NUM(id == input ? kAudioStreamTerminalTypeMicrophone : kAudioStreamTerminalTypeLine);
        case kAudioStreamPropertyStartingChannel:
            NUM(1);
        case kAudioStreamPropertyLatency:
            NUM(0);
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            DATA(pcm);
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats:
            DATA(format);
        }
    }
    return UNKNOWN;
}
static OSStatus sizeOf(Driver d, Id id, pid_t pid, const Address *a, UInt32 q, const void *v,
                       UInt32 *s) {
    return get(d, id, pid, a, q, v, 0, s, NULL);
}
static Boolean has(Driver d, Id id, pid_t pid, const Address *a) {
    UInt32 size;
    return !sizeOf(d, id, pid, a, 0, NULL, &size);
}
static OSStatus writable(Driver d, Id id, pid_t pid, const Address *a, Boolean *out) {
    if (!out || !has(d, id, pid, a))
        return UNKNOWN;
    *out = (id == input || id == output) && a->mSelector == kAudioStreamPropertyIsActive;
    return noErr;
}
static OSStatus set(Driver d, Id id, pid_t pid, const Address *a, UInt32 q, const void *v, UInt32 size,
                    const void *data) {
    Boolean ok;
    if (writable(d, id, pid, a, &ok) || !ok)
        return BAD;
    if (size != sizeof(UInt32) || !data)
        return SIZE_ERROR;
    unsigned flag = *(const UInt32 *)data != 0;
    if (atomic_exchange(id == input ? &activeIn : &activeOut, flag) != flag && host)
        host->PropertiesChanged(host, id, 1, a);
    return noErr;
}
static OSStatus start(Driver d, Id id, UInt32 cid) {
    if (id != device)
        return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&state);
    if (starts == 0) {
        for (unsigned i = 0; i < period; i++)
            atomic_store_explicit(&ring[i], 0, memory_order_relaxed);
        epoch = mach_absolute_time();
        seed++;
    }
    ++starts;
    pthread_mutex_unlock(&state);
    return noErr;
}
static OSStatus stop(Driver d, Id id, UInt32 cid) {
    if (id != device)
        return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&state);
    OSStatus result = starts == 0 ? BAD : noErr;
    if (!result)
        --starts;
    pthread_mutex_unlock(&state);
    return result;
}
static OSStatus timestamp(Driver d, Id id, UInt32 cid, Float64 *sample, UInt64 *time, UInt64 *stamp) {
    if (id != device || !sample || !time || !stamp)
        return BAD;
    UInt64 base = epoch;
    *sample = floor((mach_absolute_time() - base) / (ticksPerFrame * period)) * period;
    *time = base + (UInt64)(*sample * ticksPerFrame);
    *stamp = seed;
    return noErr;
}
static OSStatus will(Driver d, Id id, UInt32 cid, UInt32 op, Boolean *yes, Boolean *inplace) {
    if (id != device || !yes || !inplace)
        return BAD;
    *yes = (op == kAudioServerPlugInIOOperationWriteMix || op == kAudioServerPlugInIOOperationReadInput);
    *inplace = true;
    return noErr;
}
static OSStatus edge(Driver d, Id id, UInt32 cid, UInt32 op, UInt32 count, const Cycle *c) {
    return id == device ? noErr : kAudioHardwareBadObjectError;
}
static OSStatus io(Driver d, Id id, Id stream, UInt32 cid, UInt32 op, UInt32 count, const Cycle *c,
                   void *buf, void *other) {
    bool write = op == kAudioServerPlugInIOOperationWriteMix;
    if (!write && op != kAudioServerPlugInIOOperationReadInput)
        return kAudioHardwareUnsupportedOperationError;
    if (id != device || stream != (write ? output : input) || !buf || !c || count > period)
        return BAD;
    float *samples = buf;
    double t = write ? c->mOutputTime.mSampleTime : c->mInputTime.mSampleTime - offset;
    if (!isfinite(t) || fabs(t) > 0x1p52)
        return BAD;
    int64_t frame = (int64_t)t;
    bool live = starts && activeIn && activeOut;
    for (UInt32 i = 0; i < count; i++, frame++) {
        _Atomic uint64_t *cell = &ring[(uint64_t)frame & (period - 1)];
        // The low 14 frame bits are implicit in the ring offset. Tag wrap exceeds 40 years at 48 kHz.
        uint64_t tag = (((uint64_t)frame / period) + 1) << 32;
        uint32_t bits = 0;
        if (write) {
            if (live && isfinite(samples[i]))
                memcpy(&bits, &samples[i], 4);
            atomic_store_explicit(cell, tag | bits, memory_order_relaxed);
        } else {
            uint64_t word = atomic_load_explicit(cell, memory_order_relaxed);
            if (live && frame >= 0 && (word >> 32) == (tag >> 32))
                bits = (uint32_t)word;
            memcpy(&samples[i], &bits, 4);
        }
    }
    return noErr;
}
static AudioServerPlugInDriverInterface api = {.QueryInterface = query,
                                               .AddRef = retain,
                                               .Release = release,
                                               .Initialize = init,
                                               .CreateDevice = create,
                                               .DestroyDevice = destroy,
                                               .AddDeviceClient = client,
                                               .RemoveDeviceClient = client,
                                               .PerformDeviceConfigurationChange = change,
                                               .AbortDeviceConfigurationChange = change,
                                               .HasProperty = has,
                                               .IsPropertySettable = writable,
                                               .GetPropertyDataSize = sizeOf,
                                               .GetPropertyData = get,
                                               .SetPropertyData = set,
                                               .StartIO = start,
                                               .StopIO = stop,
                                               .GetZeroTimeStamp = timestamp,
                                               .WillDoIOOperation = will,
                                               .BeginIOOperation = edge,
                                               .DoIOOperation = io,
                                               .EndIOOperation = edge};
