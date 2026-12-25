#ifndef BROICES_VST_H
#define BROICES_VST_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct broices_engine broices_engine;
typedef struct broices_plugin broices_plugin;
typedef struct broices_editor broices_editor;

/* ---------------------------------------------------------------- utils */

void broices_free(void* pointer);
/** Last error on the calling thread (plugin load, engine start, etc.). */
const char* broices_last_error(void);

/* --------------------------------------------------------------- scanner */

/** Scans standard VST3 folders, returns malloc'ed JSON.  Free with broices_free(). */
char* broices_scan_plugins_json(void);

/* ------------------------------------------------------- plugin instance */

broices_plugin* broices_plugin_create(const char* path, const char* class_uid);
void            broices_plugin_destroy(broices_plugin* plugin);

int broices_plugin_has_audio_input(const broices_plugin* plugin);
int broices_plugin_audio_input_channels(const broices_plugin* plugin);
int broices_plugin_audio_output_channels(const broices_plugin* plugin);
int broices_plugin_accepts_midi(const broices_plugin* plugin);
int broices_plugin_is_instrument(const broices_plugin* plugin);
int broices_plugin_is_prepared(const broices_plugin* plugin);

/* Parameters ---------------------------------------------------------- */

int broices_plugin_param_count(const broices_plugin* plugin);
int broices_plugin_param_info(const broices_plugin* plugin, int index,
                              uint32_t* out_id,
                              char* title, int title_cap,
                              char* units, int units_cap,
                              double* out_default, int* out_steps, int* out_flags);
double broices_plugin_param_get(const broices_plugin* plugin, uint32_t id);
void   broices_plugin_param_set_local(const broices_plugin* plugin, uint32_t id, double normalized);
void   broices_plugin_param_format(const broices_plugin* plugin, uint32_t id, double normalized,
                                   char* buffer, int capacity);

/* State: allocate with malloc, release with broices_free(). */
uint8_t* broices_plugin_get_state(const broices_plugin* plugin, int controller_part, int* out_size);
int      broices_plugin_set_state(broices_plugin* plugin,
                                  const uint8_t* component_data, int component_size,
                                  const uint8_t* controller_data, int controller_size);

/* Native editor (main thread only). parent_view / window are NSView* / NSWindow*. */
broices_editor* broices_plugin_editor_create(broices_plugin* plugin,
                                             void* parent_view, void* window,
                                             char* error, int error_cap);
void   broices_editor_destroy(broices_editor* editor);
int    broices_editor_is_resizable(broices_editor* editor);
int    broices_editor_constrain_size(broices_editor* editor, int* w, int* h);
void   broices_editor_window_resized(broices_editor* editor);

/* ---------------------------------------------------------------- engine */

broices_engine* broices_engine_create(void);
void            broices_engine_destroy(broices_engine* engine);

/** Starts capture from the selected input device. */
int   broices_engine_start(broices_engine* engine);
/** Stops capture and releases the input device. */
void  broices_engine_stop(broices_engine* engine);
int   broices_engine_is_running(const broices_engine* engine);
const char* broices_engine_error(const broices_engine* engine);
double       broices_engine_sample_rate(const broices_engine* engine);

/** Human-readable name of the current input device. */
const char* broices_engine_input_device_name(const broices_engine* engine);

/** Returns true when input capture is active (AUHAL running). */
int broices_engine_input_running(const broices_engine* engine);

/** Selects the input device by CoreAudio UID (or "" for default input).
    Restarts capture when the engine is already running. Returns 1 on success. */
int broices_engine_set_input_device(broices_engine* engine, const char* uid);
int broices_engine_input_device_uid(const broices_engine* engine,
                                    char* buffer, int cap);

/* Chain -------------------------------------------------------- */

int  broices_engine_set_chain(broices_engine* engine, broices_plugin** plugins, int count);
void broices_engine_set_bypass(broices_engine* engine, int index, int bypassed);
void broices_engine_set_master_gain(broices_engine* engine, float gain);
/** Sets output channel mode. enabled=1 → stereo (keep L/R separate), enabled=0 → mono (collapse to L). */
void broices_engine_set_output_mode(broices_engine* engine, int enabled);

/* Headphone monitoring ------------------------------------------- */

/** Enables/disables monitoring of the processed output on an output device
    (headphones). Can be called before or after start(). Returns 1 on success. */
int broices_engine_set_monitor_enabled(broices_engine* engine, int enabled);
int broices_engine_monitor_enabled(const broices_engine* engine);
/** True while the monitor output unit is actually running. */
int broices_engine_monitor_running(const broices_engine* engine);
/** Selects the monitor output device by CoreAudio UID ("" = system default
    output). Restarts the monitor unit when monitoring is active. */
int broices_engine_set_monitor_device(broices_engine* engine, const char* uid);
int broices_engine_monitor_device_uid(const broices_engine* engine, char* buffer, int cap);
/** Last monitor error (empty when monitoring started cleanly). */
const char* broices_engine_monitor_error(const broices_engine* engine);

/** Queue a parameter change from the UI thread to the audio thread. */
void broices_engine_set_param(broices_engine* engine, broices_plugin* plugin,
                              uint32_t id, double normalized);

/* Metering -------------------------------------------------------- */

void   broices_engine_get_meter(const broices_engine* engine,
                                float* peak_l, float* peak_r,
                                float* rms_l, float* rms_r);
double broices_engine_cpu_load(const broices_engine* engine);

/* ------------------------------------------------------------- offline probe */

/** Feeds a 220 Hz sine through the plugin for `seconds` seconds.
    Returns 1 if the plugin produced audible output (peak > 1e-5).
    No audio hardware is touched. */
int broices_offline_probe(const char* path, const char* class_uid, double sample_rate,
                          double seconds, int* out_has_audio_input,
                          double* out_peak, double* out_rms);

#ifdef __cplusplus
}
#endif

#endif /* BROICES_VST_H */
