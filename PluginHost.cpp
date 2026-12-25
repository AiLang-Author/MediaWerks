#include "PluginHost.h"

#include "Engine.h"
#include "Song.h"
#include "VstHost.h"
#include "Vst3Bridge.h"

#include <Application.h>
#include <Bitmap.h>
#include <Directory.h>
#include <Entry.h>
#include <MessageFilter.h>
#include <Path.h>
#include <View.h>
#include <Window.h>
#include <image.h>

#include <X11/Xlib.h>
#include <kanso/plugin/Formats.h>

#include <lilv/lilv.h>

#include "lv2/atom/atom.h"
#include "lv2/buf-size/buf-size.h"
#include "lv2/log/log.h"
#include "lv2/midi/midi.h"
#include "lv2/options/options.h"
#include "lv2/parameters/parameters.h"
#include "lv2/urid/urid.h"
#include "lv2/worker/worker.h"

#include "ardour/ladspa.h"

#include <atomic>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

static_assert(kFormatLadspa == KANSO_PLUGIN_LADSPA, "LADSPA id");
static_assert(kFormatLv2 == KANSO_PLUGIN_LV2, "LV2 id");
static_assert(kFormatClap == KANSO_PLUGIN_CLAP, "CLAP id");
static_assert(kFormatVst3 == KANSO_PLUGIN_VST3, "VST3 id");
static_assert(kFormatVst2 == KANSO_PLUGIN_VST2, "VST2 id");

static const int kRate = 48000;
static const int kBlock = 256;
static const int kEditW = 480;
static const int kEditH = 440;
static const int kMaxControl = 32;
static const int kMaxShow = 8;
static const int kMaxAtom = 4;
static const int kAtomBytes = 4096;
static const char* kLadspaDir = "/data/sandboxes/ardour/ladspa";
static const char* kLv2Spec = "/data/sandboxes/ardour/prefix/lib/lv2";
static const char* kLv2Plug = "/data/sandboxes/ardour/prefix/lib/ardour9/LV2";
static const char* kClapDir = "/data/sandboxes/ardour/clap";
static const char* kVst3Dir = "/data/sandboxes/ardour/vst3";

static const char*
format_name(int format)
{
	switch (format) {
		case kFormatLadspa: return "LADSPA";
		case kFormatLv2: return "LV2";
		case kFormatClap: return "CLAP";
		case kFormatVst3: return "VST3";
		case kFormatVst2: return "VST2";
		default: return "Plugin";
	}
}

static void
copy_cap(char* dest, int cap, const char* src)
{
	if (dest == NULL || cap < 1)
		return;
	if (src == NULL)
		src = "";
	snprintf(dest, (size_t)cap, "%s", src);
}

static bool
is_elf(const char* path)
{
	FILE* file = fopen(path, "rb");
	if (file == NULL)
		return false;
	unsigned char magic[4];
	size_t got = fread(magic, 1, 4, file);
	fclose(file);
	return got == 4 && magic[0] == 0x7f && magic[1] == 'E'
		&& magic[2] == 'L' && magic[3] == 'F';
}

static float
span_from_norm(float norm, float lo, float hi, bool logarithmic)
{
	if (norm < 0.f)
		norm = 0.f;
	if (norm > 1.f)
		norm = 1.f;
	if (logarithmic && lo > 0.f && hi > lo)
		return lo * powf(hi / lo, norm);
	return lo + (hi - lo) * norm;
}

static float
span_to_norm(float value, float lo, float hi, bool logarithmic)
{
	if (hi <= lo)
		return 0.f;
	float norm;
	if (logarithmic && lo > 0.f && value > 0.f && hi > lo)
		norm = logf(value / lo) / logf(hi / lo);
	else
		norm = (value - lo) / (hi - lo);
	if (norm < 0.f)
		norm = 0.f;
	if (norm > 1.f)
		norm = 1.f;
	return norm;
}

static float
ladspa_bound(const LADSPA_PortRangeHint* hint, bool upper)
{
	if (hint == NULL)
		return upper ? 1.f : 0.f;
	int desc = hint->HintDescriptor;
	bool has = upper ? LADSPA_IS_HINT_BOUNDED_ABOVE(desc)
		: LADSPA_IS_HINT_BOUNDED_BELOW(desc);
	float value = upper ? 1.f : 0.f;
	if (has)
		value = upper ? hint->UpperBound : hint->LowerBound;
	if ((desc & LADSPA_HINT_SAMPLE_RATE) != 0)
		value *= (float)kRate;
	return value;
}

static float
ladspa_default(const LADSPA_PortRangeHint* hint, float lo, float hi)
{
	if (hint == NULL)
		return lo;
	switch (hint->HintDescriptor & LADSPA_HINT_DEFAULT_MASK) {
		case LADSPA_HINT_DEFAULT_MINIMUM: return lo;
		case LADSPA_HINT_DEFAULT_LOW: return lo * 0.75f + hi * 0.25f;
		case LADSPA_HINT_DEFAULT_MIDDLE: return (lo + hi) * 0.5f;
		case LADSPA_HINT_DEFAULT_HIGH: return lo * 0.25f + hi * 0.75f;
		case LADSPA_HINT_DEFAULT_MAXIMUM: return hi;
		case LADSPA_HINT_DEFAULT_0: return 0.f;
		case LADSPA_HINT_DEFAULT_1: return 1.f;
		case LADSPA_HINT_DEFAULT_100: return 100.f;
		case LADSPA_HINT_DEFAULT_440: return 440.f;
		default: return lo;
	}
}

// --- URID map. Growth only happens off the audio callback's hot path
// when a plugin asks for a new URI. Same shape as Kasen's map. ---

static pthread_mutex_t gUridMu = PTHREAD_MUTEX_INITIALIZER;
static char* gUrid[256];
static uint32_t gUridCount = 0;

static LV2_URID
urid_map(LV2_URID_Map_Handle, const char* uri)
{
	if (uri == NULL || uri[0] == '\0')
		return 0;
	pthread_mutex_lock(&gUridMu);
	for (uint32_t i = 0; i < gUridCount; i++) {
		if (strcmp(gUrid[i], uri) == 0) {
			pthread_mutex_unlock(&gUridMu);
			return i + 1;
		}
	}
	LV2_URID id = 0;
	if (gUridCount < 256) {
		size_t n = strlen(uri) + 1;
		char* copy = (char*)malloc(n);
		if (copy != NULL) {
			memcpy(copy, uri, n);
			gUrid[gUridCount++] = copy;
			id = gUridCount;
		}
	}
	pthread_mutex_unlock(&gUridMu);
	return id;
}

static const char*
urid_unmap(LV2_URID_Unmap_Handle, LV2_URID urid)
{
	const char* uri = NULL;
	pthread_mutex_lock(&gUridMu);
	if (urid >= 1 && urid <= gUridCount)
		uri = gUrid[urid - 1];
	pthread_mutex_unlock(&gUridMu);
	return uri;
}

static LV2_URID_Map gMap = { NULL, urid_map };
static LV2_URID_Unmap gUnmap = { NULL, urid_unmap };
static LV2_Feature gFeatMap = { LV2_URID__map, &gMap };
static LV2_Feature gFeatUnmap = { LV2_URID__unmap, &gUnmap };
static LV2_Feature gFeatBounded = { LV2_BUF_SIZE__boundedBlockLength, NULL };
static LV2_Feature gFeatPow2 = { LV2_BUF_SIZE__powerOf2BlockLength, NULL };

static int
log_vprintf(LV2_Log_Handle, LV2_URID, const char* fmt, va_list ap)
{
	char line[256];
	vsnprintf(line, sizeof(line), fmt != NULL ? fmt : "", ap);
	fprintf(stderr, "lv2: %s", line);
	size_t n = strlen(line);
	if (n == 0 || line[n - 1] != '\n')
		fputc('\n', stderr);
	return 0;
}

static int
log_printf(LV2_Log_Handle handle, LV2_URID type, const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int rc = log_vprintf(handle, type, fmt, ap);
	va_end(ap);
	return rc;
}

static LV2_Log_Log gLog = { NULL, log_printf, log_vprintf };
static LV2_Feature gFeatLog = { LV2_LOG__log, &gLog };

struct Lv2Plug {
	LilvInstance* inst;
	LV2_Handle handle;
	const LV2_Worker_Interface* worker;
	LV2_Worker_Schedule schedule;
	LV2_Feature featWorker;
	LV2_Feature featOpts;
	LV2_Options_Option options[6];
	const LV2_Feature* features[10];
	int32_t optMin;
	int32_t optMax;
	int32_t optSeq;
	float optRate;
	uint32_t uridSeq;
	uint32_t uridMidi;
	int nControl;
	float value[kMaxControl];
	float lo[kMaxControl];
	float hi[kMaxControl];
	bool logarithmic[kMaxControl];
	bool integer[kMaxControl];
	int nIn;
	int nOut;
	float inBuf[2][kBlock];
	float outBuf[2][kBlock];
	float extra[4][kBlock];
	// One float per leftover port. Sharing one float makes ACE Compressor's
	// gain-reduction, input level, and output level the same address, and
	// activate() then leaves gain reduction at -160 dB (about +10^8 linear).
	float sink[48];
	int nSink;
	int nAtom;
	bool atomMidi[kMaxAtom];
	alignas(8) uint8_t atomBuf[kMaxAtom][kAtomBytes];
	bool noted;
	bool haveResponse;
	uint32_t responseSize;
	uint8_t response[1024];
	bool activated;
};

static void
seq_clear(uint8_t* mem, uint32_t seqType)
{
	memset(mem, 0, 32);
	LV2_Atom_Sequence* seq = (LV2_Atom_Sequence*)mem;
	seq->atom.size = sizeof(LV2_Atom_Sequence_Body);
	seq->atom.type = seqType;
}

static void
seq_note_on(uint8_t* mem, uint32_t seqType, uint32_t midiType)
{
	memset(mem, 0, 64);
	LV2_Atom_Sequence* seq = (LV2_Atom_Sequence*)mem;
	uint8_t* body = (uint8_t*)(&seq->body + 1);
	LV2_Atom_Event* event = (LV2_Atom_Event*)body;
	event->time.frames = 0;
	event->body.type = midiType;
	event->body.size = 3;
	uint8_t* data = (uint8_t*)(event + 1);
	data[0] = 0x90;
	data[1] = 60;
	data[2] = 96;
	seq->atom.type = seqType;
	seq->atom.size = (uint32_t)(sizeof(LV2_Atom_Sequence_Body)
		+ sizeof(LV2_Atom_Event) + 8);
}

static LV2_Worker_Status
worker_respond(LV2_Worker_Respond_Handle handle, uint32_t size, const void* data)
{
	Lv2Plug* plug = (Lv2Plug*)handle;
	if (plug == NULL || data == NULL || size > sizeof(plug->response))
		return LV2_WORKER_ERR_NO_SPACE;
	memcpy(plug->response, data, size);
	plug->responseSize = size;
	plug->haveResponse = true;
	return LV2_WORKER_SUCCESS;
}

static LV2_Worker_Status
worker_schedule(LV2_Worker_Schedule_Handle handle, uint32_t size, const void* data)
{
	Lv2Plug* plug = (Lv2Plug*)handle;
	if (plug == NULL || plug->worker == NULL || plug->worker->work == NULL
		|| plug->handle == NULL)
		return LV2_WORKER_ERR_UNKNOWN;
	return plug->worker->work(plug->handle, worker_respond, plug, size, data);
}

static LilvWorld* gWorld = NULL;
static LilvNode* gNAudio = NULL;
static LilvNode* gNControl = NULL;
static LilvNode* gNInput = NULL;
static LilvNode* gNOutput = NULL;
static LilvNode* gNAtom = NULL;
static LilvNode* gNMidi = NULL;
static LilvNode* gNLog = NULL;
static LilvNode* gNInteger = NULL;
static bool gWorldReady = false;

static void
load_bundles(LilvWorld* world, const char* dir)
{
	BDirectory directory(dir);
	if (directory.InitCheck() != B_OK)
		return;
	BEntry entry;
	while (directory.GetNextEntry(&entry, false) == B_OK) {
		if (!entry.IsDirectory())
			continue;
		BPath path;
		if (entry.GetPath(&path) != B_OK || path.Path() == NULL)
			continue;
		LilvNode* node = lilv_new_file_uri(world, NULL, path.Path());
		if (node == NULL)
			continue;
		lilv_world_load_bundle(world, node);
		lilv_node_free(node);
	}
}

static void
ensure_world()
{
	if (gWorldReady)
		return;
	gWorld = lilv_world_new();
	if (gWorld == NULL)
		return;
	load_bundles(gWorld, kLv2Spec);
	load_bundles(gWorld, kLv2Plug);
	gNAudio = lilv_new_uri(gWorld, LILV_URI_AUDIO_PORT);
	gNControl = lilv_new_uri(gWorld, LILV_URI_CONTROL_PORT);
	gNInput = lilv_new_uri(gWorld, LILV_URI_INPUT_PORT);
	gNOutput = lilv_new_uri(gWorld, LILV_URI_OUTPUT_PORT);
	gNAtom = lilv_new_uri(gWorld, LV2_ATOM__AtomPort);
	gNMidi = lilv_new_uri(gWorld, LV2_MIDI__MidiEvent);
	gNLog = lilv_new_uri(gWorld, "http://lv2plug.in/ns/ext/port-props#logarithmic");
	gNInteger = lilv_new_uri(gWorld, "http://lv2plug.in/ns/lv2core#integer");
	gWorldReady = true;
}

static const LilvPlugin*
find_plugin(const char* uri)
{
	if (gWorld == NULL || uri == NULL)
		return NULL;
	const LilvPlugins* all = lilv_world_get_all_plugins(gWorld);
	LILV_FOREACH(plugins, it, all) {
		const LilvPlugin* plugin = lilv_plugins_get(all, it);
		const LilvNode* node = lilv_plugin_get_uri(plugin);
		if (node != NULL && lilv_node_is_uri(node)
			&& strcmp(lilv_node_as_uri(node), uri) == 0)
			return plugin;
	}
	return NULL;
}

static bool
is_fluid(const char* uri, const char* name)
{
	if (uri != NULL && strstr(uri, "fluidsynth") != NULL)
		return true;
	if (name != NULL && strstr(name, "Fluid") != NULL)
		return true;
	return false;
}

static void
lv2_free(Lv2Plug* plug)
{
	if (plug == NULL)
		return;
	if (plug->inst != NULL) {
		if (plug->activated)
			lilv_instance_deactivate(plug->inst);
		lilv_instance_free(plug->inst);
	}
	delete plug;
}

static float*
take_sink(Lv2Plug* plug)
{
	int slot = plug->nSink;
	if (slot >= (int)(sizeof(plug->sink) / sizeof(plug->sink[0])))
		slot = (int)(sizeof(plug->sink) / sizeof(plug->sink[0])) - 1;
	else
		plug->nSink++;
	plug->sink[slot] = 0.f;
	return &plug->sink[slot];
}

static Lv2Plug*
lv2_open(const LilvPlugin* plugin)
{
	if (plugin == NULL || gWorld == NULL)
		return NULL;
	Lv2Plug* plug = new Lv2Plug();
	memset(plug, 0, sizeof(*plug));
	plug->optMin = 1;
	plug->optMax = kBlock;
	plug->optSeq = kAtomBytes;
	plug->optRate = (float)kRate;
	plug->uridSeq = urid_map(NULL, LV2_ATOM__Sequence);
	plug->uridMidi = urid_map(NULL, LV2_MIDI__MidiEvent);
	uint32_t uridInt = urid_map(NULL, LV2_ATOM__Int);
	uint32_t uridFloat = urid_map(NULL, LV2_ATOM__Float);
	LV2_Options_Option* option = plug->options;
	option[0].context = LV2_OPTIONS_INSTANCE;
	option[0].subject = 0;
	option[0].key = urid_map(NULL, LV2_BUF_SIZE__minBlockLength);
	option[0].size = sizeof(int32_t);
	option[0].type = uridInt;
	option[0].value = &plug->optMin;
	option[1] = option[0];
	option[1].key = urid_map(NULL, LV2_BUF_SIZE__maxBlockLength);
	option[1].value = &plug->optMax;
	option[2] = option[0];
	option[2].key = urid_map(NULL, LV2_BUF_SIZE__sequenceSize);
	option[2].value = &plug->optSeq;
	option[3].context = LV2_OPTIONS_INSTANCE;
	option[3].subject = 0;
	option[3].key = urid_map(NULL, LV2_PARAMETERS__sampleRate);
	option[3].size = sizeof(float);
	option[3].type = uridFloat;
	option[3].value = &plug->optRate;
	memset(&option[4], 0, sizeof(option[4]));
	plug->featOpts.URI = LV2_OPTIONS__options;
	plug->featOpts.data = plug->options;
	plug->schedule.handle = plug;
	plug->schedule.schedule_work = worker_schedule;
	plug->featWorker.URI = LV2_WORKER__schedule;
	plug->featWorker.data = &plug->schedule;
	int nfeat = 0;
	plug->features[nfeat++] = &gFeatMap;
	plug->features[nfeat++] = &gFeatUnmap;
	plug->features[nfeat++] = &plug->featOpts;
	plug->features[nfeat++] = &gFeatBounded;
	plug->features[nfeat++] = &gFeatPow2;
	plug->features[nfeat++] = &gFeatLog;
	plug->features[nfeat++] = &plug->featWorker;
	plug->features[nfeat] = NULL;

	plug->inst = lilv_plugin_instantiate(plugin, kRate,
		(const LV2_Feature* const*)plug->features);
	if (plug->inst == NULL) {
		delete plug;
		return NULL;
	}
	plug->handle = lilv_instance_get_handle(plug->inst);
	plug->worker = (const LV2_Worker_Interface*)lilv_instance_get_extension_data(
		plug->inst, LV2_WORKER__interface);

	uint32_t ports = lilv_plugin_get_num_ports(plugin);
	int extra = 0;
	for (uint32_t i = 0; i < ports; i++) {
		const LilvPort* port = lilv_plugin_get_port_by_index(plugin, i);
		bool input = lilv_port_is_a(plugin, port, gNInput);
		bool audio = lilv_port_is_a(plugin, port, gNAudio);
		bool control = lilv_port_is_a(plugin, port, gNControl);
		bool atom = lilv_port_is_a(plugin, port, gNAtom);
		if (audio && input && plug->nIn < 2) {
			lilv_instance_connect_port(plug->inst, i, plug->inBuf[plug->nIn]);
			plug->nIn++;
		} else if (audio && !input && plug->nOut < 2) {
			lilv_instance_connect_port(plug->inst, i, plug->outBuf[plug->nOut]);
			plug->nOut++;
		} else if (audio && extra < 4) {
			lilv_instance_connect_port(plug->inst, i, plug->extra[extra]);
			extra++;
		} else if (control && input && plug->nControl < kMaxControl) {
			int slot = plug->nControl++;
			LilvNode* dflt = NULL;
			LilvNode* minNode = NULL;
			LilvNode* maxNode = NULL;
			lilv_port_get_range(plugin, port, &dflt, &minNode, &maxNode);
			float lo = minNode != NULL ? lilv_node_as_float(minNode) : 0.f;
			float hi = maxNode != NULL ? lilv_node_as_float(maxNode) : 1.f;
			float def = dflt != NULL ? lilv_node_as_float(dflt) : lo;
			lilv_node_free(dflt);
			lilv_node_free(minNode);
			lilv_node_free(maxNode);
			if (hi < lo) {
				float swap = lo;
				lo = hi;
				hi = swap;
			}
			plug->lo[slot] = lo;
			plug->hi[slot] = hi;
			plug->logarithmic[slot] = gNLog != NULL
				&& lilv_port_has_property(plugin, port, gNLog);
			plug->integer[slot] = gNInteger != NULL
				&& lilv_port_has_property(plugin, port, gNInteger);
			plug->value[slot] = def;
			lilv_instance_connect_port(plug->inst, i, &plug->value[slot]);
		} else if (control) {
			lilv_instance_connect_port(plug->inst, i, take_sink(plug));
		} else if (atom && plug->nAtom < kMaxAtom) {
			int slot = plug->nAtom++;
			plug->atomMidi[slot] = input && gNMidi != NULL
				&& lilv_port_supports_event(plugin, port, gNMidi);
			seq_clear(plug->atomBuf[slot], plug->uridSeq);
			lilv_instance_connect_port(plug->inst, i, plug->atomBuf[slot]);
		} else {
			lilv_instance_connect_port(plug->inst, i, take_sink(plug));
		}
	}
	if (plug->nOut < 1) {
		lv2_free(plug);
		return NULL;
	}
	lilv_instance_activate(plug->inst);
	plug->activated = true;
	return plug;
}

static float
lv2_render(Lv2Plug* plug, float* interleaved, int frames, const float* mono)
{
	if (plug == NULL || plug->inst == NULL || frames < 1)
		return 0.f;
	if (frames > kBlock)
		frames = kBlock;
	if (plug->haveResponse && plug->worker != NULL
		&& plug->worker->work_response != NULL && plug->handle != NULL) {
		plug->worker->work_response(plug->handle, plug->responseSize,
			plug->response);
		plug->haveResponse = false;
	}
	for (int channel = 0; channel < 2; channel++) {
		for (int i = 0; i < frames; i++) {
			float sample = mono != NULL ? mono[i] : 0.f;
			if (channel < plug->nIn)
				plug->inBuf[channel][i] = sample;
			if (channel < plug->nOut)
				plug->outBuf[channel][i] = 0.f;
		}
	}
	for (int atom = 0; atom < plug->nAtom; atom++) {
		if (plug->atomMidi[atom] && !plug->noted)
			seq_note_on(plug->atomBuf[atom], plug->uridSeq, plug->uridMidi);
		else
			seq_clear(plug->atomBuf[atom], plug->uridSeq);
	}
	if (!plug->noted)
		plug->noted = true;
	lilv_instance_run(plug->inst, (uint32_t)frames);
	float peak = 0.f;
	for (int i = 0; i < frames; i++) {
		float left = plug->outBuf[0][i];
		float right = plug->nOut > 1 ? plug->outBuf[1][i] : left;
		if (interleaved != NULL) {
			interleaved[i * 2] = left;
			interleaved[i * 2 + 1] = right;
		}
		if (left < 0.f)
			left = -left;
		if (right < 0.f)
			right = -right;
		if (left > peak)
			peak = left;
		if (right > peak)
			peak = right;
	}
	return peak;
}

static float
lv2_process_planar(Lv2Plug* plug, float** chans, int nch, int frames)
{
	if (plug == NULL || plug->inst == NULL || chans == NULL || nch < 1 || frames < 1)
		return 0.f;
	if (frames > kBlock)
		frames = kBlock;
	if (plug->haveResponse && plug->worker != NULL
		&& plug->worker->work_response != NULL && plug->handle != NULL) {
		plug->worker->work_response(plug->handle, plug->responseSize,
			plug->response);
		plug->haveResponse = false;
	}
	for (int channel = 0; channel < 2; channel++) {
		float* src = NULL;
		if (channel < plug->nIn && nch > 0) {
			int from = channel < nch ? channel : nch - 1;
			src = chans[from];
		}
		for (int i = 0; i < frames; i++) {
			float sample = src != NULL ? src[i] : 0.f;
			if (channel < plug->nIn)
				plug->inBuf[channel][i] = sample;
			if (channel < plug->nOut)
				plug->outBuf[channel][i] = 0.f;
		}
	}
	for (int atom = 0; atom < plug->nAtom; atom++)
		seq_clear(plug->atomBuf[atom], plug->uridSeq);
	lilv_instance_run(plug->inst, (uint32_t)frames);
	float peak = 0.f;
	for (int i = 0; i < frames; i++) {
		float left = plug->nOut > 0 ? plug->outBuf[0][i] : 0.f;
		float right = plug->nOut > 1 ? plug->outBuf[1][i] : left;
		if (chans[0] != NULL)
			chans[0][i] = left;
		if (nch > 1 && chans[1] != NULL)
			chans[1][i] = right;
		if (left < 0.f)
			left = -left;
		if (right < 0.f)
			right = -right;
		if (left > peak)
			peak = left;
		if (right > peak)
			peak = right;
	}
	return peak;
}

struct LadspaPlug {
	image_id image;
	const LADSPA_Descriptor* desc;
	LADSPA_Handle handle;
	int nControl;
	float control[kMaxShow];
	float lo[kMaxShow];
	float hi[kMaxShow];
	bool logarithmic[kMaxShow];
	bool integer[kMaxShow];
	int nIn;
	int nOut;
	float inBuf[2][kBlock];
	float outBuf[2][kBlock];
	float extra[4][kBlock];
	bool activated;
};

static void
ladspa_free(LadspaPlug* plug)
{
	if (plug == NULL)
		return;
	if (plug->handle != NULL && plug->desc != NULL) {
		if (plug->activated && plug->desc->deactivate != NULL)
			plug->desc->deactivate(plug->handle);
		if (plug->desc->cleanup != NULL)
			plug->desc->cleanup(plug->handle);
	}
	if (plug->image >= 0)
		unload_add_on(plug->image);
	delete plug;
}

static const LADSPA_Descriptor*
ladspa_find(image_id image, const char* name, LADSPA_Descriptor_Function* outFn)
{
	void* symbol = NULL;
	if (get_image_symbol(image, "ladspa_descriptor", B_SYMBOL_TYPE_TEXT, &symbol)
			!= B_OK || symbol == NULL)
		return NULL;
	LADSPA_Descriptor_Function fn = (LADSPA_Descriptor_Function)symbol;
	if (outFn != NULL)
		*outFn = fn;
	for (unsigned long index = 0; index < 32; index++) {
		const LADSPA_Descriptor* desc = fn(index);
		if (desc == NULL)
			return NULL;
		if (name == NULL || name[0] == '\0'
			|| (desc->Name != NULL && strcmp(desc->Name, name) == 0))
			return desc;
	}
	return NULL;
}

static LadspaPlug*
ladspa_open(const char* path, const char* name)
{
	if (path == NULL || !is_elf(path))
		return NULL;
	image_id image = load_add_on(path);
	if (image < 0)
		return NULL;
	const LADSPA_Descriptor* desc = ladspa_find(image, name, NULL);
	if (desc == NULL || desc->instantiate == NULL || desc->connect_port == NULL
		|| desc->run == NULL) {
		unload_add_on(image);
		return NULL;
	}
	LADSPA_Handle handle = desc->instantiate(desc, kRate);
	if (handle == NULL) {
		unload_add_on(image);
		return NULL;
	}
	LadspaPlug* plug = new LadspaPlug();
	memset(plug, 0, sizeof(*plug));
	plug->image = image;
	plug->desc = desc;
	plug->handle = handle;
	int extra = 0;
	for (unsigned long port = 0; port < desc->PortCount; port++) {
		LADSPA_PortDescriptor flags = desc->PortDescriptors[port];
		bool input = LADSPA_IS_PORT_INPUT(flags);
		bool audio = LADSPA_IS_PORT_AUDIO(flags);
		bool control = LADSPA_IS_PORT_CONTROL(flags);
		if (control && input && plug->nControl < kMaxShow) {
			int slot = plug->nControl++;
			const LADSPA_PortRangeHint* hint = &desc->PortRangeHints[port];
			float lo = ladspa_bound(hint, false);
			float hi = ladspa_bound(hint, true);
			if (hi < lo) {
				float swap = lo;
				lo = hi;
				hi = swap;
			}
			plug->lo[slot] = lo;
			plug->hi[slot] = hi;
			plug->logarithmic[slot] = (hint->HintDescriptor & LADSPA_HINT_LOGARITHMIC) != 0;
			plug->integer[slot] = (hint->HintDescriptor & LADSPA_HINT_INTEGER) != 0;
			plug->control[slot] = ladspa_default(hint, lo, hi);
			desc->connect_port(handle, port, &plug->control[slot]);
		} else if (audio && input && plug->nIn < 2) {
			desc->connect_port(handle, port, plug->inBuf[plug->nIn]);
			plug->nIn++;
		} else if (audio && !input && plug->nOut < 2) {
			desc->connect_port(handle, port, plug->outBuf[plug->nOut]);
			plug->nOut++;
		} else if (extra < 4) {
			desc->connect_port(handle, port, plug->extra[extra]);
			extra++;
		}
	}
	if (plug->nOut < 1) {
		ladspa_free(plug);
		return NULL;
	}
	if (desc->activate != NULL)
		desc->activate(handle);
	plug->activated = true;
	return plug;
}

static float
ladspa_render(LadspaPlug* plug, float* interleaved, int frames, const float* mono)
{
	if (plug == NULL || plug->desc == NULL || plug->handle == NULL)
		return 0.f;
	if (frames < 1)
		return 0.f;
	if (frames > kBlock)
		frames = kBlock;
	for (int i = 0; i < frames; i++) {
		float sample = mono != NULL ? mono[i] : 0.f;
		if (plug->nIn > 0)
			plug->inBuf[0][i] = sample;
		if (plug->nIn > 1)
			plug->inBuf[1][i] = sample;
		plug->outBuf[0][i] = 0.f;
		if (plug->nOut > 1)
			plug->outBuf[1][i] = 0.f;
	}
	plug->desc->run(plug->handle, (unsigned long)frames);
	float peak = 0.f;
	for (int i = 0; i < frames; i++) {
		float left = plug->outBuf[0][i];
		float right = plug->nOut > 1 ? plug->outBuf[1][i] : left;
		if (interleaved != NULL) {
			interleaved[i * 2] = left;
			interleaved[i * 2 + 1] = right;
		}
		if (left < 0.f)
			left = -left;
		if (right < 0.f)
			right = -right;
		if (left > peak)
			peak = left;
		if (right > peak)
			peak = right;
	}
	return peak;
}

static float
ladspa_process_planar(LadspaPlug* plug, float** chans, int nch, int frames)
{
	if (plug == NULL || plug->desc == NULL || plug->handle == NULL)
		return 0.f;
	if (chans == NULL || nch < 1 || frames < 1)
		return 0.f;
	if (frames > kBlock)
		frames = kBlock;
	for (int i = 0; i < frames; i++) {
		float left = chans[0] != NULL ? chans[0][i] : 0.f;
		float right = nch > 1 && chans[1] != NULL ? chans[1][i] : left;
		if (plug->nIn > 0)
			plug->inBuf[0][i] = left;
		if (plug->nIn > 1)
			plug->inBuf[1][i] = right;
		plug->outBuf[0][i] = 0.f;
		if (plug->nOut > 1)
			plug->outBuf[1][i] = 0.f;
	}
	plug->desc->run(plug->handle, (unsigned long)frames);
	float peak = 0.f;
	for (int i = 0; i < frames; i++) {
		float left = plug->outBuf[0][i];
		float right = plug->nOut > 1 ? plug->outBuf[1][i] : left;
		if (chans[0] != NULL)
			chans[0][i] = left;
		if (nch > 1 && chans[1] != NULL)
			chans[1][i] = right;
		if (left < 0.f)
			left = -left;
		if (right < 0.f)
			right = -right;
		if (left > peak)
			peak = left;
		if (right > peak)
			peak = right;
	}
	return peak;
}

struct Voice {
	bool editor;
	bool transport;
	bool backend;
	bool failed;
	int format;
	bool instrument;
	char name[64];
	char track[64];
	char error[96];
	Window window;
	int paramCount;
	float norm[kMaxShow];
	float lo[kMaxShow];
	float hi[kMaxShow];
	bool logarithmic[kMaxShow];
	bool integer[kMaxShow];
	char label[kMaxShow][24];
	VstInstance* vst;
	Lv2Plug* lv2;
	LadspaPlug* ladspa;
	Vst3Plug* vst3;
	// View of the processor in the graph. Not the preview instance.
	Vst3Live* live;
	bool nativeUi;
	bool onRoute;
	bool heard;
	float peak;
	bool drag;
	int dragParam;
	BBitmap* bitmap;
	BView* view;
};

static pthread_mutex_t gMu = PTHREAD_MUTEX_INITIALIZER;
/* One slot per open editor. The ten DPF plug-ins can all be on screen. */
static const int kVoiceCap = 16;
static Voice* gVoice[kVoiceCap];
static Display* gDisplay = NULL;
static GC gGC = NULL;
static const char* kPreviewBin = "/data/sandboxes/ardour/prefix/bin/ardour-preview";
static std::atomic<bool> gAudioRun(false);
static bool gAudioLive = false;
static pthread_t gAudioThread;
static bool gAudioOk = false;
static pid_t gAudioPid = -1;
static char gAudioError[80];
static int gPlace = 0;
static int gExciter = 0;
static double gExciterPhase = 0.0;

static void
excite(float* mono, int frames)
{
	for (int i = 0; i < frames; i++) {
		float sample = 0.f;
		if (gExciter < 64) {
			double phase = gExciterPhase;
			sample = (float)(phase < 0.5 ? phase * 4.0 - 1.0
				: 3.0 - phase * 4.0) * 0.4f;
			gExciterPhase += 660.0 / (double)kRate;
			if (gExciterPhase >= 1.0)
				gExciterPhase -= 1.0;
		}
		gExciter++;
		if (gExciter >= 12000) {
			gExciter = 0;
			gExciterPhase = 0.0;
		}
		mono[i] = sample;
	}
}

static float
render_voice(Voice* voice, float* interleaved, int frames, const float* mono)
{
	if (voice == NULL || !voice->backend)
		return 0.f;
	const float* input = voice->instrument ? NULL : mono;
	if (voice->vst3 != NULL)
		return vst3_render(voice->vst3, interleaved, frames, input);
	if (voice->vst != NULL)
		return vst_render(voice->vst, interleaved, frames, input);
	if (voice->lv2 != NULL)
		return lv2_render(voice->lv2, interleaved, frames, input);
	if (voice->ladspa != NULL)
		return ladspa_render(voice->ladspa, interleaved, frames, input);
	return 0.f;
}

static void*
audio_main(void*)
{
	int fds[2];
	if (pipe(fds) != 0) {
		copy_cap(gAudioError, (int)sizeof(gAudioError), "pipe failed");
		fprintf(stderr, "plugin: audio pipe failed\n");
		gAudioOk = false;
		while (gAudioRun.load())
			usleep(20000);
		return NULL;
	}
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, fds[0], STDIN_FILENO);
	posix_spawn_file_actions_addclose(&actions, fds[0]);
	posix_spawn_file_actions_addclose(&actions, fds[1]);
	pid_t pid = -1;
	char* argv[] = { const_cast<char*>(kPreviewBin), NULL };
	int spawned = posix_spawn(&pid, kPreviewBin, &actions, NULL, argv, environ);
	posix_spawn_file_actions_destroy(&actions);
	close(fds[0]);
	if (spawned != 0 || pid <= 0) {
		snprintf(gAudioError, sizeof(gAudioError), "%s", strerror(spawned));
		fprintf(stderr, "plugin: audio preview failed: %s\n", gAudioError);
		close(fds[1]);
		gAudioOk = false;
		while (gAudioRun.load())
			usleep(20000);
		return NULL;
	}
	gAudioPid = pid;
	gAudioOk = true;
	copy_cap(gAudioError, (int)sizeof(gAudioError), "");
	/* Closing the editor stops the preview. A blocking write then dies
	 * with SIGPIPE and that signal kills the whole UI, not this thread. */
	sigset_t blockPipe;
	sigemptyset(&blockPipe);
	sigaddset(&blockPipe, SIGPIPE);
	pthread_sigmask(SIG_BLOCK, &blockPipe, NULL);
	int flags = fcntl(fds[1], F_GETFL, 0);
	if (flags >= 0)
		fcntl(fds[1], F_SETFL, flags | O_NONBLOCK);
	while (gAudioRun.load()) {
		float mix[kBlock * 2];
		memset(mix, 0, sizeof(mix));
		float mono[kBlock];
		excite(mono, kBlock);
		float peak = 0.f;
		bool any = false;
		pthread_mutex_lock(&gMu);
		for (int i = 0; i < kVoiceCap; i++) {
			Voice* voice = gVoice[i];
			if (voice == NULL || !voice->backend)
				continue;
			any = true;
			float tmp[kBlock * 2];
			float one = render_voice(voice, tmp, kBlock, mono);
			voice->peak = one;
			if (one > peak)
				peak = one;
			for (int sample = 0; sample < kBlock * 2; sample++)
				mix[sample] += tmp[sample];
		}
		pthread_mutex_unlock(&gMu);
		if (!any) {
			usleep(4000);
			continue;
		}
		for (int sample = 0; sample < kBlock * 2; sample++) {
			if (mix[sample] > 1.f)
				mix[sample] = 1.f;
			if (mix[sample] < -1.f)
				mix[sample] = -1.f;
		}
		unsigned char* dst = (unsigned char*)mix;
		int need = (int)sizeof(mix);
		while (need > 0 && gAudioRun.load()) {
			ssize_t wrote = write(fds[1], dst, (size_t)need);
			if (wrote < 0) {
				if (errno == EINTR)
					continue;
				if (errno == EAGAIN || errno == EWOULDBLOCK) {
					usleep(2000);
					continue;
				}
				gAudioOk = false;
				copy_cap(gAudioError, (int)sizeof(gAudioError),
					"HDMI preview stopped");
				gAudioRun.store(false);
				break;
			}
			dst += wrote;
			need -= (int)wrote;
		}
	}
	close(fds[1]);
	if (pid > 0) {
		kill(pid, SIGTERM);
		int status = 0;
		for (int i = 0; i < 20; i++) {
			if (waitpid(pid, &status, WNOHANG) == pid)
				break;
			usleep(10000);
		}
		if (waitpid(pid, &status, WNOHANG) == 0) {
			kill(pid, SIGKILL);
			waitpid(pid, &status, 0);
		}
	}
	gAudioPid = -1;
	return NULL;
}

static bool
any_backend_locked()
{
	for (int i = 0; i < kVoiceCap; i++) {
		if (gVoice[i] != NULL && gVoice[i]->backend)
			return true;
	}
	return false;
}

static void
ensure_audio()
{
	// The preview helper is a test tone. Editors and drops do not start it.
	return;
	if (gAudioLive)
		return;
	gAudioRun.store(true);
	if (pthread_create(&gAudioThread, NULL, audio_main, NULL) != 0) {
		gAudioRun.store(false);
		copy_cap(gAudioError, (int)sizeof(gAudioError), "thread failed");
		fprintf(stderr, "plugin: audio thread failed\n");
		return;
	}
	gAudioLive = true;
}

static void
stop_audio()
{
	if (!gAudioLive)
		return;
	/* The writer closes the pipe itself. Killing the preview first
	 * delivers SIGPIPE to this process and quits the session. */
	gAudioRun.store(false);
	pthread_join(gAudioThread, NULL);
	gAudioLive = false;
	gAudioOk = false;
	gAudioPid = -1;
	fprintf(stderr, "plugin: audio stopped\n");
}

static void
slider_box(int index, int* x, int* y, int* w, int* h)
{
	*x = 16;
	*y = 88 + index * 40;
	*w = 448;
	*h = 16;
}

static int
hit_slider(int px, int py, int count)
{
	for (int i = 0; i < count; i++) {
		int x, y, w, h;
		slider_box(i, &x, &y, &w, &h);
		if (px >= x && px < x + w && py >= y - 18 && py < y + h + 8)
			return i;
	}
	return -1;
}

static float
norm_from_x(int index, int px)
{
	int x, y, w, h;
	slider_box(index, &x, &y, &w, &h);
	if (w < 1)
		return 0.f;
	return span_to_norm((float)(px - x), 0.f, (float)w, false);
}

struct SavedPlug {
	bool used;
	char track[64];
	char name[64];
	int count;
	float norm[kMaxShow];
};

static SavedPlug gSaved[32];

static SavedPlug*
saved_plug(const char* track, const char* name, bool create)
{
	if (name == NULL || name[0] == '\0')
		return NULL;
	if (track == NULL)
		track = "";
	SavedPlug* freeSlot = NULL;
	for (int i = 0; i < 32; i++) {
		if (!gSaved[i].used) {
			if (freeSlot == NULL)
				freeSlot = &gSaved[i];
			continue;
		}
		if (strcmp(gSaved[i].name, name) == 0
			&& strcmp(gSaved[i].track, track) == 0)
			return &gSaved[i];
	}
	if (!create)
		return NULL;
	if (freeSlot == NULL)
		freeSlot = &gSaved[0];
	memset(freeSlot, 0, sizeof(*freeSlot));
	freeSlot->used = true;
	copy_cap(freeSlot->track, 64, track);
	copy_cap(freeSlot->name, 64, name);
	return freeSlot;
}

static void
forget_plug(const char* track, const char* name)
{
	if (name == NULL || name[0] == '\0')
		return;
	if (track == NULL)
		track = "";
	for (int i = 0; i < 32; i++) {
		if (!gSaved[i].used)
			continue;
		if (strcmp(gSaved[i].name, name) == 0
			&& strcmp(gSaved[i].track, track) == 0)
			gSaved[i].used = false;
	}
}

static void
remember_voice(Voice* voice)
{
	if (voice == NULL || voice->paramCount <= 0)
		return;
	SavedPlug* saved = saved_plug(voice->track, voice->name, true);
	if (saved == NULL)
		return;
	saved->count = voice->paramCount;
	if (saved->count > kMaxShow)
		saved->count = kMaxShow;
	for (int i = 0; i < saved->count; i++)
		saved->norm[i] = voice->norm[i];
}

static void
remember_index(Voice* voice, int index)
{
	if (voice == NULL || index < 0 || index >= voice->paramCount)
		return;
	SavedPlug* saved = saved_plug(voice->track, voice->name, true);
	if (saved == NULL)
		return;
	if (saved->count <= 0) {
		saved->count = voice->paramCount;
		if (saved->count > kMaxShow)
			saved->count = kMaxShow;
		for (int i = 0; i < saved->count; i++)
			saved->norm[i] = voice->norm[i];
	}
	if (index < kMaxShow)
		saved->norm[index] = voice->norm[index];
	if (saved->count <= index)
		saved->count = index + 1;
}

static void
apply_norm(Voice* voice, int index, float norm)
{
	if (voice == NULL || index < 0 || index >= voice->paramCount)
		return;
	if (norm < 0.f)
		norm = 0.f;
	if (norm > 1.f)
		norm = 1.f;
	pthread_mutex_lock(&gMu);
	voice->norm[index] = norm;
	if (voice->vst != NULL)
		vst_param_set(voice->vst, index, norm);
	if (voice->vst3 != NULL)
		vst3_param_set(voice->vst3, index, norm);
	float real = span_from_norm(norm, voice->lo[index], voice->hi[index],
		voice->logarithmic[index]);
	if (voice->integer[index])
		real = roundf(real);
	if (voice->lv2 != NULL && index < voice->lv2->nControl)
		voice->lv2->value[index] = real;
	if (voice->ladspa != NULL && index < voice->ladspa->nControl)
		voice->ladspa->control[index] = real;
	pthread_mutex_unlock(&gMu);
	remember_index(voice, index);
}

static void
restore_voice(Voice* voice)
{
	if (voice == NULL)
		return;
	SavedPlug* saved = saved_plug(voice->track, voice->name, false);
	if (saved == NULL || saved->count <= 0)
		return;
	int count = saved->count;
	if (count > voice->paramCount)
		count = voice->paramCount;
	for (int i = 0; i < count; i++)
		apply_norm(voice, i, saved->norm[i]);
	fprintf(stderr, "plugin: restored %s on %s", voice->name,
		voice->track[0] != '\0' ? voice->track : "(none)");
	for (int i = 0; i < count; i++)
		fprintf(stderr, " %.2f", voice->norm[i]);
	fprintf(stderr, "\n");
}

static rgb_color
header_color(int format)
{
	rgb_color color;
	color.alpha = 255;
	switch (format) {
		case kFormatLv2:
			color.red = 30; color.green = 58; color.blue = 50; break;
		case kFormatClap:
			color.red = 36; color.green = 56; color.blue = 72; break;
		case kFormatVst3:
			color.red = 64; color.green = 48; color.blue = 24; break;
		case kFormatVst2:
			color.red = 48; color.green = 24; color.blue = 56; break;
		default:
			color.red = 48; color.green = 40; color.blue = 24; break;
	}
	return color;
}

static void
draw_voice(Voice* voice)
{
	if (voice == NULL || voice->window == None || gDisplay == NULL)
		return;
	if (voice->bitmap == NULL) {
		BRect frame(0, 0, kEditW - 1, kEditH - 1);
		BBitmap* bitmap = new BBitmap(frame, B_RGBA32, true);
		if (bitmap == NULL || bitmap->InitCheck() != B_OK) {
			delete bitmap;
			return;
		}
		BView* view = new BView(frame, "panel", B_FOLLOW_ALL, B_WILL_DRAW);
		bitmap->AddChild(view);
		voice->bitmap = bitmap;
		voice->view = view;
	}
	BBitmap* bitmap = voice->bitmap;
	BView* view = voice->view;
	if (bitmap == NULL || view == NULL || !bitmap->Lock())
		return;

	rgb_color bg = { 18, 20, 26, 255 };
	rgb_color header = header_color(voice->format);
	rgb_color text = { 232, 234, 238, 255 };
	rgb_color dim = { 168, 176, 184, 255 };
	rgb_color track = { 42, 46, 56, 255 };
	view->SetHighColor(bg);
	view->FillRect(view->Bounds());
	view->SetHighColor(header);
	view->FillRect(BRect(0, 0, kEditW - 1, 46));
	view->SetHighColor(text);
	view->SetFontSize(16);
	view->DrawString(voice->name, BPoint(16, 30));
	view->SetFontSize(12);
	view->SetHighColor(dim);
	char subtitle[160];
	if (voice->track[0] != '\0')
		snprintf(subtitle, sizeof(subtitle), "%s   on   %s",
			format_name(voice->format), voice->track);
	else
		snprintf(subtitle, sizeof(subtitle), "%s", format_name(voice->format));
	view->DrawString(subtitle, BPoint(16, 70));

	float norm[kMaxShow];
	float peak;
	char label[kMaxShow][24];
	int count;
	float lo[kMaxShow];
	float hi[kMaxShow];
	bool logarithmic[kMaxShow];
	bool integer[kMaxShow];
	char error[96];
	bool failed;
	bool backend;
	pthread_mutex_lock(&gMu);
	count = voice->paramCount;
	peak = voice->peak;
	failed = voice->failed;
	backend = voice->backend;
	copy_cap(error, (int)sizeof(error), voice->error);
	for (int i = 0; i < count; i++) {
		norm[i] = voice->norm[i];
		lo[i] = voice->lo[i];
		hi[i] = voice->hi[i];
		logarithmic[i] = voice->logarithmic[i];
		integer[i] = voice->integer[i];
		copy_cap(label[i], 24, voice->label[i]);
	}
	pthread_mutex_unlock(&gMu);

	for (int i = 0; i < count; i++) {
		int x, y, w, h;
		slider_box(i, &x, &y, &w, &h);
		view->SetHighColor(text);
		view->SetFontSize(12);
		view->DrawString(label[i], BPoint(x, y - 6));
		float real = span_from_norm(norm[i], lo[i], hi[i], logarithmic[i]);
		char shown[32];
		if (integer[i])
			snprintf(shown, sizeof(shown), "%.0f", real);
		else
			snprintf(shown, sizeof(shown), "%.2f", real);
		view->SetHighColor(dim);
		view->DrawString(shown, BPoint(x + w - 64, y - 6));
		view->SetHighColor(track);
		view->FillRect(BRect(x, y, x + w, y + h));
		int fill = (int)(norm[i] * (float)w);
		if (fill < 2)
			fill = 2;
		view->SetHighColor(header);
		view->FillRect(BRect(x, y, x + fill, y + h));
		view->SetHighColor(text);
		view->FillRect(BRect(x + fill - 3, y - 2, x + fill + 3, y + h + 2));
	}

	view->SetFontSize(12);
	view->SetHighColor(text);
	char status[160];
	if (failed)
		snprintf(status, sizeof(status), "%s", error[0] != '\0' ? error
			: "Could not start this plug-in");
	else if (!backend)
		snprintf(status, sizeof(status), "No audio backend");
	else if (!gAudioOk && gAudioError[0] != '\0')
		snprintf(status, sizeof(status), "HDMI preview unavailable: %s", gAudioError);
	else if (!gAudioOk)
		snprintf(status, sizeof(status), "Opening HDMI preview…");
	else
		snprintf(status, sizeof(status), "HDMI preview   peak %.3f", peak);
	view->DrawString(status, BPoint(16, kEditH - 22));
	view->Sync();

	int stride = bitmap->BytesPerRow();
	int height = (int)bitmap->Bounds().IntegerHeight() + 1;
	int width = (int)bitmap->Bounds().IntegerWidth() + 1;
	size_t bytes = (size_t)stride * (size_t)height;
	char* pixels = (char*)malloc(bytes);
	if (pixels != NULL && bitmap->Bits() != NULL)
		memcpy(pixels, bitmap->Bits(), bytes);
	bitmap->Unlock();
	if (pixels == NULL)
		return;
	XImage* image = XCreateImage(gDisplay, DefaultVisual(gDisplay, DefaultScreen(gDisplay)),
		24, ZPixmap, 0, pixels, (unsigned)width, (unsigned)height, 32, stride);
	if (image == NULL) {
		free(pixels);
		return;
	}
	if (gGC == 0)
		gGC = XCreateGC(gDisplay, voice->window, 0, NULL);
	if (gGC != 0)
		XPutImage(gDisplay, voice->window, gGC, image, 0, 0, 0, 0,
			(unsigned)width, (unsigned)height);
	XFlush(gDisplay);
	XDestroyImage(image);
}

static void
destroy_backend(Voice* voice)
{
	if (voice == NULL)
		return;
	if (voice->live != NULL) {
		vst3_live_detach(voice->live);
		voice->live = NULL;
	}
	if (voice->vst != NULL) {
		vst_editor_close(voice->vst);
		vst_close(voice->vst);
		voice->vst = NULL;
	}
	if (voice->vst3 != NULL) {
		vst3_detach(voice->vst3);
		vst3_close(voice->vst3);
		voice->vst3 = NULL;
	}
	if (voice->lv2 != NULL) {
		lv2_free(voice->lv2);
		voice->lv2 = NULL;
	}
	if (voice->ladspa != NULL) {
		ladspa_free(voice->ladspa);
		voice->ladspa = NULL;
	}
	voice->backend = false;
	if (voice->bitmap != NULL) {
		delete voice->bitmap;
		voice->bitmap = NULL;
		voice->view = NULL;
	}
}

static void
destroy_window(Voice* voice)
{
	if (voice == NULL)
		return;
	// removed() while the parent window still exists.
	if (voice->live != NULL) {
		vst3_live_detach(voice->live);
		voice->live = NULL;
	}
	if (voice->window == None || gDisplay == NULL)
		return;
	if (voice->format == kFormatLadspa)
		XDestroyWindow(gDisplay, voice->window);
	else
		kanso_plugin_editor_close(gDisplay, voice->window);
	voice->window = None;
}

static int
add_voice(Voice* voice)
{
	pthread_mutex_lock(&gMu);
	int slot = -1;
	for (int i = 0; i < kVoiceCap; i++) {
		if (gVoice[i] == NULL) {
			gVoice[i] = voice;
			slot = i;
			break;
		}
	}
	pthread_mutex_unlock(&gMu);
	return slot;
}

static Voice*
take_voice(Voice* voice)
{
	pthread_mutex_lock(&gMu);
	for (int i = 0; i < kVoiceCap; i++) {
		if (gVoice[i] == voice)
			gVoice[i] = NULL;
	}
	pthread_mutex_unlock(&gMu);
	return voice;
}

static void
pull_params(Voice* voice)
{
	if (voice == NULL || !voice->nativeUi)
		return;
	pthread_mutex_lock(&gMu);
	int count = voice->paramCount;
	if (count > kMaxShow)
		count = kMaxShow;
	for (int i = 0; i < count; i++) {
		if (voice->vst3 != NULL)
			voice->norm[i] = vst3_param_get(voice->vst3, i);
		else if (voice->vst != NULL && vst_has_editor(voice->vst))
			voice->norm[i] = vst_param_get(voice->vst, i);
	}
	pthread_mutex_unlock(&gMu);
}

static void
release_voice(Voice* voice)
{
	if (voice == NULL)
		return;
	if (voice->onRoute) {
		pull_params(voice);
		remember_voice(voice);
		if (voice->vst != NULL)
			vst_editor_close(voice->vst);
		if (voice->vst3 != NULL)
			vst3_detach(voice->vst3);
		voice->nativeUi = false;
		destroy_window(voice);
		voice->editor = false;
		fprintf(stderr, "plugin: editor closed %s (still on %s)\n",
			voice->name, voice->track[0] != '\0' ? voice->track : "track");
		return;
	}
	take_voice(voice);
	pull_params(voice);
	remember_voice(voice);
	destroy_window(voice);
	destroy_backend(voice);
	delete voice;
	bool any = false;
	pthread_mutex_lock(&gMu);
	any = any_backend_locked();
	pthread_mutex_unlock(&gMu);
	if (!any)
		stop_audio();
}

static void
fill_params_from_vst3(Voice* voice, Vst3Plug* plug)
{
	voice->paramCount = vst3_param_count(plug);
	for (int i = 0; i < voice->paramCount; i++) {
		voice->lo[i] = 0.f;
		voice->hi[i] = 1.f;
		voice->logarithmic[i] = false;
		voice->integer[i] = false;
		voice->norm[i] = vst3_param_get(plug, i);
		vst3_param_name(plug, i, voice->label[i], 24);
	}
}

static void
fill_params_from_vst(Voice* voice, VstInstance* vst)
{
	voice->paramCount = vst_param_count(vst);
	for (int i = 0; i < voice->paramCount; i++) {
		copy_cap(voice->label[i], 24, vst_param_name(vst, i));
		voice->lo[i] = 0.f;
		voice->hi[i] = 1.f;
		voice->norm[i] = vst_param_get(vst, i);
	}
}

static void
fill_params_from_lv2(Voice* voice, Lv2Plug* plug, const LilvPlugin* plugin)
{
	int shown = plug->nControl < kMaxShow ? plug->nControl : kMaxShow;
	voice->paramCount = shown;
	for (int i = 0; i < shown; i++) {
		voice->lo[i] = plug->lo[i];
		voice->hi[i] = plug->hi[i];
		voice->logarithmic[i] = plug->logarithmic[i];
		voice->integer[i] = plug->integer[i];
		voice->norm[i] = span_to_norm(plug->value[i], plug->lo[i], plug->hi[i],
			plug->logarithmic[i]);
		copy_cap(voice->label[i], 24, "Control");
		if (plugin != NULL) {
			uint32_t seen = 0;
			uint32_t ports = lilv_plugin_get_num_ports(plugin);
			for (uint32_t portIndex = 0; portIndex < ports; portIndex++) {
				const LilvPort* port = lilv_plugin_get_port_by_index(plugin, portIndex);
				if (!lilv_port_is_a(plugin, port, gNControl)
					|| !lilv_port_is_a(plugin, port, gNInput))
					continue;
				if ((int)seen == i) {
					LilvNode* node = lilv_port_get_name(plugin, port);
					if (node != NULL) {
						copy_cap(voice->label[i], 24, lilv_node_as_string(node));
						lilv_node_free(node);
					}
					break;
				}
				seen++;
			}
		}
	}
}

static void
fill_params_from_ladspa(Voice* voice, LadspaPlug* plug)
{
	voice->paramCount = plug->nControl;
	for (int i = 0; i < plug->nControl; i++) {
		voice->lo[i] = plug->lo[i];
		voice->hi[i] = plug->hi[i];
		voice->logarithmic[i] = plug->logarithmic[i];
		voice->integer[i] = plug->integer[i];
		voice->norm[i] = span_to_norm(plug->control[i], plug->lo[i], plug->hi[i],
			plug->logarithmic[i]);
		const char* name = "Control";
		if (plug->desc != NULL) {
			int seen = 0;
			for (unsigned long port = 0; port < plug->desc->PortCount; port++) {
				LADSPA_PortDescriptor flags = plug->desc->PortDescriptors[port];
				if (!LADSPA_IS_PORT_CONTROL(flags) || !LADSPA_IS_PORT_INPUT(flags))
					continue;
				if (seen == i) {
					name = plug->desc->PortNames[port];
					break;
				}
				seen++;
			}
		}
		copy_cap(voice->label[i], 24, name);
	}
}

static bool
attach_backend(Voice* voice, const Effect* effect)
{
	if (effect == NULL)
		return false;
	if (effect->format == kFormatVst2) {
		voice->vst = vst_open(effect->path.String());
		if (voice->vst == NULL)
			return false;
		fill_params_from_vst(voice, voice->vst);
		voice->backend = true;
		return true;
	}
	if (effect->format == kFormatLv2) {
		if (is_fluid(effect->path.String(), effect->name.String())) {
			copy_cap(voice->error, (int)sizeof(voice->error),
				"ACE Fluid Synth needs a SoundFont and is not started");
			return false;
		}
		const LilvPlugin* plugin = find_plugin(effect->path.String());
		voice->lv2 = lv2_open(plugin);
		if (voice->lv2 == NULL) {
			copy_cap(voice->error, (int)sizeof(voice->error),
				"LV2 instantiate failed");
			return false;
		}
		fill_params_from_lv2(voice, voice->lv2, plugin);
		voice->backend = true;
		return true;
	}
	if (effect->format == kFormatLadspa) {
		voice->ladspa = ladspa_open(effect->path.String(), effect->name.String());
		if (voice->ladspa == NULL)
			return false;
		fill_params_from_ladspa(voice, voice->ladspa);
		voice->backend = true;
		return true;
	}
	if (effect->format == kFormatVst3) {
		const char* uid = effect->uid.String();
		if (uid == NULL || strlen(uid) != 32) {
			copy_cap(voice->error, (int)sizeof(voice->error), "VST3 class id missing");
			return false;
		}
		char err[96];
		voice->vst3 = vst3_open(effect->path.String(), uid, err, (int)sizeof(err));
		if (voice->vst3 == NULL) {
			copy_cap(voice->error, (int)sizeof(voice->error),
				err[0] != '\0' ? err : "VST3 instantiate failed");
			return false;
		}
		fill_params_from_vst3(voice, voice->vst3);
		voice->backend = true;
		return true;
	}
	snprintf(voice->error, sizeof(voice->error),
		"%s is listed, this host does not run it yet", format_name(effect->format));
	return false;
}

static Voice*
voice_for(const char* track, const char* name)
{
	if (name == NULL || name[0] == '\0')
		return NULL;
	if (track == NULL)
		track = "";
	Voice* found = NULL;
	pthread_mutex_lock(&gMu);
	for (int i = 0; i < kVoiceCap; i++) {
		Voice* voice = gVoice[i];
		if (voice == NULL || strcmp(voice->name, name) != 0)
			continue;
		if (track[0] != '\0' && voice->track[0] != '\0'
			&& strcmp(voice->track, track) != 0)
			continue;
		found = voice;
		break;
	}
	pthread_mutex_unlock(&gMu);
	return found;
}

class EditorPointerFilter : public BMessageFilter {
public:
	explicit EditorPointerFilter(BView* view)
		: BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE),
		fView(view)
	{
	}

	filter_result Filter(BMessage* message, BHandler** target)
	{
		(void)target;
		if (message->what != B_MOUSE_DOWN)
			return B_DISPATCH_MESSAGE;
		/* ChromeView::MouseDown does not grab the pointer. A drag then
		 * never delivers MouseMoved, so a knob sees a click and no turn. */
		if (fView != NULL)
			fView->SetMouseEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
		return B_DISPATCH_MESSAGE;
	}

private:
	BView* fView;
};

static void
editor_title(const Effect* effect, char* title, int cap)
{
	snprintf(title, cap, "%s: %s", format_name(effect->format),
		effect->name.String());
}

static BWindow*
find_titled_window(const char* title)
{
	if (be_app == NULL || title == NULL)
		return NULL;
	/* CountWindows aborts unless the application looper is locked.
	 * This runs on the session window thread, which already holds that
	 * window, so the app lock must time out rather than wait forever. */
	if (be_app->LockWithTimeout(200000) != B_OK)
		return NULL;
	BWindow* found = NULL;
	int32 count = be_app->CountWindows();
	for (int32 i = 0; i < count && found == NULL; i++) {
		BWindow* window = be_app->WindowAt(i);
		if (window == NULL || window->LockWithTimeout(200000) != B_OK)
			continue;
		if (strcmp(window->Title(), title) == 0)
			found = window;
		window->Unlock();
	}
	be_app->Unlock();
	return found;
}

static void
raise_plugin_window(const char* title)
{
	BWindow* window = find_titled_window(title);
	if (window != NULL && window->LockWithTimeout(200000) == B_OK) {
		window->Activate(true);
		window->Unlock();
	}
}

static void
arm_plugin_pointer(const char* title)
{
	BWindow* window = find_titled_window(title);
	if (window == NULL || window->LockWithTimeout(200000) != B_OK)
		return;
	window->AddCommonFilter(new EditorPointerFilter(window->ChildAt(0)));
	window->Unlock();
}

static void
open_voice(const Effect* effect, const char* track, bool editor)
{
	if (effect == NULL)
		return;
	Voice* existing = voice_for(track, effect->name.String());
	if (existing != NULL && !editor)
		return;
	if (existing != NULL && existing->window != None) {
		char title[96];
		editor_title(effect, title, (int)sizeof(title));
		raise_plugin_window(title);
		fprintf(stderr, "plugin: raise %s\n", effect->name.String());
		return;
	}
	if (existing != NULL && !existing->backend)
		return;

	Voice* voice = existing;
	bool fresh = existing == NULL;
	if (fresh) {
		voice = new Voice();
		memset(voice, 0, sizeof(*voice));
	}
	voice->editor = editor;
	voice->transport = false;
	if (fresh) {
		voice->format = effect->format;
		voice->instrument = effect->instrument;
		voice->window = None;
		copy_cap(voice->name, 64, effect->name.String());
		copy_cap(voice->track, 64, track != NULL ? track : "");
		for (int i = 0; i < kMaxShow; i++) {
			voice->lo[i] = 0.f;
			voice->hi[i] = 1.f;
		}
	}
	if (fresh && !attach_backend(voice, effect)) {
		voice->failed = true;
		if (voice->error[0] == '\0')
			copy_cap(voice->error, (int)sizeof(voice->error),
				"Could not load this plug-in");
		fprintf(stderr, "plugin: open failed %s %s (%s)\n",
			format_name(effect->format), voice->name, voice->error);
		if (!editor) {
			delete voice;
			return;
		}
	} else if (fresh) {
		fprintf(stderr, "plugin: open %s %s %s\n",
			format_name(effect->format),
			voice->instrument ? "instrument" : "effect", voice->name);
		restore_voice(voice);
	}

	if (editor) {
		if (gDisplay == NULL)
			gDisplay = XOpenDisplay(NULL);
		if (gDisplay == NULL) {
			fprintf(stderr, "plugin: XOpenDisplay failed\n");
			if (fresh) {
				destroy_backend(voice);
				delete voice;
			}
			return;
		}
		int x = 160 + (gPlace % 6) * 28;
		int y = 56 + (gPlace % 6) * 24;
		gPlace++;
		Window window = None;
		if (effect->format == kFormatLadspa) {
			window = XCreateSimpleWindow(gDisplay,
				RootWindow(gDisplay, DefaultScreen(gDisplay)),
				x, y, (unsigned)kEditW, (unsigned)kEditH, 0, 0, 0x00302818);
			char title[160];
			snprintf(title, sizeof(title), "LADSPA: %s", voice->name);
			if (window != None)
				XStoreName(gDisplay, window, title);
		} else if (effect->format == kFormatLv2 || effect->format == kFormatVst2
			|| effect->format == kFormatClap || effect->format == kFormatVst3) {
			window = kanso_plugin_editor_open(gDisplay, None,
				(kanso_plugin_format)effect->format, voice->name,
				x, y, (unsigned)kEditW, (unsigned)kEditH);
		}
		if (window == None && (effect->format == kFormatLv2
			|| effect->format == kFormatVst2 || effect->format == kFormatClap
			|| effect->format == kFormatVst3)) {
			/* A plug-in XCloseDisplay drops the shared display. The
			 * pointer still looks live. Open a new one and try once. */
			fprintf(stderr, "plugin: display reset %s\n", voice->name);
			gDisplay = XOpenDisplay(NULL);
			if (gDisplay != NULL)
				window = kanso_plugin_editor_open(gDisplay, None,
					(kanso_plugin_format)effect->format, voice->name,
					x, y, (unsigned)kEditW, (unsigned)kEditH);
		}
		if (window == None) {
			fprintf(stderr, "plugin: editor window failed %s\n", voice->name);
			if (fresh) {
				destroy_backend(voice);
				delete voice;
			}
			return;
		}
		XSelectInput(gDisplay, window,
			ButtonPressMask | ButtonReleaseMask | PointerMotionMask | ExposureMask);
		if (effect->format == kFormatLadspa)
			XMapWindow(gDisplay, window);
		XFlush(gDisplay);
		voice->window = window;
		fprintf(stderr, "plugin: editor %s \"%s\" window %lu\n",
			format_name(effect->format), voice->name,
			(unsigned long)window);
		if (voice->backend && voice->format == kFormatVst3) {
			/* getSize() opens the plug-in's own X connection. Resizing
			 * our window afterwards locks a display the shim no longer
			 * owns. The plug-in sizes the window it created.
			 * glBars stores the spectrum on the instance that process()
			 * runs. The preview copy never receives the song, so its
			 * bars stay idle. Attach the insert that is already on
			 * the route when there is one. */
			char parentId[32];
			snprintf(parentId, sizeof(parentId), "%lu", (unsigned long)window);
			setenv("MW_GL_PARENT", parentId, 1);
			std::shared_ptr<ARDOUR::Plugin> heard
				= engine_insert_plugin(voice->track, voice->name);
			if (heard)
				voice->live = vst3_live_attach(heard, (unsigned long)window);
			if (voice->live != NULL)
				voice->nativeUi = true;
			else if (vst3_has_editor(voice->vst3)
				&& vst3_attach(voice->vst3, (unsigned long)window))
				voice->nativeUi = true;
		}
		if (voice->backend && voice->format == kFormatVst2
			&& vst_has_editor(voice->vst)
			&& vst_editor_open(voice->vst, gDisplay, (unsigned long)window))
			voice->nativeUi = true;
		if (voice->nativeUi)
			fprintf(stderr, "plugin: native editor %s\n", voice->name);
		if (voice->nativeUi) {
			char title[96];
			editor_title(effect, title, (int)sizeof(title));
			arm_plugin_pointer(title);
			raise_plugin_window(title);
		}
	}

	if (fresh && add_voice(voice) < 0) {
		fprintf(stderr, "plugin: too many open plug-ins\n");
		destroy_window(voice);
		destroy_backend(voice);
		delete voice;
		return;
	}
	if (editor && !voice->nativeUi)
		draw_voice(voice);
}

static Voice*
voice_for_window(Window window)
{
	if (window == None)
		return NULL;
	for (int i = 0; i < kVoiceCap; i++) {
		if (gVoice[i] != NULL && gVoice[i]->window == window)
			return gVoice[i];
	}
	return NULL;
}

static Atom
delete_atom()
{
	if (gDisplay == NULL)
		return 0;
	return XInternAtom(gDisplay, "WM_DELETE_WINDOW", False);
}

typedef void (*MwXHandler)(unsigned long window, int type, int x, int y,
	unsigned int state);
typedef void (*MwIdle)(void);

static MwXHandler gXHandler[8];
static MwIdle gIdleHandler[8];
static int gXCount = 0;
static int gIdleCount = 0;

static void
add_xhandler(MwXHandler* list, int* count, MwXHandler fn)
{
	if (fn == NULL || count == NULL)
		return;
	for (int i = 0; i < *count; i++) {
		if (list[i] == fn)
			return;
	}
	if (*count < 8)
		list[(*count)++] = fn;
}

static void
drop_xhandler(MwXHandler* list, int* count, MwXHandler fn)
{
	if (fn == NULL || count == NULL)
		return;
	for (int i = 0; i < *count; i++) {
		if (list[i] != fn)
			continue;
		list[i] = list[*count - 1];
		list[*count - 1] = NULL;
		(*count)--;
		return;
	}
}

extern "C" void
mediawerks_host_set_xhandler(MwXHandler fn)
{
	add_xhandler(gXHandler, &gXCount, fn);
}

extern "C" void
mediawerks_host_clear_xhandler(MwXHandler fn)
{
	drop_xhandler(gXHandler, &gXCount, fn);
}

extern "C" void
mediawerks_host_set_idle(MwIdle fn)
{
	add_xhandler((MwXHandler*)gIdleHandler, &gIdleCount, (MwXHandler)fn);
}

extern "C" void
mediawerks_host_clear_idle(MwIdle fn)
{
	drop_xhandler((MwXHandler*)gIdleHandler, &gIdleCount, (MwXHandler)fn);
}

static void
forward_x(unsigned long window, int type, int x, int y, unsigned int state)
{
	MwXHandler fn[8];
	int n = gXCount;
	if (n > 8)
		n = 8;
	for (int i = 0; i < n; i++)
		fn[i] = gXHandler[i];
	for (int i = 0; i < n; i++) {
		if (fn[i] != NULL)
			fn[i](window, type, x, y, state);
	}
}

static void
forward_idle()
{
	MwIdle fn[8];
	int n = gIdleCount;
	if (n > 8)
		n = 8;
	for (int i = 0; i < n; i++)
		fn[i] = gIdleHandler[i];
	for (int i = 0; i < n; i++) {
		if (fn[i] != NULL)
			fn[i]();
	}
}

static void
event_point(const XEvent& event, int* x, int* y, unsigned int* state)
{
	*x = 0;
	*y = 0;
	*state = 0;
	if (event.type == Expose) {
		*x = event.xexpose.x;
		*y = event.xexpose.y;
	} else if (event.type == MotionNotify) {
		*x = event.xmotion.x;
		*y = event.xmotion.y;
		*state = event.xmotion.state;
	} else if (event.type == ButtonPress || event.type == ButtonRelease) {
		*x = event.xbutton.x;
		*y = event.xbutton.y;
		*state = event.xbutton.state;
	}
}

static int
is_pointer_event(int type)
{
	return type == Expose || type == ButtonPress || type == ButtonRelease
		|| type == MotionNotify;
}

void
plugin_editor_open(const Effect* effect, const char* track)
{
	open_voice(effect, track, true);
	if (effect == NULL || track == NULL || track[0] == '\0')
		return;
	float norm[kMaxShow];
	int got = engine_insert_params(track, effect->name.String(), norm, kMaxShow);
	Voice* voice = voice_for(track, effect->name.String());
	if (voice == NULL || got <= 0)
		return;
	int count = got;
	if (count > voice->paramCount)
		count = voice->paramCount;
	for (int i = 0; i < count; i++)
		apply_norm(voice, i, norm[i]);
}

void
plugin_dismiss(const char* track, const char* name)
{
	if (name == NULL || name[0] == '\0')
		return;
	if (track == NULL)
		track = "";
	Voice* drop[kVoiceCap];
	int n = 0;
	pthread_mutex_lock(&gMu);
	for (int i = 0; i < kVoiceCap; i++) {
		Voice* voice = gVoice[i];
		if (voice == NULL || strcmp(voice->name, name) != 0)
			continue;
		if (voice->track[0] != '\0' && strcmp(voice->track, track) != 0)
			continue;
		if (n < kVoiceCap)
			drop[n++] = voice;
	}
	pthread_mutex_unlock(&gMu);
	fprintf(stderr, "plugin: remove %s on %s\n", name,
		track[0] != '\0' ? track : "(none)");
	for (int i = 0; i < n; i++)
		release_voice(drop[i]);
	// release_voice stores the current knobs. A removed plug-in starts
	// clean the next time it is loaded on this track.
	forget_plug(track, name);
}

void
plugin_editors_pump()
{
	vst3_idle();
	forward_idle();
	for (int i = 0; i < kVoiceCap; i++) {
		Voice* voice = gVoice[i];
		if (voice != NULL && voice->nativeUi && voice->vst != NULL)
			vst_editor_idle(voice->vst);
	}
	if (gDisplay == NULL)
		return;
	Atom destroy = delete_atom();
	Voice* closing[kVoiceCap];
	int nClosing = 0;
	while (XPending(gDisplay) > 0) {
		XEvent event;
		if (XNextEvent(gDisplay, &event) != Success)
			break;
		Voice* voice = voice_for_window(event.xany.window);
		if (voice == NULL) {
			if (is_pointer_event(event.type)) {
				int x = 0;
				int y = 0;
				unsigned int state = 0;
				event_point(event, &x, &y, &state);
				forward_x((unsigned long)event.xany.window, event.type, x, y, state);
			}
			continue;
		}
		if (event.type == ClientMessage
			&& event.xclient.data.l[0] == (long)destroy) {
			if (nClosing < kVoiceCap)
				closing[nClosing++] = voice;
			continue;
		}
		if (voice->nativeUi) {
			if (is_pointer_event(event.type)) {
				int x = 0;
				int y = 0;
				unsigned int state = 0;
				event_point(event, &x, &y, &state);
				forward_x((unsigned long)event.xany.window, event.type, x, y, state);
			}
			continue;
		}
		if (event.type == Expose) {
			draw_voice(voice);
			continue;
		}
		if (event.type == ButtonPress) {
			int index = hit_slider(event.xbutton.x, event.xbutton.y, voice->paramCount);
			if (index >= 0) {
				voice->drag = true;
				voice->dragParam = index;
				float norm = norm_from_x(index, event.xbutton.x);
				apply_norm(voice, index, norm);
				if (voice->track[0] != '\0')
					engine_set_insert_param(voice->track, voice->name, index, norm);
				draw_voice(voice);
			}
		} else if (event.type == MotionNotify && voice->drag) {
			float norm = norm_from_x(voice->dragParam, event.xmotion.x);
			apply_norm(voice, voice->dragParam, norm);
			if (voice->track[0] != '\0')
				engine_set_insert_param(voice->track, voice->name,
					voice->dragParam, norm);
			draw_voice(voice);
		} else if (event.type == ButtonRelease) {
			voice->drag = false;
		}
	}
	for (int i = 0; i < nClosing; i++) {
		fprintf(stderr, "plugin: close %s\n", closing[i]->name);
		release_voice(closing[i]);
	}
	static int redraws = 0;
	if ((++redraws % 8) != 0)
		return;
	for (int i = 0; i < kVoiceCap; i++) {
		Voice* voice = gVoice[i];
		if (voice != NULL && voice->editor && voice->window != None
			&& !voice->nativeUi)
			draw_voice(voice);
	}
}

void
plugin_sync_transport(bool playing, const Song&)
{
	if (playing)
		return;
	// A plug-in sitting on a route stays. Only a stray preview voice goes.
	Voice* drop[kVoiceCap];
	int n = 0;
	pthread_mutex_lock(&gMu);
	for (int i = 0; i < kVoiceCap; i++) {
		Voice* voice = gVoice[i];
		if (voice == NULL || voice->onRoute || voice->editor || !voice->transport)
			continue;
		if (n < kVoiceCap)
			drop[n++] = voice;
	}
	pthread_mutex_unlock(&gMu);
	for (int i = 0; i < n; i++)
		release_voice(drop[i]);
}

static const Song* gCatalog = NULL;

static float
process_slice(Voice* voice, float** chans, int nch, int frames)
{
	if (voice->vst3 != NULL)
		return vst3_process_planar(voice->vst3, chans, nch, frames);
	if (voice->vst != NULL)
		return vst_process_planar(voice->vst, chans, nch, frames);
	if (voice->lv2 != NULL)
		return lv2_process_planar(voice->lv2, chans, nch, frames);
	if (voice->ladspa != NULL)
		return ladspa_process_planar(voice->ladspa, chans, nch, frames);
	return 0.f;
}

void*
plugin_prepare_insert_name(const char* track, const char* name)
{
	if (gCatalog == NULL || track == NULL || name == NULL || name[0] == '\0')
		return NULL;
	const Effect* effect = gCatalog->FindEffect(name);
	if (effect == NULL || effect->instrument || effect->format == kFormatClap)
		return NULL;
	Voice* existing = voice_for(track, name);
	if (existing != NULL && existing->backend) {
		if (!existing->onRoute)
			existing->heard = false;
		existing->onRoute = true;
		return existing;
	}
	if (existing != NULL)
		return NULL;
	open_voice(effect, track, false);
	existing = voice_for(track, name);
	if (existing == NULL || !existing->backend)
		return NULL;
	existing->onRoute = true;
	existing->heard = false;
	return existing;
}

void
plugin_release_insert(const char* track, const char* name)
{
	Voice* voice = voice_for(track, name);
	if (voice == NULL)
		return;
	voice->onRoute = false;
	fprintf(stderr, "plugin: insert off %s on %s\n",
		name, track != NULL && track[0] != '\0' ? track : "(none)");
	release_voice(voice);
	forget_plug(track != NULL ? track : "", name);
}

float
plugin_process_voice(void* handle, float** chans, int nch, int frames)
{
	Voice* voice = (Voice*)handle;
	if (voice == NULL || !voice->backend || !voice->onRoute || voice->instrument)
		return 0.f;
	if (chans == NULL || nch < 1 || frames < 1)
		return 0.f;
	if (nch > 8)
		nch = 8;
	float outPeak = 0.f;
	float inPeak = 0.f;
	int done = 0;
	while (done < frames) {
		int count = frames - done;
		if (count > kBlock)
			count = kBlock;
		float* slice[8];
		for (int channel = 0; channel < nch; channel++) {
			slice[channel] = chans[channel] != NULL ? chans[channel] + done : NULL;
			if (slice[channel] == NULL)
				continue;
			for (int i = 0; i < count; i++) {
				float sample = slice[channel][i];
				if (sample < 0.f)
					sample = -sample;
				if (sample > inPeak)
					inPeak = sample;
			}
		}
		float one = process_slice(voice, slice, nch, count);
		if (one > outPeak)
			outPeak = one;
		done += count;
	}
	if (!voice->heard && inPeak > 0.001f) {
		voice->heard = true;
		fprintf(stderr, "plugin: wet %s on %s in %.3f out %.3f\n",
			voice->name, voice->track, inPeak, outPeak);
	}
	return outPeak;
}

bool
plugin_set_insert_param(const char* track, const char* name, int index, float norm)
{
	if (index < 0 || index >= kMaxShow)
		return false;
	bool heard = engine_set_insert_param(track, name, index, norm);
	Voice* voice = voice_for(track, name);
	if (voice != NULL && voice->backend && index < voice->paramCount)
		apply_norm(voice, index, norm);
	return heard;
}

int
plugin_insert_params(const char* track, const char* name, float* out, int max)
{
	return engine_insert_params(track, name, out, max);
}

static Track*
chain_track(Song& song, int trackIndex)
{
	if (trackIndex >= 0 && trackIndex < (int)song.tracks.size())
		return &song.tracks[(size_t)trackIndex];
	if (song.hasMaster && trackIndex == (int)song.tracks.size())
		return &song.master;
	return NULL;
}

static const Track*
chain_track(const Song& song, int trackIndex)
{
	if (trackIndex >= 0 && trackIndex < (int)song.tracks.size())
		return &song.tracks[(size_t)trackIndex];
	if (song.hasMaster && trackIndex == (int)song.tracks.size())
		return &song.master;
	return NULL;
}

void
plugin_apply_chain(int trackIndex, Song& song)
{
	Track* held = chain_track(song, trackIndex);
	if (held == NULL)
		return;
	Track& track = *held;
	EnginePlug plugs[4];
	memset(plugs, 0, sizeof(plugs));
	int count = 0;
	int slotOf[4];
	for (int slot = 0; slot < 4 && count < 4; slot++) {
		const char* name = track.insert[slot].String();
		if (name == NULL || name[0] == '\0')
			continue;
		const Effect* effect = song.FindEffect(name);
		if (effect == NULL || effect->format == kFormatClap)
			continue;
		if (effect->instrument && !track.midi)
			continue;
		EnginePlug& plug = plugs[count];
		copy_cap(plug.name, (int)sizeof(plug.name), name);
		copy_cap(plug.path, (int)sizeof(plug.path), effect->path.String());
		copy_cap(plug.uid, (int)sizeof(plug.uid), effect->uid.String());
		plug.format = effect->format;
		slotOf[count] = slot;
		count++;
	}
	gCatalog = &song;
	engine_set_inserts(track.name.String(), plugs, count);
	gCatalog = NULL;
	plugin_apply_bypass(trackIndex, song);
	for (int i = 0; i < count; i++) {
		int slot = slotOf[i];
		const char* name = track.insert[slot].String();
		float norm[3];
		int got = plugin_insert_params(track.name.String(), name, norm, 3);
		for (int knob = 0; knob < got; knob++)
			track.knob[slot][knob] = norm[knob];
	}
}

void
plugin_apply_bypass(int trackIndex, const Song& song)
{
	const Track* held = chain_track(song, trackIndex);
	if (held == NULL)
		return;
	const Track& track = *held;
	for (int slot = 0; slot < 4; slot++) {
		const char* name = track.insert[slot].String();
		if (name == NULL || name[0] == '\0')
			continue;
		const Effect* effect = song.FindEffect(name);
		if (effect == NULL || effect->format == kFormatClap)
			continue;
		if (effect->instrument && !track.midi)
			continue;
		int on = track.chainOn && track.insertOn[slot];
		engine_set_insert_enabled(track.name.String(), name, on);
	}
}

void
plugin_editors_shutdown()
{
	stop_audio();
	for (int i = 0; i < kVoiceCap; i++) {
		Voice* voice = gVoice[i];
		gVoice[i] = NULL;
		if (voice == NULL)
			continue;
		destroy_window(voice);
		destroy_backend(voice);
		delete voice;
	}
}

static void
push_info(PlugInfo* out, int max, int* count, const PlugInfo* info)
{
	if (*count >= max)
		return;
	out[*count] = *info;
	(*count)++;
}

static void
scan_vst(const char* dir, PlugInfo* out, int max, int* count)
{
	VstInfo found[32];
	int n = vst_scan(dir, found, 32);
	for (int i = 0; i < n; i++) {
		PlugInfo info;
		memset(&info, 0, sizeof(info));
		info.format = kFormatVst2;
		copy_cap(info.name, 64, found[i].name);
		copy_cap(info.path, 512, found[i].path);
		copy_cap(info.category, 16, "VST2");
		info.instrument = found[i].instrument;
		info.paramCount = found[i].paramCount;
		if (info.paramCount > kMaxShow)
			info.paramCount = kMaxShow;
		for (int p = 0; p < info.paramCount; p++)
			copy_cap(info.paramName[p], 24, found[i].paramName[p]);
		push_info(out, max, count, &info);
	}
}

static void
trial_peak(const char* kind, const char* name, float peak)
{
	fprintf(stderr, "plugin: %s %s peak %.3f\n", kind, name, peak);
}

static void
scan_lv2(PlugInfo* out, int max, int* count)
{
	ensure_world();
	if (gWorld == NULL) {
		fprintf(stderr, "plugin: LV2 world failed\n");
		return;
	}
	const LilvPlugins* all = lilv_world_get_all_plugins(gWorld);
	LILV_FOREACH(plugins, it, all) {
		const LilvPlugin* plugin = lilv_plugins_get(all, it);
		if (plugin == NULL || lilv_plugin_is_replaced(plugin))
			continue;
		const LilvNode* uriNode = lilv_plugin_get_uri(plugin);
		const char* uri = uriNode != NULL && lilv_node_is_uri(uriNode)
			? lilv_node_as_uri(uriNode) : "";
		LilvNode* nameNode = lilv_plugin_get_name(plugin);
		const char* name = nameNode != NULL ? lilv_node_as_string(nameNode) : "LV2";
		PlugInfo info;
		memset(&info, 0, sizeof(info));
		info.format = kFormatLv2;
		copy_cap(info.name, 64, name);
		copy_cap(info.path, 512, uri);
		copy_cap(info.category, 16, "LV2");
		int ins = 0;
		int outs = 0;
		int controls = 0;
		uint32_t ports = lilv_plugin_get_num_ports(plugin);
		for (uint32_t p = 0; p < ports; p++) {
			const LilvPort* port = lilv_plugin_get_port_by_index(plugin, p);
			bool input = lilv_port_is_a(plugin, port, gNInput);
			if (lilv_port_is_a(plugin, port, gNAudio) && input)
				ins++;
			else if (lilv_port_is_a(plugin, port, gNAudio))
				outs++;
			else if (lilv_port_is_a(plugin, port, gNControl) && input
				&& controls < kMaxShow) {
				LilvNode* portName = lilv_port_get_name(plugin, port);
				copy_cap(info.paramName[controls], 24,
					portName != NULL ? lilv_node_as_string(portName) : "Control");
				lilv_node_free(portName);
				controls++;
			}
		}
		info.paramCount = controls;
		info.instrument = ins == 0 && outs > 0;
		fprintf(stderr, "plugin: try LV2 %s\n", info.name);
		if (!is_fluid(uri, name)) {
			Lv2Plug* plug = lv2_open(plugin);
			if (plug != NULL) {
				float mono[kBlock];
				for (int i = 0; i < kBlock; i++)
					mono[i] = (i < 64) ? 0.4f : 0.f;
				float peak = lv2_render(plug, NULL, kBlock,
					info.instrument ? NULL : mono);
				trial_peak(info.instrument ? "LV2 instrument" : "LV2 effect",
					info.name, peak);
				lv2_free(plug);
			} else {
				fprintf(stderr, "plugin: LV2 instantiate failed %s\n", info.name);
			}
		} else {
			fprintf(stderr, "plugin: LV2 %s listed, SoundFont not loaded\n",
				info.name);
		}
		lilv_node_free(nameNode);
		push_info(out, max, count, &info);
	}
}

static void
scan_ladspa_file(const char* path, PlugInfo* out, int max, int* count)
{
	image_id image = load_add_on(path);
	if (image < 0)
		return;
	LADSPA_Descriptor_Function fn = NULL;
	void* symbol = NULL;
	if (get_image_symbol(image, "ladspa_descriptor", B_SYMBOL_TYPE_TEXT, &symbol)
			!= B_OK || symbol == NULL) {
		unload_add_on(image);
		return;
	}
	fn = (LADSPA_Descriptor_Function)symbol;
	for (unsigned long index = 0; index < 8; index++) {
		const LADSPA_Descriptor* desc = fn(index);
		if (desc == NULL || desc->Name == NULL)
			break;
		PlugInfo info;
		memset(&info, 0, sizeof(info));
		info.format = kFormatLadspa;
		copy_cap(info.name, 64, desc->Name);
		copy_cap(info.path, 512, path);
		copy_cap(info.category, 16, "LADSPA");
		int ins = 0;
		int controls = 0;
		for (unsigned long port = 0; port < desc->PortCount; port++) {
			LADSPA_PortDescriptor flags = desc->PortDescriptors[port];
			if (LADSPA_IS_PORT_AUDIO(flags) && LADSPA_IS_PORT_INPUT(flags))
				ins++;
			if (LADSPA_IS_PORT_CONTROL(flags) && LADSPA_IS_PORT_INPUT(flags)
				&& controls < kMaxShow) {
				copy_cap(info.paramName[controls], 24,
					desc->PortNames[port] != NULL ? desc->PortNames[port] : "Control");
				controls++;
			}
		}
		info.paramCount = controls;
		info.instrument = ins == 0;
		LadspaPlug* plug = ladspa_open(path, desc->Name);
		if (plug != NULL) {
			float mono[kBlock];
			for (int i = 0; i < kBlock; i++)
				mono[i] = 0.5f;
			float peak = ladspa_render(plug, NULL, kBlock,
				info.instrument ? NULL : mono);
			trial_peak(info.instrument ? "LADSPA instrument" : "LADSPA effect",
				info.name, peak);
			ladspa_free(plug);
		}
		push_info(out, max, count, &info);
	}
	unload_add_on(image);
}

static void
scan_ladspa(PlugInfo* out, int max, int* count)
{
	BDirectory directory(kLadspaDir);
	if (directory.InitCheck() != B_OK) {
		fprintf(stderr, "plugin: LADSPA 0 in %s\n", kLadspaDir);
		return;
	}
	BEntry entry;
	while (directory.GetNextEntry(&entry, false) == B_OK) {
		if (*count >= max)
			break;
		if (!entry.IsFile())
			continue;
		BPath path;
		if (entry.GetPath(&path) != B_OK || path.Path() == NULL)
			continue;
		if (!is_elf(path.Path()))
			continue;
		scan_ladspa_file(path.Path(), out, max, count);
	}
}

static void
scan_vst3(PlugInfo* out, int max, int* count)
{
	Vst3Class found[16];
	int n = vst3_scan(kVst3Dir, found, 16);
	for (int i = 0; i < n; i++) {
		PlugInfo info;
		memset(&info, 0, sizeof(info));
		info.format = kFormatVst3;
		copy_cap(info.name, 64, found[i].name);
		copy_cap(info.path, 512, found[i].path);
		copy_cap(info.uid, 40, found[i].uid);
		copy_cap(info.category, 16, "VST3");
		info.instrument = found[i].instrument != 0;
		char err[96];
		Vst3Plug* plug = vst3_open(found[i].path, found[i].uid, err, (int)sizeof(err));
		if (plug == NULL) {
			fprintf(stderr, "plugin: VST3 instantiate failed %s (%s)\n",
				info.name, err);
		} else {
			info.paramCount = vst3_param_count(plug);
			if (info.paramCount > kMaxShow)
				info.paramCount = kMaxShow;
			for (int p = 0; p < info.paramCount; p++)
				vst3_param_name(plug, p, info.paramName[p], 24);
			float mono[kBlock];
			for (int s = 0; s < kBlock; s++)
				mono[s] = s < 64 ? 0.4f : 0.f;
			float peak = vst3_render(plug, NULL, kBlock,
				info.instrument ? NULL : mono);
			trial_peak(info.instrument ? "VST3 instrument" : "VST3 effect",
				info.name, peak);
			vst3_close(plug);
		}
		push_info(out, max, count, &info);
	}
}

static int
count_symbol(const char* dir, const char* symbol, int depth)
{
	if (dir == NULL || symbol == NULL || depth > 4)
		return 0;
	BDirectory directory(dir);
	if (directory.InitCheck() != B_OK)
		return 0;
	int found = 0;
	BEntry entry;
	while (directory.GetNextEntry(&entry, false) == B_OK) {
		BPath path;
		if (entry.GetPath(&path) != B_OK || path.Path() == NULL)
			continue;
		if (entry.IsDirectory()) {
			found += count_symbol(path.Path(), symbol, depth + 1);
			continue;
		}
		if (!entry.IsFile() || !is_elf(path.Path()))
			continue;
		image_id image = load_add_on(path.Path());
		if (image < 0)
			continue;
		void* sym = NULL;
		if (get_image_symbol(image, symbol, B_SYMBOL_TYPE_TEXT, &sym) == B_OK
			&& sym != NULL) {
			fprintf(stderr, "plugin: found %s %s (not hosted)\n", symbol, path.Path());
			found++;
		}
		unload_add_on(image);
	}
	return found;
}

int
plugin_scan(const char* vstDirectory, PlugInfo* out, int max)
{
	if (out == NULL || max <= 0)
		return 0;
	int count = 0;
	int vst = 0;
	int lv2 = 0;
	int ladspa = 0;
	scan_vst(vstDirectory, out, max, &count);
	vst = count;
	scan_lv2(out, max, &count);
	lv2 = count - vst;
	scan_ladspa(out, max, &count);
	ladspa = count - vst - lv2;
	int beforeVst3 = count;
	scan_vst3(out, max, &count);
	int vst3 = count - beforeVst3;
	int clap = count_symbol(kClapDir, "clap_entry", 0);
	fprintf(stderr, "plugin: %d VST2, %d LV2, %d LADSPA, %d CLAP, %d VST3\n",
		vst, lv2, ladspa, clap, vst3);
	return count;
}

#ifdef PLUGIN_PROBE_MAIN
int
main()
{
	PlugInfo found[32];
	int n = plugin_scan("/data/sandboxes/ardour/vst", found, 32);
	printf("probe %d\n", n);
	for (int i = 0; i < n; i++) {
		printf("probe %s %s %s params %d\n", found[i].category,
			found[i].instrument ? "instrument" : "effect",
			found[i].name, found[i].paramCount);
	}
	return 0;
}
#endif
