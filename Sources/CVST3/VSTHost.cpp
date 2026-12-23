#include "VSTInternal.h"

#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/utility/stringconvert.h"
#include "public.sdk/source/common/memorystream.h"

#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/vstspeaker.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <sstream>
#include <sys/stat.h>
#include <mach/mach_time.h>

namespace broices {

using namespace Steinberg;
using namespace Steinberg::Vst;

/* ------------------------------------------------------------------ host */

namespace {

class BRoicesHostApplication : public HostApplication {
public:
    tresult PLUGIN_API getName(String128 name) override {
        return StringConvert::convert(std::string("BRoices"), name) ? kResultTrue : kInternalError;
    }
};

class ComponentHandlerImpl : public IComponentHandler {
public:
    explicit ComponentHandlerImpl(HostedPlugin* plugin) : plugin_(plugin) {}

    tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API performEdit(ParamID id, ParamValue valueNormalized) override {
        if (plugin_) plugin_->pushParamChange(id, valueNormalized);
        return kResultOk;
    }
    tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API restartComponent(int32) override { return kResultOk; }

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (FUnknownPrivate::iidEqual(iid, IComponentHandler::iid) ||
            FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
            *obj = static_cast<IComponentHandler*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }

private:
    HostedPlugin* plugin_;
};

} // namespace

FUnknown* hostContext() {
    static FUnknown* context = []() -> FUnknown* {
        auto* app = new BRoicesHostApplication();
        PluginContextFactory::instance().setPluginContext(app);
        return app;
    }();
    return context;
}

/* ---------------------------------------------------------- HostedPlugin */

struct ProcessScratch {
    EventList events{256};
    ParameterChanges inputParams{64};
    ParameterChanges outputParams{32};
    ProcessContext context{};

    ProcessScratch() {
        std::memset(&context, 0, sizeof(context));
        context.sampleRate = 48000.0;
        context.tempo = 120.0;
        context.timeSigNumerator = 4;
        context.timeSigDenominator = 4;
        context.state = ProcessContext::kPlaying;
    }
};

struct HostedPlugin::Impl {
    VST3::Hosting::Module::Ptr module;
    VST3::Hosting::ClassInfo classInfo;
    std::unique_ptr<PlugProvider> provider;
    IPtr<IComponent> component;
    IPtr<IAudioProcessor> processor;
    IPtr<IEditController> controller;
    IPtr<IComponentHandler> handler;
};

HostedPlugin::HostedPlugin() : impl_(std::make_unique<Impl>()) {}

HostedPlugin::~HostedPlugin() {
    if (prepared_) unprepare();
    controllerRaw_ = nullptr;
    processorRaw_ = nullptr;
    componentVoid_ = nullptr;
    if (impl_ && impl_->controller) impl_->controller->setComponentHandler(nullptr);
    /* provider (and its connection proxies) must die before the module. */
    if (impl_) {
        impl_->handler = nullptr;
        impl_->controller = nullptr;
        impl_->processor = nullptr;
        impl_->component = nullptr;
        impl_->provider.reset();
        impl_->module.reset();
    }
}

std::unique_ptr<HostedPlugin> HostedPlugin::create(const std::string& path, const std::string& uid,
                                                   std::string& error) {
    hostContext(); /* make sure the plugin context is installed before loading */
    auto plugin = std::unique_ptr<HostedPlugin>(new HostedPlugin());
    plugin->path_ = path;
    plugin->impl_->module = VST3::Hosting::Module::create(path, error);
    if (!plugin->impl_->module) {
        if (error.empty()) error = "Tidak dapat memuat bundle plugin";
        return nullptr;
    }
    if (!plugin->initialize(uid, error)) return nullptr;
    return plugin;
}

bool HostedPlugin::initialize(const std::string& uidString, std::string& error) {
    auto uid = VST3::UID::fromString(uidString);
    if (!uid) {
        error = "Class UID tidak valid";
        return false;
    }
    auto factory = impl_->module->getFactory();
    bool found = false;
    for (const auto& info : factory.classInfos()) {
        if (info.category() != "Audio Module Class") continue;
        if (info.ID() == *uid) {
            impl_->classInfo = info;
            found = true;
            break;
        }
    }
    if (!found) {
        error = "Class audio tidak ditemukan di dalam bundle";
        return false;
    }
    name_ = impl_->classInfo.name();
    impl_->provider = std::make_unique<PlugProvider>(factory, impl_->classInfo);
    if (!impl_->provider->initialize() || !impl_->provider->getComponentPtr()) {
        error = "Plugin gagal diinisialisasi";
        return false;
    }
    impl_->component = impl_->provider->getComponentPtr();
    impl_->controller = impl_->provider->getControllerPtr();
    impl_->processor = U::cast<IAudioProcessor>(impl_->component);
    if (!impl_->processor) {
        error = "Plugin tidak menyediakan IAudioProcessor";
        return false;
    }
    impl_->handler = owned(new ComponentHandlerImpl(this));
    if (impl_->controller) impl_->controller->setComponentHandler(impl_->handler.get());

    componentVoid_ = impl_->component.get();
    controllerRaw_ = impl_->controller.get();
    processorRaw_ = impl_->processor.get();
    if (std::getenv("BROICES_DEBUG")) {
        const bool single = impl_->controller && impl_->component &&
            static_cast<const void*>(impl_->controller.get()) == static_cast<const void*>(impl_->component.get());
        std::fprintf(stderr, "[init %s] controller=%p single=%d paramCount=%d\n",
                     name_.c_str(), (void*)impl_->controller.get(), single ? 1 : 0,
                     impl_->controller ? impl_->controller->getParameterCount() : -1);
    }
    updateBusMetadata();
    return true;
}

void HostedPlugin::updateBusMetadata() {
    hasAudioInput_ = false;
    hasAudioOutput_ = false;
    acceptsMidi_ = false;
    isInstrument_ = false;
    inChannels_ = 0;
    outChannels_ = 0;
    if (!componentVoid_) return;
    auto* component = impl_->component.get();
    int32 nIn = component->getBusCount(kAudio, kInput);
    int32 nOut = component->getBusCount(kAudio, kOutput);
    if (nIn > 0) {
        BusInfo info{};
        if (component->getBusInfo(kAudio, kInput, 0, info) == kResultOk)
            inChannels_ = info.channelCount;
    }
    if (nOut > 0) {
        BusInfo info{};
        if (component->getBusInfo(kAudio, kOutput, 0, info) == kResultOk)
            outChannels_ = info.channelCount;
    }
    hasAudioInput_ = nIn > 0 && inChannels_ > 0;
    hasAudioOutput_ = nOut > 0 && outChannels_ > 0;
    acceptsMidi_ = component->getBusCount(kEvent, kInput) > 0;
    isInstrument_ = !hasAudioInput_ && hasAudioOutput_;
}

bool HostedPlugin::prepare(double sampleRate, int maxBlock) {
    if (!componentVoid_ || !processorRaw_) return false;
    if (prepared_) unprepare();
    if (maxBlock <= 0) maxBlock = kEngineBlockSize;
    auto* component = impl_->component.get();
    auto* processor = impl_->processor.get();

    int32 nIn = component->getBusCount(kAudio, kInput);
    int32 nOut = component->getBusCount(kAudio, kOutput);
    const bool debug = std::getenv("BROICES_DEBUG") != nullptr;
    if (debug) std::fprintf(stderr, "[prepare %s] audio buses in=%d out=%d\n", name_.c_str(), nIn, nOut);
    if (nOut <= 0) return false;

    std::vector<SpeakerArrangement> ins(static_cast<size_t>(nIn), 0);
    std::vector<SpeakerArrangement> outs(static_cast<size_t>(nOut), 0);
    for (int32 i = 0; i < nIn; ++i) processor->getBusArrangement(kInput, i, ins[static_cast<size_t>(i)]);
    for (int32 i = 0; i < nOut; ++i) processor->getBusArrangement(kOutput, i, outs[static_cast<size_t>(i)]);
    /* Ask for stereo on the main bus whenever the default supports at least two channels. */
    if (nIn > 0 && SpeakerArr::getChannelCount(ins[0]) >= 2) ins[0] = SpeakerArr::kStereo;
    if (nOut > 0 && SpeakerArr::getChannelCount(outs[0]) >= 2) outs[0] = SpeakerArr::kStereo;
    for (int32 i = 0; i < nIn; ++i) {
        BusInfo bi{}; component->getBusInfo(kAudio, kInput, i, bi);
        if (debug) std::fprintf(stderr, "  in bus %d: type=%d flags=%d channels=%d arr=0x%llx\n", i, bi.busType, bi.flags, bi.channelCount, (unsigned long long)ins[static_cast<size_t>(i)]);
    }
    for (int32 i = 0; i < nOut; ++i) {
        BusInfo bi{}; component->getBusInfo(kAudio, kOutput, i, bi);
        if (debug) std::fprintf(stderr, "  out bus %d: type=%d flags=%d channels=%d arr=0x%llx\n", i, bi.busType, bi.flags, bi.channelCount, (unsigned long long)outs[static_cast<size_t>(i)]);
    }
    tresult arrRes = processor->setBusArrangements(nIn > 0 ? ins.data() : nullptr, nIn, outs.data(), nOut);
    if (debug) std::fprintf(stderr, "  setBusArrangements -> %d\n", arrRes);

    int actualIn = 0;
    int actualOut = 0;
    if (nIn > 0) {
        SpeakerArrangement a{};
        if (processor->getBusArrangement(kInput, 0, a) == kResultOk)
            actualIn = SpeakerArr::getChannelCount(a);
        else {
            BusInfo info{};
            if (component->getBusInfo(kAudio, kInput, 0, info) == kResultOk) actualIn = info.channelCount;
        }
    }
    if (nOut > 0) {
        SpeakerArrangement a{};
        if (processor->getBusArrangement(kOutput, 0, a) == kResultOk)
            actualOut = SpeakerArr::getChannelCount(a);
        else {
            BusInfo info{};
            if (component->getBusInfo(kAudio, kOutput, 0, info) == kResultOk) actualOut = info.channelCount;
        }
    }
    actualIn = std::clamp(actualIn, 0, 32);
    actualOut = std::clamp(actualOut, 0, 32);
    if (actualOut == 0) return false;

    for (int32 i = 0; i < nIn; ++i) component->activateBus(kAudio, kInput, i, i == 0 && actualIn > 0);
    for (int32 i = 0; i < nOut; ++i) component->activateBus(kAudio, kOutput, i, i == 0 && actualOut > 0);
    int32 nEventIn = component->getBusCount(kEvent, kInput);
    for (int32 i = 0; i < nEventIn; ++i) component->activateBus(kEvent, kInput, i, i == 0);
    int32 nEventOut = component->getBusCount(kEvent, kOutput);
    for (int32 i = 0; i < nEventOut; ++i) component->activateBus(kEvent, kOutput, i, false);

    inChannels_ = actualIn;
    outChannels_ = actualOut;
    hasAudioInput_ = nIn > 0 && actualIn > 0;
    hasAudioOutput_ = actualOut > 0;
    acceptsMidi_ = nEventIn > 0;
    isInstrument_ = !hasAudioInput_ && hasAudioOutput_;

    ProcessSetup setup{};
    setup.processMode = kRealtime;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = maxBlock;
    setup.sampleRate = sampleRate;
    tresult r1 = processor->setupProcessing(setup);
    if (debug) std::fprintf(stderr, "  setupProcessing -> %d (in=%d out=%d)\n", r1, actualIn, actualOut);
    if (r1 != kResultOk) return false;
    tresult r2 = component->setActive(true);
    if (debug) std::fprintf(stderr, "  setActive -> %d\n", r2);
    if (r2 != kResultOk) return false;
    tresult r3 = processor->setProcessing(true);
    if (debug) std::fprintf(stderr, "  setProcessing -> %d\n", r3);
    /* A few plugins (e.g. u-he, Roland) return kNotImplemented here even though
       they process correctly; REAPER and other hosts ignore this result too. */
    (void)r3;

    inBuffers_.assign(static_cast<size_t>(actualIn), std::vector<float>(static_cast<size_t>(maxBlock), 0.0f));
    outBuffers_.assign(static_cast<size_t>(actualOut), std::vector<float>(static_cast<size_t>(maxBlock), 0.0f));
    inPointers_.resize(static_cast<size_t>(actualIn));
    outPointers_.resize(static_cast<size_t>(actualOut));
    for (size_t i = 0; i < inPointers_.size(); ++i) inPointers_[i] = inBuffers_[i].data();
    for (size_t i = 0; i < outPointers_.size(); ++i) outPointers_[i] = outBuffers_[i].data();
    scratch_ = std::make_unique<ProcessScratch>();

    sampleRate_ = sampleRate;
    maxBlock_ = maxBlock;
    prepared_ = true;
    return true;
}

void HostedPlugin::unprepare() {
    if (!prepared_) return;
    prepared_ = false;
    auto* processor = impl_ ? impl_->processor.get() : nullptr;
    auto* component = impl_ ? impl_->component.get() : nullptr;
    if (processor) processor->setProcessing(false);
    if (component) component->setActive(false);
    scratch_.reset();
    inBuffers_.clear();
    outBuffers_.clear();
    inPointers_.clear();
    outPointers_.clear();
}

void HostedPlugin::pushParamChange(uint32_t id, double value) {
    float clamped = static_cast<float>(std::clamp(value, 0.0, 1.0));
    paramQueue_.push(id, clamped);
}

bool HostedPlugin::process(float* inLeft, float* inRight, float* outLeft, float* outRight,
                           int frames, const MidiEvent* events, int eventCount, int64_t samplePos) {
    if (!prepared_ || !processorRaw_ || !scratch_) return false;
    if (frames <= 0 || frames > maxBlock_) return false;
    auto* processor = impl_->processor.get();

    /* Copy input audio into the plugin's channel buffers. */
    for (int ch = 0; ch < inChannels_; ++ch) {
        float* dst = inBuffers_[static_cast<size_t>(ch)].data();
        if (ch == 0) {
            if (inLeft && inRight) {
                for (int i = 0; i < frames; ++i) dst[i] = 0.5f * (inLeft[i] + inRight[i]);
            } else if (inLeft) {
                std::memcpy(dst, inLeft, sizeof(float) * static_cast<size_t>(frames));
            } else if (inRight) {
                std::memcpy(dst, inRight, sizeof(float) * static_cast<size_t>(frames));
            } else {
                std::memset(dst, 0, sizeof(float) * static_cast<size_t>(frames));
            }
        } else if (ch == 1) {
            if (inRight) {
                std::memcpy(dst, inRight, sizeof(float) * static_cast<size_t>(frames));
            } else if (inLeft) {
                std::memcpy(dst, inLeft, sizeof(float) * static_cast<size_t>(frames));
            } else {
                std::memset(dst, 0, sizeof(float) * static_cast<size_t>(frames));
            }
        } else {
            std::memset(dst, 0, sizeof(float) * static_cast<size_t>(frames));
        }
    }
    for (int ch = 0; ch < outChannels_; ++ch) {
        std::memset(outBuffers_[static_cast<size_t>(ch)].data(), 0, sizeof(float) * static_cast<size_t>(frames));
    }

    /* Events. */
    auto& eventList = scratch_->events;
    eventList.clear();
    if (acceptsMidi_ && events && eventCount > 0) {
        int limit = std::min(eventCount, 250);
        for (int i = 0; i < limit; ++i) {
            const MidiEvent& source = events[i];
            Event event{};
            event.busIndex = 0;
            event.sampleOffset = std::clamp<int>(source.offset, 0, frames - 1);
            event.flags = Event::kIsLive;
            event.ppqPosition = 0.0;
            if (source.type == kMidiNoteOn && source.data2 > 0) {
                event.type = Event::kNoteOnEvent;
                event.noteOn.channel = static_cast<int16>(source.channel & 0x0F);
                event.noteOn.pitch = static_cast<int16>(source.data1 & 0x7F);
                event.noteOn.velocity = static_cast<float>(source.data2 & 0x7F) / 127.0f;
                event.noteOn.tuning = 0.0f;
                event.noteOn.length = 0;
                event.noteOn.noteId = -1;
            } else if (source.type == kMidiNoteOn || source.type == kMidiNoteOff) {
                event.type = Event::kNoteOffEvent;
                event.noteOff.channel = static_cast<int16>(source.channel & 0x0F);
                event.noteOff.pitch = static_cast<int16>(source.data1 & 0x7F);
                event.noteOff.velocity = static_cast<float>(source.data2 & 0x7F) / 127.0f;
                event.noteOff.tuning = 0.0f;
                event.noteOff.noteId = -1;
            } else if (source.type == kMidiControlChange) {
                event.type = Event::kLegacyMIDICCOutEvent;
                event.midiCCOut.channel = static_cast<int16>(source.channel & 0x0F);
                event.midiCCOut.controlNumber = static_cast<uint8>(source.data1 & 0x7F);
                event.midiCCOut.value = static_cast<int8>(source.data2 & 0x7F);
                event.midiCCOut.value2 = 0;
            } else if (source.type == kMidiPitchBend) {
                // VST3 3.8 has no dedicated pitch-bend event: hosts send the
                // legacy MIDI CC event with controlNumber = kPitchBend (129),
                // value = LSB and value2 = MSB.
                event.type = Event::kLegacyMIDICCOutEvent;
                event.midiCCOut.channel = static_cast<int16>(source.channel & 0x0F);
                event.midiCCOut.controlNumber = 129;
                event.midiCCOut.value = static_cast<int8>(source.data1 & 0x7F);
                event.midiCCOut.value2 = static_cast<int8>(source.data2 & 0x7F);
            } else {
                continue;
            }
            eventList.addEvent(event);
        }
    }

    /* Parameter changes collected from the editor / generic UI since the last block. */
    auto& inputParams = scratch_->inputParams;
    auto& outputParams = scratch_->outputParams;
    inputParams.clearQueue();
    outputParams.clearQueue();
    {
        uint32_t id = 0;
        float value = 0.0f;
        int added = 0;
        while (added < 64 && paramQueue_.pop(id, value)) {
            int32 index = 0;
            if (auto* queue = inputParams.addParameterData(static_cast<ParamID>(id), index)) {
                int32 pointIndex = 0;
                queue->addPoint(0, value, pointIndex);
                ++added;
            } else {
                break;
            }
        }
    }

    /* Process context. */
    auto& context = scratch_->context;
    context.sampleRate = sampleRate_;
    context.continousTimeSamples = samplePos;
    context.projectTimeSamples = samplePos;
    context.systemTime = static_cast<int64>(mach_absolute_time());
    double quarterNotes = samplePos / sampleRate_ * 2.0;
    context.projectTimeMusic = quarterNotes;
    context.barPositionMusic = quarterNotes;
    context.cycleStartMusic = 0.0;
    context.cycleEndMusic = 0.0;
    context.tempo = 120.0;
    context.timeSigNumerator = 4;
    context.timeSigDenominator = 4;
    context.state = ProcessContext::kPlaying;

    AudioBusBuffers inputBus{};
    AudioBusBuffers outputBus{};
    if (inChannels_ > 0) {
        inputBus.numChannels = inChannels_;
        inputBus.channelBuffers32 = inPointers_.data();
        inputBus.silenceFlags = 0;
    }
    if (outChannels_ > 0) {
        outputBus.numChannels = outChannels_;
        outputBus.channelBuffers32 = outPointers_.data();
        outputBus.silenceFlags = 0;
    }

    ProcessData data{};
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = frames;
    data.numInputs = inChannels_ > 0 ? 1 : 0;
    data.inputs = data.numInputs > 0 ? &inputBus : nullptr;
    data.numOutputs = outChannels_ > 0 ? 1 : 0;
    data.outputs = data.numOutputs > 0 ? &outputBus : nullptr;
    data.inputParameterChanges = &inputParams;
    data.outputParameterChanges = &outputParams;
    data.inputEvents = acceptsMidi_ ? &eventList : nullptr;
    data.outputEvents = nullptr;
    data.processContext = &context;

    tresult result = processor->process(data);
    eventList.clear();
    inputParams.clearQueue();
    outputParams.clearQueue();
    if (result != kResultOk) return false;

    if (outChannels_ >= 2) {
        std::memcpy(outLeft, outBuffers_[0].data(), sizeof(float) * static_cast<size_t>(frames));
        std::memcpy(outRight, outBuffers_[1].data(), sizeof(float) * static_cast<size_t>(frames));
    } else if (outChannels_ == 1) {
        std::memcpy(outLeft, outBuffers_[0].data(), sizeof(float) * static_cast<size_t>(frames));
        std::memcpy(outRight, outBuffers_[0].data(), sizeof(float) * static_cast<size_t>(frames));
    }
    return true;
}

int HostedPlugin::paramCount() const {
    return controllerRaw_ ? std::max<int>(0, controllerRaw_->getParameterCount()) : 0;
}

bool HostedPlugin::paramInfo(int index, uint32_t& id, std::string& title, std::string& units,
                             double& defaultNormalized, int& stepCount, int& flags) const {
    if (!controllerRaw_) return false;
    ParameterInfo info{};
    if (controllerRaw_->getParameterInfo(index, info) != kResultOk) return false;
    id = static_cast<uint32_t>(info.id);
    title = StringConvert::convert(info.title, 127);
    units = StringConvert::convert(info.units, 127);
    defaultNormalized = info.defaultNormalizedValue;
    stepCount = info.stepCount;
    flags = info.flags;
    return true;
}

double HostedPlugin::paramGet(uint32_t id) const {
    if (!controllerRaw_) return 0.0;
    return controllerRaw_->getParamNormalized(static_cast<ParamID>(id));
}

void HostedPlugin::paramSetLocal(uint32_t id, double normalized) const {
    if (!controllerRaw_) return;
    controllerRaw_->setParamNormalized(static_cast<ParamID>(id), std::clamp(normalized, 0.0, 1.0));
}

std::string HostedPlugin::paramFormat(uint32_t id, double normalized) const {
    if (!controllerRaw_) return {};
    String128 text{};
    if (controllerRaw_->getParamStringByValue(static_cast<ParamID>(id), normalized, text) != kResultOk)
        return {};
    return StringConvert::convert(text, 127);
}

bool HostedPlugin::getComponentState(std::vector<uint8_t>& data) const {
    data.clear();
    if (!impl_ || !impl_->component) return false;
    MemoryStream stream;
    if (impl_->component->getState(&stream) != kResultOk) return false;
    const auto size = static_cast<size_t>(stream.getSize());
    if (size > 0 && stream.getData()) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(stream.getData());
        data.assign(bytes, bytes + size);
    }
    return true;
}

bool HostedPlugin::getControllerState(std::vector<uint8_t>& data) const {
    data.clear();
    if (!impl_ || !impl_->controller) return false;
    MemoryStream stream;
    if (impl_->controller->getState(&stream) != kResultOk) return false;
    const auto size = static_cast<size_t>(stream.getSize());
    if (size > 0 && stream.getData()) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(stream.getData());
        data.assign(bytes, bytes + size);
    }
    return true;
}

bool HostedPlugin::restoreState(const std::vector<uint8_t>& componentData,
                                const std::vector<uint8_t>& controllerData) {
    if (!impl_ || !impl_->component) return false;
    if (prepared_) return false;
    bool ok = true;
    if (!componentData.empty()) {
        // The controller must receive the component state FIRST: some plugins
        // (e.g. Roland ZENOLOGY 2.0.6) dereference null inside
        // IComponent::setState when their controller was not initialised from
        // the state yet, which crashes the whole host on session restore.
        if (impl_->controller) {
            MemoryStream controllerStream(const_cast<uint8_t*>(componentData.data()),
                                          static_cast<TSize>(componentData.size()));
            impl_->controller->setComponentState(&controllerStream);
        }
        MemoryStream stream(const_cast<uint8_t*>(componentData.data()),
                            static_cast<TSize>(componentData.size()));
        if (impl_->component->setState(&stream) != kResultOk) ok = false;
        // ...and again afterwards so the controller's parameter values reflect
        // the state the component just loaded (needed e.g. by Dexed, whose
        // controller only updates its parameters on setComponentState).
        if (impl_->controller) {
            MemoryStream finalStream(const_cast<uint8_t*>(componentData.data()),
                                     static_cast<TSize>(componentData.size()));
            impl_->controller->setComponentState(&finalStream);
        }
    }
    if (!controllerData.empty() && impl_->controller) {
        MemoryStream stream(const_cast<uint8_t*>(controllerData.data()),
                            static_cast<TSize>(controllerData.size()));
        if (impl_->controller->setState(&stream) != kResultOk) ok = false;
    }
    return ok;
}

IEditController* HostedPlugin::controller() const {
    return controllerRaw_;
}

IPlugView* HostedPlugin::createEditorView() {
    if (!impl_ || !impl_->controller) return nullptr;
    IPlugView* view = impl_->controller->createView(ViewType::kEditor);
    return view;
}

/* ---------------------------------------------------------------- scanner */

namespace {

bool endsWithIgnoreCase(const std::string& value, const std::string& suffix) {
    if (value.size() < suffix.size()) return false;
    for (size_t i = 0; i < suffix.size(); ++i) {
        char a = value[value.size() - suffix.size() + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

std::string jsonEscape(const std::string& input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char c : input) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                out += buffer;
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    return out;
}

double fileTimestamp(const std::string& path) {
    struct stat st{};
    if (stat(path.c_str(), &st) == 0) return static_cast<double>(st.st_mtimespec.tv_sec);
    return 0.0;
}

std::vector<std::string> findPluginBundles() {
    std::vector<std::string> dirs;
    if (const char* home = std::getenv("HOME")) {
        dirs.push_back(std::string(home) + "/Library/Audio/Plug-Ins/VST3");
    }
    dirs.push_back("/Library/Audio/Plug-Ins/VST3");
    dirs.push_back("/Network/Library/Audio/Plug-Ins/VST3");
    std::vector<std::string> bundles;
    namespace fs = std::filesystem;
    for (const auto& dir : dirs) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) continue;
        fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
        fs::recursive_directory_iterator end;
        for (; !ec && it != end; it.increment(ec)) {
            const fs::directory_entry& entry = *it;
            std::error_code entryError;
            const std::string name = entry.path().filename().string();
            if (!entry.is_directory(entryError)) continue;
            if (endsWithIgnoreCase(name, ".vst3")) {
                bundles.push_back(entry.path().string());
                it.disable_recursion_pending();
            } else if (!name.empty() && name[0] == '.') {
                it.disable_recursion_pending();
            }
        }
    }
    std::sort(bundles.begin(), bundles.end());
    bundles.erase(std::unique(bundles.begin(), bundles.end()), bundles.end());
    return bundles;
}

bool containsIgnoreCase(const std::vector<std::string>& items, const std::string& needle) {
    for (const auto& item : items) {
        if (item.size() == needle.size()) {
            bool same = true;
            for (size_t i = 0; i < item.size(); ++i) {
                char a = item[i];
                char b = needle[i];
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
                if (a != b) { same = false; break; }
            }
            if (same) return true;
        }
    }
    return false;
}

} // namespace

std::string scanPluginsJson() {
    const auto started = std::chrono::steady_clock::now();
    const auto bundles = findPluginBundles();
    std::vector<std::string> pluginEntries;
    std::vector<std::pair<std::string, std::string>> errors;

    for (const auto& bundle : bundles) {
        std::string error;
        VST3::Hosting::Module::Ptr module;
        try {
            module = VST3::Hosting::Module::create(bundle, error);
        } catch (...) {
            error = "Pengecualian saat memuat plugin";
        }
        if (!module) {
            errors.emplace_back(bundle, error.empty() ? "Gagal memuat plugin" : error);
            continue;
        }
        try {
            auto factory = module->getFactory();
            const std::string factoryVendor = factory.info().vendor();
            const std::string bundleName =
                std::filesystem::path(bundle).filename().replace_extension("").string();
            double modified = fileTimestamp(bundle);
            modified = std::max(modified, fileTimestamp(bundle + "/Contents/Info.plist"));

            for (const auto& info : factory.classInfos()) {
                if (info.category() != "Audio Module Class") continue;
                const auto& subCategories = info.subCategories();
                bool isInstrument = containsIgnoreCase(subCategories, "Instrument") ||
                                    containsIgnoreCase(subCategories, "Synth");
                bool isEffect = containsIgnoreCase(subCategories, "Fx") ||
                                containsIgnoreCase(subCategories, "Effect");
                if (!isInstrument && !isEffect) isEffect = true;
                std::string category = "Effect";
                if (isInstrument && isEffect) category = "Instrument & Effect";
                else if (isInstrument) category = "Instrument";

                std::string vendor = info.vendor().empty() ? factoryVendor : info.vendor();
                std::string uid = info.ID().toString();
                std::ostringstream entry;
                entry << "{";
                entry << "\"id\":\"" << jsonEscape(bundle + "#" + uid) << "\",";
                entry << "\"name\":\"" << jsonEscape(info.name()) << "\",";
                entry << "\"vendor\":\"" << jsonEscape(vendor) << "\",";
                entry << "\"version\":\"" << jsonEscape(info.version()) << "\",";
                entry << "\"category\":\"" << jsonEscape(category) << "\",";
                entry << "\"subCategories\":[";
                for (size_t i = 0; i < subCategories.size(); ++i) {
                    if (i > 0) entry << ",";
                    entry << "\"" << jsonEscape(subCategories[i]) << "\"";
                }
                entry << "],";
                entry << "\"path\":\"" << jsonEscape(bundle) << "\",";
                entry << "\"classUID\":\"" << jsonEscape(uid) << "\",";
                entry << "\"bundleName\":\"" << jsonEscape(bundleName) << "\",";
                entry << "\"sdkVersion\":\"" << jsonEscape(info.sdkVersion()) << "\",";
                entry << "\"modified\":" << modified << ",";
                entry << "\"isInstrument\":" << (isInstrument ? "true" : "false") << ",";
                entry << "\"isEffect\":" << (isEffect ? "true" : "false");
                entry << "}";
                pluginEntries.push_back(entry.str());
            }
        } catch (...) {
            errors.emplace_back(bundle, "Pengecualian saat membaca informasi plugin");
        }
        module.reset();
    }

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();

    std::ostringstream out;
    out << "{\"scannedAt\":" << now << ",\"durationMs\":" << elapsed << ",\"plugins\":[";
    for (size_t i = 0; i < pluginEntries.size(); ++i) {
        if (i > 0) out << ",";
        out << pluginEntries[i];
    }
    out << "],\"errors\":[";
    for (size_t i = 0; i < errors.size(); ++i) {
        if (i > 0) out << ",";
        out << "{\"path\":\"" << jsonEscape(errors[i].first) << "\",\"message\":\""
            << jsonEscape(errors[i].second) << "\"}";
    }
    out << "]}";
    return out.str();
}

} // namespace broices
