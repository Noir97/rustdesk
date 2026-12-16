// In-process plug-in host. No mic capture, playback, HAL registration or audio settings.
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CFPlugInCOM.h>
#include <assert.h>
#include <math.h>
#include <opus/opus.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
typedef AudioServerPlugInDriverRef Driver;
typedef AudioObjectID Id;
typedef AudioObjectPropertyAddress Addr;
static struct AudioServerPlugInHostInterface fakeHost;
static Driver d;
static Id dev, in, out;
enum { delay = 512, frames = 480 };
static void property(Id id, UInt32 selector, UInt32 scope, UInt32 n, void *v) {
    Addr a = {selector, scope, 0};
    UInt32 size;
    assert((*d)->HasProperty(d, id, 0, &a));
    assert(!(*d)->GetPropertyDataSize(d, id, 0, &a, 0, NULL, &size) && size == n);
    assert(!(*d)->GetPropertyData(d, id, 0, &a, 0, NULL, n, &size, v) && size == n);
}
static void transfer(bool write, int64_t t, float *p, unsigned n) {
    AudioServerPlugInIOCycleInfo cycle = {0};
    cycle.mInputTime.mSampleTime = cycle.mOutputTime.mSampleTime = t;
    UInt32 op = write ? kAudioServerPlugInIOOperationWriteMix : kAudioServerPlugInIOOperationReadInput;
    assert(!(*d)->DoIOOperation(d, dev, write ? out : in, 0, op, n, &cycle, p, NULL));
}
static void silence(int64_t t) {
    float x[frames];
    memset(x, 1, sizeof(x));
    transfer(false, t, x, frames);
    for (unsigned i = 0; i < frames; i++)
        assert(x[i] == 0);
}
static void opus_test(int hz, int channels) {
    int err = 0;
    OpusEncoder *enc = opus_encoder_create(hz, channels, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &err);
    assert(enc && !err);
    OpusDecoder *dec = opus_decoder_create(48000, 1, &err);
    assert(dec && !err);
    float input[960], mono[5760], result[frames];
    unsigned char packet[4096];
    int n = hz / 100;
    double power = 0, projection_s = 0, projection_c = 0;
    for (int block = 0; block < 200; block++) {
        for (int i = 0; i < n; i++) {
            float v = 0.25f * sinf(2 * M_PI * 1000 * (i + n * block) / hz);
            for (int ch = 0; ch < channels; ch++)
                input[i * channels + ch] = v;
        }
        int len = opus_encode_float(enc, input, n, packet, sizeof(packet));
        assert(len > 0);
        int got = opus_decode_float(dec, packet, len, mono, 5760, 0);
        assert(got == frames);
        int t = frames * block;
        transfer(true, t, mono, frames);
        // Ask for two unequal chunks, spanning wraparound when applicable.
        transfer(false, t + delay, result, 173);
        transfer(false, t + delay + 173, result + 173, frames - 173);
        assert(!memcmp(mono, result, sizeof(result)));
        for (int i = 0; i < frames; i++) {
            assert(isfinite(result[i]));
            power += result[i] * result[i];
            projection_s += result[i] * sin(2 * M_PI * 1000 * (t + i) / 48000.);
            projection_c += result[i] * cos(2 * M_PI * 1000 * (t + i) / 48000.);
        }
    }
    double ratio =
        2 * (projection_s * projection_s + projection_c * projection_c) / (power * frames * 200);
    assert(power > 100 && ratio > 0.85);
    printf("Opus %d Hz x %d -> 48000 Hz mono: 200 blocks, bit-identical loopback, tone energy %.2f%%\n",
           hz, channels, ratio * 100);
    silence(200 * frames + delay);
    opus_decoder_destroy(dec);
    opus_encoder_destroy(enc);
}
int main(int argc, char **argv) {
    assert(argc == 2);
    CFURLRef url =
        CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)argv[1], strlen(argv[1]), true);
    CFPlugInRef plug = CFPlugInCreate(NULL, url);
    assert(plug);
    CFArrayRef ids = CFPlugInFindFactoriesForPlugInTypeInPlugIn(kAudioServerPlugInTypeUUID, plug);
    assert(ids && CFArrayGetCount(ids) == 1);
    CFUUIDRef uuid = CFArrayGetValueAtIndex(ids, 0);
    void *base = CFPlugInInstanceCreate(NULL, uuid, kAudioServerPlugInTypeUUID);
    assert(base);
    Driver obj = base;
    assert((*obj)->QueryInterface(base, CFUUIDGetUUIDBytes(kAudioServerPlugInDriverInterfaceUUID),
                                  (void **)&d) == S_OK);
    (*obj)->Release(base);
    assert(!(*d)->Initialize(d, &fakeHost));
    property(kAudioObjectPlugInObject, kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal,
             sizeof(dev), &dev);
    property(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, sizeof(in), &in);
    property(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, sizeof(out), &out);
    UInt32 allowed = 0;
    property(dev, kAudioDevicePropertyDeviceCanBeDefaultDevice, kAudioObjectPropertyScopeInput, 4,
             &allowed);
    assert(allowed == 1);
    property(dev, kAudioDevicePropertyDeviceCanBeDefaultDevice, kAudioObjectPropertyScopeOutput, 4,
             &allowed);
    assert(!allowed);
    CFStringRef name = NULL;
    property(dev, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, sizeof(name), &name);
    assert(CFEqual(name, CFSTR("RD Mic Lab")));
    CFRelease(name);
    for (int i = 0; i < 2; i++) {
        AudioStreamBasicDescription pcm;
        property(i ? in : out, kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal,
                 sizeof(pcm), &pcm);
        assert(pcm.mSampleRate == 48000 && pcm.mChannelsPerFrame == 1 && pcm.mBytesPerFrame == 4);
    }
    Addr uidAddress = {kAudioPlugInPropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal, 0};
    CFStringRef uid = CFSTR("local.rdmic.lab.mono48");
    UInt32 size = 0;
    Id translated = 0;
    assert(!(*d)->GetPropertyData(d, kAudioObjectPlugInObject, 0, &uidAddress, sizeof(uid), &uid,
                                  sizeof(Id), &size, &translated));
    assert(translated == dev && size == sizeof(Id));
    uid = CFSTR("not-our-microphone");
    assert(!(*d)->GetPropertyData(d, kAudioObjectPlugInObject, 0, &uidAddress, sizeof(uid), &uid,
                                  sizeof(Id), &size, &translated));
    assert(translated == kAudioObjectUnknown);
    assert((*d)->GetPropertyData(d, kAudioObjectPlugInObject, 0, &uidAddress, sizeof(uid), &uid, 1,
                                 &size, &translated) == kAudioHardwareBadPropertySizeError);
    assert(!(*d)->StartIO(d, dev, 1) && !(*d)->StartIO(d, dev, 2));
    Float64 sample;
    UInt64 clock, seed;
    assert(!(*d)->GetZeroTimeStamp(d, dev, 1, &sample, &clock, &seed) && clock && seed);
    silence(0);
    for (int i = 0; i < 5; i++)
        for (int c = 1; c <= 2; c++)
            opus_test((int[]){8000, 12000, 16000, 24000, 48000}[i], c);
    float x[frames] = {1.0f, NAN};
    transfer(true, 0, x, frames);
    assert(!(*d)->StopIO(d, dev, 1));
    transfer(false, delay, x, frames);
    assert(x[0] == 1 && x[1] == 0);
    silence(16384 + delay);
    assert(!(*d)->StopIO(d, dev, 2));
    assert(!(*d)->StartIO(d, dev, 3));
    silence(delay);
    UInt64 newer;
    assert(!(*d)->GetZeroTimeStamp(d, dev, 3, &sample, &clock, &newer) && newer != seed);
    assert(!(*d)->StopIO(d, dev, 3));
    (*d)->Release(d);
    CFRelease(ids);
    CFRelease(plug);
    CFRelease(url);
    puts("PASS: factory, topology, flags, initial silence, 2000 packets, wrap, underrun, two active "
         "clients, restart");
    return 0;
}
