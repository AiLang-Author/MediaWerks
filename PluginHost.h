#ifndef ARDOUR_UI_PLUGIN_HOST_H
#define ARDOUR_UI_PLUGIN_HOST_H

// Plugin catalog and editors. VST2 uses Kasen's clean-room ABI. LV2 uses
// lilv with the same feature set Kasen instantiates (URID map, options,
// bounded block, worker). LADSPA uses ladspa_descriptor. Editors are X11
// windows from the installed kanso_x11 shim, not a BSlider panel.
// VST3 runs through libardour's VST3PI, outside the session.
// CLAP is scanned and not hosted.

enum {
	kFormatLadspa = 1,
	kFormatLv2 = 2,
	kFormatClap = 3,
	kFormatVst3 = 4,
	kFormatVst2 = 5
};

struct PlugInfo {
	int		format;
	char	name[64];
	char	path[512];
	char	uid[40];
	char	category[16];
	bool	instrument;
	int		paramCount;
	char	paramName[8][24];
};

struct Effect;
class Song;

// Fills out[0..return). vstDirectory is the VST2 folder. LV2 and LADSPA
// use their own fixed directories. Does not open the session or ALSA.
int		plugin_scan(const char* vstDirectory, PlugInfo* out, int max);

// Own X11 window. Opening it does not play a test tone. track may be NULL.
void	plugin_editor_open(const Effect* effect, const char* track);

// Close the open editor for this track and plugin, and drop its
// remembered settings. Does not write the session.
void	plugin_dismiss(const char* track, const char* name);

// Drain X events and redraw open editors. Safe when none are open.
void	plugin_editors_pump();

// Effects on a track run inside that route. This does not start a tone.
void	plugin_sync_transport(bool playing, const Song& song);

// Match the route's pre-fader inserts to this track. Instruments are
// skipped so a synth does not drone. Copies each plug's live parameter
// positions into the strip knobs. Does not write the session.
void	plugin_apply_chain(int trackIndex, Song& song);
// The strip sliders are the first parameters, normalized 0..1.
// False means that plug is not running on the route.
bool	plugin_set_insert_param(const char* track, const char* name,
			int index, float norm);
int		plugin_insert_params(const char* track, const char* name,
			float* out, int max);
// Push each insert's power, and the Inserts header, to the processor.
// Does not rebuild the chain and does not write the session.
void	plugin_apply_bypass(int trackIndex, const Song& song);

// Called from the route while the session graph is running.
void*	plugin_prepare_insert_name(const char* track, const char* name);
void	plugin_release_insert(const char* track, const char* name);
float	plugin_process_voice(void* voice, float** chans, int nch, int frames);

// Close every editor and the preview stream. The session is not saved.
void	plugin_editors_shutdown();

#endif
