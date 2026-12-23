#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include <unistd.h>

static double gPeak = 0; static long gFrames = 0; static long gCalls = 0;

static OSStatus ioproc(AudioObjectID dev, const AudioTimeStamp* now, const AudioBufferList* inData,
                       const AudioTimeStamp* inTime, AudioBufferList* outData, const AudioTimeStamp* outTime,
                       void* refCon) {
    (void)dev;(void)now;(void)inTime;(void)outData;(void)outTime;(void)refCon;
    gCalls++;
    if (!inData) return noErr;
    for (UInt32 b = 0; b < inData->mNumberBuffers; ++b) {
        UInt32 n = inData->mBuffers[b].mDataByteSize / sizeof(float);
        const float* p = (const float*)inData->mBuffers[b].mData;
        for (UInt32 i = 0; i < n; ++i) { double a = fabs(p[i]); if (a > gPeak) gPeak = a; }
    }
    if (inData->mNumberBuffers > 0) gFrames += inData->mBuffers[0].mDataByteSize / (2*sizeof(float));
    return noErr;
}

int main(void) {
    AudioObjectPropertyAddress addr = { kAudioHardwarePropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    CFStringRef uid = CFSTR("com.brahard.BRoices.Device");
    AudioDeviceID dev = kAudioObjectUnknown; UInt32 size = sizeof(dev);
    OSStatus st = AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, sizeof(uid), &uid, &size, &dev);
    printf("translate uid -> st=%d dev=%u\n", (int)st, (unsigned)dev);
    if (dev == kAudioObjectUnknown) return 1;

    AudioStreamBasicDescription fmt; size = sizeof(fmt);
    AudioObjectPropertyAddress fa = { kAudioDevicePropertyStreamFormat, kAudioDevicePropertyScopeInput, 0 };
    st = AudioObjectGetPropertyData(dev, &fa, 0, NULL, &size, &fmt);
    printf("stream format -> st=%d rate=%.0f ch=%u flags=%u bpf=%u\n", (int)st, fmt.mSampleRate, fmt.mChannelsPerFrame, fmt.mFormatFlags, fmt.mBytesPerFrame);

    AudioDeviceIOProcID proc = NULL;
    st = AudioDeviceCreateIOProcID(dev, ioproc, NULL, &proc);
    printf("create ioproc -> %d\n", (int)st);
    if (st != noErr) return 2;
    st = AudioDeviceStart(dev, proc);
    printf("start -> %d\n", (int)st);
    usleep(1500000);
    AudioDeviceStop(dev, proc);
    printf("calls=%ld frames=%ld peak=%.6f\n", gCalls, gFrames, gPeak);
    AudioDeviceDestroyIOProcID(dev, proc);
    return 0;
}
