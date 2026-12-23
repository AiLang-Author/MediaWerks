#ifndef ARDOUR_UI_VST_HOST_H
#define ARDOUR_UI_VST_HOST_H

// In-process VST2 scan and load. Same entry points Kasen uses:
// load_add_on, then VSTPluginMain / main_plugin / main, against vst2_abi.h.

struct VstInfo {
	char	name[64];
	char	path[512];
	bool	instrument;
	int		paramCount;
	char	paramName[8][16];
};

struct VstInstance;

// Fills out[0..return). Skips non-ELF files and images with no VST2 entry.
int				vst_scan(const char* directory, VstInfo* out, int max);

VstInstance*	vst_open(const char* path);
void			vst_close(VstInstance* instance);
const char*		vst_name(VstInstance* instance);
int				vst_param_count(VstInstance* instance);
const char*		vst_param_name(VstInstance* instance, int index);
float			vst_param_get(VstInstance* instance, int index);
void			vst_param_set(VstInstance* instance, int index, float value);
// One 256-frame block at 48 kHz. Returns the peak absolute sample.
float			vst_process(VstInstance* instance);

// frames is at most 256. mono is copied to every audio input; NULL is
// silence. interleaved receives stereo when non-NULL. Returns the peak.
float			vst_render(VstInstance* instance, float* interleaved, int frames,
					const float* mono);

// In place. chans[0..nch) are planar track channels. frames is at most 256.
float			vst_process_planar(VstInstance* instance, float** chans, int nch,
					int frames);

// Editor calls. A plug-in without effFlagsHasEditor stays on the host panel.
int				vst_has_editor(VstInstance* instance);
// display is the X Display. window is the toplevel from the shim.
// effEditOpen's return is ignored when the editor flag is set.
int				vst_editor_open(VstInstance* instance, void* display,
					unsigned long window);
void			vst_editor_close(VstInstance* instance);
void			vst_editor_idle(VstInstance* instance);

#endif
