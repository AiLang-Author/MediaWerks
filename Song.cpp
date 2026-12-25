#include "Song.h"

#include <algorithm>
#include <cmath>
#include <stdio.h>
#include <string.h>

#include "FaderScale.h"
#include "PluginHost.h"

rgb_color
ui_rgb(uint8 r, uint8 g, uint8 b)
{
	rgb_color c;
	c.red = r;
	c.green = g;
	c.blue = b;
	c.alpha = 255;
	return c;
}

rgb_color
ui_mix(rgb_color c, uint8 toward, float t)
{
	if (t < 0)
		t = 0;
	if (t > 1)
		t = 1;
	c.red = (uint8)(c.red + (toward - c.red) * t);
	c.green = (uint8)(c.green + (toward - c.green) * t);
	c.blue = (uint8)(c.blue + (toward - c.blue) * t);
	return c;
}

static void
add_clip(Song& song, int track, float start, float length, const char* name,
	bool audio)
{
	Clip clip;
	clip.track = track;
	clip.startBeat = start;
	clip.lengthBeats = length;
	clip.name = name;
	clip.color = song.tracks[track].color;
	clip.audio = audio;
	song.clips.push_back(clip);
}

Song::Song()
	:
	sessionName("test"),
	playhead(0),
	cutBeat(8),
	bpm(120),
	beatsPerBar(4),
	beatWidth(16),
	trackHeight(50),
	rulerHeight(44),
	snapBeats(4),
	loop(true),
	loopStart(16),
	loopEnd(80),
	selectedTrack(2),
	selectedClip(2),
	tool(kToolPointer),
	rangeOn(false),
	rangeStart(0),
	rangeEnd(0),
	showAuto(false),
	autoShape(0),
	clockMode(0),
	showMarkers(true),
	followPlayhead(true),
	pointerBeat(-1.f),
	beatTime(false),
	beatUnit(4),
	lengthBars(28),
	keySignature("C"),
	audioDevice("HDMI hw:1,11"),
	hasMaster(false),
	masterOutputId("hdmi:1:11"),
	sampleRate(48000),
	blockSize(256),
	inputLatency(0),
	outputLatency(0),
	periods(2),
	deviceReleased(false),
	autostartEngine(false),
	copyImports(true),
	recentCount(10),
	undoDepth(100),
	periodicBackup(true),
	bufferedIo(false),
	monitorModel(0),
	metroEmphasis(true),
	metroRecordOnly(false),
	scanPlugins(true),
	guiScale(100),
	sessionParent("/data/sandboxes/ardour/home"),
	audioSearch("/data/sandboxes/ardour/home/test"),
	midiSearch("/data/sandboxes/ardour/home/test"),
	vstPath("/data/sandboxes/ardour/vst")
{
	master.name = "Master";
	master.bus = true;
	master.output = "HDMI";
	master.channels = 2;
	master.color = ui_rgb(210, 176, 64);
	const char* names[] = {
		"Drums", "Bass", "Mr Circuit", "Keys", "Vocal"
	};
	rgb_color colors[] = {
		ui_rgb(46, 140, 86),
		ui_rgb(36, 150, 170),
		ui_rgb(196, 112, 48),
		ui_rgb(126, 92, 176),
		ui_rgb(186, 84, 112)
	};
	for (int i = 0; i < 5; i++) {
		Track track;
		track.name = names[i];
		track.color = colors[i];
		track.fader = 0.78f;
		track.pan = 0;
		track.mute = false;
		track.solo = false;
		track.rec = false;
		track.input = false;
		track.midi = false;
		track.channels = 0;
		for (int slot = 0; slot < 4; slot++) {
			for (int k = 0; k < 3; k++)
				track.knob[slot][k] = 0.5f;
		}
		tracks.push_back(track);
	}

	add_clip(*this, 0, 0, 112, "Beat", true);
	add_clip(*this, 1, 16, 64, "Bass", true);
	add_clip(*this, 2, 0, 80, "Mr Circuit", true);
	add_clip(*this, 3, 48, 32, "Chords", false);
	add_clip(*this, 4, 16, 32, "Verse", true);
	add_clip(*this, 4, 48, 32, "Chorus", true);

	Section intro;
	intro.name = "Intro";
	intro.startBeat = 0;
	intro.lengthBeats = 16;
	intro.color = ui_rgb(92, 78, 150);
	sections.push_back(intro);

	Section verse;
	verse.name = "Verse";
	verse.startBeat = 16;
	verse.lengthBeats = 32;
	verse.color = ui_rgb(168, 104, 48);
	sections.push_back(verse);

	Section chorus;
	chorus.name = "Chorus";
	chorus.startBeat = 48;
	chorus.lengthBeats = 32;
	chorus.color = ui_rgb(48, 132, 96);
	sections.push_back(chorus);

	Section outro;
	outro.name = "Outro";
	outro.startBeat = 80;
	outro.lengthBeats = 32;
	outro.color = ui_rgb(48, 96, 150);
	sections.push_back(outro);

	const char* media[] = { "Mr Circuit.wav", "Drum Loop.wav", "Bass.wav" };
	for (int i = 0; i < 3; i++) {
		PoolItem item;
		item.name = media[i];
		item.folder = kFolderMedia;
		item.audio = true;
		pool.push_back(item);
	}

	ResetIo();
	ScanMidiPorts();

	// C major triad on Keys, eight times across the Chords clip.
	const int triad[] = { 60, 64, 67 };
	for (int i = 0; i < 8; i++) {
		for (int n = 0; n < 3; n++) {
			MidiNote note;
			note.track = 3;
			note.pitch = triad[n];
			note.startBeat = 48.f + (float)i * 4.f;
			note.lengthBeats = 3.f;
			note.velocity = 96;
			notes.push_back(note);
		}
	}
	ScanPlugins();
}

void
Song::ScanPlugins()
{
	effects.clear();
	if (!scanPlugins)
		return;
	PlugInfo found[32];
	int count = plugin_scan(vstPath.String(), found, 32);
	for (int i = 0; i < count; i++) {
		Effect effect;
		effect.name = found[i].name;
		effect.path = found[i].path;
		effect.uid = found[i].uid;
		effect.instrument = found[i].instrument;
		effect.format = found[i].format;
		effect.category = found[i].category;
		effect.paramCount = found[i].paramCount;
		if (effect.paramCount > 8)
			effect.paramCount = 8;
		if (effect.paramCount < 0)
			effect.paramCount = 0;
		for (int param = 0; param < effect.paramCount; param++)
			effect.paramName[param] = found[i].paramName[param];
		effects.push_back(effect);
	}
}

const Effect*
Song::FindEffect(const char* name) const
{
	if (name == NULL || name[0] == '\0')
		return NULL;
	for (size_t i = 0; i < effects.size(); i++) {
		if (effects[i].name == name)
			return &effects[i];
	}
	return NULL;
}

static void
output_name(const char* id, const char* label, int connected, char* shown,
	size_t size)
{
	if (id == NULL)
		id = "";
	if (label == NULL)
		label = "";
	if (strncmp(id, "hdmi:", 5) == 0) {
		const char* last = strrchr(id, ':');
		const char* dev = last != NULL ? last + 1 : "";
		if (connected && strcmp(label, "HDMI") == 0)
			snprintf(shown, size, "HDMI");
		else
			snprintf(shown, size, "HDMI %s", dev);
		return;
	}
	if (strncmp(id, "analog:", 7) == 0) {
		const char* name = strchr(id + 7, ':');
		name = name != NULL ? name + 1 : id;
		if (strstr(name, "Headphone") != NULL) {
			snprintf(shown, size, "Headphones");
			return;
		}
		size_t len = strlen(name);
		if (len > 5 && strcmp(name + len - 5, " Jack") == 0)
			snprintf(shown, size, "%.*s", (int)(len - 5), name);
		else
			snprintf(shown, size, "%s", name);
		return;
	}
	if (label[0] != '\0')
		snprintf(shown, size, "%s", label);
	else
		snprintf(shown, size, "%s", id);
}

void
Song::LoadHardwareOutputs()
{
	hardwareOutputs.clear();
	hardwareIds.clear();
	masterOutputId = "hdmi:1:11";
	master.output = "HDMI";

	FILE* file = fopen("/var/kanso/audio/outputs", "r");
	if (file == NULL)
		return;
	char line[512];
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strncmp(line, "output\t", 7) != 0)
			continue;
		char* fields[8];
		int count = 0;
		char* cursor = line;
		while (count < 8 && cursor != NULL) {
			fields[count++] = cursor;
			char* tab = strchr(cursor, '\t');
			if (tab == NULL)
				break;
			*tab = '\0';
			cursor = tab + 1;
		}
		if (count < 2)
			continue;
		char* end = strchr(fields[count - 1], '\n');
		if (end != NULL)
			*end = '\0';
		const char* id = fields[1];
		const char* label = count >= 8 ? fields[7] : "";
		int connected = count >= 3 && fields[2][0] == '1';
		char shown[96];
		output_name(id, label, connected, shown, sizeof(shown));
		hardwareIds.push_back(id);
		hardwareOutputs.push_back(shown);
		if (connected && strcmp(shown, "HDMI") == 0) {
			masterOutputId = id;
			master.output = shown;
		}
	}
	fclose(file);
}

void
Song::ResetIo()
{
	if (!defaultInputs.empty() || !defaultOutputs.empty()) {
		inputs = defaultInputs;
		outputs = defaultOutputs;
		return;
	}
	inputs.clear();
	outputs.clear();

	IoRow input;
	input.name = "Input 1";
	input.stereo = true;
	input.left = 0;
	input.right = 1;
	inputs.push_back(input);

	IoRow output;
	output.name = "Main";
	output.stereo = true;
	output.left = 0;
	output.right = 1;
	outputs.push_back(output);
}

void
Song::ScanMidiPorts()
{
	devices.clear();
	FILE* file = fopen("/proc/asound/seq/clients", "r");
	if (file == NULL)
		return;

	char line[256];
	bool skipClient = true;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strncmp(line, "Client", 6) == 0) {
			skipClient = strstr(line, "\"System\"") != NULL;
			continue;
		}
		if (skipClient || strstr(line, "Port") == NULL)
			continue;
		const char* openQuote = strchr(line, '"');
		if (openQuote == NULL)
			continue;
		const char* closeQuote = strchr(openQuote + 1, '"');
		if (closeQuote == NULL)
			continue;
		BString name(openQuote + 1, (int32)(closeQuote - openQuote - 1));
		if (name.Length() == 0 || name == "Timer" || name == "Announce")
			continue;
		MidiDevice device;
		device.name = name;
		device.kind = "Keyboard";
		device.receive = true;
		device.send = true;
		device.channels = 0xffff;
		devices.push_back(device);
	}
	fclose(file);
}

float
Song::SongBeats() const
{
	float end = 16;
	for (size_t i = 0; i < clips.size(); i++) {
		float clipEnd = clips[i].startBeat + clips[i].lengthBeats;
		if (clipEnd > end)
			end = clipEnd;
	}
	if (lengthBars > 0 && beatsPerBar > 0) {
		float marked = (float)lengthBars * (float)beatsPerBar;
		if (marked > end)
			end = marked;
	}
	return end;
}

float
Song::Snap(float beat) const
{
	if (snapBeats <= 0)
		return beat < 0 ? 0 : beat;
	float grid = (float)snapBeats;
	float snapped = floorf(beat / grid + 0.5f) * grid;
	if (snapped < 0)
		snapped = 0;
	return snapped;
}

void
Song::CycleSnap()
{
	float bar = beatsPerBar > 0 ? (float)beatsPerBar : 4.f;
	if (snapBeats >= bar - 0.01f)
		snapBeats = 1.f;
	else if (fabsf(snapBeats - 1.f) < 0.01f)
		snapBeats = 0.f;
	else
		snapBeats = bar;
}

const char*
Song::SnapName() const
{
	if (snapBeats <= 0.001f)
		return "Off";
	float bar = beatsPerBar > 0 ? (float)beatsPerBar : 4.f;
	if (fabsf(snapBeats - bar) < 0.01f && bar > 1.5f)
		return "Bar";
	if (fabsf(snapBeats - 1.f) < 0.01f)
		return "Beat";
	if (fabsf(snapBeats - 0.5f) < 0.01f)
		return "1/8";
	if (fabsf(snapBeats - 0.25f) < 0.01f)
		return "1/16";
	if (fabsf(snapBeats - 0.125f) < 0.01f)
		return "1/32";
	if (fabsf(snapBeats - 0.0625f) < 0.01f)
		return "1/64";
	if (fabsf(snapBeats - 0.03125f) < 0.01f)
		return "1/128";
	if (fabsf(snapBeats - (1.f / 3.f)) < 0.01f)
		return "1/3";
	if (fabsf(snapBeats - (1.f / 6.f)) < 0.01f)
		return "1/6";
	if (fabsf(snapBeats - (1.f / 12.f)) < 0.01f)
		return "1/12";
	if (fabsf(snapBeats - (1.f / 24.f)) < 0.01f)
		return "1/24";
	if (fabsf(snapBeats - 0.2f) < 0.01f)
		return "1/5";
	if (fabsf(snapBeats - 0.1f) < 0.01f)
		return "1/10";
	if (fabsf(snapBeats - 0.05f) < 0.01f)
		return "1/20";
	if (fabsf(snapBeats - (1.f / 7.f)) < 0.01f)
		return "1/7";
	if (fabsf(snapBeats - (1.f / 14.f)) < 0.01f)
		return "1/14";
	if (fabsf(snapBeats - (1.f / 28.f)) < 0.01f)
		return "1/28";
	return "Grid";
}

float
Song::AutoLaneHeight() const
{
	return showAuto ? 56.f : 0.f;
}

int
Song::LaneCount(int track) const
{
	if (!showAuto || track < 0 || track >= (int)tracks.size())
		return 0;
	int count = (int)tracks[(size_t)track].lanes.size();
	if (count < 1)
		count = 1;
	if (count > 2)
		count = 2;
	return count;
}

float
Song::TrackExtent(int index) const
{
	float extent = trackHeight + (float)LaneCount(index) * AutoLaneHeight();
	if (extent < 1.f)
		extent = 1.f;
	return extent;
}

float
Song::TrackTop(int index) const
{
	if (index < 0)
		index = 0;
	int last = (int)tracks.size();
	if (index > last)
		index = last;
	float y = rulerHeight;
	for (int i = 0; i < index; i++)
		y += TrackExtent(i);
	return y;
}

int
Song::TrackAt(float y) const
{
	if (y < rulerHeight)
		return -1;
	float cursor = rulerHeight;
	for (int i = 0; i < (int)tracks.size(); i++) {
		float next = cursor + TrackExtent(i);
		if (y < next)
			return i;
		cursor = next;
	}
	return -1;
}

AutoLane
Song::LaneSpec(int track, int lane) const
{
	AutoLane spec;
	if (track < 0 || track >= (int)tracks.size() || lane < 0)
		return spec;
	const Track& row = tracks[(size_t)track];
	if (lane >= (int)row.lanes.size())
		return spec;
	return row.lanes[(size_t)lane];
}

int
Song::LaneIndex(int track, const AutoLane& lane) const
{
	if (track < 0 || track >= (int)tracks.size())
		return -1;
	const Track& row = tracks[(size_t)track];
	if (row.lanes.empty())
		return lane.kind == 0 ? 0 : -1;
	int count = (int)row.lanes.size();
	if (count > 2)
		count = 2;
	for (int i = 0; i < count; i++) {
		if (row.lanes[(size_t)i].Same(lane))
			return i;
	}
	return -1;
}

bool
Song::LaneBounds(int track, int lane, float* top, float* bottom) const
{
	if (lane < 0 || lane >= LaneCount(track))
		return false;
	float y = TrackTop(track) + trackHeight + (float)lane * AutoLaneHeight();
	if (top != NULL)
		*top = y;
	if (bottom != NULL)
		*bottom = y + AutoLaneHeight() - 1.f;
	return true;
}

bool
Song::AutoLaneAt(float y, int* track, int* lane, float* top, float* bottom) const
{
	if (!showAuto || y < rulerHeight)
		return false;
	int index = TrackAt(y);
	if (index < 0)
		return false;
	int count = LaneCount(index);
	for (int i = 0; i < count; i++) {
		float laneTop = 0;
		float laneBottom = 0;
		if (!LaneBounds(index, i, &laneTop, &laneBottom))
			continue;
		if (y < laneTop || y > laneBottom)
			continue;
		if (track != NULL)
			*track = index;
		if (lane != NULL)
			*lane = i;
		if (top != NULL)
			*top = laneTop;
		if (bottom != NULL)
			*bottom = laneBottom;
		return true;
	}
	return false;
}

static float
manual_value(const Track& track, const AutoLane& lane)
{
	if (lane.kind == 1)
		return track.pan;
	if (lane.kind == 2) {
		int slot = lane.slot;
		int param = lane.param;
		if (slot < 0 || slot > 3)
			slot = 0;
		if (param < 0 || param > 2)
			param = 0;
		return track.knob[slot][param];
	}
	return track.fader;
}

float
Song::ValueAt(int track, const AutoLane& lane, float beat) const
{
	if (track < 0 || track >= (int)tracks.size())
		return lane.kind == 1 ? 0.f : (lane.kind == 0 ? 0.75f : 0.5f);
	std::vector<const AutoPoint*> points;
	for (size_t i = 0; i < autos.size(); i++) {
		const AutoPoint& point = autos[i];
		if (point.Matches(track, lane))
			points.push_back(&point);
	}
	if (points.empty())
		return manual_value(tracks[(size_t)track], lane);
	for (size_t i = 1; i < points.size(); i++) {
		const AutoPoint* held = points[i];
		size_t j = i;
		while (j > 0 && points[j - 1]->beat > held->beat) {
			points[j] = points[j - 1];
			j--;
		}
		points[j] = held;
	}
	if (beat <= points[0]->beat)
		return points[0]->value;
	if (beat >= points[points.size() - 1]->beat)
		return points[points.size() - 1]->value;
	for (size_t i = 1; i < points.size(); i++) {
		if (beat > points[i]->beat)
			continue;
		float span = points[i]->beat - points[i - 1]->beat;
		float t = span <= 0.001f ? 0.f : (beat - points[i - 1]->beat) / span;
		return points[i - 1]->value + t * (points[i]->value - points[i - 1]->value);
	}
	return points[points.size() - 1]->value;
}

float
Song::VolumeAt(int track, float beat) const
{
	AutoLane lane;
	return ValueAt(track, lane, beat);
}

const char*
Song::LaneLabel(int track, const AutoLane& lane, char* buf, int size) const
{
	if (buf == NULL || size < 2)
		return "";
	if (lane.kind == 1) {
		snprintf(buf, (size_t)size, "Pan");
		return buf;
	}
	if (lane.kind != 2) {
		snprintf(buf, (size_t)size, "Volume");
		return buf;
	}
	const char* plug = "Plugin";
	const char* param = NULL;
	if (track >= 0 && track < (int)tracks.size()
		&& lane.slot >= 0 && lane.slot < 4) {
		const Track& row = tracks[(size_t)track];
		if (row.insert[lane.slot].Length() > 0)
			plug = row.insert[lane.slot].String();
		const Effect* effect = FindEffect(row.insert[lane.slot].String());
		if (effect != NULL && lane.param >= 0 && lane.param < 8
			&& effect->paramName[lane.param].Length() > 0)
			param = effect->paramName[lane.param].String();
	}
	if (param != NULL)
		snprintf(buf, (size_t)size, "%s - %s", plug, param);
	else
		snprintf(buf, (size_t)size, "%s", plug);
	return buf;
}

static AutoLane
next_lane(const Song& song, int track)
{
	AutoLane volume;
	AutoLane pan;
	pan.kind = 1;
	if (song.LaneIndex(track, volume) < 0)
		return volume;
	if (song.LaneIndex(track, pan) < 0)
		return pan;
	if (track >= 0 && track < (int)song.tracks.size()) {
		const Track& row = song.tracks[(size_t)track];
		for (int slot = 0; slot < 4; slot++) {
			if (row.insert[slot].Length() == 0)
				continue;
			int params = 3;
			const Effect* effect = song.FindEffect(row.insert[slot].String());
			if (effect != NULL && effect->paramCount > 0 && effect->paramCount < 3)
				params = effect->paramCount;
			for (int param = 0; param < params; param++) {
				AutoLane spec;
				spec.kind = 2;
				spec.slot = slot;
				spec.param = param;
				if (song.LaneIndex(track, spec) < 0)
					return spec;
			}
		}
	}
	return pan;
}

void
Song::SetLane(int track, int lane, const AutoLane& spec)
{
	if (track < 0 || track >= (int)tracks.size() || lane < 0 || lane > 1)
		return;
	Track& row = tracks[(size_t)track];
	if (row.lanes.empty())
		row.lanes.push_back(AutoLane());
	if (lane >= (int)row.lanes.size())
		return;
	for (int i = 0; i < (int)row.lanes.size() && i < 2; i++) {
		if (i != lane && row.lanes[(size_t)i].Same(spec))
			return;
	}
	row.lanes[(size_t)lane] = spec;
	fprintf(stderr, "ui: lane %d kind %d slot %d param %d\n",
		track, spec.kind, spec.slot, spec.param);
}

void
Song::AddLane(int track)
{
	if (track < 0 || track >= (int)tracks.size())
		return;
	Track& row = tracks[(size_t)track];
	if (row.lanes.empty())
		row.lanes.push_back(AutoLane());
	if ((int)row.lanes.size() >= 2)
		return;
	AutoLane spec = next_lane(*this, track);
	row.lanes.push_back(spec);
	fprintf(stderr, "ui: lane %d add kind %d slot %d param %d\n",
		track, spec.kind, spec.slot, spec.param);
}

void
Song::RemoveLane(int track, int lane)
{
	if (track < 0 || track >= (int)tracks.size())
		return;
	Track& row = tracks[(size_t)track];
	if ((int)row.lanes.size() < 2 || lane < 0 || lane >= (int)row.lanes.size())
		return;
	row.lanes.erase(row.lanes.begin() + lane);
	fprintf(stderr, "ui: lane %d remove %d\n", track, lane);
}

void
Song::RevealLane(int track, const AutoLane& spec)
{
	if (track < 0 || track >= (int)tracks.size())
		return;
	showAuto = true;
	Track& row = tracks[(size_t)track];
	if (row.lanes.empty())
		row.lanes.push_back(AutoLane());
	for (int i = 0; i < (int)row.lanes.size() && i < 2; i++) {
		if (row.lanes[(size_t)i].Same(spec))
			return;
	}
	if ((int)row.lanes.size() < 2) {
		row.lanes.push_back(spec);
		fprintf(stderr, "ui: lane %d show kind %d slot %d param %d\n",
			track, spec.kind, spec.slot, spec.param);
		return;
	}
	row.lanes[1] = spec;
	fprintf(stderr, "ui: lane %d show kind %d slot %d param %d\n",
		track, spec.kind, spec.slot, spec.param);
}

void
lane_format(const AutoLane& lane, float value, char* buf, int size)
{
	if (buf == NULL || size < 2)
		return;
	if (lane.kind == 1) {
		if (fabsf(value) < 0.02f)
			snprintf(buf, (size_t)size, "C");
		else if (value < 0.f)
			snprintf(buf, (size_t)size, "L %d",
				(int)(fabsf(value) * 100.f + 0.5f));
		else
			snprintf(buf, (size_t)size, "R %d",
				(int)(value * 100.f + 0.5f));
		return;
	}
	if (lane.kind == 2) {
		int percent = (int)(lane_clamp(value, 0.f, 1.f) * 100.f + 0.5f);
		snprintf(buf, (size_t)size, "%d%%", percent);
		return;
	}
	fader_format(value, buf, size);
}

int
Song::SplitAt(float beat)
{
	int made = 0;
	for (int i = (int)clips.size() - 1; i >= 0; i--) {
		Clip& clip = clips[i];
		float end = clip.startBeat + clip.lengthBeats;
		if (beat < clip.startBeat + 0.05f || beat > end - 0.05f)
			continue;
		Clip tail = clip;
		float headLen = beat - clip.startBeat;
		float wave = clip.waveBeats > 0 ? clip.waveBeats : clip.lengthBeats;
		clip.lengthBeats = headLen;
		if (clip.waveBeats > 0)
			clip.waveBeats = headLen < wave ? headLen : wave;
		tail.startBeat = beat;
		tail.lengthBeats = end - beat;
		tail.offsetBeats = clip.offsetBeats + headLen;
		float remain = wave - headLen;
		if (remain <= 0.001f)
			tail.waveBeats = 0;
		else if (remain >= tail.lengthBeats - 0.001f)
			tail.waveBeats = 0;
		else
			tail.waveBeats = remain;
		clips.insert(clips.begin() + i + 1, tail);
		if (selectedClip > i)
			selectedClip++;
		made++;
	}
	return made;
}

static const float kMinClip = 0.05f;

bool
Song::TrimStart(int index, float beat)
{
	if (index < 0 || index >= (int)clips.size())
		return false;
	Clip& clip = clips[index];
	float end = clip.startBeat + clip.lengthBeats;
	float start = Snap(beat);
	if (clip.sourceBeats > 0) {
		float earliest = clip.startBeat - clip.offsetBeats;
		if (start < earliest)
			start = earliest;
	}
	if (start < 0)
		start = 0;
	if (start > end - kMinClip)
		start = end - kMinClip;
	float delta = start - clip.startBeat;
	if (fabsf(delta) < 0.001f)
		return false;
	if (clip.sourceBeats > 0)
		clip.offsetBeats += delta;
	clip.lengthBeats -= delta;
	clip.startBeat = start;
	if (clip.waveBeats > 0) {
		clip.waveBeats -= delta;
		if (clip.waveBeats < 0)
			clip.waveBeats = 0;
	}
	return true;
}

bool
Song::TrimEnd(int index, float beat)
{
	if (index < 0 || index >= (int)clips.size())
		return false;
	Clip& clip = clips[index];
	float end = Snap(beat);
	float minEnd = clip.startBeat + kMinClip;
	if (end < minEnd)
		end = minEnd;
	if (clip.sourceBeats > 0) {
		float latest = clip.startBeat
			+ (clip.sourceBeats - clip.offsetBeats);
		if (end > latest)
			end = latest;
	}
	if (fabsf(end - (clip.startBeat + clip.lengthBeats)) < 0.001f)
		return false;
	clip.lengthBeats = end - clip.startBeat;
	if (clip.waveBeats > clip.lengthBeats)
		clip.waveBeats = clip.lengthBeats;
	return true;
}

bool
Song::MoveClip(int index, float startBeat)
{
	if (index < 0 || index >= (int)clips.size())
		return false;
	if (startBeat < 0)
		startBeat = 0;
	if (fabsf(clips[index].startBeat - startBeat) < 0.001f)
		return false;
	clips[index].startBeat = startBeat;
	return true;
}

int
Song::NextOnTrack(int index) const
{
	if (index < 0 || index >= (int)clips.size())
		return -1;
	const Clip& clip = clips[index];
	float end = clip.startBeat + clip.lengthBeats;
	int next = -1;
	float best = 0;
	for (int i = 0; i < (int)clips.size(); i++) {
		if (i == index)
			continue;
		const Clip& other = clips[i];
		if (other.track != clip.track)
			continue;
		if (other.startBeat + kMinClip < end)
			continue;
		if (next < 0 || other.startBeat < best) {
			best = other.startBeat;
			next = i;
		}
	}
	return next;
}

bool
Song::SpliceNext(int index)
{
	int next = NextOnTrack(index);
	if (next < 0)
		return false;
	int keep = index;
	Clip& head = clips[index];
	Clip& tail = clips[next];
	float headEnd = head.startBeat + head.lengthBeats;
	float tailEnd = tail.startBeat + tail.lengthBeats;
	float gap = tail.startBeat - headEnd;
	float headWave = head.waveBeats > 0 ? head.waveBeats : head.lengthBeats;
	bool sameAudio = head.peakId >= 0 && head.peakId == tail.peakId
		&& fabsf((head.offsetBeats + head.lengthBeats) - tail.offsetBeats)
			< kMinClip;
	head.lengthBeats = tailEnd - head.startBeat;
	if (sameAudio && gap < kMinClip) {
		float joined = headWave + (tail.waveBeats > 0
			? tail.waveBeats : tail.lengthBeats);
		if (joined >= head.lengthBeats - 0.001f)
			head.waveBeats = 0;
		else
			head.waveBeats = joined;
	} else {
		head.waveBeats = headWave;
	}
	clips.erase(clips.begin() + next);
	if (next < keep)
		keep--;
	selectedClip = keep;
	selectedTrack = clips[keep].track;
	return true;
}

int
Song::CloseGaps(int track)
{
	if (track < 0 || track >= (int)tracks.size())
		return 0;
	std::vector<int> order;
	for (int i = 0; i < (int)clips.size(); i++) {
		if (clips[i].track == track)
			order.push_back(i);
	}
	std::sort(order.begin(), order.end(),
		[this](int a, int b) {
			return clips[a].startBeat < clips[b].startBeat;
		});
	int moved = 0;
	for (size_t i = 1; i < order.size(); i++) {
		const Clip& prev = clips[order[i - 1]];
		Clip& clip = clips[order[i]];
		float end = prev.startBeat + prev.lengthBeats;
		if (clip.startBeat - end > kMinClip) {
			clip.startBeat = end;
			moved++;
		}
	}
	return moved;
}

int
Song::DuplicateClip(int index)
{
	if (index < 0 || index >= (int)clips.size())
		return -1;
	Clip copy = clips[index];
	copy.startBeat = clips[index].startBeat + clips[index].lengthBeats;
	clips.insert(clips.begin() + index + 1, copy);
	selectedClip = index + 1;
	selectedTrack = copy.track;
	return selectedClip;
}

float
Song::RegionBoundary(int track, float beat, bool forward) const
{
	bool found = false;
	float best = 0;
	for (size_t i = 0; i < clips.size(); i++) {
		if (track >= 0 && clips[i].track != track)
			continue;
		float edges[2];
		edges[0] = clips[i].startBeat;
		edges[1] = clips[i].startBeat + clips[i].lengthBeats;
		for (int e = 0; e < 2; e++) {
			float edge = edges[e];
			if (forward) {
				if (edge <= beat + 0.01f)
					continue;
				if (!found || edge < best) {
					best = edge;
					found = true;
				}
			} else if (edge < beat - 0.01f && (!found || edge > best)) {
				best = edge;
				found = true;
			}
		}
	}
	return found ? best : -1.f;
}

int
Song::ClipAt(int track, float beat) const
{
	for (int i = (int)clips.size() - 1; i >= 0; i--) {
		const Clip& clip = clips[i];
		if (clip.track != track)
			continue;
		if (beat >= clip.startBeat && beat < clip.startBeat + clip.lengthBeats)
			return i;
	}
	return -1;
}

const char*
Song::Clock() const
{
	float tempo = bpm > 1.f ? bpm : 120.f;
	if (clockMode == 1)
		return Bars();
	if (clockMode == 2) {
		int rate = sampleRate > 0 ? sampleRate : 48000;
		long long samples = (long long)(playhead * 60.0 / tempo * (double)rate);
		if (samples < 0)
			samples = 0;
		snprintf(fClock, sizeof(fClock), "%lld", samples);
		return fClock;
	}
	if (clockMode == 3) {
		double seconds = playhead * 60.0 / tempo;
		if (seconds < 0)
			seconds = 0;
		int frame = (int)(seconds * 30.0 + 0.0001);
		int ff = frame % 30;
		int whole = frame / 30;
		snprintf(fClock, sizeof(fClock), "%02d:%02d:%02d:%02d",
			whole / 3600, (whole / 60) % 60, whole % 60, ff);
		return fClock;
	}
	float seconds = playhead * 60.f / tempo;
	int whole = (int)seconds;
	if (whole < 0)
		whole = 0;
	int frames = (int)((seconds - whole) * 100);
	if (frames > 99)
		frames = 99;
	if (frames < 0)
		frames = 0;
	snprintf(fClock, sizeof(fClock), "%02d:%02d:%02d",
		whole / 60, whole % 60, frames);
	return fClock;
}

const char*
Song::Bars() const
{
	int beat = (int)playhead;
	if (beat < 0)
		beat = 0;
	int bar = beat / beatsPerBar + 1;
	int inBar = beat % beatsPerBar + 1;
	int tick = (int)((playhead - floorf(playhead)) * 100);
	snprintf(fBars, sizeof(fBars), "%d.%d.%02d", bar, inBar, tick);
	return fBars;
}
