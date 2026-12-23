#include "VstHost.h"

#include "vst2_abi.h"

#include <Directory.h>
#include <Entry.h>
#include <Path.h>
#include <image.h>
#include <stdio.h>
#include <string.h>

static const int kRate = 48000;
static const int kBlock = 256;
static const int kMaxChannels = 8;

static intptr_t VST_CALL_CONV
host_callback(AEffect* effect, int32_t opcode, int32_t index, intptr_t value,
	void* ptr, float opt)
{
	(void)effect;
	(void)index;
	(void)value;
	(void)opt;
	switch (opcode) {
		case audioMasterVersion:
			return 2400;
		case audioMasterGetSampleRate:
			return kRate;
		case audioMasterGetBlockSize:
			return kBlock;
		case audioMasterGetTime: {
			static VstTimeInfo time;
			memset(&time, 0, sizeof(time));
			time.sampleRate = kRate;
			time.tempo = 120.0;
			time.timeSigNumerator = 4;
			time.timeSigDenominator = 4;
			time.flags = kVstTempoValid | kVstPpqPosValid | kVstTimeSigValid;
			return (intptr_t)&time;
		}
		case audioMasterWantMidi:
		case audioMasterSizeWindow:
			return 1;
		case audioMasterCurrentId:
			return 0;
		case audioMasterGetCurrentProcessLevel:
			return 0;
		case audioMasterCanDo:
			if (ptr != NULL
				&& (strcmp((const char*)ptr, "sendVstMidiEvent") == 0
					|| strcmp((const char*)ptr, "receiveVstMidiEvent") == 0
					|| strcmp((const char*)ptr, "sendVstTimeInfo") == 0
					|| strcmp((const char*)ptr, "sizeWindow") == 0))
				return 1;
			return 0;
		default:
			return 0;
	}
}

struct VstInstance {
	image_id	image;
	AEffect*	effect;
	char		name[64];
	bool		instrument;
	int			paramCount;
	char		paramName[8][16];
	bool		editor;
};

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
	FILE* file = fopen(path, "rb");
	if (file == NULL)
		return false;
	unsigned char magic[4];
	size_t got = fread(magic, 1, 4, file);
	fclose(file);
	return got == 4 && magic[0] == 0x7f && magic[1] == 'E'
		&& magic[2] == 'L' && magic[3] == 'F';
}

static void
query_name(AEffect* effect, char* dest, int cap)
{
	char raw[64];
	memset(raw, 0, sizeof(raw));
	if (effect != NULL && effect->dispatcher != NULL)
		effect->dispatcher(effect, effGetEffectName, 0, 0, raw, 0.f);
	raw[sizeof(raw) - 1] = '\0';
	if (raw[0] == '\0')
		copy_text(dest, cap, "VST");
	else
		copy_text(dest, cap, raw);
}

static bool
is_synth(AEffect* effect)
{
	if (effect == NULL)
		return false;
	if ((effect->flags & effFlagsIsSynth) != 0)
		return true;
	if (effect->dispatcher == NULL)
		return false;
	return effect->dispatcher(effect, effGetPlugCategory, 0, 0, NULL, 0.f)
		== kPlugCategSynth;
}

static void
query_params(AEffect* effect, char names[][16], int* count)
{
	*count = 0;
	if (effect == NULL)
		return;
	int n = effect->numParams;
	if (n < 0)
		n = 0;
	if (n > 8)
		n = 8;
	for (int i = 0; i < n; i++) {
		char raw[64];
		memset(raw, 0, sizeof(raw));
		if (effect->dispatcher != NULL)
			effect->dispatcher(effect, effGetParamName, i, 0, raw, 0.f);
		raw[sizeof(raw) - 1] = '\0';
		if (raw[0] == '\0') {
			char fallback[16];
			snprintf(fallback, sizeof(fallback), "Param %d", i + 1);
			copy_text(names[i], 16, fallback);
		} else {
			copy_text(names[i], 16, raw);
		}
	}
	*count = n;
}

static AEffect*
load_effect(const char* path, image_id* image)
{
	*image = -1;
	if (path == NULL || path[0] != '/')
		return NULL;
	image_id addon = load_add_on(path);
	if (addon < 0)
		return NULL;
	static const char* kEntry[] = { "VSTPluginMain", "main_plugin", "main" };
	Vst2EntryProc entry = NULL;
	for (int i = 0; i < 3; i++) {
		void* symbol = NULL;
		if (get_image_symbol(addon, kEntry[i], B_SYMBOL_TYPE_TEXT, &symbol)
				== B_OK && symbol != NULL) {
			entry = (Vst2EntryProc)symbol;
			break;
		}
	}
	if (entry == NULL) {
		unload_add_on(addon);
		return NULL;
	}
	AEffect* effect = entry(host_callback);
	if (effect == NULL || effect->magic != kEffectMagic || effect->dispatcher == NULL) {
		unload_add_on(addon);
		return NULL;
	}
	effect->dispatcher(effect, effOpen, 0, 0, NULL, 0.f);
	effect->dispatcher(effect, effSetSampleRate, 0, 0, NULL, (float)kRate);
	effect->dispatcher(effect, effSetBlockSize, 0, kBlock, NULL, 0.f);
	effect->dispatcher(effect, effMainsChanged, 0, 1, NULL, 0.f);
	effect->dispatcher(effect, effStartProcess, 0, 0, NULL, 0.f);
	*image = addon;
	return effect;
}

static void
close_effect(AEffect* effect, image_id image)
{
	if (effect != NULL && effect->dispatcher != NULL) {
		if ((effect->flags & effFlagsHasEditor) != 0)
			effect->dispatcher(effect, effEditClose, 0, 0, NULL, 0.f);
		effect->dispatcher(effect, effStopProcess, 0, 0, NULL, 0.f);
		effect->dispatcher(effect, effMainsChanged, 0, 0, NULL, 0.f);
		effect->dispatcher(effect, effClose, 0, 0, NULL, 0.f);
	}
	if (image >= 0)
		unload_add_on(image);
}

static bool
describe(const char* path, VstInfo* info, float* peak)
{
	memset(info, 0, sizeof(*info));
	copy_text(info->path, (int)sizeof(info->path), path);
	image_id image = -1;
	AEffect* effect = load_effect(path, &image);
	if (effect == NULL)
		return false;
	query_name(effect, info->name, (int)sizeof(info->name));
	if (info->name[0] == '\0' || strcmp(info->name, "VST") == 0) {
		const char* base = strrchr(path, '/');
		base = base != NULL ? base + 1 : path;
		copy_text(info->name, (int)sizeof(info->name), base);
	}
	info->instrument = is_synth(effect);
	query_params(effect, info->paramName, &info->paramCount);
	VstInstance live;
	memset(&live, 0, sizeof(live));
	live.effect = effect;
	*peak = vst_process(&live);
	fprintf(stderr, "vst: %s %s %s peak %.3f\n", info->name,
		info->instrument ? "instrument" : "effect", path, *peak);
	close_effect(effect, image);
	return true;
}

static void
scan_dir(const char* dir, VstInfo* out, int max, int* count, int depth)
{
	if (dir == NULL || depth > 2 || *count >= max)
		return;
	// readdir's dirent layout does not match this binary once image.h is
	// included. BDirectory is the same walk the rest of the UI uses.
	BDirectory directory(dir);
	if (directory.InitCheck() != B_OK)
		return;
	BEntry entry;
	while (directory.GetNextEntry(&entry, false) == B_OK) {
		if (*count >= max)
			break;
		char leaf[B_FILE_NAME_LENGTH];
		if (entry.GetName(leaf) != B_OK)
			continue;
		if (leaf[0] == '\0' || strcmp(leaf, ".") == 0 || strcmp(leaf, "..") == 0)
			continue;
		BPath path;
		if (entry.GetPath(&path) != B_OK || path.Path() == NULL)
			continue;
		if (entry.IsDirectory()) {
			scan_dir(path.Path(), out, max, count, depth + 1);
			continue;
		}
		if (!entry.IsFile() || !is_elf(path.Path()))
			continue;
		float peak = 0.f;
		if (describe(path.Path(), &out[*count], &peak))
			(*count)++;
		else
			fprintf(stderr, "vst: skip %s\n", path.Path());
	}
}

int
vst_scan(const char* directory, VstInfo* out, int max)
{
	if (out == NULL || max <= 0)
		return 0;
	int count = 0;
	if (directory != NULL && directory[0] != '\0')
		scan_dir(directory, out, max, &count, 0);
	fprintf(stderr, "vst: %d plugins in %s\n", count,
		directory != NULL && directory[0] != '\0' ? directory : "(none)");
	return count;
}

VstInstance*
vst_open(const char* path)
{
	image_id image = -1;
	AEffect* effect = load_effect(path, &image);
	if (effect == NULL) {
		fprintf(stderr, "vst: open failed %s\n", path != NULL ? path : "");
		return NULL;
	}
	VstInstance* instance = new VstInstance();
	memset(instance, 0, sizeof(*instance));
	instance->image = image;
	instance->effect = effect;
	query_name(effect, instance->name, (int)sizeof(instance->name));
	instance->instrument = is_synth(effect);
	query_params(effect, instance->paramName, &instance->paramCount);
	fprintf(stderr, "vst: open %s\n", instance->name);
	return instance;
}

void
vst_close(VstInstance* instance)
{
	if (instance == NULL)
		return;
	fprintf(stderr, "vst: close %s\n", instance->name);
	close_effect(instance->effect, instance->image);
	instance->effect = NULL;
	instance->image = -1;
	delete instance;
}

const char*
vst_name(VstInstance* instance)
{
	if (instance == NULL || instance->name[0] == '\0')
		return "";
	return instance->name;
}

int
vst_param_count(VstInstance* instance)
{
	if (instance == NULL)
		return 0;
	int count = instance->paramCount;
	if (count < 0)
		count = 0;
	if (count > 8)
		count = 8;
	return count;
}

const char*
vst_param_name(VstInstance* instance, int index)
{
	if (instance == NULL || index < 0 || index >= vst_param_count(instance))
		return "";
	return instance->paramName[index];
}

float
vst_param_get(VstInstance* instance, int index)
{
	if (instance == NULL || instance->effect == NULL
		|| instance->effect->getParameter == NULL)
		return 0.f;
	if (index < 0 || index >= vst_param_count(instance))
		return 0.f;
	return instance->effect->getParameter(instance->effect, index);
}

void
vst_param_set(VstInstance* instance, int index, float value)
{
	if (instance == NULL || instance->effect == NULL
		|| instance->effect->setParameter == NULL)
		return;
	if (index < 0 || index >= vst_param_count(instance))
		return;
	if (value < 0.f)
		value = 0.f;
	if (value > 1.f)
		value = 1.f;
	instance->effect->setParameter(instance->effect, index, value);
}

float
vst_render(VstInstance* instance, float* interleaved, int frames, const float* mono)
{
	if (instance == NULL || instance->effect == NULL
		|| instance->effect->processReplacing == NULL)
		return 0.f;
	if (frames < 1)
		return 0.f;
	if (frames > kBlock)
		frames = kBlock;
	AEffect* effect = instance->effect;
	int inputs = effect->numInputs;
	int outputs = effect->numOutputs;
	if (inputs < 0)
		inputs = 0;
	if (outputs < 0)
		outputs = 0;
	if (inputs > kMaxChannels || outputs > kMaxChannels || outputs == 0)
		return 0.f;
	float inBuf[kMaxChannels][kBlock];
	float outBuf[kMaxChannels][kBlock];
	float* inPtr[kMaxChannels];
	float* outPtr[kMaxChannels];
	for (int channel = 0; channel < kMaxChannels; channel++) {
		for (int i = 0; i < frames; i++) {
			float excite = mono != NULL ? mono[i] : 0.f;
			inBuf[channel][i] = excite;
			outBuf[channel][i] = 0.f;
		}
		inPtr[channel] = inBuf[channel];
		outPtr[channel] = outBuf[channel];
	}
	effect->processReplacing(effect, inputs > 0 ? inPtr : NULL, outPtr, frames);
	float peak = 0.f;
	int heard = outputs > 2 ? 2 : outputs;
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
vst_process_planar(VstInstance* instance, float** chans, int nch, int frames)
{
	if (instance == NULL || instance->effect == NULL
		|| instance->effect->processReplacing == NULL)
		return 0.f;
	if (chans == NULL || nch < 1 || frames < 1)
		return 0.f;
	if (frames > kBlock)
		frames = kBlock;
	if (nch > kMaxChannels)
		nch = kMaxChannels;
	AEffect* effect = instance->effect;
	int inputs = effect->numInputs;
	int outputs = effect->numOutputs;
	if (inputs < 0)
		inputs = 0;
	if (outputs < 0)
		outputs = 0;
	if (inputs > kMaxChannels || outputs > kMaxChannels || outputs == 0)
		return 0.f;
	float inBuf[kMaxChannels][kBlock];
	float outBuf[kMaxChannels][kBlock];
	float* inPtr[kMaxChannels];
	float* outPtr[kMaxChannels];
	for (int channel = 0; channel < kMaxChannels; channel++) {
		float* src = NULL;
		if (inputs > 0 && channel < inputs && nch > 0) {
			int from = channel < nch ? channel : nch - 1;
			src = chans[from];
		}
		for (int i = 0; i < frames; i++) {
			inBuf[channel][i] = src != NULL ? src[i] : 0.f;
			outBuf[channel][i] = 0.f;
		}
		inPtr[channel] = inBuf[channel];
		outPtr[channel] = outBuf[channel];
	}
	effect->processReplacing(effect, inputs > 0 ? inPtr : NULL, outPtr, frames);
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

float
vst_process(VstInstance* instance)
{
	float mono[kBlock];
	for (int i = 0; i < kBlock; i++)
		mono[i] = 0.5f;
	return vst_render(instance, NULL, kBlock, mono);
}

int
vst_has_editor(VstInstance* instance)
{
	if (instance == NULL || instance->effect == NULL)
		return 0;
	return (instance->effect->flags & effFlagsHasEditor) != 0 ? 1 : 0;
}

int
vst_editor_open(VstInstance* instance, void* display, unsigned long window)
{
	if (!vst_has_editor(instance) || instance->effect->dispatcher == NULL)
		return 0;
	if (window == 0)
		return 0;
	if (instance->editor)
		return 1;
	ERect* rect = NULL;
	instance->effect->dispatcher(instance->effect, effEditGetRect, 0, 0, &rect, 0.f);
	instance->effect->dispatcher(instance->effect, effEditOpen, 0,
		(intptr_t)display, (void*)(uintptr_t)window, 0.f);
	instance->editor = true;
	return 1;
}

void
vst_editor_close(VstInstance* instance)
{
	if (instance == NULL || !instance->editor)
		return;
	instance->editor = false;
	if (instance->effect != NULL && instance->effect->dispatcher != NULL
		&& (instance->effect->flags & effFlagsHasEditor) != 0)
		instance->effect->dispatcher(instance->effect, effEditClose, 0, 0, NULL, 0.f);
}

void
vst_editor_idle(VstInstance* instance)
{
	if (instance == NULL || !instance->editor || instance->effect == NULL
		|| instance->effect->dispatcher == NULL)
		return;
	if ((instance->effect->flags & effFlagsHasEditor) == 0)
		return;
	instance->effect->dispatcher(instance->effect, effEditIdle, 0, 0, NULL, 0.f);
}
