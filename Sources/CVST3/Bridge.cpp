#include "VSTInternal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using broices::AudioEngine;
using broices::HostedPlugin;

namespace {

thread_local std::string gLastError;

void setLastError(const std::string& message) {
    gLastError = message;
}

void copyString(const std::string& source, char* destination, int capacity) {
    if (!destination || capacity <= 0) return;
    const size_t count = std::min(source.size(), static_cast<size_t>(capacity - 1));
    if (count > 0) std::memcpy(destination, source.data(), count);
    destination[count] = '\0';
}

inline HostedPlugin* asPlugin(broices_plugin* plugin) {
    return reinterpret_cast<HostedPlugin*>(plugin);
}
inline const HostedPlugin* asPlugin(const broices_plugin* plugin) {
    return reinterpret_cast<const HostedPlugin*>(plugin);
}
inline AudioEngine* asEngine(broices_engine* engine) {
    return reinterpret_cast<AudioEngine*>(engine);
}
inline const AudioEngine* asEngine(const broices_engine* engine) {
    return reinterpret_cast<const AudioEngine*>(engine);
}

} // namespace

extern "C" {

/* ------------------------------------------------------------------ utils */

void broices_free(void* pointer) { std::free(pointer); }

const char* broices_last_error(void) { return gLastError.c_str(); }

/* ---------------------------------------------------------------- scanner */

char* broices_scan_plugins_json(void) {
    std::string json = broices::scanPluginsJson();
    auto* out = static_cast<char*>(std::malloc(json.size() + 1));
    if (!out) return nullptr;
    std::memcpy(out, json.c_str(), json.size() + 1);
    return out;
}

/* -------------------------------------------------------- plugin instance */

broices_plugin* broices_plugin_create(const char* path, const char* class_uid) {
    if (!path || !class_uid) {
        setLastError("Path atau class UID kosong");
        return nullptr;
    }
    std::string error;
    auto plugin = HostedPlugin::create(path, class_uid, error);
    if (!plugin) {
        setLastError(error.empty() ? "Gagal memuat plugin" : error);
        return nullptr;
    }
    return reinterpret_cast<broices_plugin*>(plugin.release());
}

void broices_plugin_destroy(broices_plugin* plugin) {
    delete asPlugin(plugin);
}

int broices_plugin_has_audio_input(const broices_plugin* plugin) {
    const auto* p = asPlugin(plugin);
    return p && p->hasAudioInput() ? 1 : 0;
}
int broices_plugin_audio_input_channels(const broices_plugin* plugin) {
    const auto* p = asPlugin(plugin);
    return p ? p->inputChannels() : 0;
}
int broices_plugin_audio_output_channels(const broices_plugin* plugin) {
    const auto* p = asPlugin(plugin);
    return p ? p->outputChannels() : 0;
}
int broices_plugin_accepts_midi(const broices_plugin* plugin) {
    const auto* p = asPlugin(plugin);
    return p && p->acceptsMidi() ? 1 : 0;
}
int broices_plugin_is_instrument(const broices_plugin* plugin) {
    const auto* p = asPlugin(plugin);
    return p && p->isInstrument() ? 1 : 0;
}
int broices_plugin_is_prepared(const broices_plugin* plugin) {
    const auto* p = asPlugin(plugin);
    return p && p->isPrepared() ? 1 : 0;
}

int broices_plugin_param_count(const broices_plugin* plugin) {
    const auto* p = asPlugin(plugin);
    return p ? p->paramCount() : 0;
}

int broices_plugin_param_info(const broices_plugin* plugin, int index, uint32_t* out_id, char* title,
                         int title_cap, char* units, int units_cap, double* out_default,
                         int* out_steps, int* out_flags) {
    const auto* p = asPlugin(plugin);
    if (!p) return 0;
    uint32_t id = 0;
    std::string titleText;
    std::string unitsText;
    double defaultValue = 0.0;
    int steps = 0;
    int flags = 0;
    if (!p->paramInfo(index, id, titleText, unitsText, defaultValue, steps, flags)) return 0;
    if (out_id) *out_id = id;
    copyString(titleText, title, title_cap);
    copyString(unitsText, units, units_cap);
    if (out_default) *out_default = defaultValue;
    if (out_steps) *out_steps = steps;
    if (out_flags) *out_flags = flags;
    return 1;
}

double broices_plugin_param_get(const broices_plugin* plugin, uint32_t id) {
    const auto* p = asPlugin(plugin);
    return p ? p->paramGet(id) : 0.0;
}

void broices_plugin_param_set_local(const broices_plugin* plugin, uint32_t id, double normalized) {
    const auto* p = asPlugin(plugin);
    if (p) p->paramSetLocal(id, normalized);
}

void broices_plugin_param_format(const broices_plugin* plugin, uint32_t id, double normalized, char* buffer,
                            int capacity) {
    if (!buffer || capacity <= 0) return;
    buffer[0] = '\0';
    const auto* p = asPlugin(plugin);
    if (!p) return;
    copyString(p->paramFormat(id, normalized), buffer, capacity);
}

uint8_t* broices_plugin_get_state(const broices_plugin* plugin, int controller_part, int* out_size) {
    if (out_size) *out_size = 0;
    const auto* p = asPlugin(plugin);
    if (!p) return nullptr;
    std::vector<uint8_t> data;
    const bool ok = controller_part ? p->getControllerState(data) : p->getComponentState(data);
    if (!ok) return nullptr;
    const size_t size = data.empty() ? 1 : data.size();
    auto* out = static_cast<uint8_t*>(std::malloc(size));
    if (!out) return nullptr;
    if (!data.empty()) std::memcpy(out, data.data(), data.size());
    if (out_size) *out_size = static_cast<int>(data.size());
    return out;
}

int broices_plugin_set_state(broices_plugin* plugin, const uint8_t* component_data, int component_size,
                        const uint8_t* controller_data, int controller_size) {
    auto* p = asPlugin(plugin);
    if (!p) return 0;
    std::vector<uint8_t> component;
    std::vector<uint8_t> controller;
    if (component_data && component_size > 0)
        component.assign(component_data, component_data + component_size);
    if (controller_data && controller_size > 0)
        controller.assign(controller_data, controller_data + controller_size);
    return p->restoreState(component, controller) ? 1 : 0;
}

/* ------------------------------------------------------------------ engine */

broices_engine* broices_engine_create(void) {
    return reinterpret_cast<broices_engine*>(new AudioEngine());
}

void broices_engine_destroy(broices_engine* engine) {
    delete asEngine(engine);
}

int broices_engine_start(broices_engine* engine) {
    auto* e = asEngine(engine);
    if (!e) return 0;
    std::string error;
    if (!e->start(error)) {
        setLastError(error);
        return 0;
    }
    return 1;
}

void broices_engine_stop(broices_engine* engine) {
    if (auto* e = asEngine(engine)) e->stop();
}

int broices_engine_is_running(const broices_engine* engine) {
    const auto* e = asEngine(engine);
    return e && e->isRunning() ? 1 : 0;
}

const char* broices_engine_error(const broices_engine* engine) {
    const auto* e = asEngine(engine);
    return e ? e->error().c_str() : gLastError.c_str();
}

double broices_engine_sample_rate(const broices_engine* engine) {
    const auto* e = asEngine(engine);
    return e ? e->sampleRate() : 0.0;
}

const char* broices_engine_input_device_name(const broices_engine* engine) {
    const auto* e = asEngine(engine);
    return e ? e->deviceName().c_str() : "";
}

int broices_engine_input_running(const broices_engine* engine) {
    const auto* e = asEngine(engine);
    return e && e->inputRunning() ? 1 : 0;
}

int broices_engine_set_input_device(broices_engine* engine, const char* uid) {
    auto* e = asEngine(engine);
    if (!e) return 0;
    std::string error;
    if (!e->setInputDevice(uid ? uid : "", error)) {
        setLastError(error);
        return 0;
    }
    return 1;
}

int broices_engine_input_device_uid(const broices_engine* engine, char* buffer, int cap) {
    const auto* e = asEngine(engine);
    if (!e || !buffer || cap <= 0) return 0;
    copyString(e->inputDeviceUid(), buffer, cap);
    return 1;
}

int broices_engine_set_chain(broices_engine* engine, broices_plugin** plugins, int count) {
    auto* e = asEngine(engine);
    if (!e) return 0;
    std::vector<HostedPlugin*> chain;
    chain.reserve(static_cast<size_t>(std::max(0, count)));
    for (int i = 0; i < count; ++i) chain.push_back(asPlugin(plugins ? plugins[i] : nullptr));
    return e->setChain(chain) ? 1 : 0;
}

void broices_engine_set_bypass(broices_engine* engine, int index, int bypassed) {
    if (auto* e = asEngine(engine)) e->setBypass(index, bypassed != 0);
}

void broices_engine_set_master_gain(broices_engine* engine, float gain) {
    if (auto* e = asEngine(engine)) e->setMasterGain(gain);
}

void broices_engine_set_output_mode(broices_engine* engine, int enabled) {
    if (auto* e = asEngine(engine)) e->setOutputMode(enabled != 0);
}

int broices_engine_set_monitor_enabled(broices_engine* engine, int enabled) {
    auto* e = asEngine(engine);
    if (!e) return 0;
    std::string error;
    if (!e->setMonitorEnabled(enabled != 0, error)) {
        setLastError(error);
        return 0;
    }
    return 1;
}

int broices_engine_monitor_enabled(const broices_engine* engine) {
    const auto* e = asEngine(engine);
    return e && e->monitorEnabled() ? 1 : 0;
}

int broices_engine_monitor_running(const broices_engine* engine) {
    const auto* e = asEngine(engine);
    return e && e->monitorRunning() ? 1 : 0;
}

int broices_engine_set_monitor_device(broices_engine* engine, const char* uid) {
    auto* e = asEngine(engine);
    if (!e) return 0;
    std::string error;
    if (!e->setMonitorDevice(uid ? uid : "", error)) {
        setLastError(error);
        return 0;
    }
    return 1;
}

int broices_engine_monitor_device_uid(const broices_engine* engine, char* buffer, int cap) {
    const auto* e = asEngine(engine);
    if (!e || !buffer || cap <= 0) return 0;
    copyString(e->monitorDeviceUid(), buffer, cap);
    return 1;
}

const char* broices_engine_monitor_error(const broices_engine* engine) {
    const auto* e = asEngine(engine);
    return e ? e->monitorError().c_str() : "";
}

void broices_engine_set_param(broices_engine* engine, broices_plugin* plugin, uint32_t id, double normalized) {
    auto* e = asEngine(engine);
    auto* p = asPlugin(plugin);
    if (!e || !p) return;
    const double value = std::clamp(normalized, 0.0, 1.0);
    p->paramSetLocal(id, value);
    e->queueParam(p, id, value);
}

void broices_engine_get_meter(const broices_engine* engine, float* peak_l, float* peak_r, float* rms_l,
                         float* rms_r) {
    float pl = 0, pr = 0, rl = 0, rr = 0;
    const auto* e = asEngine(engine);
    if (e) e->getMeter(pl, pr, rl, rr);
    if (peak_l) *peak_l = pl;
    if (peak_r) *peak_r = pr;
    if (rms_l) *rms_l = rl;
    if (rms_r) *rms_r = rr;
}

double broices_engine_cpu_load(const broices_engine* engine) {
    const auto* e = asEngine(engine);
    return e ? e->cpuLoad() : 0.0;
}

/* ------------------------------------------------------------- offline probe */

int broices_offline_probe(const char* path, const char* class_uid, double sample_rate, double seconds,
                     int* out_has_audio_input, double* out_peak, double* out_rms) {
    if (out_has_audio_input) *out_has_audio_input = 0;
    if (out_peak) *out_peak = 0.0;
    if (out_rms) *out_rms = 0.0;
    if (!path || !class_uid) {
        setLastError("Path atau class UID kosong");
        return 0;
    }
    if (sample_rate <= 0) sample_rate = 48000.0;
    if (seconds <= 0) seconds = 1.5;
    std::string error;
    auto plugin = HostedPlugin::create(path, class_uid, error);
    if (!plugin) {
        setLastError(error.empty() ? "Gagal memuat plugin" : error);
        return 0;
    }
    constexpr int kFrames = 512;
    if (!plugin->prepare(sample_rate, kFrames)) {
        setLastError("Plugin gagal disiapkan untuk pemrosesan audio");
        plugin->unprepare();
        return 0;
    }
    const bool hasInput = plugin->hasAudioInput();
    if (out_has_audio_input) *out_has_audio_input = hasInput ? 1 : 0;

    const int totalBlocks = std::max(1, static_cast<int>(std::ceil(seconds * sample_rate / kFrames)));
    std::vector<float> inL(kFrames), inR(kFrames), outL(kFrames), outR(kFrames);
    double peak = 0.0;
    double sumSquares = 0.0;
    long long sampleCount = 0;
    double phase = 0.0;
    const double phaseIncrement = 2.0 * 3.14159265358979323846 * 220.0 / sample_rate;

    for (int block = 0; block < totalBlocks; ++block) {
        for (int i = 0; i < kFrames; ++i) {
            const float sample = 0.2f * static_cast<float>(std::sin(phase));
            phase += phaseIncrement;
            inL[static_cast<size_t>(i)] = sample;
            inR[static_cast<size_t>(i)] = sample;
        }
        broices::MidiEvent events[2];
        int eventCount = 0;
        if (!hasInput) {
            if (block == 1) {
                broices::MidiEvent event{};
                event.type = broices::kMidiNoteOn;
                event.channel = 0;
                event.data1 = 60;
                event.data2 = 100;
                events[eventCount++] = event;
            }
            if (block == totalBlocks / 3) {
                broices::MidiEvent event{};
                event.type = broices::kMidiNoteOff;
                event.channel = 0;
                event.data1 = 60;
                event.data2 = 0;
                events[eventCount++] = event;
            }
        }
        const bool ok = plugin->process(hasInput ? inL.data() : nullptr,
                                        hasInput ? inR.data() : nullptr, outL.data(), outR.data(),
                                        kFrames, events, eventCount,
                                        static_cast<int64_t>(block) * kFrames);
        if (!ok) {
            setLastError("Plugin mengembalikan error saat process()");
            plugin->unprepare();
            return 0;
        }
        for (int i = 0; i < kFrames; ++i) {
            const double l = outL[static_cast<size_t>(i)];
            const double r = outR[static_cast<size_t>(i)];
            peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
            sumSquares += l * l + r * r;
            sampleCount += 2;
        }
    }
    plugin->unprepare();
    const double rms = sampleCount > 0 ? std::sqrt(sumSquares / static_cast<double>(sampleCount)) : 0.0;
    if (out_peak) *out_peak = peak;
    if (out_rms) *out_rms = rms;
    return peak > 1e-5 ? 1 : 0;
}

} // extern "C"
