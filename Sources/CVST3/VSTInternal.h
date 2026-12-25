#pragma once

#include "BRoicesVST.h"
#include "BRoicesShared.h"

#include <AudioToolbox/AudioToolbox.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Steinberg {
class FUnknown;
class IPlugView;
namespace Vst {
class IComponent;
class IAudioProcessor;
class IEditController;
}
}

namespace broices {

constexpr int kEngineBlockSize = 1024;

enum MidiEventType : uint8_t {
    kMidiNoteOn = 0,
    kMidiNoteOff = 1,
    kMidiControlChange = 2,
    kMidiPitchBend = 3,
};

struct MidiEvent {
    uint8_t type = kMidiNoteOn;
    uint8_t channel = 0;
    uint8_t data1 = 0;
    uint8_t data2 = 0;
    int32_t offset = 0;
};

/* Lock-free single-producer / single-consumer queue for parameter changes. */
class ParamQueue {
public:
    void push(uint32_t id, float value);
    bool pop(uint32_t& id, float& value);
    bool empty() const { return read_.load(std::memory_order_acquire) == write_.load(std::memory_order_acquire); }

private:
    static constexpr uint32_t kCapacity = 2048;
    struct Item {
        uint32_t id;
        float value;
    };
    Item items_[kCapacity];
    std::atomic<uint32_t> write_{0};
    std::atomic<uint32_t> read_{0};
};

class HostedPlugin {
public:
    static std::unique_ptr<HostedPlugin> create(const std::string& path, const std::string& uid,
                                                std::string& error);
    ~HostedPlugin();

    HostedPlugin(const HostedPlugin&) = delete;
    HostedPlugin& operator=(const HostedPlugin&) = delete;

    /* DSP lifecycle (main thread, engine stopped). */
    bool prepare(double sampleRate, int maxBlock);
    void unprepare();
    bool isPrepared() const { return prepared_; }
    double preparedSampleRate() const { return sampleRate_; }
    int preparedMaxBlock() const { return maxBlock_; }

    /* Audio thread. Returns true when the output buffers were filled. */
    bool process(float* inLeft, float* inRight, float* outLeft, float* outRight, int frames,
                 const MidiEvent* events, int eventCount, int64_t samplePos);

    /* UI thread -> audio thread parameter changes. */
    void pushParamChange(uint32_t id, double value);

    /* Metadata. */
    bool hasAudioInput() const { return hasAudioInput_; }
    int inputChannels() const { return inChannels_; }
    int outputChannels() const { return outChannels_; }
    bool acceptsMidi() const { return acceptsMidi_; }
    bool isInstrument() const { return isInstrument_; }
    const std::string& name() const { return name_; }
    const std::string& path() const { return path_; }

    /* Parameters. */
    int paramCount() const;
    bool paramInfo(int index, uint32_t& id, std::string& title, std::string& units,
                   double& defaultNormalized, int& stepCount, int& flags) const;
    double paramGet(uint32_t id) const;
    void paramSetLocal(uint32_t id, double normalized) const;
    std::string paramFormat(uint32_t id, double normalized) const;

    /* State. */
    bool getComponentState(std::vector<uint8_t>& data) const;
    bool getControllerState(std::vector<uint8_t>& data) const;
    bool restoreState(const std::vector<uint8_t>& componentData,
                      const std::vector<uint8_t>& controllerData);

    /* Editor. */
    Steinberg::IPlugView* createEditorView();
    Steinberg::Vst::IEditController* controller() const;

    std::atomic<bool> bypassed{false};

private:
    HostedPlugin();
    bool initialize(const std::string& uidString, std::string& error);
    void updateBusMetadata();

    std::string path_;
    std::string name_;

    struct Impl;
    std::unique_ptr<Impl> impl_;

    void* componentVoid_ = nullptr; /* IComponent* (kept alive by impl) */
    Steinberg::Vst::IEditController* controllerRaw_ = nullptr;
    Steinberg::Vst::IAudioProcessor* processorRaw_ = nullptr;

    /* Bus layout. */
    bool hasAudioInput_ = false;
    bool hasAudioOutput_ = false;
    bool acceptsMidi_ = false;
    bool isInstrument_ = false;
    int inChannels_ = 0;
    int outChannels_ = 0;

    /* DSP state. */
    bool prepared_ = false;
    double sampleRate_ = 48000.0;
    int maxBlock_ = 0;
    std::vector<std::vector<float>> inBuffers_;
    std::vector<std::vector<float>> outBuffers_;
    std::vector<float*> inPointers_;
    std::vector<float*> outPointers_;
    std::unique_ptr<struct ProcessScratch> scratch_;

    ParamQueue paramQueue_;
};

/* Microphone -> VST3 chain -> shared-memory ring consumed by BRoicesDriver. */
class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();

    bool start(std::string& error);
    void stop();
    bool isRunning() const { return running_.load(std::memory_order_relaxed); }
    double sampleRate() const { return sampleRate_; }
    const std::string& deviceName() const { return deviceName_; }
    const std::string& error() const { return error_; }

    /* Input device selection.  Empty uid = system default input device.
       Restarts the capture unit when the engine is already running. */
    bool setInputDevice(const std::string& uid, std::string& error);
    const std::string& inputDeviceUid() const { return selectedUid_; }

    bool setChain(const std::vector<HostedPlugin*>& plugins);
    void setBypass(int index, bool value);
    void setMasterGain(float gain);
    /* Output channel mode: true = stereo (L/R independent), false = mono. */
    void setOutputMode(bool stereo);
    bool inputRunning() const { return inputRunning_.load(std::memory_order_relaxed); }
    void queueParam(HostedPlugin* plugin, uint32_t id, double normalized);

    /* Headphone monitoring: plays the processed output on an output device. */
    bool setMonitorEnabled(bool enabled, std::string& error);
    bool monitorEnabled() const { return monitorEnabled_.load(std::memory_order_relaxed); }
    bool monitorRunning() const { return monitorRunning_.load(std::memory_order_relaxed); }
    bool setMonitorDevice(const std::string& uid, std::string& error);
    const std::string& monitorDeviceUid() const { return monitorUid_; }
    const std::string& monitorError() const { return monitorError_; }

    void getMeter(float& peakL, float& peakR, float& rmsL, float& rmsR) const;
    double cpuLoad() const { return cpuLoad_.load(std::memory_order_relaxed); }

private:
    bool startSharedMemory(std::string& error);
    void stopSharedMemory();
    bool startInputUnit(std::string& error);
    void stopInputUnit();
    void releaseInputUnit();
    bool startMonitorUnit(std::string& error);
    void stopMonitorUnit();
    void releaseMonitorUnit();
    OSStatus onMonitor(UInt32 frames, AudioBufferList* ioData);
    OSStatus onInput(UInt32 frames, const AudioTimeStamp* timestamp);
    void renderChunk(const float* inL, const float* inR, int frames, float* outL, float* outR);
    void writeToSharedRing(const float* left, const float* right, int frames);
    void writeMonitorRing(const float* left, const float* right, int frames);
    int  readMonitorRing(float* left, float* right, int frames);
    void ensureConvBuffers(int capacity);
    static OSStatus inputCallback(void* refCon, AudioUnitRenderActionFlags* flags,
                                  const AudioTimeStamp* timestamp, UInt32 bus, UInt32 frames,
                                  AudioBufferList* ioData);
    static OSStatus monitorCallback(void* refCon, AudioUnitRenderActionFlags* flags,
                                    const AudioTimeStamp* timestamp, UInt32 bus, UInt32 frames,
                                    AudioBufferList* ioData);

    void* inputUnit_ = nullptr; /* AudioComponentInstance */
    bool inputInitialized_ = false;
    std::atomic<bool> inputRunning_{false};
    std::atomic<bool> running_{false};
    double sampleRate_ = 48000.0;
    std::string deviceName_;
    std::string selectedUid_;
    std::string error_;

    /* POSIX shared memory (filled here, read by the HAL driver). */
    int shmFd_ = -1;
    void* shmBase_ = nullptr;
    ::BRoicesShmHeader* shmHeader_ = nullptr;
    float* shmRing_ = nullptr;
    uint64_t writeSeq_ = 0;
    /* True when this engine owns (produces into) the shared segment.  A
       second process attaching to a live producer's segment is passive and
       must not write the ring or change the active flag. */
    bool shmOwner_ = false;

    /* Input capture resampler (device rate -> 48 kHz). */
    double deviceRate_ = 48000.0;
    double resamplePos_ = 0.0;
    float prevL_ = 0.0f;
    float prevR_ = 0.0f;
    std::vector<float> convL_, convR_;

    std::mutex renderMutex_;
    std::vector<HostedPlugin*> chain_;
    std::vector<HostedPlugin*> preparedSet_;

    /* Scratch buffers, audio thread under renderMutex_. */
    std::vector<float> sourceL_, sourceR_;
    std::vector<float> bufA_L_, bufA_R_, bufB_L_, bufB_R_;
    std::vector<float> outL_, outR_;
    int scratchSize_ = 0;
    int64_t samplePos_ = 0;
    std::atomic<float> masterGain_{0.8f};
    /* true = stereo output, false = mono output (collapsed to both channels). */
    std::atomic<bool> stereoOutput_{true};
    /* Number of channels the physical capture device provides. */
    int deviceInputChannels_ = 0;
    /* True when the capture device reports a single channel (mono mic). */
    std::atomic<bool> deviceMono_{false};

    /* Input capture. */
    struct InputScratch;
    std::unique_ptr<InputScratch> inputScratch_;

    /* Headphone monitoring (processed output -> output device). */
    void* monitorUnit_ = nullptr; /* AudioComponentInstance */
    bool monitorInitialized_ = false;
    std::atomic<bool> monitorRunning_{false};
    std::atomic<bool> monitorEnabled_{false};
    std::string monitorUid_;
    std::string monitorError_;
    double monitorRate_ = 48000.0;
    /* Ring buffer 48 kHz stereo float, producer = input callback, consumer = monitor callback. */
    std::vector<float> monitorRing_;
    std::atomic<uint64_t> monitorWrite_{0};
    std::atomic<uint64_t> monitorRead_{0};
    /* Monitor resampler (48 kHz -> output device rate), touched only by the monitor callback. */
    double monitorResamplePos_ = 0.0;
    float monitorPrevL_ = 0.0f;
    float monitorPrevR_ = 0.0f;
    std::vector<float> monitorScratchL_, monitorScratchR_;

    /* Metering. */
    std::atomic<float> peakL_{0}, peakR_{0}, rmsL_{0}, rmsR_{0};
    std::atomic<double> cpuLoad_{0};
};

/* Shared host objects (defined in VSTHost.cpp). */
Steinberg::FUnknown* hostContext();

std::string scanPluginsJson();

} // namespace broices
