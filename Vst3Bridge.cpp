// VST3 host side. Compiled with the engine flags, not the BeAPI UI,
// so Steinberg's int8 does not meet SupportDefs.h. Instances are
// Steinberg::VST3PI. They are not inserted into a Session.

#include "Vst3Bridge.h"

#include "ardour/audioengine.h"
#include "ardour/vst3_module.h"
#include "ardour/vst3_plugin.h"

#include "pbd/failed_constructor.h"

#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"

#include <glib.h>

#include <dirent.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

struct Vst3Plug {
	std::shared_ptr<ARDOUR::VST3PluginModule> module;
	Steinberg::VST3PI* pi;
	int attached;
};

static const int kRate = 48000;
static const int kBlock = 256;

static void
set_error(char* error, int cap, const char* text)
{
	if (error == NULL || cap < 1)
		return;
	if (text == NULL)
		text = "";
	std::snprintf(error, (size_t)cap, "%s", text);
}

static void
copy_text(char* dest, int cap, const char* src)
{
	if (dest == NULL || cap < 1)
		return;
	int i = 0;
	if (src != NULL) {
		for (; i < cap - 1 && src[i] != '\0'; i++)
			dest[i] = src[i];
	}
	dest[i] = '\0';
}

static bool
is_elf(const char* path)
{
	FILE* file = std::fopen(path, "rb");
	if (file == NULL)
		return false;
	unsigned char magic[4];
	size_t got = std::fread(magic, 1, 4, file);
	std::fclose(file);
	return got == 4 && magic[0] == 0x7f && magic[1] == 'E'
		&& magic[2] == 'L' && magic[3] == 'F';
}

static bool
ends_so(const char* name)
{
	if (name == NULL)
		return false;
	size_t n = std::strlen(name);
	return n > 3 && std::strcmp(name + n - 3, ".so") == 0;
}

static bool
has_instrument(const char* sub)
{
	return sub != NULL && std::strstr(sub, "Instrument") != NULL;
}

static void
scan_file(const char* path, Vst3Class* out, int max, int* count)
{
	if (*count >= max || !is_elf(path))
		return;
	std::shared_ptr<ARDOUR::VST3PluginModule> module;
	try {
		module = ARDOUR::VST3PluginModule::load(path);
	} catch (const std::exception&) {
		std::fprintf(stderr, "vst3: skip %s\n", path);
		return;
	} catch (...) {
		std::fprintf(stderr, "vst3: skip %s\n", path);
		return;
	}
	Steinberg::IPluginFactory* factory = module->factory();
	if (factory == NULL)
		return;
	Steinberg::IPluginFactory2* factory2 = NULL;
	if (factory->queryInterface(Steinberg::IPluginFactory2_iid,
			(void**)&factory2) != Steinberg::kResultOk)
		factory2 = NULL;
	Steinberg::int32 classes = factory->countClasses();
	for (Steinberg::int32 i = 0; i < classes && *count < max; i++) {
		Steinberg::PClassInfo info;
		std::memset(&info, 0, sizeof(info));
		if (factory->getClassInfo(i, &info) != Steinberg::kResultOk)
			continue;
		if (std::strcmp(info.category, kVstAudioEffectClass) != 0)
			continue;
		char sub[160];
		sub[0] = '\0';
		if (factory2 != NULL) {
			Steinberg::PClassInfo2 info2;
			std::memset(&info2, 0, sizeof(info2));
			if (factory2->getClassInfo2(i, &info2) == Steinberg::kResultOk)
				copy_text(sub, (int)sizeof(sub), info2.subCategories);
		}
		Steinberg::FUID id = Steinberg::FUID::fromTUID(info.cid);
		char uid[40];
		std::memset(uid, 0, sizeof(uid));
		id.toString(uid);
		if (uid[0] == '\0')
			continue;
		Vst3Class* row = &out[*count];
		std::memset(row, 0, sizeof(*row));
		copy_text(row->name, (int)sizeof(row->name), info.name);
		copy_text(row->uid, (int)sizeof(row->uid), uid);
		copy_text(row->path, (int)sizeof(row->path), path);
		row->instrument = has_instrument(sub) ? 1 : 0;
		std::fprintf(stderr, "vst3: %s %s\n",
			row->instrument ? "instrument" : "effect", row->name);
		(*count)++;
	}
	if (factory2 != NULL)
		factory2->release();
}

static void
scan_dir(const char* dir, Vst3Class* out, int max, int* count, int depth)
{
	if (dir == NULL || depth > 6 || *count >= max)
		return;
	DIR* handle = opendir(dir);
	if (handle == NULL)
		return;
	struct dirent* entry;
	while ((entry = readdir(handle)) != NULL) {
		if (*count >= max)
			break;
		const char* leaf = entry->d_name;
		if (leaf[0] == '\0' || std::strcmp(leaf, ".") == 0
			|| std::strcmp(leaf, "..") == 0)
			continue;
		char path[512];
		std::snprintf(path, sizeof(path), "%s/%s", dir, leaf);
		struct stat st;
		if (stat(path, &st) != 0)
			continue;
		if (S_ISDIR(st.st_mode)) {
			scan_dir(path, out, max, count, depth + 1);
			continue;
		}
		if (!S_ISREG(st.st_mode) || !ends_so(leaf))
			continue;
		scan_file(path, out, max, count);
	}
	closedir(handle);
}

int
vst3_scan(const char* dir, Vst3Class* out, int max)
{
	if (out == NULL || max <= 0)
		return 0;
	int count = 0;
	scan_dir(dir, out, max, &count, 0);
	std::fprintf(stderr, "vst3: %d classes in %s\n", count,
		dir != NULL && dir[0] != '\0' ? dir : "(none)");
	return count;
}

static void
destroy_pi(Vst3Plug* plug)
{
	if (plug == NULL || plug->pi == NULL)
		return;
	if (plug->attached) {
		plug->pi->close_view();
		plug->attached = 0;
	}
	delete plug->pi;
	plug->pi = NULL;
}

Vst3Plug*
vst3_open(const char* path, const char* uid, char* error, int errorCap)
{
	set_error(error, errorCap, "");
	if (path == NULL || path[0] == '\0' || uid == NULL || std::strlen(uid) != 32) {
		set_error(error, errorCap, "VST3 class id missing");
		return NULL;
	}
	if (ARDOUR::AudioEngine::instance() == NULL) {
		set_error(error, errorCap, "audio engine is not running");
		return NULL;
	}
	Vst3Plug* plug = new Vst3Plug();
	plug->pi = NULL;
	plug->attached = 0;
	try {
		plug->module = ARDOUR::VST3PluginModule::load(path);
		plug->pi = new Steinberg::VST3PI(plug->module, uid);
	} catch (const std::exception&) {
		destroy_pi(plug);
		plug->module.reset();
		delete plug;
		set_error(error, errorCap, "VST3 instantiate failed");
		return NULL;
	} catch (...) {
		destroy_pi(plug);
		plug->module.reset();
		delete plug;
		set_error(error, errorCap, "VST3 instantiate failed");
		return NULL;
	}
	plug->pi->context().sampleRate = (double)kRate;
	if (!plug->pi->set_block_size(kBlock) || !plug->pi->activate()) {
		destroy_pi(plug);
		plug->module.reset();
		delete plug;
		set_error(error, errorCap, "VST3 activate failed");
		return NULL;
	}
	if (plug->pi->n_audio_outputs() == 0) {
		destroy_pi(plug);
		plug->module.reset();
		delete plug;
		set_error(error, errorCap, "VST3 has no audio output");
		return NULL;
	}
	std::fprintf(stderr, "vst3: open %s ins %u outs %u params %u\n", uid,
		plug->pi->n_audio_inputs(), plug->pi->n_audio_outputs(),
		plug->pi->parameter_count());
	return plug;
}

void
vst3_close(Vst3Plug* plug)
{
	if (plug == NULL)
		return;
	destroy_pi(plug);
	plug->module.reset();
	delete plug;
}

int
vst3_param_count(Vst3Plug* plug)
{
	if (plug == NULL || plug->pi == NULL)
		return 0;
	int count = (int)plug->pi->parameter_count();
	if (count < 0)
		count = 0;
	if (count > 8)
		count = 8;
	return count;
}

void
vst3_param_name(Vst3Plug* plug, int index, char* dest, int cap)
{
	const char* text = "";
	std::string label;
	if (plug != NULL && plug->pi != NULL && index >= 0
		&& index < vst3_param_count(plug)) {
		label = plug->pi->parameter_label((uint32_t)index);
		text = label.c_str();
	}
	copy_text(dest, cap, text);
}

float
vst3_param_get(Vst3Plug* plug, int index)
{
	if (plug == NULL || plug->pi == NULL || plug->pi->controller() == NULL)
		return 0.f;
	if (index < 0 || index >= vst3_param_count(plug))
		return 0.f;
	Steinberg::Vst::ParamID id = plug->pi->index_to_id((uint32_t)index);
	return (float)plug->pi->controller()->getParamNormalized(id);
}

void
vst3_param_set(Vst3Plug* plug, int index, float norm)
{
	if (plug == NULL || plug->pi == NULL)
		return;
	if (index < 0 || index >= vst3_param_count(plug))
		return;
	if (norm < 0.f)
		norm = 0.f;
	if (norm > 1.f)
		norm = 1.f;
	plug->pi->set_parameter((uint32_t)index, norm, 0, true, true);
	if (plug->pi->controller() != NULL) {
		Steinberg::Vst::ParamID id = plug->pi->index_to_id((uint32_t)index);
		plug->pi->controller()->setParamNormalized(id, norm);
	}
}

float
vst3_render(Vst3Plug* plug, float* interleaved, int frames, const float* mono)
{
	if (plug == NULL || plug->pi == NULL || !plug->pi->active())
		return 0.f;
	if (frames < 1)
		return 0.f;
	if (frames > kBlock)
		frames = kBlock;
	uint32_t inputs = plug->pi->n_audio_inputs();
	uint32_t outputs = plug->pi->n_audio_outputs();
	if (outputs == 0 || outputs > 8 || inputs > 8)
		return 0.f;
	float inBuf[8][kBlock];
	float outBuf[8][kBlock];
	float* inPtr[8];
	float* outPtr[8];
	for (uint32_t channel = 0; channel < 8; channel++) {
		for (int i = 0; i < frames; i++) {
			inBuf[channel][i] = mono != NULL ? mono[i] : 0.f;
			outBuf[channel][i] = 0.f;
		}
		inPtr[channel] = inBuf[channel];
		outPtr[channel] = outBuf[channel];
	}
	plug->pi->process(inputs > 0 ? inPtr : NULL, outPtr, (uint32_t)frames);
	float peak = 0.f;
	uint32_t heard = outputs > 2 ? 2 : outputs;
	for (int i = 0; i < frames; i++) {
		float left = outBuf[0][i];
		float right = heard > 1 ? outBuf[1][i] : left;
		if (interleaved != NULL) {
			interleaved[i * 2] = left;
			interleaved[i * 2 + 1] = right;
		}
		float a = left < 0.f ? -left : left;
		float b = right < 0.f ? -right : right;
		if (a > peak)
			peak = a;
		if (b > peak)
			peak = b;
	}
	return peak;
}

float
vst3_process_planar(Vst3Plug* plug, float** chans, int nch, int frames)
{
	if (plug == NULL || plug->pi == NULL || !plug->pi->active())
		return 0.f;
	if (chans == NULL || nch < 1 || frames < 1)
		return 0.f;
	if (frames > kBlock)
		frames = kBlock;
	if (nch > 8)
		nch = 8;
	uint32_t inputs = plug->pi->n_audio_inputs();
	uint32_t outputs = plug->pi->n_audio_outputs();
	if (outputs == 0 || outputs > 8 || inputs > 8)
		return 0.f;
	float inBuf[8][kBlock];
	float outBuf[8][kBlock];
	float* inPtr[8];
	float* outPtr[8];
	for (uint32_t channel = 0; channel < 8; channel++) {
		float* src = NULL;
		if (inputs > 0 && nch > 0) {
			uint32_t from = channel < (uint32_t)nch ? channel : (uint32_t)nch - 1;
			if (channel < inputs)
				src = chans[from];
		}
		for (int i = 0; i < frames; i++) {
			inBuf[channel][i] = src != NULL ? src[i] : 0.f;
			outBuf[channel][i] = 0.f;
		}
		inPtr[channel] = inBuf[channel];
		outPtr[channel] = outBuf[channel];
	}
	plug->pi->process(inputs > 0 ? inPtr : NULL, outPtr, (uint32_t)frames);
	float peak = 0.f;
	for (int i = 0; i < frames; i++) {
		float left = outBuf[0][i];
		float right = outputs > 1 ? outBuf[1][i] : left;
		if (chans[0] != NULL)
			chans[0][i] = left;
		if (nch > 1 && chans[1] != NULL)
			chans[1][i] = right;
		float a = left < 0.f ? -left : left;
		float b = right < 0.f ? -right : right;
		if (a > peak)
			peak = a;
		if (b > peak)
			peak = b;
	}
	return peak;
}

int
vst3_has_editor(Vst3Plug* plug)
{
	if (plug == NULL || plug->pi == NULL)
		return 0;
	return plug->pi->has_editor() ? 1 : 0;
}

int
vst3_editor_size(Vst3Plug* plug, int* width, int* height)
{
	if (width != NULL)
		*width = 0;
	if (height != NULL)
		*height = 0;
	if (plug == NULL || plug->pi == NULL || !plug->pi->has_editor())
		return 0;
	Steinberg::IPlugView* view = plug->pi->view();
	if (view == NULL)
		return 0;
	Steinberg::ViewRect rect;
	if (view->getSize(&rect) != Steinberg::kResultOk)
		return 0;
	int w = rect.right - rect.left;
	int h = rect.bottom - rect.top;
	if (w < 32 || h < 32)
		return 0;
	if (width != NULL)
		*width = w;
	if (height != NULL)
		*height = h;
	return 1;
}

int
vst3_attach(Vst3Plug* plug, unsigned long window)
{
	if (plug == NULL || plug->pi == NULL || window == 0)
		return 0;
	if (plug->attached)
		return 1;
	if (!plug->pi->has_editor())
		return 0;
	Steinberg::IPlugView* view = plug->pi->view();
	if (view == NULL)
		return 0;
	void* parent = (void*)(uintptr_t)window;
	if (view->attached(parent, Steinberg::kPlatformTypeX11EmbedWindowID)
			!= Steinberg::kResultOk) {
		plug->pi->close_view();
		return 0;
	}
	plug->attached = 1;
	Steinberg::ViewRect rect;
	if (view->getSize(&rect) == Steinberg::kResultOk)
		view->onSize(&rect);
	std::fprintf(stderr, "vst3: editor attached window %lu\n", window);
	return 1;
}

void
vst3_detach(Vst3Plug* plug)
{
	if (plug == NULL || plug->pi == NULL || !plug->attached)
		return;
	plug->pi->close_view();
	plug->attached = 0;
}

struct Vst3Live {
	std::shared_ptr<ARDOUR::VST3Plugin> plugin;
};

static int
attach_view(const std::shared_ptr<ARDOUR::VST3Plugin>& vst, unsigned long window)
{
	if (!vst || window == 0)
		return 0;
	Steinberg::IPlugView* view = vst->view();
	if (view == NULL)
		return 0;
	void* parent = (void*)(uintptr_t)window;
	if (view->attached(parent, Steinberg::kPlatformTypeX11EmbedWindowID)
			== Steinberg::kResultOk)
		return 1;
	// A view left attached by a closed window refuses the next parent.
	vst->close_view();
	view = vst->view();
	if (view == NULL)
		return 0;
	if (view->attached(parent, Steinberg::kPlatformTypeX11EmbedWindowID)
			!= Steinberg::kResultOk) {
		vst->close_view();
		return 0;
	}
	return 1;
}

Vst3Live*
vst3_live_attach(const std::shared_ptr<ARDOUR::Plugin>& plugin, unsigned long window)
{
	std::shared_ptr<ARDOUR::VST3Plugin> vst
		= std::dynamic_pointer_cast<ARDOUR::VST3Plugin>(plugin);
	if (!vst) {
		std::fprintf(stderr, "vst3: live editor is not VST3\n");
		return NULL;
	}
	if (!attach_view(vst, window)) {
		std::fprintf(stderr, "vst3: live editor refused window %lu\n", window);
		return NULL;
	}
	Steinberg::IPlugView* view = vst->view();
	Steinberg::ViewRect rect;
	if (view != NULL && view->getSize(&rect) == Steinberg::kResultOk)
		view->onSize(&rect);
	Vst3Live* live = new Vst3Live();
	live->plugin = vst;
	std::fprintf(stderr, "vst3: live editor attached window %lu\n", window);
	return live;
}

void
vst3_live_detach(Vst3Live* live)
{
	if (live == NULL)
		return;
	if (live->plugin)
		live->plugin->close_view();
	delete live;
}

void
vst3_idle(void)
{
	static int ticks = 0;
	ticks++;
	if (ticks == 1 || (ticks % 50) == 0)
		std::fprintf(stderr, "vst3: idle %d\n", ticks);
	g_main_context_iteration(NULL, FALSE);
}

std::shared_ptr<ARDOUR::PluginInfo>
vst3_plugin_info(const char* name, const char* path, const char* uid)
{
	if (name == NULL || path == NULL || uid == NULL)
		return std::shared_ptr<ARDOUR::PluginInfo>();
	if (std::strlen(uid) != 32 || !is_elf(path))
		return std::shared_ptr<ARDOUR::PluginInfo>();
	std::shared_ptr<ARDOUR::VST3PluginInfo> info(new ARDOUR::VST3PluginInfo());
	info->name = name;
	info->path = path;
	info->unique_id = uid;
	// Marker so the engine can copy the live bus counts after load.
	// A scanned plug-in keeps the vendor string from its factory.
	info->creator = "VST3";
	info->n_inputs.set_audio(1);
	info->n_outputs.set_audio(1);
	std::fprintf(stderr, "engine: vst3 %s from file\n", name);
	return info;
}
