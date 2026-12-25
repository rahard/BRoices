#include "VSTInternal.h"

#include "BRoicesShared.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <limits>

namespace broices {
namespace {

constexpr int kInputMaxFrames = 8192;

/* The shared header uses plain float fields; GCC-style __atomic builtins only
   accept integer/pointer destinations, so go through the bit pattern. */
void storeSharedFloat(float* address, float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    __atomic_store_n(reinterpret_cast<uint32_t*>(address), bits, __ATOMIC_RELAXED);
}

double machTimeSeconds() {
    static mach_timebase_info_data_t info = [] {
        mach_timebase_info_data_t value{};
        mach_timebase_info(&value);
        return value;
    }();
    return static_cast<double>(mach_absolute_time()) * static_cast<double>(info.numer) /
           static_cast<double>(info.denom) / 1e9;
}

std::string cfStringToStd(CFStringRef string) {
    if (!string) return {};
    std::string result;
    const CFIndex length = CFStringGetLength(string);
    const CFIndex maxSize = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    result.resize(static_cast<size_t>(maxSize));
    if (CFStringGetCString(string, result.data(), maxSize, kCFStringEncodingUTF8)) {
        result.resize(std::strlen(result.c_str()));
    } else {
        result.clear();
    }
    return result;
}

AudioDeviceID defaultInputDevice() {
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    AudioObjectPropertyAddress address{kAudioHardwarePropertyDefaultInputDevice,
                                       kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size,
                                   &device) != noErr) {
        return kAudioObjectUnknown;
    }
    return device;
}

AudioDeviceID defaultOutputDevice() {
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    AudioObjectPropertyAddress address{kAudioHardwarePropertyDefaultOutputDevice,
                                       kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size,
                                   &device) != noErr) {
        return kAudioObjectUnknown;
    }
    return device;
}

int outputChannelCount(AudioDeviceID device) {
    AudioObjectPropertyAddress address{kAudioDevicePropertyStreamConfiguration,
                                       kAudioObjectPropertyScopeOutput,
                                       kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &address, 0, nullptr, &size) != noErr || size == 0) {
        return 0;
    }
    std::vector<char> buffer(static_cast<size_t>(size));
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, buffer.data()) != noErr) {
        return 0;
    }
    auto* list = reinterpret_cast<AudioBufferList*>(buffer.data());
    int channels = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i) {
        channels += static_cast<int>(list->mBuffers[i].mNumberChannels);
    }
    return channels;
}

std::string deviceUID(AudioDeviceID device) {
    CFStringRef uid = nullptr;
    UInt32 size = sizeof(uid);
    AudioObjectPropertyAddress address{kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &uid) != noErr || !uid) {
        return {};
    }
    std::string result = cfStringToStd(uid);
    CFRelease(uid);
    return result;
}

AudioDeviceID deviceForOutputUID(const std::string& uid) {
    if (uid.empty()) return defaultOutputDevice();
    CFStringRef string = CFStringCreateWithCString(kCFAllocatorDefault, uid.c_str(),
                                                   kCFStringEncodingUTF8);
    if (!string) return kAudioObjectUnknown;
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    AudioObjectPropertyAddress address{kAudioHardwarePropertyTranslateUIDToDevice,
                                       kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    const OSStatus status = AudioObjectGetPropertyData(kAudioObjectSystemObject, &address,
                                                       sizeof(CFStringRef), &string, &size,
                                                       &device);
    CFRelease(string);
    if (status != noErr) return kAudioObjectUnknown;
    return device;
}

constexpr const char* kVirtualDeviceUID = "com.brahard.BRoices.Device";
constexpr uint32_t kMonitorRingBits = 15;
constexpr uint32_t kMonitorRingFrames = 1u << kMonitorRingBits;
constexpr uint32_t kMonitorRingMask = kMonitorRingFrames - 1u;

AudioDeviceID deviceForUID(const std::string& uid) {
    if (uid.empty()) return defaultInputDevice();
    CFStringRef string = CFStringCreateWithCString(kCFAllocatorDefault, uid.c_str(),
                                                   kCFStringEncodingUTF8);
    if (!string) return kAudioObjectUnknown;
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    AudioObjectPropertyAddress address{kAudioHardwarePropertyTranslateUIDToDevice,
                                       kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    const OSStatus status = AudioObjectGetPropertyData(kAudioObjectSystemObject, &address,
                                                       sizeof(CFStringRef), &string, &size,
                                                       &device);
    CFRelease(string);
    if (status != noErr) return kAudioObjectUnknown;
    return device;
}

} // namespace

/* ------------------------------------------------------------ ParamQueue */

void ParamQueue::push(uint32_t id, float value) {
    uint32_t w = write_.load(std::memory_order_relaxed);
    uint32_t next = (w + 1) % kCapacity;
    if (next == read_.load(std::memory_order_acquire)) return;
    items_[w].id = id;
    items_[w].value = value;
    write_.store(next, std::memory_order_release);
}

bool ParamQueue::pop(uint32_t& id, float& value) {
    uint32_t r = read_.load(std::memory_order_relaxed);
    if (r == write_.load(std::memory_order_acquire)) return false;
    id = items_[r].id;
    value = items_[r].value;
    read_.store((r + 1) % kCapacity, std::memory_order_release);
    return true;
}

/* ---------------------------------------------------------- InputScratch */

struct AudioEngine::InputScratch {
    std::vector<float> left;
    std::vector<float> right;
    alignas(AudioBufferList) uint8_t storage[sizeof(AudioBufferList) + sizeof(AudioBuffer)]{};

    InputScratch() : left(kInputMaxFrames), right(kInputMaxFrames) {
        auto* list = abl();
        list->mNumberBuffers = 2;
        list->mBuffers[0].mNumberChannels = 1;
        list->mBuffers[0].mData = left.data();
        list->mBuffers[0].mDataByteSize = kInputMaxFrames * sizeof(float);
        list->mBuffers[1].mNumberChannels = 1;
        list->mBuffers[1].mData = right.data();
        list->mBuffers[1].mDataByteSize = kInputMaxFrames * sizeof(float);
    }
    AudioBufferList* abl() { return reinterpret_cast<AudioBufferList*>(storage); }
};

/* ------------------------------------------------------------ AudioEngine */

AudioEngine::AudioEngine() {
    sourceL_.assign(kEngineBlockSize, 0.0f);
    sourceR_.assign(kEngineBlockSize, 0.0f);
    bufA_L_.assign(kEngineBlockSize, 0.0f);
    bufA_R_.assign(kEngineBlockSize, 0.0f);
    bufB_L_.assign(kEngineBlockSize, 0.0f);
    bufB_R_.assign(kEngineBlockSize, 0.0f);
    outL_.assign(kEngineBlockSize, 0.0f);
    outR_.assign(kEngineBlockSize, 0.0f);
    convL_.assign(kEngineBlockSize, 0.0f);
    convR_.assign(kEngineBlockSize, 0.0f);
    monitorRing_.assign(static_cast<size_t>(kMonitorRingFrames) * 2, 0.0f);
    sampleRate_ = BROICES_SAMPLE_RATE;
    deviceRate_ = BROICES_SAMPLE_RATE;
}

AudioEngine::~AudioEngine() {
    stop();
    {
        std::lock_guard<std::mutex> lock(renderMutex_);
        for (auto* plugin : preparedSet_) {
            if (plugin) plugin->unprepare();
        }
        preparedSet_.clear();
        chain_.clear();
    }
    releaseMonitorUnit();
    releaseInputUnit();
    stopSharedMemory();
}

OSStatus AudioEngine::inputCallback(void* refCon, AudioUnitRenderActionFlags*,
                                    const AudioTimeStamp* timestamp, UInt32, UInt32 frames,
                                    AudioBufferList*) {
    return static_cast<AudioEngine*>(refCon)->onInput(frames, timestamp);
}

OSStatus AudioEngine::monitorCallback(void* refCon, AudioUnitRenderActionFlags*,
                                      const AudioTimeStamp*, UInt32, UInt32 frames,
                                      AudioBufferList* ioData) {
    return static_cast<AudioEngine*>(refCon)->onMonitor(frames, ioData);
}

/* ---------------------------------------------------------- shared memory */

bool AudioEngine::startSharedMemory(std::string& error) {
    if (shmHeader_ && shmRing_) return true;
    int fd = shm_open(BROICES_SHM_PATH, O_CREAT | O_RDWR, 0666);
    if (fd < 0) {
        error = "Tidak dapat membuat shared memory audio (errno " + std::to_string(errno) + ")";
        return false;
    }
    /* A segment left behind by a previous run already has the right size.
       macOS rejects ftruncate() on a POSIX shm fd in some states (EINVAL), so
       only resize when the file is actually too small and recreate it if that
       resize fails. */
    struct stat st{};
    if (fstat(fd, &st) != 0) {
        close(fd);
        error = "Tidak dapat membaca ukuran shared memory audio (errno " + std::to_string(errno) + ")";
        return false;
    }
    const off_t needed = static_cast<off_t>(BROICES_SEGMENT_BYTES);
    if (st.st_size < needed && ftruncate(fd, needed) != 0) {
        close(fd);
        shm_unlink(BROICES_SHM_PATH);
        fd = shm_open(BROICES_SHM_PATH, O_CREAT | O_RDWR, 0666);
        if (fd < 0) {
            error = "Tidak dapat membuat shared memory audio (errno " + std::to_string(errno) + ")";
            return false;
        }
        if (ftruncate(fd, needed) != 0 || fstat(fd, &st) != 0 || st.st_size < needed) {
            close(fd);
            error = "Tidak dapat mengatur ukuran shared memory audio (errno " + std::to_string(errno) + ")";
            return false;
        }
    }
    void* base = mmap(nullptr, BROICES_SEGMENT_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) {
        close(fd);
        error = "Tidak dapat memetakan shared memory audio";
        return false;
    }
    auto* header = reinterpret_cast<BRoicesShmHeader*>(base);
    if (header->magic != BROICES_SHM_MAGIC || header->version != BROICES_SHM_VERSION ||
        header->ringBits != BROICES_RING_BITS || header->frameBytes != BROICES_CHANNELS * 4u) {
        std::memset(base, 0, BROICES_SEGMENT_BYTES);
        header->magic = BROICES_SHM_MAGIC;
        header->version = BROICES_SHM_VERSION;
        header->channels = BROICES_CHANNELS;
        header->sampleRate = BROICES_SAMPLE_RATE;
        header->ringBits = BROICES_RING_BITS;
        header->frameBytes = BROICES_CHANNELS * 4u;
        header->writeSeq = 0;
    }
    /* Only one process may produce into the ring.  If another live process
       owns the segment (typically the BRoices app, while a CLI tool starts
       its own engine), attach as a passive opener: do not touch the ring,
       the counters or the active flag, so the driver keeps receiving the
       owner's audio. */
    const uint32_t self = static_cast<uint32_t>(getpid());
    const uint32_t owner = __atomic_load_n(&header->producerPid, __ATOMIC_ACQUIRE);
    bool ownerAlive = false;
    if (owner != 0 && owner != self) {
        errno = 0;
        ownerAlive = kill(static_cast<pid_t>(owner), 0) == 0 || errno == EPERM;
    }
    if (!ownerAlive) {
        __atomic_store_n(&header->producerPid, self, __ATOMIC_RELEASE);
    }
    shmFd_ = fd;
    shmBase_ = base;
    shmHeader_ = header;
    shmRing_ = reinterpret_cast<float*>(static_cast<uint8_t*>(base) + BROICES_DATA_OFFSET);
    shmOwner_ = !ownerAlive;
    writeSeq_ = __atomic_load_n(&header->writeSeq, __ATOMIC_ACQUIRE);
    if (shmOwner_) __atomic_store_n(&header->active, 1u, __ATOMIC_RELEASE);
    return true;
}

void AudioEngine::stopSharedMemory() {
    if (shmHeader_ && shmOwner_) {
        __atomic_store_n(&shmHeader_->active, 0u, __ATOMIC_RELEASE);
        const uint32_t self = static_cast<uint32_t>(getpid());
        uint32_t expected = self;
        __atomic_compare_exchange_n(&shmHeader_->producerPid, &expected, 0u, false,
                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        storeSharedFloat(&shmHeader_->cpuLoad, 0.0f);
        storeSharedFloat(&shmHeader_->peakL, 0.0f);
        storeSharedFloat(&shmHeader_->peakR, 0.0f);
        storeSharedFloat(&shmHeader_->rmsL, 0.0f);
        storeSharedFloat(&shmHeader_->rmsR, 0.0f);
    }
    if (shmBase_) munmap(shmBase_, BROICES_SEGMENT_BYTES);
    if (shmFd_ >= 0) close(shmFd_);
    shmBase_ = nullptr;
    shmHeader_ = nullptr;
    shmRing_ = nullptr;
    shmFd_ = -1;
    shmOwner_ = false;
}

/* -------------------------------------------------------------- lifecycle */

bool AudioEngine::start(std::string& error) {
    if (running_.load(std::memory_order_acquire)) return true;
    error_.clear();
    std::string err;
    if (!startSharedMemory(err)) {
        error_ = err;
        error = err;
        return false;
    }
    if (!startInputUnit(err)) {
        stopSharedMemory();
        error_ = err;
        error = err;
        return false;
    }
    /* startSharedMemory() may reuse a segment mapped during a previous run
       whose active flag was cleared by stop(); mark it live again. */
    if (shmHeader_ && shmOwner_) __atomic_store_n(&shmHeader_->active, 1u, __ATOMIC_RELEASE);
    if (monitorEnabled_.load(std::memory_order_relaxed)) {
        std::string monitorErr;
        if (!startMonitorUnit(monitorErr)) {
            /* Capture keeps running; the UI surfaces the monitor error. */
            monitorError_ = monitorErr;
        }
    }
    running_.store(true, std::memory_order_release);
    return true;
}

void AudioEngine::stop() {
    if (!running_.load(std::memory_order_acquire)) return;
    stopMonitorUnit();
    stopInputUnit();
    if (shmHeader_ && shmOwner_) __atomic_store_n(&shmHeader_->active, 0u, __ATOMIC_RELEASE);
    running_.store(false, std::memory_order_release);
}

/* ------------------------------------------------------- headphone monitor */

bool AudioEngine::setMonitorEnabled(bool enabled, std::string& error) {
    const bool current = monitorEnabled_.load(std::memory_order_relaxed);
    if (enabled == current && (!enabled || monitorRunning_.load())) return true;
    monitorEnabled_.store(enabled, std::memory_order_relaxed);
    if (!running_.load(std::memory_order_acquire)) {
        if (!enabled) stopMonitorUnit();
        return true;
    }
    if (enabled) {
        if (!startMonitorUnit(error)) {
            monitorError_ = error;
            return false;
        }
        monitorError_.clear();
        return true;
    }
    stopMonitorUnit();
    return true;
}

bool AudioEngine::setMonitorDevice(const std::string& uid, std::string& error) {
    if (uid == monitorUid_) return true;
    monitorUid_ = uid;
    if (!monitorEnabled_.load(std::memory_order_relaxed)) return true;
    const bool wasRunning = monitorRunning_.load();
    stopMonitorUnit();
    releaseMonitorUnit();
    if (!wasRunning || !running_.load(std::memory_order_acquire)) return true;
    if (!startMonitorUnit(error)) {
        monitorError_ = error;
        return false;
    }
    monitorError_.clear();
    return true;
}

void AudioEngine::releaseMonitorUnit() {
    if (monitorUnit_) {
        auto unit = reinterpret_cast<AudioComponentInstance>(monitorUnit_);
        if (monitorInitialized_) AudioUnitUninitialize(unit);
        AudioComponentInstanceDispose(unit);
        monitorUnit_ = nullptr;
        monitorInitialized_ = false;
    }
    monitorScratchL_.clear();
    monitorScratchR_.clear();
}

bool AudioEngine::startMonitorUnit(std::string& error) {
    if (monitorRunning_.load()) return true;
    if (!monitorUnit_) {
        AudioComponentDescription description{};
        description.componentType = kAudioUnitType_Output;
        description.componentSubType = kAudioUnitSubType_HALOutput;
        description.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent component = AudioComponentFindNext(nullptr, &description);
        if (!component) {
            error = "Unit keluaran audio tidak ditemukan";
            return false;
        }
        AudioComponentInstance unit = nullptr;
        OSStatus status = AudioComponentInstanceNew(component, &unit);
        if (status != noErr || !unit) {
            error = "Tidak dapat membuat unit keluaran audio (kode " + std::to_string(status) + ")";
            return false;
        }
        /* Default output enabled (bus 0), input disabled (bus 1). */
        UInt32 disable = 0;
        AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1,
                             &disable, sizeof(disable));
        UInt32 enable = 1;
        AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0,
                             &enable, sizeof(enable));

        AudioDeviceID device = deviceForOutputUID(monitorUid_);
        if (device == kAudioObjectUnknown) {
            AudioComponentInstanceDispose(unit);
            error = monitorUid_.empty() ? "Tidak ada perangkat keluaran audio"
                                        : "Perangkat keluaran audio tidak ditemukan";
            return false;
        }
        if (outputChannelCount(device) <= 0) {
            AudioComponentInstanceDispose(unit);
            error = "Perangkat tidak memiliki kanal keluaran";
            return false;
        }
        /* Guard against routing the monitor back into the virtual input
           (which would feed the processed audio back into the microphone). */
        if (deviceUID(device) == kVirtualDeviceUID) {
            AudioComponentInstanceDispose(unit);
            error = "Perangkat keluaran tidak boleh perangkat virtual BRoices";
            return false;
        }

        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_CurrentDevice,
                                      kAudioUnitScope_Global, 0, &device, sizeof(device));
        if (status != noErr) {
            AudioComponentInstanceDispose(unit);
            error = "Tidak dapat memilih perangkat keluaran audio";
            return false;
        }

        double rate = BROICES_SAMPLE_RATE;
        Float64 nominal = 0.0;
        UInt32 size = sizeof(nominal);
        AudioObjectPropertyAddress rateAddress{kAudioDevicePropertyNominalSampleRate,
                                               kAudioObjectPropertyScopeGlobal,
                                               kAudioObjectPropertyElementMain};
        if (AudioObjectGetPropertyData(device, &rateAddress, 0, nullptr, &size, &nominal) == noErr &&
            nominal > 0.0) {
            rate = nominal;
        }
        monitorRate_ = rate;

        AudioStreamBasicDescription format{};
        format.mSampleRate = rate;
        format.mFormatID = kAudioFormatLinearPCM;
        format.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked |
                              kAudioFormatFlagIsNonInterleaved;
        format.mFramesPerPacket = 1;
        format.mChannelsPerFrame = 2;
        format.mBitsPerChannel = 32;
        format.mBytesPerFrame = sizeof(float);
        format.mBytesPerPacket = sizeof(float);
        status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input,
                                      0, &format, sizeof(format));
        if (status != noErr) {
            AudioComponentInstanceDispose(unit);
            error = "Perangkat keluaran tidak mendukung format host (kode " + std::to_string(status) + ")";
            return false;
        }

        AURenderCallbackStruct callback{};
        callback.inputProc = &AudioEngine::monitorCallback;
        callback.inputProcRefCon = this;
        status = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input,
                                      0, &callback, sizeof(callback));
        if (status != noErr) {
            AudioComponentInstanceDispose(unit);
            error = "Tidak dapat memasang callback keluaran";
            return false;
        }
        status = AudioUnitInitialize(unit);
        if (status != noErr) {
            AudioComponentInstanceDispose(unit);
            error = "Tidak dapat menginisialisasi keluaran audio (kode " + std::to_string(status) + ")";
            return false;
        }
        /* Start the monitor from a fresh, empty ring. */
        monitorWrite_.store(0, std::memory_order_relaxed);
        monitorRead_.store(0, std::memory_order_release);
        monitorResamplePos_ = 0.0;
        monitorPrevL_ = 0.0f;
        monitorPrevR_ = 0.0f;
        monitorUnit_ = unit;
        monitorInitialized_ = true;
    }
    OSStatus status = AudioOutputUnitStart(reinterpret_cast<AudioComponentInstance>(monitorUnit_));
    if (status != noErr) {
        error = "Tidak dapat memulai keluaran audio (kode " + std::to_string(status) + ")";
        return false;
    }
    monitorRunning_.store(true, std::memory_order_release);
    return true;
}

void AudioEngine::stopMonitorUnit() {
    if (!monitorUnit_ || !monitorRunning_.load()) return;
    AudioOutputUnitStop(reinterpret_cast<AudioComponentInstance>(monitorUnit_));
    monitorRunning_.store(false, std::memory_order_release);
}

bool AudioEngine::setInputDevice(const std::string& uid, std::string& error) {
    if (uid == selectedUid_) return true;
    selectedUid_ = uid;
    if (!running_.load(std::memory_order_acquire)) return true;
    const bool wasRunning = inputRunning_.load();
    stopInputUnit();
    releaseInputUnit();
    if (!wasRunning) return true;
    std::string err;
    if (!startInputUnit(err)) {
        error_ = err;
        error = err;
        return false;
    }
    return true;
}

/* ----------------------------------------------------------- input unit */

void AudioEngine::releaseInputUnit() {
    if (inputUnit_) {
        auto unit = reinterpret_cast<AudioComponentInstance>(inputUnit_);
        if (inputInitialized_) AudioUnitUninitialize(unit);
        AudioComponentInstanceDispose(unit);
        inputUnit_ = nullptr;
        inputInitialized_ = false;
    }
    inputScratch_.reset();
}

bool AudioEngine::startInputUnit(std::string& error) {
    if (inputRunning_.load()) return true;
    if (!inputUnit_) {
        AudioComponentDescription description{};
        description.componentType = kAudioUnitType_Output;
        description.componentSubType = kAudioUnitSubType_HALOutput;
        description.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent component = AudioComponentFindNext(nullptr, &description);
        if (!component) {
            error = "Unit input audio tidak ditemukan";
            return false;
        }
        AudioComponentInstance unit = nullptr;
        OSStatus status = AudioComponentInstanceNew(component, &unit);
        if (status != noErr || !unit) {
            error = "Tidak dapat membuat unit input audio (kode " + std::to_string(status) + ")";
            return false;
        }
        UInt32 enable = 1;
        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input,
                                      1, &enable, sizeof(enable));
        UInt32 disable = 0;
        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output,
                                      0, &disable, sizeof(disable));

        AudioDeviceID device = deviceForUID(selectedUid_);
        if (device == kAudioObjectUnknown) {
            AudioComponentInstanceDispose(unit);
            error = selectedUid_.empty() ? "Tidak ada perangkat input audio"
                                         : "Perangkat input audio tidak ditemukan";
            return false;
        }
        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_CurrentDevice,
                                      kAudioUnitScope_Global, 0, &device, sizeof(device));
        if (status != noErr) {
            AudioComponentInstanceDispose(unit);
            error = "Tidak dapat memilih perangkat input audio";
            return false;
        }

        double rate = BROICES_SAMPLE_RATE;
        Float64 nominal = 0.0;
        UInt32 size = sizeof(nominal);
        AudioObjectPropertyAddress rateAddress{kAudioDevicePropertyNominalSampleRate,
                                               kAudioObjectPropertyScopeGlobal,
                                               kAudioObjectPropertyElementMain};
        if (AudioObjectGetPropertyData(device, &rateAddress, 0, nullptr, &size, &nominal) == noErr &&
            nominal > 0.0) {
            rate = nominal;
        }
        deviceRate_ = rate;

        CFStringRef name = nullptr;
        size = sizeof(name);
        AudioObjectPropertyAddress nameAddress{kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
                                               kAudioObjectPropertyElementMain};
        if (AudioObjectGetPropertyData(device, &nameAddress, 0, nullptr, &size, &name) == noErr &&
            name) {
            deviceName_ = cfStringToStd(name);
            CFRelease(name);
        }
        if (deviceName_.empty()) deviceName_ = "Input Audio";

        AudioStreamBasicDescription format{};
        format.mSampleRate = rate;
        format.mFormatID = kAudioFormatLinearPCM;
        format.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked |
                              kAudioFormatFlagIsNonInterleaved;
        format.mFramesPerPacket = 1;
        format.mChannelsPerFrame = 2;
        format.mBitsPerChannel = 32;
        format.mBytesPerFrame = sizeof(float);
        format.mBytesPerPacket = sizeof(float);
        status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output,
                                      1, &format, sizeof(format));
        if (status != noErr) {
            AudioComponentInstanceDispose(unit);
            error = "Perangkat input tidak mendukung format host (kode " + std::to_string(status) + ")";
            return false;
        }

        /* Detect physical device channel count so we know if it's mono. */
        {
            UInt32 propSize = 0;
            AudioObjectPropertyAddress chanAddr{kAudioDevicePropertyStreamConfiguration,
                                                kAudioObjectPropertyScopeInput,
                                                kAudioObjectPropertyElementMain};
            OSStatus s = AudioObjectGetPropertyDataSize(device, &chanAddr, 0, nullptr, &propSize);
            int physChans = 0;
            if (s == noErr && propSize > 0) {
                std::vector<char> buffer(static_cast<size_t>(propSize));
                if (AudioObjectGetPropertyData(device, &chanAddr, 0, nullptr, &propSize, buffer.data()) == noErr) {
                    auto* list = reinterpret_cast<AudioBufferList*>(buffer.data());
                    for (UInt32 i = 0; i < list->mNumberBuffers; ++i)
                        physChans += static_cast<int>(list->mBuffers[i].mNumberChannels);
                }
            }
            deviceInputChannels_ = physChans;
            deviceMono_.store(physChans <= 1, std::memory_order_relaxed);
        }

        AURenderCallbackStruct callback{};
        callback.inputProc = &AudioEngine::inputCallback;
        callback.inputProcRefCon = this;
        status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_SetInputCallback,
                                      kAudioUnitScope_Global, 0, &callback, sizeof(callback));
        if (status != noErr) {
            AudioComponentInstanceDispose(unit);
            error = "Tidak dapat memasang callback input";
            return false;
        }
        status = AudioUnitInitialize(unit);
        if (status != noErr) {
            AudioComponentInstanceDispose(unit);
            error = "Tidak dapat menginisialisasi input audio (kode " + std::to_string(status) + ")";
            return false;
        }
        inputScratch_ = std::make_unique<InputScratch>();
        resamplePos_ = 0.0;
        prevL_ = 0.0f;
        prevR_ = 0.0f;
        samplePos_ = 0;
        inputUnit_ = unit;
        inputInitialized_ = true;
    }
    OSStatus status = AudioOutputUnitStart(reinterpret_cast<AudioComponentInstance>(inputUnit_));
    if (status != noErr) {
        error = "Tidak dapat memulai input audio (kode " + std::to_string(status) + ")";
        return false;
    }
    inputRunning_.store(true, std::memory_order_release);
    return true;
}

void AudioEngine::stopInputUnit() {
    if (!inputUnit_ || !inputRunning_.load()) return;
    AudioOutputUnitStop(reinterpret_cast<AudioComponentInstance>(inputUnit_));
    inputRunning_.store(false, std::memory_order_release);
}

/* -------------------------------------------------------------- chain */

bool AudioEngine::setChain(const std::vector<HostedPlugin*>& plugins) {
    bool ok = true;
    {
        std::lock_guard<std::mutex> lock(renderMutex_);
        for (auto* plugin : preparedSet_) {
            if (!plugin) continue;
            const bool stillPresent = std::find(plugins.begin(), plugins.end(), plugin) != plugins.end();
            const bool sameConfig = plugin->isPrepared() &&
                                    plugin->preparedSampleRate() == sampleRate_ &&
                                    plugin->preparedMaxBlock() == kEngineBlockSize;
            if (!stillPresent || !sameConfig) plugin->unprepare();
        }
        std::vector<HostedPlugin*> newPrepared;
        for (auto* plugin : plugins) {
            if (!plugin) continue;
            if (!plugin->isPrepared()) {
                if (!plugin->prepare(sampleRate_, kEngineBlockSize)) ok = false;
            }
            if (plugin->isPrepared()) newPrepared.push_back(plugin);
        }
        preparedSet_ = newPrepared;
        chain_ = plugins;
    }
    return ok;
}

void AudioEngine::setBypass(int index, bool value) {
    std::lock_guard<std::mutex> lock(renderMutex_);
    if (index >= 0 && index < static_cast<int>(chain_.size()) && chain_[static_cast<size_t>(index)]) {
        chain_[static_cast<size_t>(index)]->bypassed.store(value, std::memory_order_relaxed);
    }
}

void AudioEngine::setMasterGain(float gain) {
    masterGain_.store(std::clamp(gain, 0.0f, 2.0f), std::memory_order_relaxed);
}

void AudioEngine::setOutputMode(bool stereo) {
    stereoOutput_.store(stereo, std::memory_order_relaxed);
}

void AudioEngine::queueParam(HostedPlugin* plugin, uint32_t id, double normalized) {
    if (!plugin) return;
    plugin->pushParamChange(id, normalized);
}

void AudioEngine::getMeter(float& peakLValue, float& peakRValue, float& rmsLValue,
                           float& rmsRValue) const {
    peakLValue = peakL_.load(std::memory_order_relaxed);
    peakRValue = peakR_.load(std::memory_order_relaxed);
    rmsLValue = rmsL_.load(std::memory_order_relaxed);
    rmsRValue = rmsR_.load(std::memory_order_relaxed);
}

/* ---------------------------------------------------------- audio thread */

void AudioEngine::ensureConvBuffers(int capacity) {
    const size_t needed = static_cast<size_t>(std::max(capacity, 1)) + 16;
    if (convL_.size() < needed) {
        convL_.resize(needed, 0.0f);
        convR_.resize(needed, 0.0f);
    }
}

OSStatus AudioEngine::onInput(UInt32 frames, const AudioTimeStamp* timestamp) {
    if (!inputUnit_ || !inputScratch_) return noErr;
    if (frames > static_cast<UInt32>(kInputMaxFrames)) frames = static_cast<UInt32>(kInputMaxFrames);
    if (frames == 0) return noErr;
    AudioBufferList* list = inputScratch_->abl();
    list->mBuffers[0].mDataByteSize = kInputMaxFrames * sizeof(float);
    list->mBuffers[1].mDataByteSize = kInputMaxFrames * sizeof(float);
    OSStatus status = AudioUnitRender(reinterpret_cast<AudioComponentInstance>(inputUnit_), nullptr,
                                      timestamp, 1, frames, list);
    if (status != noErr) return status;

    const double blockStart = machTimeSeconds();
    const float* inL = static_cast<const float*>(list->mBuffers[0].mData);
    const float* inR = static_cast<const float*>(list->mBuffers[1].mData);
    if (!inL || !inR) return noErr;

    int produced = 0;
    if (std::fabs(deviceRate_ - static_cast<double>(BROICES_SAMPLE_RATE)) < 0.5) {
        ensureConvBuffers(static_cast<int>(frames));
        std::memcpy(convL_.data(), inL, sizeof(float) * frames);
        std::memcpy(convR_.data(), inR, sizeof(float) * frames);
        produced = static_cast<int>(frames);
    } else {
        const double step = deviceRate_ / static_cast<double>(BROICES_SAMPLE_RATE);
        const int needed = static_cast<int>(std::ceil(static_cast<double>(frames) / step)) + 4;
        ensureConvBuffers(needed);
        double position = resamplePos_;
        int out = 0;
        while (position < static_cast<double>(frames)) {
            float l, r;
            if (position < 0.0) {
                const float fraction = static_cast<float>(position + 1.0);
                l = prevL_ + (inL[0] - prevL_) * fraction;
                r = prevR_ + (inR[0] - prevR_) * fraction;
            } else {
                const int index = static_cast<int>(position);
                const float fraction = static_cast<float>(position - static_cast<double>(index));
                const int next = index + 1 < static_cast<int>(frames) ? index + 1 : index;
                l = inL[index] + (inL[next] - inL[index]) * fraction;
                r = inR[index] + (inR[next] - inR[index]) * fraction;
            }
            convL_[static_cast<size_t>(out)] = l;
            convR_[static_cast<size_t>(out)] = r;
            ++out;
            position += step;
        }
        resamplePos_ = position - static_cast<double>(frames);
        prevL_ = inL[frames - 1];
        prevR_ = inR[frames - 1];
        produced = out;
    }

    std::unique_lock<std::mutex> lock(renderMutex_, std::try_to_lock);
    if (lock.owns_lock()) {
        const bool doStereo = stereoOutput_.load(std::memory_order_relaxed);
        const bool monoIn = deviceMono_.load(std::memory_order_relaxed);
        int offset = 0;
        while (offset < produced) {
            const int chunk = std::min(produced - offset, kEngineBlockSize);
            const float* inL = convL_.data() + offset;
            const float* inR = convR_.data() + offset;
            if (doStereo && monoIn) {
                // Duplicate mono input to both channels so plugins see stereo.
                std::memcpy(convR_.data() + offset, inL, sizeof(float) * static_cast<size_t>(chunk));
                inR = convR_.data() + offset;
            }
            renderChunk(inL, inR, chunk, outL_.data(), outR_.data());
            writeToSharedRing(outL_.data(), outR_.data(), chunk);
            writeMonitorRing(outL_.data(), outR_.data(), chunk);
            samplePos_ += chunk;
            offset += chunk;
        }
    }
    const double elapsed = machTimeSeconds() - blockStart;
    const double blockDuration = static_cast<double>(frames) / deviceRate_;
    if (blockDuration > 0.0) {
        const double load = std::clamp(elapsed / blockDuration, 0.0, 2.0);
        cpuLoad_.store(cpuLoad_.load(std::memory_order_relaxed) * 0.9 + load * 0.1,
                       std::memory_order_relaxed);
        if (shmHeader_ && shmOwner_) {
            storeSharedFloat(&shmHeader_->cpuLoad,
                             static_cast<float>(cpuLoad_.load(std::memory_order_relaxed)));
        }
    }
    return noErr;
}

void AudioEngine::renderChunk(const float* inL, const float* inR, int frames, float* outLeft,
                              float* outRight) {
    float* currentL = bufA_L_.data();
    float* currentR = bufA_R_.data();
    float* nextL = bufB_L_.data();
    float* nextR = bufB_R_.data();
    std::memcpy(currentL, inL, sizeof(float) * static_cast<size_t>(frames));
    std::memcpy(currentR, inR, sizeof(float) * static_cast<size_t>(frames));
    for (HostedPlugin* plugin : chain_) {
        if (!plugin || !plugin->isPrepared() || plugin->bypassed.load(std::memory_order_relaxed)) {
            continue;
        }
        if (plugin->process(currentL, currentR, nextL, nextR, frames, nullptr, 0, samplePos_)) {
            std::swap(currentL, nextL);
            std::swap(currentR, nextR);
        }
    }
    const float gain = masterGain_.load(std::memory_order_relaxed);
    const bool doStereo = stereoOutput_.load(std::memory_order_relaxed);
    float peakLValue = 0.0f;
    float peakRValue = 0.0f;
    double sumL = 0.0;
    double sumR = 0.0;
    for (int i = 0; i < frames; ++i) {
        float l = currentL[i] * gain;
        float r = currentR[i] * gain;
        if (!std::isfinite(l)) l = 0.0f;
        if (!std::isfinite(r)) r = 0.0f;
        l = std::clamp(l, -1.0f, 1.0f);
        r = std::clamp(r, -1.0f, 1.0f);
        if (!doStereo) {
            // Mono: collapse both channels to the same signal.
            const float mono = 0.5f * (l + r);
            l = mono;
            r = mono;
        }
        outLeft[i] = l;
        outRight[i] = r;
        const float al = std::fabs(l);
        const float ar = std::fabs(r);
        if (al > peakLValue) peakLValue = al;
        if (ar > peakRValue) peakRValue = ar;
        sumL += static_cast<double>(l) * l;
        sumR += static_cast<double>(r) * r;
    }
    const float previousPeakL = peakL_.load(std::memory_order_relaxed);
    const float previousPeakR = peakR_.load(std::memory_order_relaxed);
    const float newPeakL = std::max(peakLValue, previousPeakL * 0.94f);
    const float newPeakR = std::max(peakRValue, previousPeakR * 0.94f);
    peakL_.store(newPeakL, std::memory_order_relaxed);
    peakR_.store(newPeakR, std::memory_order_relaxed);
    const float newRmsL = static_cast<float>(std::sqrt(sumL / std::max(1, frames)));
    const float newRmsR = static_cast<float>(std::sqrt(sumR / std::max(1, frames)));
    const float smoothedRmsL = rmsL_.load(std::memory_order_relaxed) * 0.72f + newRmsL * 0.28f;
    const float smoothedRmsR = rmsR_.load(std::memory_order_relaxed) * 0.72f + newRmsR * 0.28f;
    rmsL_.store(smoothedRmsL, std::memory_order_relaxed);
    rmsR_.store(smoothedRmsR, std::memory_order_relaxed);
    if (shmHeader_ && shmOwner_) {
        storeSharedFloat(&shmHeader_->peakL, newPeakL);
        storeSharedFloat(&shmHeader_->peakR, newPeakR);
        storeSharedFloat(&shmHeader_->rmsL, smoothedRmsL);
        storeSharedFloat(&shmHeader_->rmsR, smoothedRmsR);
    }
}

void AudioEngine::writeToSharedRing(const float* left, const float* right, int frames) {
    if (!shmOwner_ || !shmHeader_ || !shmRing_ || frames <= 0) return;
    const uint64_t start = writeSeq_;
    for (int i = 0; i < frames; ++i) {
        const uint64_t slot = (start + static_cast<uint64_t>(i)) & BROICES_RING_MASK;
        shmRing_[static_cast<size_t>(slot) * 2] = left[i];
        shmRing_[static_cast<size_t>(slot) * 2 + 1] = right[i];
    }
    writeSeq_ = start + static_cast<uint64_t>(frames);
    __atomic_store_n(&shmHeader_->writeSeq, writeSeq_, __ATOMIC_RELEASE);
}

/* --------------------------------------------------- headphone monitor I/O */

void AudioEngine::writeMonitorRing(const float* left, const float* right, int frames) {
    if (!monitorRunning_.load(std::memory_order_relaxed) || frames <= 0) return;
    const uint64_t write = monitorWrite_.load(std::memory_order_relaxed);
    const uint64_t read = monitorRead_.load(std::memory_order_acquire);
    const uint64_t used = write - read;
    if (used >= kMonitorRingFrames) return; /* consumer is behind; drop this block */
    const int count = static_cast<int>(std::min<uint64_t>(
        static_cast<uint64_t>(frames), kMonitorRingFrames - used));
    for (int i = 0; i < count; ++i) {
        const uint64_t slot = (write + static_cast<uint64_t>(i)) & kMonitorRingMask;
        monitorRing_[static_cast<size_t>(slot) * 2] = left[i];
        monitorRing_[static_cast<size_t>(slot) * 2 + 1] = right[i];
    }
    monitorWrite_.store(write + static_cast<uint64_t>(count), std::memory_order_release);
}

int AudioEngine::readMonitorRing(float* left, float* right, int frames) {
    const uint64_t read = monitorRead_.load(std::memory_order_relaxed);
    const uint64_t write = monitorWrite_.load(std::memory_order_acquire);
    const int available = static_cast<int>(std::min<uint64_t>(write - read,
                                                               static_cast<uint64_t>(frames)));
    for (int i = 0; i < available; ++i) {
        const uint64_t slot = (read + static_cast<uint64_t>(i)) & kMonitorRingMask;
        left[i] = monitorRing_[static_cast<size_t>(slot) * 2];
        right[i] = monitorRing_[static_cast<size_t>(slot) * 2 + 1];
    }
    monitorRead_.store(read + static_cast<uint64_t>(available), std::memory_order_release);
    return available;
}

OSStatus AudioEngine::onMonitor(UInt32 frames, AudioBufferList* ioData) {
    if (!ioData || frames == 0 || ioData->mNumberBuffers == 0) return noErr;
    const size_t needed = static_cast<size_t>(frames) + 16;
    if (monitorScratchL_.size() < needed) {
        monitorScratchL_.assign(needed, 0.0f);
        monitorScratchR_.assign(needed, 0.0f);
    }
    const bool sameRate = std::fabs(monitorRate_ - static_cast<double>(BROICES_SAMPLE_RATE)) < 0.5;
    int inputFrames = static_cast<int>(frames);
    if (!sameRate) {
        const double step = static_cast<double>(BROICES_SAMPLE_RATE) / monitorRate_;
        inputFrames = static_cast<int>(std::ceil(static_cast<double>(frames) * step)) + 4;
        if (monitorScratchL_.size() < static_cast<size_t>(inputFrames) + 16) {
            monitorScratchL_.assign(static_cast<size_t>(inputFrames) + 16, 0.0f);
            monitorScratchR_.assign(static_cast<size_t>(inputFrames) + 16, 0.0f);
        }
    }
    const int got = readMonitorRing(monitorScratchL_.data(), monitorScratchR_.data(), inputFrames);
    for (int i = got; i < inputFrames; ++i) {
        monitorScratchL_[static_cast<size_t>(i)] = 0.0f;
        monitorScratchR_[static_cast<size_t>(i)] = 0.0f;
    }

    float* outL = nullptr;
    float* outR = nullptr;
    float* interleaved = nullptr;
    if (ioData->mNumberBuffers >= 2) {
        outL = static_cast<float*>(ioData->mBuffers[0].mData);
        outR = static_cast<float*>(ioData->mBuffers[1].mData);
    } else if (ioData->mBuffers[0].mNumberChannels >= 2) {
        interleaved = static_cast<float*>(ioData->mBuffers[0].mData);
    } else {
        outL = static_cast<float*>(ioData->mBuffers[0].mData);
        outR = outL;
    }
    if (!outL && !interleaved) return noErr;

    auto emit = [&](int index, float l, float r) {
        if (interleaved) {
            interleaved[static_cast<size_t>(index) * 2] = l;
            interleaved[static_cast<size_t>(index) * 2 + 1] = r;
        } else if (outL == outR) {
            outL[index] = 0.5f * (l + r);
        } else {
            outL[index] = l;
            outR[index] = r;
        }
    };

    if (sameRate) {
        for (UInt32 i = 0; i < frames; ++i) {
            emit(static_cast<int>(i), monitorScratchL_[i], monitorScratchR_[i]);
        }
    } else {
        const double step = static_cast<double>(BROICES_SAMPLE_RATE) / monitorRate_;
        double position = monitorResamplePos_;
        UInt32 out = 0;
        const int count = static_cast<int>(frames);
        while (out < frames && position < static_cast<double>(got)) {
            float l, r;
            if (position < 0.0) {
                const float fraction = static_cast<float>(position + 1.0);
                l = monitorPrevL_ + (monitorScratchL_[0] - monitorPrevL_) * fraction;
                r = monitorPrevR_ + (monitorScratchR_[0] - monitorPrevR_) * fraction;
            } else {
                const int index = static_cast<int>(position);
                const float fraction = static_cast<float>(position - static_cast<double>(index));
                const int next = index + 1 < got ? index + 1 : index;
                l = monitorScratchL_[static_cast<size_t>(index)] +
                    (monitorScratchL_[static_cast<size_t>(next)] - monitorScratchL_[static_cast<size_t>(index)]) * fraction;
                r = monitorScratchR_[static_cast<size_t>(index)] +
                    (monitorScratchR_[static_cast<size_t>(next)] - monitorScratchR_[static_cast<size_t>(index)]) * fraction;
            }
            emit(static_cast<int>(out), l, r);
            ++out;
            position += step;
        }
        for (UInt32 i = out; i < frames; ++i) emit(static_cast<int>(i), 0.0f, 0.0f);
        monitorResamplePos_ = position - static_cast<double>(got);
        if (got > 0) {
            monitorPrevL_ = monitorScratchL_[static_cast<size_t>(got - 1)];
            monitorPrevR_ = monitorScratchR_[static_cast<size_t>(got - 1)];
        }
    }
    return noErr;
}

} // namespace broices
