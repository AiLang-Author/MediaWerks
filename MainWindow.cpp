#include "MainWindow.h"

#include <Alert.h>
#include <AppDefs.h>
#include <Application.h>
#include <Entry.h>
#include <FilePanel.h>
#include <InterfaceDefs.h>
#include <Menu.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <Node.h>
#include <Path.h>
#include <Screen.h>
#include <cmath>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ArrangeView.h"
#include "Commands.h"
#include "Dialogs.h"
#include "Engine.h"
#include "FaderScale.h"
#include "Peaks.h"
#include "PluginHost.h"
#include "SetupWindows.h"
#include "InspectorView.h"
#include "MixerView.h"
#include "TrackListView.h"
#include "TransportView.h"
#include "Ui.h"

// 0 refused, 1 already a MIDI track, 2 an empty audio track was replaced.
// A route that still holds audio is left alone.
static int
prepare_midi_track(Track& track)
{
	int made = engine_ensure_midi_track(track.name.String());
	if (made == 0)
		return 0;
	track.midi = true;
	if (made == 2) {
		track.send[0] = "";
		track.send[1] = "";
		track.channels = 0;
	}
	return made;
}

class MainWindow::MixerWindow : public BWindow {
public:
	MixerWindow(BRect frame, MixerView* mixer, BWindow* main)
		:
		BWindow(frame, "Console", B_TITLED_WINDOW, B_ASYNCHRONOUS_CONTROLS),
		fMixer(mixer),
		fMain(main),
		fAllowQuit(false)
	{
		SetSizeLimits(320, 4096, 180, 4096);
		AddChild(mixer);
		mixer->MoveTo(0, 0);
		mixer->ResizeTo(Bounds().Width(), Bounds().Height());
	}

	void AllowQuit()
	{
		fAllowQuit = true;
	}

	void MessageReceived(BMessage* message)
	{
		if (message->what == kMsgInvalidate) {
			if (fMixer != NULL)
				fMixer->Invalidate();
			return;
		}
		if (message->what == kMsgMeters) {
			if (fMixer != NULL)
				fMixer->PumpMeters();
			return;
		}
		if (message->what == kMsgAttachMixer) {
			if (fMain != NULL)
				fMain->PostMessage(kMsgAttachMixer);
			return;
		}
		BWindow::MessageReceived(message);
	}

	bool QuitRequested()
	{
		if (fAllowQuit)
			return true;
		if (fMain != NULL)
			fMain->PostMessage(kMsgAttachMixer);
		return false;
	}

	void FrameResized(float newWidth, float newHeight)
	{
		if (fMixer != NULL)
			fMixer->ResizeTo(newWidth, newHeight);
		BWindow::FrameResized(newWidth, newHeight);
	}

private:
	MixerView*	fMixer;
	BWindow*	fMain;
	bool		fAllowQuit;
};

class SplitterView : public BView {
public:
	SplitterView(Studio* studio)
		:
		BView(BRect(0, 0, 10, 6), "split", B_FOLLOW_NONE, B_WILL_DRAW),
		fStudio(studio),
		fStart(0),
		fOrigin(0)
	{
		SetViewColor(ui_rgb(46, 46, 54));
	}

	void MouseDown(BPoint where)
	{
		SetMouseEventMask(B_POINTER_EVENTS);
		fStart = fStudio->MixerHeight();
		fOrigin = ConvertToScreen(where).y;
		fStudio->GetDrag().kind = kDragSplit;
		fStudio->GetDrag().moved = true;
	}

	void MouseMoved(BPoint where, uint32 transit, const BMessage* message)
	{
		(void)transit;
		(void)message;
		if (fStudio->GetDrag().kind != kDragSplit)
			return;
		float y = ConvertToScreen(where).y;
		fStudio->SetMixerHeight(fStart + (fOrigin - y));
	}

	void MouseUp(BPoint where)
	{
		fStudio->EndDrag(ConvertToScreen(where));
	}

	void Draw(BRect updateRect)
	{
		(void)updateRect;
		SetHighColor(ui_rgb(90, 90, 100));
		float y = Bounds().Height() / 2.f;
		StrokeLine(BPoint(12, y), BPoint(Bounds().Width() - 12, y));
	}

private:
	Studio*	fStudio;
	float	fStart;
	float	fOrigin;
};

// command is the prototype behavior. action is Ardour's action name.
// Unwired items use kMsgMenuAction and do not touch the song.
static BMenuItem*
add_action(BMenu* menu, const char* label, const char* action, uint32 command,
	char shortcut = 0, uint32 modifiers = B_COMMAND_KEY)
{
	BMessage* message = new BMessage(command);
	message->AddString("action", action);
	BMenuItem* item = new BMenuItem(label, message, shortcut, modifiers);
	menu->AddItem(item);
	return item;
}

static void
set_menu_targets(BMenu* menu, BHandler* target)
{
	menu->SetTargetForItems(target);
	for (int32 i = 0; i < menu->CountItems(); i++) {
		BMenu* sub = menu->SubmenuAt(i);
		if (sub != NULL)
			set_menu_targets(sub, target);
	}
}

static BString
parent_folder(const BString& folder)
{
	BPath path(folder.String());
	BPath parent;
	if (path.InitCheck() == B_OK && path.GetParent(&parent) == B_OK
		&& parent.Path() != NULL)
		return parent.Path();
	return folder;
}

static int
clamp_int(int value, int low, int high)
{
	if (value < low)
		return low;
	if (value > high)
		return high;
	return value;
}

static bool
allowed_rate(int rate)
{
	return rate == 44100 || rate == 48000 || rate == 88200 || rate == 96000;
}

static bool
allowed_block(int block)
{
	return block == 64 || block == 128 || block == 256 || block == 512
		|| block == 1024;
}

static void
read_routes(BMessage* message, const char* nameKey, const char* stereoKey,
	const char* leftKey, const char* rightKey, int maxColumn,
	std::vector<IoRow>* rows)
{
	rows->clear();
	const char* name = NULL;
	for (int32 i = 0; message->FindString(nameKey, i, &name) == B_OK; i++) {
		IoRow row;
		row.name = name != NULL ? name : "";
		bool stereo = false;
		int32 left = -1;
		int32 right = -1;
		message->FindBool(stereoKey, i, &stereo);
		message->FindInt32(leftKey, i, &left);
		message->FindInt32(rightKey, i, &right);
		row.stereo = stereo;
		row.left = (int)left;
		row.right = stereo ? (int)right : -1;
		if (row.left < -1 || row.left > maxColumn)
			row.left = -1;
		if (row.right < -1 || row.right > maxColumn)
			row.right = -1;
		if (row.name.Length() == 0)
			row.name = stereo ? "Stereo" : "Mono";
		rows->push_back(row);
	}
}

static void
read_devices(BMessage* message, std::vector<MidiDevice>* devices)
{
	devices->clear();
	const char* name = NULL;
	for (int32 i = 0; message->FindString("d_name", i, &name) == B_OK; i++) {
		MidiDevice device;
		device.name = name != NULL && name[0] != '\0' ? name : "Device";
		const char* kind = NULL;
		const char* maker = NULL;
		message->FindString("d_kind", i, &kind);
		message->FindString("d_maker", i, &maker);
		device.kind = kind != NULL && kind[0] != '\0' ? kind : "Keyboard";
		if (device.kind != "Keyboard" && device.kind != "Instrument"
			&& device.kind != "Control Surface")
			device.kind = "Keyboard";
		device.manufacturer = maker != NULL ? maker : "";
		bool receive = true;
		bool send = true;
		message->FindBool("d_recv", i, &receive);
		message->FindBool("d_send", i, &send);
		device.receive = receive;
		device.send = send;
		int32 channels = 0xffff;
		if (message->FindInt32("d_chan", i, &channels) != B_OK)
			channels = 0xffff;
		device.channels = (uint16)clamp_int((int)channels, 0, 0xffff);
		bool value = false;
		message->FindBool("d_fa", i, &value);
		device.filterAftertouch = value;
		value = false;
		message->FindBool("d_fp", i, &value);
		device.filterProgram = value;
		value = false;
		message->FindBool("d_fb", i, &value);
		device.filterPitch = value;
		value = false;
		message->FindBool("d_fc", i, &value);
		device.filterControl = value;
		value = false;
		message->FindBool("d_def", i, &value);
		device.defaultInput = value;
		devices->push_back(device);
	}
	bool seen = false;
	for (size_t i = 0; i < devices->size(); i++) {
		if (!(*devices)[i].defaultInput)
			continue;
		if (seen)
			(*devices)[i].defaultInput = false;
		seen = true;
	}
}

class SessionRefFilter : public BRefFilter {
public:
	bool Filter(const entry_ref* ref, BNode* node, struct stat_beos* stat,
		const char* mimeType)
	{
		(void)stat;
		(void)mimeType;
		if (node != NULL && node->IsDirectory())
			return true;
		if (ref == NULL || ref->name == NULL)
			return false;
		size_t n = strlen(ref->name);
		return n > 7 && strcmp(ref->name + n - 7, ".ardour") == 0;
	}
};

MainWindow::MainWindow()
	:
	BWindow(BRect(40, 24, 1320, 704), "test - MediaWerks",
		B_TITLED_WINDOW, B_ASYNCHRONOUS_CONTROLS),
	fScrollX(0),
	fMixerHeight(230),
	fMixerOpen(true),
	fMixerDetached(false),
	fPlaying(false),
	fShowTips(true),
	fRunner(NULL),
	fPluginRunner(NULL),
	fMenu(NULL),
	fMixerItem(NULL),
	fTipsItem(NULL),
	fTransport(NULL),
	fTracks(NULL),
	fArrange(NULL),
	fInspector(NULL),
	fMixer(NULL),
	fMixerWindow(NULL),
	fSplit(NULL),
	fSessionName("test"),
	fSessionFolder("/data/sandboxes/ardour/home/live"),
	fDirty(false),
	fSuspendUndo(false),
	fCleanUndo(0),
	fCleanLost(false),
	fOpenPanel(NULL),
	fImportPanel(NULL),
	fNewDialog(NULL),
	fRecentDialog(NULL),
	fSaveAsDialog(NULL),
	fPromptDialog(NULL),
	fAddDialog(NULL),
	fPropertiesDialog(NULL),
	fSongDialog(NULL),
	fOptionsDialog(NULL),
	fMidiDialog(NULL),
	fMidiTrack(-1),
	fConnectionDialog(NULL),
	fHasClipboard(false),
	fPunchOn(false),
	fPunchStart(0),
	fPunchEnd(0)
{
	// BLooperList::AddLooper() already holds the lock for this thread.
	// A second Lock() is nested, and BWindow::Run() only unlocks once, so
	// the window thread blocks forever and never draws.
	if (!IsLocked())
		fprintf(stderr, "ardour-ui: window was not locked\n");

	BScreen screen;
	if (screen.IsValid()) {
		BRect desk = screen.Frame();
		float width = desk.Width() - 70;
		float height = desk.Height() - 96;
		if (width > 1320)
			width = 1320;
		if (height > 740)
			height = 740;
		if (width < 900)
			width = desk.Width() > 30 ? desk.Width() - 16 : 900;
		if (height < 520)
			height = desk.Height() > 40 ? desk.Height() - 36 : 520;
		ResizeTo(width, height);
		MoveTo(24, 28);
	}

	fMenu = new BMenuBar(BRect(0, 0, 100, 20), "menu");
	BuildMenus();
	AddChild(fMenu);

	fTransport = new TransportView(this);
	fTracks = new TrackListView(this);
	fArrange = new ArrangeView(this);
	fInspector = new InspectorView(this);
	fSplit = new SplitterView(this);
	fMixer = new MixerView(this);
	AddChild(fTransport);
	AddChild(fTracks);
	AddChild(fArrange);
	AddChild(fInspector);
	AddChild(fSplit);
	AddChild(fMixer);

	BMessage plug(kMsgPluginPump);
	fPluginRunner = new BMessageRunner(BMessenger(this), &plug, 40000);
	if (fPluginRunner->InitCheck() != B_OK) {
		delete fPluginRunner;
		fPluginRunner = NULL;
	}
}

MainWindow::~MainWindow()
{
	plugin_editors_shutdown();
	delete fPluginRunner;
	fPluginRunner = NULL;
	delete fRunner;
	fRunner = NULL;
	delete fOpenPanel;
	delete fImportPanel;
}

static bool
snap_action(const char* action, const Song& song, float* out)
{
	if (action == NULL || out == NULL)
		return false;
	float bar = song.beatsPerBar > 0 ? (float)song.beatsPerBar : 4.f;
	if (strcmp(action, "grid-type-none") == 0)
		*out = 0;
	else if (strcmp(action, "grid-type-bar") == 0)
		*out = bar;
	else if (strcmp(action, "grid-type-beat") == 0)
		*out = 1.f;
	else if (strcmp(action, "grid-type-halves") == 0)
		*out = 0.5f;
	else if (strcmp(action, "grid-type-quarters") == 0)
		*out = 0.25f;
	else if (strcmp(action, "grid-type-eighths") == 0)
		*out = 0.125f;
	else if (strcmp(action, "grid-type-asixteenthbeat") == 0)
		*out = 0.0625f;
	else if (strcmp(action, "grid-type-thirtyseconds") == 0)
		*out = 0.03125f;
	else if (strcmp(action, "grid-type-thirds") == 0)
		*out = 1.f / 3.f;
	else if (strcmp(action, "grid-type-sixths") == 0)
		*out = 1.f / 6.f;
	else if (strcmp(action, "grid-type-twelfths") == 0)
		*out = 1.f / 12.f;
	else if (strcmp(action, "grid-type-twentyfourths") == 0)
		*out = 1.f / 24.f;
	else if (strcmp(action, "grid-type-fifths") == 0)
		*out = 0.2f;
	else if (strcmp(action, "grid-type-tenths") == 0)
		*out = 0.1f;
	else if (strcmp(action, "grid-type-twentieths") == 0)
		*out = 0.05f;
	else if (strcmp(action, "grid-type-sevenths") == 0)
		*out = 1.f / 7.f;
	else if (strcmp(action, "grid-type-fourteenths") == 0)
		*out = 1.f / 14.f;
	else if (strcmp(action, "grid-type-twentyeighths") == 0)
		*out = 1.f / 28.f;
	else if (strcmp(action, "grid-type-timecode") == 0
		|| strcmp(action, "grid-type-minsec") == 0
		|| strcmp(action, "grid-type-cdframe") == 0) {
		float bpm = song.bpm > 1.f ? song.bpm : 120.f;
		if (strcmp(action, "grid-type-timecode") == 0) {
			*out = bpm / 60.f / 30.f;
			fprintf(stderr, "arrange: clock timecode\n");
		} else if (strcmp(action, "grid-type-minsec") == 0) {
			*out = bpm / 60.f;
			fprintf(stderr, "arrange: clock minsec\n");
		} else {
			*out = bpm / 60.f / 75.f;
			fprintf(stderr, "arrange: clock cdframe\n");
		}
	} else if (strcmp(action, "set-global-quantization-1-bar") == 0)
		*out = bar;
	else if (strcmp(action, "set-global-quantization-quarter-note") == 0)
		*out = 1.f;
	else if (strcmp(action, "set-global-quantization-eighth-note") == 0)
		*out = 0.5f;
	else if (strcmp(action, "set-global-quantization-sixteenth-note") == 0)
		*out = 0.25f;
	else if (strcmp(action, "set-global-quantization-thirtysecond-note") == 0)
		*out = 0.125f;
	else if (strcmp(action, "set-global-quantization-sixtyfourth-note") == 0)
		*out = 0.0625f;
	else if (strcmp(action, "set-global-quantization-onetwentyeighth-note") == 0)
		*out = 0.03125f;
	else
		return false;
	return true;
}

static void
start_roll_runner(MainWindow* window, BMessageRunner** runner, bool* playing,
	TransportView* transport, Song& song)
{
	*playing = true;
	plugin_sync_transport(true, song);
	if (*runner == NULL) {
		BMessage tick(kMsgTick);
		*runner = new BMessageRunner(BMessenger(window), &tick, 50000);
		if ((*runner)->InitCheck() != B_OK) {
			delete *runner;
			*runner = NULL;
			*playing = false;
		}
	}
	if (transport != NULL)
		transport->InvalidateRoll();
}

static void
reload_marks(Song& song)
{
	song.marks.clear();
	if (!engine_ok())
		return;
	int count = engine_mark_count();
	for (int i = 0; i < count; i++) {
		EngineMark item;
		if (!engine_mark(i, &item))
			continue;
		Mark mark;
		mark.name = item.name;
		mark.beat = item.beat;
		song.marks.push_back(mark);
	}
}

static float
grid_at(const Song& song, int index)
{
	float bar = song.beatsPerBar > 0 ? (float)song.beatsPerBar : 4.f;
	static const float kFine[] = {
		1.f, 0.5f, 0.25f, 0.125f, 0.0625f, 0.03125f,
		1.f / 3.f, 1.f / 6.f, 1.f / 12.f, 1.f / 24.f,
		0.2f, 0.1f, 0.05f,
		1.f / 7.f, 1.f / 14.f, 1.f / 28.f
	};
	const int count = (int)(sizeof(kFine) / sizeof(kFine[0]));
	if (index <= 0)
		return 0;
	if (index == 1)
		return bar;
	int fine = index - 2;
	if (fine < 0 || fine >= count)
		return bar;
	return kFine[fine];
}

static int
grid_index(const Song& song)
{
	float bar = song.beatsPerBar > 0 ? (float)song.beatsPerBar : 4.f;
	if (song.snapBeats <= 0.001f)
		return 0;
	if (fabsf(song.snapBeats - bar) < 0.01f)
		return 1;
	for (int i = 2; i < 18; i++) {
		if (fabsf(song.snapBeats - grid_at(song, i)) < 0.01f)
			return i;
	}
	return 1;
}

static int
neighbor_clip(const Song& song, int index, bool next)
{
	if (index < 0 || index >= (int)song.clips.size())
		return -1;
	const Clip& clip = song.clips[(size_t)index];
	float mine = clip.startBeat + clip.lengthBeats;
	int best = -1;
	float bestAt = 0;
	for (int i = 0; i < (int)song.clips.size(); i++) {
		if (i == index || song.clips[(size_t)i].track != clip.track)
			continue;
		const Clip& other = song.clips[(size_t)i];
		float end = other.startBeat + other.lengthBeats;
		if (next) {
			if (other.startBeat < mine - 0.01f)
				continue;
			if (best < 0 || other.startBeat < bestAt) {
				best = i;
				bestAt = other.startBeat;
			}
		} else if (end <= clip.startBeat + 0.01f
			&& (best < 0 || end > bestAt)) {
			best = i;
			bestAt = end;
		}
	}
	return best;
}

static bool
trim_clip_to(Song& song, int index, float start, float end)
{
	if (index < 0 || index >= (int)song.clips.size())
		return false;
	if (start > end) {
		float swap = start;
		start = end;
		end = swap;
	}
	const Clip& clip = song.clips[(size_t)index];
	float clipEnd = clip.startBeat + clip.lengthBeats;
	if (clipEnd <= start + 0.001f || clip.startBeat >= end - 0.001f)
		return false;
	bool changed = false;
	if (clip.startBeat < start - 0.001f)
		changed = song.TrimStart(index, start) || changed;
	clipEnd = song.clips[(size_t)index].startBeat
		+ song.clips[(size_t)index].lengthBeats;
	if (clipEnd > end + 0.001f)
		changed = song.TrimEnd(index, end) || changed;
	return changed;
}

void
MainWindow::ToggleRecordArm()
{
	int index = fSong.selectedTrack;
	if (index < 0 || index >= (int)fSong.tracks.size())
		return;
	Track& track = fSong.tracks[(size_t)index];
	track.rec = !track.rec;
	if (!engine_set_rec(track.name.String(), track.rec ? 1 : 0))
		track.rec = !track.rec;
	InvalidateSong();
}

void
MainWindow::SetEditRange(float start, float end)
{
	if (start > end) {
		float swap = start;
		start = end;
		end = swap;
	}
	if (end - start < 0.01f)
		return;
	fSong.rangeOn = true;
	fSong.rangeStart = start;
	fSong.rangeEnd = end;
	fprintf(stderr, "ui: range %.2f %.2f\n", start, end);
	InvalidateArrange();
}

void
MainWindow::ApplyPunch(double start, double end, int on)
{
	if (end < start) {
		double swap = start;
		start = end;
		end = swap;
	}
	if (on && end - start < 0.05)
		return;
	if (!engine_set_punch(start, end, on))
		return;
	fPunchOn = on != 0;
	if (on) {
		fPunchStart = (float)start;
		fPunchEnd = (float)end;
	}
}

int
MainWindow::FirstClipBetween(float start, float end, bool inside) const
{
	if (start > end) {
		float swap = start;
		start = end;
		end = swap;
	}
	int track = fSong.selectedTrack;
	for (int i = 0; i < (int)fSong.clips.size(); i++) {
		const Clip& clip = fSong.clips[(size_t)i];
		if (track >= 0 && clip.track != track)
			continue;
		float clipEnd = clip.startBeat + clip.lengthBeats;
		bool hit = inside
			? clip.startBeat >= start - 0.001f && clipEnd <= end + 0.001f
			: clipEnd > start + 0.001f && clip.startBeat < end - 0.001f;
		if (hit)
			return i;
	}
	if (track < 0)
		return -1;
	for (int i = 0; i < (int)fSong.clips.size(); i++) {
		const Clip& clip = fSong.clips[(size_t)i];
		float clipEnd = clip.startBeat + clip.lengthBeats;
		bool hit = inside
			? clip.startBeat >= start - 0.001f && clipEnd <= end + 0.001f
			: clipEnd > start + 0.001f && clip.startBeat < end - 0.001f;
		if (hit)
			return i;
	}
	return -1;
}

void
MainWindow::MoveRangeEdge(bool startEdge, bool forward)
{
	if (!fSong.rangeOn)
		return;
	float edge = startEdge ? fSong.rangeStart : fSong.rangeEnd;
	float next = fSong.RegionBoundary(fSong.selectedTrack, edge, forward);
	if (next < 0)
		return;
	if (startEdge)
		fSong.rangeStart = next;
	else
		fSong.rangeEnd = next;
	fprintf(stderr, "ui: range %.2f %.2f\n", fSong.rangeStart, fSong.rangeEnd);
	InvalidateArrange();
}

static bool
edit_span(const Song& song, float* start, float* end)
{
	if (!song.rangeOn || start == NULL || end == NULL)
		return false;
	float a = song.rangeStart;
	float b = song.rangeEnd;
	if (a > b) {
		float swap = a;
		a = b;
		b = swap;
	}
	if (b - a < 0.05f)
		return false;
	*start = a;
	*end = b;
	return true;
}

static const char*
selected_track_name(const Song& song)
{
	if (song.selectedTrack < 0 || song.selectedTrack >= (int)song.tracks.size())
		return NULL;
	return song.tracks[(size_t)song.selectedTrack].name.String();
}

static void
select_track_index(Song& song, int index)
{
	if (index < 0 || index >= (int)song.tracks.size())
		return;
	song.selectedTrack = index;
	song.selectedClip = -1;
	for (int clip = 0; clip < (int)song.clips.size(); clip++) {
		if (song.clips[(size_t)clip].track != index)
			continue;
		song.selectedClip = clip;
		break;
	}
}

static void
select_message_track(Song& song, BMessage* message)
{
	if (message == NULL)
		return;
	int32 index = -1;
	if (message->FindInt32("track", &index) == B_OK) {
		select_track_index(song, (int)index);
		return;
	}
	const char* name = message->FindString("track");
	if (name == NULL || name[0] == '\0')
		return;
	for (int i = 0; i < (int)song.tracks.size(); i++) {
		if (song.tracks[(size_t)i].name != name)
			continue;
		select_track_index(song, i);
		return;
	}
}

static void
set_clock_mode(Song& song, const char* mode)
{
	if (mode == NULL)
		return;
	if (strcmp(mode, "bbt") == 0)
		song.clockMode = 1;
	else if (strcmp(mode, "samples") == 0)
		song.clockMode = 2;
	else if (strcmp(mode, "timecode") == 0)
		song.clockMode = 3;
	else
		song.clockMode = 0;
	fprintf(stderr, "ui: clock %s\n", mode);
}

void
MainWindow::HandleMenuAction(const char* action, BMessage* message)
{
	if (action == NULL)
		return;
	if (message == NULL)
		message = CurrentMessage();
	select_message_track(fSong, message);
	if (message != NULL) {
		const char* track = message->FindString("track");
		int32 trackIndex = -1;
		bool haveIndex = message->FindInt32("track", &trackIndex) == B_OK;
		const char* given = message->FindString("name");
		float beat = -1.f;
		bool haveBeat = message->FindFloat("beat", &beat) == B_OK;
		if ((track != NULL && track[0] != '\0') || haveIndex
			|| (given != NULL && given[0] != '\0') || haveBeat) {
			fprintf(stderr,
				"ui: mact %s track [%s] index %d name [%s] beat %.2f\n",
				action, track != NULL ? track : "",
				haveIndex ? (int)trackIndex : -1,
				given != NULL ? given : "", haveBeat ? beat : -1.f);
		}
	}
	if (strcmp(action, "toggle-session-options-editor") == 0) {
		fprintf(stderr, "ui: properties\n");
		PostMessage(kMsgProperties);
		return;
	}
	if (strcmp(action, "toggle-tool-tips") == 0) {
		fShowTips = !fShowTips;
		if (fTipsItem != NULL)
			fTipsItem->SetMarked(fShowTips);
		if (fTransport != NULL)
			fTransport->SetTipsEnabled(fShowTips);
		fprintf(stderr, "ui: tool tips %s\n", fShowTips ? "on" : "off");
		return;
	}
	if (strcmp(action, "OpenVideo") == 0) {
		fprintf(stderr, "engine: video none\n");
		BAlert* alert = new BAlert("Video", "This build has no video monitor.",
			"OK");
		alert->Show();
		return;
	}
	if (strcmp(action, "QuickExport") == 0 || strcmp(action, "ExportAudio") == 0
		|| strcmp(action, "export-mixdown") == 0 || strcmp(action, "StemExport") == 0
		|| strcmp(action, "export-stems") == 0) {
		int mode = (strcmp(action, "StemExport") == 0
			|| strcmp(action, "export-stems") == 0) ? 2 : 0;
		char path[512];
		engine_export(mode, NULL, path, (int)sizeof(path));
		return;
	}
	if (strcmp(action, "ToggleClick") == 0) {
		engine_click_toggle();
		return;
	}
	if (strcmp(action, "TogglePunch") == 0 || strcmp(action, "TogglePunchIn") == 0
		|| strcmp(action, "TogglePunchOut") == 0) {
		int on = 1;
		if (strcmp(action, "TogglePunch") == 0)
			on = fPunchOn ? 0 : 1;
		double start = 0;
		double end = 4;
		if (fSong.rangeOn) {
			start = fSong.rangeStart;
			end = fSong.rangeEnd;
		} else if (fPunchEnd > fPunchStart + 0.05f) {
			start = fPunchStart;
			end = fPunchEnd;
		}
		ApplyPunch(start, end, on);
		return;
	}
	if (strcmp(action, "set-punch-from-edit-range") == 0) {
		if (!fSong.rangeOn)
			return;
		ApplyPunch(fSong.rangeStart, fSong.rangeEnd, 1);
		return;
	}
	if (strcmp(action, "set-punch-from-region") == 0) {
		int index = fSong.selectedClip;
		if (index < 0 || index >= (int)fSong.clips.size())
			return;
		const Clip& clip = fSong.clips[(size_t)index];
		ApplyPunch(clip.startBeat, clip.startBeat + clip.lengthBeats, 1);
		return;
	}
	if (strcmp(action, "PlaySelection") == 0) {
		double start = fSong.playhead;
		double end = start + 1.0;
		if (fSong.rangeOn) {
			start = fSong.rangeStart;
			end = fSong.rangeEnd;
		} else if (fSong.selectedClip >= 0
			&& fSong.selectedClip < (int)fSong.clips.size()) {
			const Clip& clip = fSong.clips[(size_t)fSong.selectedClip];
			if (clip.lengthBeats > 0.05f && clip.lengthBeats <= 8.f) {
				start = clip.startBeat;
				end = clip.startBeat + clip.lengthBeats;
			}
		}
		if (engine_play_range(start, end))
			start_roll_runner(this, &fRunner, &fPlaying, fTransport, fSong);
		return;
	}
	if (strcmp(action, "play-selected-regions") == 0) {
		int index = fSong.selectedClip;
		if (index < 0 || index >= (int)fSong.clips.size())
			return;
		const Clip& clip = fSong.clips[(size_t)index];
		if (clip.lengthBeats < 0.05f)
			return;
		if (engine_play_range(clip.startBeat,
			clip.startBeat + clip.lengthBeats))
			start_roll_runner(this, &fRunner, &fPlaying, fTransport, fSong);
		return;
	}
	if (strcmp(action, "Loop") == 0) {
		if (!fSong.loop || fSong.loopEnd <= fSong.loopStart + 0.05f)
			return;
		ApplyLoop();
		if (engine_play_range(fSong.loopStart, fSong.loopEnd))
			start_roll_runner(this, &fRunner, &fPlaying, fTransport, fSong);
		return;
	}
	if (strcmp(action, "record-roll") == 0) {
		bool armed = false;
		for (size_t i = 0; i < fSong.tracks.size(); i++) {
			if (fSong.tracks[i].rec)
				armed = true;
		}
		if (!armed) {
			int index = fSong.selectedTrack;
			if (index >= 0 && index < (int)fSong.tracks.size()
				&& !fSong.tracks[(size_t)index].midi
				&& !fSong.tracks[(size_t)index].bus) {
				Track& track = fSong.tracks[(size_t)index];
				track.rec = true;
				if (!engine_set_rec(track.name.String(), 1))
					track.rec = false;
				armed = track.rec;
			}
		}
		if (!armed || !engine_begin_record())
			return;
		start_roll_runner(this, &fRunner, &fPlaying, fTransport, fSong);
		InvalidateSong();
		return;
	}
	if (strcmp(action, "toggle-audio-connection-manager") == 0) {
		if (fConnectionDialog != NULL) {
			fConnectionDialog->PostMessage(B_QUIT_REQUESTED);
			return;
		}
		fConnectionDialog = show_connection_matrix(BMessenger(this), Frame());
		return;
	}
	if (strcmp(action, "show-touched-automation") == 0
		|| strcmp(action, "toggle-all-existing-automation") == 0) {
		fSong.showAuto = !fSong.showAuto;
		fprintf(stderr, "ui: automation %s\n", fSong.showAuto ? "on" : "off");
		InvalidateSong();
		return;
	}
	if (strcmp(action, "new-midi-track") == 0) {
		if (fPlaying)
			Stop();
		if (!engine_add_midi_track("MIDI", 1, 3, NULL))
			return;
		LoadArrangement();
		for (int i = 0; i < (int)fSong.tracks.size(); i++) {
			if (fSong.tracks[(size_t)i].midi)
				fSong.selectedTrack = i;
		}
		InvalidateSong();
		return;
	}
	if (strcmp(action, "paint-clip") == 0) {
		int track = fSong.selectedTrack;
		if (track < 0)
			track = 0;
		PaintClip(track, fSong.Snap(fSong.playhead));
		return;
	}
	if (strcmp(action, "auto-point") == 0
		|| strcmp(action, "auto-point-pan") == 0
		|| strcmp(action, "auto-point-plugin") == 0) {
		int track = fSong.selectedTrack;
		if (track < 0 || track >= (int)fSong.tracks.size())
			return;
		int kind = 0;
		if (strcmp(action, "auto-point-pan") == 0)
			kind = 1;
		else if (strcmp(action, "auto-point-plugin") == 0)
			kind = 2;
		int count = 0;
		for (size_t i = 0; i < fSong.autos.size(); i++) {
			if (fSong.autos[i].track == track && fSong.autos[i].kind == kind)
				count++;
		}
		float beat = 1.f + (float)count * 4.f;
		float value = count == 0 ? 0.85f : 0.4f;
		if (kind == 1)
			value = value * 2.f - 1.f;
		fSong.showAuto = true;
		AddAutoPoint(track, beat, value, kind);
		return;
	}
	if (strcmp(action, "reverse-region") == 0 || strcmp(action, "pitch-shift-region") == 0
		|| strcmp(action, "strip-region-silence") == 0
		|| strcmp(action, "loudness-analyze-region") == 0
		|| strcmp(action, "spectral-analyze-region") == 0
		|| strcmp(action, "editor-analyze-loudness") == 0
		|| strcmp(action, "editor-analyze-spectrum") == 0
		|| strcmp(action, "LoudnessAssistant") == 0
		|| strcmp(action, "editor-loudness-assistant") == 0) {
		if (fSong.selectedClip < 0
			|| fSong.selectedClip >= (int)fSong.clips.size())
			return;
		Clip& clip = fSong.clips[(size_t)fSong.selectedClip];
		if (clip.regionId.Length() == 0)
			return;
		if (strcmp(action, "loudness-analyze-region") == 0
			|| strcmp(action, "spectral-analyze-region") == 0
			|| strcmp(action, "editor-analyze-loudness") == 0
			|| strcmp(action, "editor-analyze-spectrum") == 0
			|| strcmp(action, "LoudnessAssistant") == 0
			|| strcmp(action, "editor-loudness-assistant") == 0) {
			float lufs = 0;
			float hz = 0;
			fprintf(stderr, "ui: analyze %s\n", action);
			engine_loudness(clip.regionId.String(), &lufs, &hz);
			return;
		}
		if (strcmp(action, "strip-region-silence") == 0) {
			BString id = clip.regionId;
			if (!engine_strip_silence(id.String()))
				return;
			LoadArrangement();
			for (int i = 0; i < (int)fSong.clips.size(); i++) {
				if (fSong.clips[(size_t)i].regionId != id)
					continue;
				fSong.selectedClip = i;
				fSong.selectedTrack = fSong.clips[(size_t)i].track;
				break;
			}
			SyncDirty();
			InvalidateSong();
			return;
		}
		Song before = fSong;
		EnginePlacement placed;
		float semis = strcmp(action, "pitch-shift-region") == 0 ? 1.f : 0.f;
		int reverse = strcmp(action, "reverse-region") == 0 ? 1 : 0;
		if (!engine_render_region(clip.regionId.String(), semis, reverse, &placed))
			return;
		clip.regionId = placed.id;
		clip.name = placed.name[0] != '\0' ? placed.name : "Audio";
		ui_strip_wav(clip.name);
		clip.lengthBeats = (float)placed.length_beats;
		clip.offsetBeats = 0;
		clip.sourceBeats = (float)placed.source_beats;
		clip.channels = placed.channels > 0 ? placed.channels : 1;
		clip.scaleAmplitude = 1.f;
		clip.peakId = peaks_load(placed.path[0],
			placed.path[1][0] != '\0' ? placed.path[1] : NULL);
		ApplyEdit(before);
		return;
	}
	if (strcmp(action, "transpose-region") == 0 || strcmp(action, "quantize-region") == 0
		|| strcmp(action, "legatize-region") == 0
		|| strcmp(action, "remove-overlap") == 0) {
		int track = fSong.selectedTrack;
		if (fSong.selectedClip >= 0 && fSong.selectedClip < (int)fSong.clips.size()) {
			int clipTrack = fSong.clips[(size_t)fSong.selectedClip].track;
			if (clipTrack >= 0 && clipTrack < (int)fSong.tracks.size()
				&& fSong.tracks[(size_t)clipTrack].midi)
				track = clipTrack;
		}
		if (track < 0 || track >= (int)fSong.tracks.size()
			|| !fSong.tracks[(size_t)track].midi) {
			fprintf(stderr, "engine: midi refused\n");
			return;
		}
		int op = 0;
		float amount = 1.f;
		if (strcmp(action, "quantize-region") == 0) {
			op = 1;
			amount = fSong.snapBeats > 0.01f ? fSong.snapBeats : 1.f;
		} else if (strcmp(action, "legatize-region") == 0)
			op = 2;
		else if (strcmp(action, "remove-overlap") == 0)
			op = 3;
		if (!engine_edit_midi(fSong.tracks[(size_t)track].name.String(), op, amount))
			return;
		for (size_t i = fSong.notes.size(); i > 0; i--) {
			if (fSong.notes[i - 1].track == track)
				fSong.notes.erase(fSong.notes.begin() + (int)(i - 1));
		}
		int notes = engine_note_count();
		for (int i = 0; i < notes; i++) {
			EngineNote item;
			if (!engine_note(i, &item) || item.track != track)
				continue;
			MidiNote note;
			note.track = item.track;
			note.pitch = item.pitch;
			note.startBeat = item.start;
			note.lengthBeats = item.length;
			note.velocity = item.velocity;
			fSong.notes.push_back(note);
		}
		NoteDirty();
		InvalidateSong();
		return;
	}
	if (strcmp(action, "nudge-playhead-forward") == 0) {
		Nudge(1);
		return;
	}
	if (strcmp(action, "nudge-playhead-backward") == 0) {
		Nudge(-1);
		return;
	}
	if (strcmp(action, "add-location-from-playhead") == 0) {
		if (!engine_add_mark())
			return;
		reload_marks(fSong);
		fprintf(stderr, "ui: marks %d\n", (int)fSong.marks.size());
		InvalidateSong();
		return;
	}
	if (strcmp(action, "remove-location-from-playhead") == 0) {
		engine_remove_mark();
		reload_marks(fSong);
		fprintf(stderr, "ui: marks %d\n", (int)fSong.marks.size());
		InvalidateSong();
		return;
	}
	if (strcmp(action, "toggle-location-at-playhead") == 0) {
		if (engine_remove_mark() == 0)
			engine_add_mark();
		reload_marks(fSong);
		fprintf(stderr, "ui: marks %d\n", (int)fSong.marks.size());
		InvalidateSong();
		return;
	}
	if (strncmp(action, "goto-mark-", 10) == 0) {
		float beat = 0;
		if (!engine_goto_mark(atoi(action + 10), &beat))
			return;
		SetPlayhead(beat, false);
		return;
	}
	if (strcmp(action, "jump-forward-to-mark") == 0
		|| strcmp(action, "jump-backward-to-mark") == 0) {
		float beat = 0;
		int direction = strcmp(action, "jump-forward-to-mark") == 0 ? 1 : -1;
		if (!engine_jump_mark(direction, &beat))
			return;
		SetPlayhead(beat, false);
		return;
	}
	if (strcmp(action, "playhead-forward-to-grid") == 0
		|| strcmp(action, "playhead-backward-to-grid") == 0) {
		float grid = fSong.snapBeats > 0 ? (float)fSong.snapBeats : 1.f;
		float beat = fSong.playhead;
		bool forward = strcmp(action, "playhead-forward-to-grid") == 0;
		if (forward)
			beat = ceilf((beat + 0.001f) / grid) * grid;
		else {
			beat = floorf((beat - 0.001f) / grid) * grid;
			if (beat < 0)
				beat = 0;
		}
		SetPlayhead(beat);
		return;
	}
	if (strcmp(action, "jump-to-loop-start") == 0) {
		SetPlayhead(fSong.loopStart < 0 ? 0 : fSong.loopStart);
		return;
	}
	if (strcmp(action, "jump-to-loop-end") == 0) {
		SetPlayhead(fSong.loopEnd < 0 ? 0 : fSong.loopEnd);
		return;
	}
	if (strcmp(action, "GotoEnd") == 0) {
		GoToEnd();
		return;
	}
	if (strcmp(action, "Forward") == 0) {
		Seek(1);
		return;
	}
	if (strcmp(action, "select-next-route") == 0) {
		if (fSong.selectedTrack + 1 < (int)fSong.tracks.size())
			fSong.selectedTrack++;
		InvalidateSong();
		return;
	}
	if (strcmp(action, "select-prev-route") == 0) {
		if (fSong.selectedTrack > 0)
			fSong.selectedTrack--;
		InvalidateSong();
		return;
	}
	if (strcmp(action, "cycle-snap-mode") == 0) {
		fSong.CycleSnap();
		fprintf(stderr, "arrange: snap %.2f\n", fSong.snapBeats);
		InvalidateSong();
		return;
	}
	if (strcmp(action, "prev-grid-choice") == 0
		|| strcmp(action, "next-grid-choice") == 0) {
		int index = grid_index(fSong);
		if (strcmp(action, "next-grid-choice") == 0) {
			if (index < 17)
				index++;
		} else if (index > 0) {
			index--;
		}
		fSong.snapBeats = grid_at(fSong, index);
		fprintf(stderr, "arrange: snap %.2f\n", fSong.snapBeats);
		InvalidateSong();
		return;
	}
	if (strcmp(action, "Record") == 0) {
		ToggleRecordArm();
		return;
	}
	float grid = 0;
	if (snap_action(action, fSong, &grid)) {
		fSong.snapBeats = grid;
		fprintf(stderr, "arrange: snap %.2f\n", fSong.snapBeats);
		InvalidateSong();
		return;
	}
	if (strcmp(action, "toggle-region-mute") == 0) {
		int index = fSong.selectedClip;
		if (index < 0 || index >= (int)fSong.clips.size())
			return;
		PushUndo();
		fSong.clips[index].muted = !fSong.clips[index].muted;
		CommitEdit();
		return;
	}
	if (strcmp(action, "track-record-enable-toggle") == 0
		|| strcmp(action, "track-solo-toggle") == 0
		|| strcmp(action, "track-mute-toggle") == 0) {
		int index = fSong.selectedTrack;
		if (index < 0 || index >= (int)fSong.tracks.size())
			return;
		Track& track = fSong.tracks[index];
		if (strcmp(action, "track-record-enable-toggle") == 0) {
			ToggleRecordArm();
			return;
		} else if (strcmp(action, "track-solo-toggle") == 0) {
			track.solo = !track.solo;
			if (!engine_set_solo(track.name.String(), track.solo ? 1 : 0))
				track.solo = !track.solo;
		} else {
			track.mute = !track.mute;
			if (!engine_set_mute(track.name.String(), track.mute ? 1 : 0))
				track.mute = !track.mute;
		}
		InvalidateSong();
		return;
	}
	if (strcmp(action, "move-selected-tracks-up") == 0
		|| strcmp(action, "move-selected-tracks-down") == 0) {
		int from = fSong.selectedTrack;
		int to = from + (strcmp(action, "move-selected-tracks-down") == 0
			? 1 : -1);
		if (from < 0 || to < 0 || from >= (int)fSong.tracks.size()
			|| to >= (int)fSong.tracks.size())
			return;
		PushUndo();
		Track held = fSong.tracks[from];
		fSong.tracks[from] = fSong.tracks[to];
		fSong.tracks[to] = held;
		for (size_t i = 0; i < fSong.clips.size(); i++) {
			int& which = fSong.clips[i].track;
			if (which == from)
				which = to;
			else if (which == to)
				which = from;
		}
		for (size_t i = 0; i < fSong.notes.size(); i++) {
			int& which = fSong.notes[i].track;
			if (which == from)
				which = to;
			else if (which == to)
				which = from;
		}
		fSong.selectedTrack = to;
		CommitEdit();
		return;
	}
	if (strcmp(action, "remove-track") == 0) {
		int index = fSong.selectedTrack;
		if (index < 0 || index >= (int)fSong.tracks.size())
			return;
		if (fPlaying)
			Stop();
		BString name = fSong.tracks[(size_t)index].name;
		if (!engine_remove_route(name.String()))
			return;
		LoadArrangement();
		InvalidateSong();
		return;
	}
	float height = 0;
	if (strcmp(action, "track-height-small") == 0)
		height = 36;
	else if (strcmp(action, "track-height-normal") == 0)
		height = 50;
	else if (strcmp(action, "track-height-large") == 0)
		height = 72;
	else if (strcmp(action, "track-height-larger") == 0)
		height = 96;
	else if (strcmp(action, "track-height-largest") == 0)
		height = 128;
	if (height > 0) {
		fSong.trackHeight = height;
		InvalidateSong();
		return;
	}
	if (strcmp(action, "temporal-zoom-in") == 0
		|| strcmp(action, "temporal-zoom-out") == 0) {
		float width = fSong.beatWidth;
		if (strcmp(action, "temporal-zoom-in") == 0)
			width *= 1.25f;
		else
			width /= 1.25f;
		if (width < 4.f)
			width = 4.f;
		if (width > 64.f)
			width = 64.f;
		fSong.beatWidth = width;
		InvalidateSong();
		return;
	}
	if (strcmp(action, "zoom-to-session") == 0 && fArrange != NULL) {
		float beats = fSong.SongBeats();
		if (beats < 1.f)
			beats = 1.f;
		float width = (fArrange->Bounds().Width() - 24.f) / beats;
		if (width < 4.f)
			width = 4.f;
		if (width > 64.f)
			width = 64.f;
		fSong.beatWidth = width;
		SetScrollX(0);
		InvalidateSong();
		return;
	}
	if (strcmp(action, "scroll-forward") == 0) {
		SetScrollX(fScrollX + 80.f);
		return;
	}
	if (strcmp(action, "scroll-backward") == 0) {
		SetScrollX(fScrollX - 80.f);
		return;
	}
	if (strcmp(action, "show-editor") == 0) {
		Activate(true);
		return;
	}
	if (strcmp(action, "show-mixer") == 0) {
		SetMixerOpen(true);
		return;
	}
	if (strcmp(action, "hide-mixer") == 0) {
		SetMixerOpen(false);
		return;
	}
	if (strcmp(action, "attach-mixer") == 0) {
		AttachMixer();
		return;
	}
	if (strcmp(action, "detach-mixer") == 0) {
		DetachMixer(BPoint(Frame().left + 48, Frame().top + 80));
		return;
	}
	if (strcmp(action, "hide-preferences") == 0) {
		if (fOptionsDialog != NULL)
			fOptionsDialog->PostMessage(B_QUIT_REQUESTED);
		return;
	}
	if (strcmp(action, "toggle-about") == 0) {
		BString about("MediaWerks\n");
		const char* text = engine_ok() ? engine_detail() : engine_status();
		if (text != NULL)
			about << text;
		BAlert* alert = new BAlert("About MediaWerks", about.String(), "OK");
		alert->Go(NULL);
		return;
	}
	if (strcmp(action, "remove-unused-files") == 0) {
		bool unused = false;
		for (size_t i = 0; i < fSong.pool.size(); i++) {
			const BString& name = fSong.pool[i].name;
			BString stem = name;
			int32 dot = stem.FindLast('.');
			if (dot > 0)
				stem.Truncate(dot);
			bool used = false;
			for (size_t c = 0; c < fSong.clips.size(); c++) {
				if (fSong.clips[c].name == name
					|| fSong.clips[c].name == stem) {
					used = true;
					break;
				}
			}
			if (!used) {
				unused = true;
				break;
			}
		}
		if (!unused)
			return;
		PushUndo();
		for (int i = (int)fSong.pool.size() - 1; i >= 0; i--) {
			const BString& name = fSong.pool[i].name;
			BString stem = name;
			int32 dot = stem.FindLast('.');
			if (dot > 0)
				stem.Truncate(dot);
			bool used = false;
			for (size_t c = 0; c < fSong.clips.size(); c++) {
				if (fSong.clips[c].name == name
					|| fSong.clips[c].name == stem) {
					used = true;
					break;
				}
			}
			if (!used)
				fSong.pool.erase(fSong.pool.begin() + i);
		}
		CommitEdit();
		return;
	}
	if (strcmp(action, "expand-tracks") == 0
		|| strcmp(action, "shrink-tracks") == 0) {
		float next = fSong.trackHeight;
		if (strcmp(action, "expand-tracks") == 0)
			next += 8.f;
		else
			next -= 8.f;
		if (next < 36.f)
			next = 36.f;
		if (next > 128.f)
			next = 128.f;
		fSong.trackHeight = next;
		InvalidateSong();
		return;
	}
	if (strcmp(action, "center-playhead") == 0 && fArrange != NULL) {
		float head = fSong.playhead * fSong.beatWidth;
		SetScrollX(head - fArrange->Bounds().Width() * 0.5f);
		return;
	}
	if (strcmp(action, "playhead-to-edit") == 0) {
		SetPlayhead(fSong.cutBeat);
		return;
	}
	if (strcmp(action, "playhead-to-next-region-boundary") == 0
		|| strcmp(action, "playhead-to-previous-region-boundary") == 0
		|| strcmp(action, "playhead-to-next-region-boundary-noselection") == 0
		|| strcmp(action, "playhead-to-previous-region-boundary-noselection") == 0) {
		bool forward = strstr(action, "next") != NULL;
		bool keepTrack = strstr(action, "noselection") == NULL;
		int track = keepTrack ? fSong.selectedTrack : -1;
		float edge = fSong.RegionBoundary(track, fSong.playhead, forward);
		if (edge >= 0)
			SetPlayhead(edge);
		return;
	}
	if (strcmp(action, "deselect-all") == 0) {
		fSong.selectedClip = -1;
		fprintf(stderr, "ui: select -1\n");
		InvalidateArrange();
		return;
	}
	if (strcmp(action, "invert-selection") == 0) {
		if (fSong.selectedClip >= 0)
			fSong.selectedClip = -1;
		else if (!fSong.clips.empty()) {
			fSong.selectedClip = 0;
			fSong.selectedTrack = fSong.clips[0].track;
		}
		fprintf(stderr, "ui: select %d\n", fSong.selectedClip);
		InvalidateArrange();
		return;
	}
	if (strcmp(action, "select-all-objects") == 0) {
		if (!fSong.clips.empty()) {
			fSong.selectedClip = 0;
			fSong.selectedTrack = fSong.clips[0].track;
			InvalidateArrange();
		}
		return;
	}
	if (strcmp(action, "select-all-after-edit-cursor") == 0
		|| strcmp(action, "select-all-before-edit-cursor") == 0) {
		bool after = strcmp(action, "select-all-after-edit-cursor") == 0;
		int track = fSong.selectedTrack;
		int best = -1;
		float bestAt = 0;
		for (int i = 0; i < (int)fSong.clips.size(); i++) {
			const Clip& clip = fSong.clips[i];
			if (track >= 0 && clip.track != track)
				continue;
			float end = clip.startBeat + clip.lengthBeats;
			bool take = after
				? clip.startBeat + 0.001f >= fSong.playhead
				: end <= fSong.playhead + 0.001f;
			if (!take)
				continue;
			if (best < 0
				|| (after && clip.startBeat < bestAt)
				|| (!after && end > bestAt)) {
				best = i;
				bestAt = after ? clip.startBeat : end;
			}
		}
		if (best >= 0) {
			fSong.selectedClip = best;
			fSong.selectedTrack = fSong.clips[best].track;
			InvalidateArrange();
		}
		return;
	}
	if (strcmp(action, "start-range") == 0) {
		fSong.rangeOn = true;
		fSong.rangeStart = fSong.Snap(fSong.playhead);
		fSong.rangeEnd = fSong.rangeStart;
		InvalidateArrange();
		return;
	}
	if (strcmp(action, "finish-range") == 0) {
		if (!fSong.rangeOn)
			fSong.rangeStart = fSong.Snap(fSong.playhead);
		fSong.rangeOn = true;
		fSong.rangeEnd = fSong.Snap(fSong.playhead);
		fprintf(stderr, "ui: range %.2f %.2f\n", fSong.rangeStart,
			fSong.rangeEnd);
		InvalidateArrange();
		return;
	}
	if (strcmp(action, "select-loop-range") == 0) {
		if (!fSong.loop)
			return;
		SetEditRange(fSong.loopStart, fSong.loopEnd);
		return;
	}
	if (strcmp(action, "select-punch-range") == 0) {
		SetEditRange(fPunchStart, fPunchEnd);
		return;
	}
	if (strcmp(action, "select-from-regions") == 0
		|| strcmp(action, "set-selection-from-region") == 0) {
		int index = fSong.selectedClip;
		if (index < 0 || index >= (int)fSong.clips.size())
			return;
		const Clip& clip = fSong.clips[(size_t)index];
		SetEditRange(clip.startBeat, clip.startBeat + clip.lengthBeats);
		return;
	}
	if (strcmp(action, "select-all-in-loop-range") == 0
		|| strcmp(action, "select-all-in-punch-range") == 0
		|| strcmp(action, "select-all-between-cursors") == 0
		|| strcmp(action, "select-all-within-cursors") == 0) {
		float start = 0;
		float end = 0;
		bool have = false;
		if (strcmp(action, "select-all-in-loop-range") == 0 && fSong.loop) {
			start = fSong.loopStart;
			end = fSong.loopEnd;
			have = true;
		} else if (strcmp(action, "select-all-in-punch-range") == 0) {
			start = fPunchStart;
			end = fPunchEnd;
			have = end > start + 0.01f;
		} else if (fSong.rangeOn) {
			start = fSong.rangeStart;
			end = fSong.rangeEnd;
			have = true;
		}
		if (!have)
			return;
		bool inside = strcmp(action, "select-all-within-cursors") == 0;
		int hit = FirstClipBetween(start, end, inside);
		if (hit < 0)
			return;
		fSong.selectedClip = hit;
		fSong.selectedTrack = fSong.clips[(size_t)hit].track;
		fprintf(stderr, "ui: select %d\n", hit);
		InvalidateArrange();
		return;
	}
	if (strcmp(action, "move-range-start-to-previous-region-boundary") == 0
		|| strcmp(action, "move-range-start-to-next-region-boundary") == 0
		|| strcmp(action, "move-range-end-to-previous-region-boundary") == 0
		|| strcmp(action, "move-range-end-to-next-region-boundary") == 0) {
		bool startEdge = strstr(action, "range-start") != NULL;
		bool forward = strstr(action, "next") != NULL;
		MoveRangeEdge(startEdge, forward);
		return;
	}
	if (strcmp(action, "set-loop-from-edit-range") == 0 && fSong.rangeOn) {
		float a = fSong.rangeStart;
		float b = fSong.rangeEnd;
		if (a > b) {
			float swap = a;
			a = b;
			b = swap;
		}
		if (b - a < 0.05f)
			return;
		Song before = fSong;
		fSong.loop = true;
		fSong.loopStart = a;
		fSong.loopEnd = b;
		ApplyEdit(before);
		ApplyLoop();
		return;
	}

	if (strcmp(action, "editor-copy") == 0) {
		CopySelection();
		return;
	}
	if (strcmp(action, "editor-cut") == 0) {
		CutSelection();
		return;
	}
	if (strcmp(action, "editor-paste") == 0) {
		float beat = -1.f;
		if (message != NULL)
			message->FindFloat("beat", &beat);
		PasteClipboard(beat);
		return;
	}
	if (strcmp(action, "boost-region-gain") == 0
		|| strcmp(action, "cut-region-gain") == 0
		|| strcmp(action, "reset-region-gain") == 0
		|| strcmp(action, "normalize-region") == 0
		|| strcmp(action, "toggle-region-polarity") == 0
		|| strcmp(action, "toggle-region-fade-in") == 0
		|| strcmp(action, "toggle-region-fade-out") == 0) {
		AdjustRegionGain(action);
		return;
	}

	const char* trackName = selected_track_name(fSong);
	if (strcmp(action, "editor-consolidate") == 0
		|| strcmp(action, "editor-consolidate-with-processing") == 0) {
		float start = 0;
		float end = 0;
		int processing = strcmp(action, "editor-consolidate-with-processing") == 0;
		EnginePlacement placed;
		if (edit_span(fSong, &start, &end)
			&& engine_bounce_range(trackName, start, end, processing, 1, &placed))
			ReloadKept();
		return;
	}
	if (strcmp(action, "insert-time") == 0 || strcmp(action, "remove-time") == 0) {
		float start = 0;
		float end = 0;
		if (!edit_span(fSong, &start, &end)) {
			fprintf(stderr, "engine: %s refused\n",
				strcmp(action, "remove-time") == 0 ? "remove time" : "insert time");
			return;
		}
		bool ok = strcmp(action, "remove-time") == 0
			? engine_remove_time(trackName, start, end - start)
			: engine_insert_time(trackName, start, end - start);
		if (ok)
			ReloadKept();
		return;
	}
	if (strcmp(action, "new-playlists-for-all-tracks") == 0
		|| strcmp(action, "new-playlists-for-armed-tracks") == 0
		|| strcmp(action, "new-playlists-for-selected-tracks") == 0
		|| strcmp(action, "copy-playlists-for-all-tracks") == 0
		|| strcmp(action, "copy-playlists-for-armed-tracks") == 0
		|| strcmp(action, "copy-playlists-for-selected-tracks") == 0) {
		int copy = strstr(action, "copy-") == action ? 1 : 0;
		int which = 1;
		const char* name = NULL;
		if (strstr(action, "armed") != NULL)
			which = 2;
		else if (strstr(action, "selected") != NULL) {
			which = 0;
			name = trackName;
		}
		if (engine_playlist(name, copy, which))
			ReloadKept();
		return;
	}
	if (strcmp(action, "copy-paste-section") == 0
		|| strcmp(action, "cut-paste-section") == 0
		|| strcmp(action, "delete-section") == 0) {
		float start = 0;
		float end = 0;
		if (!edit_span(fSong, &start, &end)) {
			fprintf(stderr, "engine: section refused\n");
			return;
		}
		int op = 0;
		if (strcmp(action, "cut-paste-section") == 0)
			op = 1;
		else if (strcmp(action, "delete-section") == 0)
			op = 2;
		if (engine_section(start, end, fSong.playhead, op))
			ReloadKept();
		return;
	}
	if (strcmp(action, "PlayPreroll") == 0) {
		if (engine_play_preroll(fSong.playhead))
			fPlaying = true;
		return;
	}
	if (strcmp(action, "play-from-edit-point-and-return") == 0) {
		if (engine_roll_return(fSong.playhead, fSong.playhead))
			fPlaying = true;
		return;
	}
	if (strcmp(action, "solo-selection") == 0) {
		float start = 0;
		float end = 0;
		edit_span(fSong, &start, &end);
		if (engine_solo_selection(trackName, 1, start, end)) {
			fPlaying = true;
			ReloadKept();
		}
		return;
	}
	if (strcmp(action, "panic") == 0) {
		engine_midi_panic();
		return;
	}
	if (strcmp(action, "auto-shape-line") == 0
		|| strcmp(action, "auto-shape-parabola") == 0
		|| strcmp(action, "auto-shape-sine") == 0
		|| strcmp(action, "auto-shape-bend") == 0) {
		int shape = 1;
		if (strcmp(action, "auto-shape-parabola") == 0)
			shape = 2;
		else if (strcmp(action, "auto-shape-sine") == 0)
			shape = 3;
		else if (strcmp(action, "auto-shape-bend") == 0)
			shape = 4;
		float beat = fSong.playhead;
		if (message != NULL)
			message->FindFloat("beat", &beat);
		BakeAutoShape(shape, beat);
		return;
	}
	if (strcmp(action, "insert-patch-change") == 0
		|| strcmp(action, "transform-region") == 0
		|| strcmp(action, "fork-region") == 0
		|| strcmp(action, "fork-regions-from-unselected") == 0
		|| strcmp(action, "deinterlace-midi") == 0) {
		const char* name = selected_track_name(fSong);
		if (name == NULL)
			return;
		bool ok = false;
		if (strcmp(action, "insert-patch-change") == 0) {
			int program = 1;
			float beat = fSong.playhead;
			if (message != NULL) {
				int32 program32 = program;
				if (message->FindInt32("program", &program32) == B_OK)
					program = (int)program32;
				message->FindFloat("beat", &beat);
			}
			ok = engine_midi_patch(name, beat, program);
		} else if (strcmp(action, "transform-region") == 0)
			ok = engine_midi_transform(name);
		else if (strcmp(action, "deinterlace-midi") == 0)
			ok = engine_midi_deinterlace(name);
		else
			ok = engine_midi_unlink(name);
		if (ok)
			ReloadKept();
		return;
	}
	if (strncmp(action, "primary-clock-", 14) == 0
		|| strncmp(action, "secondary-clock-", 16) == 0) {
		const char* mode = action + (strncmp(action, "primary-clock-", 14) == 0
			? 14 : 16);
		set_clock_mode(fSong, mode);
		InvalidateSong();
		return;
	}
	if (strcmp(action, "toggle-marker-ruler") == 0) {
		fSong.showMarkers = !fSong.showMarkers;
		fprintf(stderr, "ui: markers %s\n", fSong.showMarkers ? "on" : "off");
		InvalidateSong();
		return;
	}
	if (strcmp(action, "toggle-follow-playhead") == 0) {
		fSong.followPlayhead = !fSong.followPlayhead;
		fprintf(stderr, "ui: follow %s\n", fSong.followPlayhead ? "on" : "off");
		return;
	}
	if (strncmp(action, "save-visual-state-", 18) == 0
		|| strncmp(action, "goto-visual-state-", 18) == 0) {
		int slot = atoi(action + 18);
		if (slot < 1 || slot > 12)
			return;
		Song::EditorView& view = fSong.views[slot - 1];
		if (strncmp(action, "save-", 5) == 0) {
			view.used = true;
			view.beatWidth = fSong.beatWidth;
			view.scroll = fScrollX;
			view.trackHeight = fSong.trackHeight;
			view.clockMode = fSong.clockMode;
			fprintf(stderr, "ui: view %d saved\n", slot);
			return;
		}
		if (!view.used) {
			fprintf(stderr, "ui: view %d empty\n", slot);
			return;
		}
		float width = view.beatWidth;
		if (width < 4.f)
			width = 4.f;
		if (width > 64.f)
			width = 64.f;
		fSong.beatWidth = width;
		fSong.trackHeight = view.trackHeight;
		fSong.clockMode = view.clockMode;
		SetScrollX(view.scroll);
		fprintf(stderr, "ui: view %d\n", slot);
		InvalidateSong();
		return;
	}
	if (strcmp(action, "set-playhead") == 0) {
		float beat = fSong.pointerBeat;
		if (message != NULL)
			message->FindFloat("beat", &beat);
		if (beat < 0.f)
			beat = fSong.cutBeat;
		SetPlayhead(beat);
		fprintf(stderr, "ui: playhead %.2f\n", fSong.playhead);
		return;
	}
	if (strcmp(action, "set-session-start-from-playhead") == 0) {
		engine_session_mark(0, fSong.playhead);
		return;
	}
	if (strcmp(action, "set-session-end-from-playhead") == 0) {
		engine_session_mark(1, fSong.playhead);
		return;
	}
	if (strcmp(action, "EditMetadata") == 0) {
		const char* artist = "MediaWerks";
		const char* album = "Session";
		const char* genre = "Audio";
		if (message != NULL) {
			const char* got = message->FindString("artist");
			if (got != NULL && got[0] != '\0')
				artist = got;
			got = message->FindString("album");
			if (got != NULL && got[0] != '\0')
				album = got;
			got = message->FindString("genre");
			if (got != NULL && got[0] != '\0')
				genre = got;
		}
		fSong.artist = artist;
		fSong.album = album;
		fSong.genre = genre;
		fprintf(stderr, "ui: metadata %s / %s / %s\n",
			fSong.artist.String(), fSong.album.String(), fSong.genre.String());
		return;
	}
	if (strcmp(action, "CleanupUnusedSources") == 0) {
		engine_report_sources();
		return;
	}
	if (strcmp(action, "CleanupUnusedRegions") == 0) {
		engine_report_regions();
		return;
	}
	if (strcmp(action, "FlushWastebasket") == 0) {
		engine_report_wastebasket();
		return;
	}
	if (strcmp(action, "CleanupPeakFiles") == 0) {
		const char* id = NULL;
		if (fSong.selectedClip >= 0
			&& fSong.selectedClip < (int)fSong.clips.size())
			id = fSong.clips[(size_t)fSong.selectedClip].regionId.String();
		if (id == NULL || id[0] == '\0') {
			for (size_t i = 0; i < fSong.clips.size(); i++) {
				if (!fSong.clips[i].audio)
					continue;
				id = fSong.clips[i].regionId.String();
				break;
			}
		}
		engine_rebuild_peaks(id);
		return;
	}

	int index = fSong.selectedClip;
	bool haveClip = index >= 0 && index < (int)fSong.clips.size();
	if (!haveClip)
		return;

	if (strcmp(action, "trim-front") == 0) {
		Song before = fSong;
		if (fSong.TrimStart(index, fSong.playhead))
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "trim-back") == 0) {
		Song before = fSong;
		if (fSong.TrimEnd(index, fSong.playhead))
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "trim-region-to-loop") == 0) {
		if (!fSong.loop)
			return;
		Song before = fSong;
		if (trim_clip_to(fSong, index, fSong.loopStart, fSong.loopEnd))
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "trim-region-to-punch") == 0) {
		Song before = fSong;
		if (trim_clip_to(fSong, index, fPunchStart, fPunchEnd))
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "trim-to-previous-region") == 0) {
		int previous = neighbor_clip(fSong, index, false);
		if (previous < 0)
			return;
		const Clip& other = fSong.clips[(size_t)previous];
		Song before = fSong;
		if (fSong.TrimStart(index, other.startBeat + other.lengthBeats))
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "trim-to-next-region") == 0) {
		int next = neighbor_clip(fSong, index, true);
		if (next < 0)
			return;
		Song before = fSong;
		if (fSong.TrimEnd(index, fSong.clips[(size_t)next].startBeat))
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "snap-regions-to-grid") == 0) {
		Song before = fSong;
		float start = fSong.Snap(fSong.clips[(size_t)index].startBeat);
		if (fSong.MoveClip(index, start))
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "editor-crop") == 0) {
		if (!fSong.rangeOn)
			return;
		float a = fSong.rangeStart;
		float b = fSong.rangeEnd;
		if (a > b) {
			float swap = a;
			a = b;
			b = swap;
		}
		if (b - a < 0.05f)
			return;
		const Clip& clip = fSong.clips[index];
		float end = clip.startBeat + clip.lengthBeats;
		if (end <= a + 0.001f || clip.startBeat >= b - 0.001f)
			return;
		Song before = fSong;
		bool changed = false;
		if (clip.startBeat < a)
			changed = fSong.TrimStart(index, a) || changed;
		if (end > b)
			changed = fSong.TrimEnd(index, b) || changed;
		if (changed)
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "nudge-forward") == 0
		|| strcmp(action, "nudge-backward") == 0) {
		float step = fSong.snapBeats > 0 ? (float)fSong.snapBeats : 1.f;
		if (strcmp(action, "nudge-backward") == 0)
			step = -step;
		Song before = fSong;
		if (fSong.MoveClip(index, fSong.clips[index].startBeat + step))
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "align-regions-start") == 0) {
		Song before = fSong;
		if (fSong.MoveClip(index, fSong.Snap(fSong.playhead)))
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "align-regions-end") == 0) {
		float start = fSong.Snap(fSong.playhead) - fSong.clips[index].lengthBeats;
		Song before = fSong;
		if (fSong.MoveClip(index, start))
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "align-regions-sync") == 0
		|| strcmp(action, "align-regions-sync-relative") == 0) {
		float at = fSong.playhead;
		if (strcmp(action, "align-regions-sync-relative") == 0)
			at = fSong.cutBeat;
		if (engine_align_sync(fSong.clips[(size_t)index].regionId.String(), at))
			ReloadKept();
		return;
	}
	if (strcmp(action, "rename-region") == 0) {
		const char* name = "Region";
		if (message != NULL) {
			const char* got = message->FindString("name");
			if (got != NULL && got[0] != '\0')
				name = got;
		}
		if (engine_rename_region(fSong.clips[(size_t)index].regionId.String(), name))
			ReloadKept();
		return;
	}
	if (strcmp(action, "group-selected-regions") == 0
		|| strcmp(action, "ungroup-selected-regions") == 0) {
		int on = strcmp(action, "group-selected-regions") == 0 ? 1 : 0;
		if (engine_group_regions(trackName, on))
			ReloadKept();
		return;
	}
	if (strcmp(action, "set-fade-in-length") == 0
		|| strcmp(action, "set-fade-out-length") == 0) {
		if (engine_set_fades(fSong.clips[(size_t)index].regionId.String(), 0.25))
			ReloadKept();
		return;
	}
	if (strcmp(action, "split-region-at-transients") == 0) {
		if (engine_split_transients(fSong.clips[(size_t)index].regionId.String()))
			ReloadKept();
		return;
	}
	if (strcmp(action, "split-multichannel-region") == 0) {
		if (engine_make_mono(fSong.clips[(size_t)index].regionId.String()))
			ReloadKept();
		return;
	}
	if (strcmp(action, "place-transient") == 0) {
		if (engine_place_transient(fSong.clips[(size_t)index].regionId.String(),
			fSong.playhead))
			ReloadKept();
		return;
	}
	if (strcmp(action, "tab-to-transient-forwards") == 0
		|| strcmp(action, "tab-to-transient-backwards") == 0) {
		int direction = strcmp(action, "tab-to-transient-forwards") == 0 ? 1 : -1;
		double beat = 0;
		if (!engine_tab_transient(fSong.clips[(size_t)index].regionId.String(),
			fSong.playhead, direction, &beat))
			return;
		SetPlayhead((float)beat);
		return;
	}
	if (strcmp(action, "combine-regions") == 0) {
		CombineClip(index);
		return;
	}
	if (strcmp(action, "close-region-gaps") == 0
		|| strcmp(action, "remove-gaps") == 0) {
		Song before = fSong;
		if (fSong.CloseGaps(fSong.clips[index].track) > 0)
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "duplicate-region") == 0) {
		Song before = fSong;
		if (fSong.DuplicateClip(index) >= 0)
			ApplyEdit(before);
		return;
	}
	if (strcmp(action, "bounce-regions-unprocessed") == 0
		|| strcmp(action, "bounce-regions-processed") == 0) {
		int processing = strcmp(action, "bounce-regions-processed") == 0;
		EnginePlacement placed;
		engine_bounce_region(fSong.clips[(size_t)index].regionId.String(),
			processing, &placed);
		return;
	}
	if (strcmp(action, "export-region") == 0) {
		char path[512];
		engine_export_region(fSong.clips[(size_t)index].regionId.String(),
			path, (int)sizeof(path));
		return;
	}
	if (strcmp(action, "uncombine-regions") == 0) {
		if (engine_uncombine_region(fSong.clips[(size_t)index].regionId.String()))
			ReloadKept();
		return;
	}
	if (strcmp(action, "toggle-region-lock") == 0
		|| strcmp(action, "toggle-opaque-region") == 0
		|| strcmp(action, "set-region-sync-position") == 0
		|| strcmp(action, "remove-region-sync") == 0
		|| strcmp(action, "raise-region") == 0
		|| strcmp(action, "lower-region") == 0
		|| strcmp(action, "raise-region-to-top") == 0
		|| strcmp(action, "lower-region-to-bottom") == 0
		|| strcmp(action, "naturalize-region") == 0
		|| strcmp(action, "reset-region-gain-envelopes") == 0) {
		int op = 0;
		if (strcmp(action, "toggle-opaque-region") == 0)
			op = 1;
		else if (strcmp(action, "set-region-sync-position") == 0)
			op = 2;
		else if (strcmp(action, "remove-region-sync") == 0)
			op = 3;
		else if (strcmp(action, "raise-region") == 0)
			op = 4;
		else if (strcmp(action, "lower-region") == 0)
			op = 5;
		else if (strcmp(action, "raise-region-to-top") == 0)
			op = 6;
		else if (strcmp(action, "lower-region-to-bottom") == 0)
			op = 7;
		else if (strcmp(action, "naturalize-region") == 0)
			op = 8;
		else if (strcmp(action, "reset-region-gain-envelopes") == 0)
			op = 9;
		if (engine_region_op(fSong.clips[(size_t)index].regionId.String(), op,
			fSong.playhead))
			ReloadKept();
		return;
	}
	if (strcmp(action, "multi-duplicate-region") == 0
		|| strcmp(action, "region-fill-track") == 0) {
		int fill = strcmp(action, "region-fill-track") == 0;
		if (engine_repeat_region(fSong.clips[(size_t)index].regionId.String(),
			3, fill))
			ReloadKept();
		return;
	}
	if (strcmp(action, "sequence-regions") == 0) {
		if (engine_sequence_track(trackName))
			ReloadKept();
		return;
	}
	if (strcmp(action, "separate-from-loop") == 0
		|| strcmp(action, "separate-from-punch") == 0
		|| strcmp(action, "separate-under-region") == 0) {
		float start = 0;
		float end = 0;
		if (strcmp(action, "separate-from-loop") == 0) {
			if (!fSong.loop) {
				fprintf(stderr, "engine: separate refused\n");
				return;
			}
			start = fSong.loopStart;
			end = fSong.loopEnd;
			if (engine_separate_range(trackName, start, end))
				ReloadKept();
			return;
		}
		if (strcmp(action, "separate-from-punch") == 0) {
			if (!fPunchOn) {
				fprintf(stderr, "engine: separate refused\n");
				return;
			}
			start = fPunchStart;
			end = fPunchEnd;
			if (engine_separate_range(trackName, start, end))
				ReloadKept();
			return;
		}
		const Clip& clip = fSong.clips[(size_t)index];
		start = clip.startBeat;
		end = clip.startBeat + clip.lengthBeats;
		bool changed = false;
		for (int i = 0; i < (int)fSong.tracks.size(); i++) {
			if (i == clip.track || fSong.tracks[(size_t)i].midi
				|| fSong.tracks[(size_t)i].bus)
				continue;
			if (engine_separate_range(fSong.tracks[(size_t)i].name.String(),
				start, end))
				changed = true;
		}
		if (changed)
			ReloadKept();
		return;
	}
	if (strcmp(action, "set-tempo-from-region") == 0) {
		const Clip& clip = fSong.clips[(size_t)index];
		if (engine_tempo_from_bar(clip.startBeat, clip.startBeat + clip.lengthBeats)) {
			fSong.bpm = (float)engine_bpm();
			ReloadRegionBeats();
			InvalidateSong();
		}
		return;
	}
	if (strcmp(action, "set-tempo-from-edit-range") == 0) {
		float start = 0;
		float end = 0;
		if (edit_span(fSong, &start, &end)
			&& engine_tempo_from_bar(start, end)) {
			fSong.bpm = (float)engine_bpm();
			ReloadRegionBeats();
			InvalidateSong();
		}
		return;
	}
	if (strcmp(action, "loop-region") == 0
		|| strcmp(action, "set-loop-from-region") == 0) {
		const Clip& clip = fSong.clips[index];
		Song before = fSong;
		fSong.loop = true;
		fSong.loopStart = clip.startBeat;
		fSong.loopEnd = clip.startBeat + clip.lengthBeats;
		ApplyEdit(before);
		ApplyLoop();
	}
}

void
MainWindow::BuildMenus()
{
	// Lane 1: Ardour's Session menu. Labels and action names match
	// ardour.menus.in. Mixbus, Vapor, and macOS-only items are omitted.
	BMenu* session = new BMenu("Session");
	add_action(session, "New...", "New", kMsgNewSession, 'N');
	add_action(session, "Open...", "Open", kMsgOpenSession, 'O');
	add_action(session, "Recent...", "Recent", kMsgRecentSession);
	add_action(session, "Close", "Close", kMsgMenuAction);
	session->AddSeparatorItem();
	add_action(session, "Save", "Save", kMsgSaveSession, 'S');
	add_action(session, "Rename...", "Rename", kMsgRenameSession);
	add_action(session, "Snapshot (keep working on current version) ...",
		"SnapshotStay", kMsgSnapshotStay);
	add_action(session, "Snapshot (switch to new version) ...",
		"SnapshotSwitch", kMsgSnapshotSwitch);
	add_action(session, "Save Session Copy As...", "SaveAs", kMsgSaveAs, 'S',
		B_COMMAND_KEY | B_SHIFT_KEY);
	session->AddSeparatorItem();
	add_action(session, "Add New Track, Bus, VCA or Foldback...",
		"AddTrackBus", kMsgAddTrackBus);
	add_action(session, "Import Audio/MIDI files...", "addExistingAudioFiles",
		kMsgImportAudio);
	session->AddSeparatorItem();
	add_action(session, "Open Video...", "OpenVideo", kMsgMenuAction);
	add_action(session, "Remove Video", "CloseVideo", kMsgMenuAction);
	session->AddSeparatorItem();
	BMenu* exportMenu = new BMenu("Export");
	add_action(exportMenu, "Quick Audio Export...", "QuickExport",
		kMsgMenuAction);
	add_action(exportMenu, "Export to Audio File(s)...", "ExportAudio",
		kMsgMenuAction);
	add_action(exportMenu, "Stem export...", "StemExport", kMsgMenuAction);
	add_action(exportMenu, "Export to Video File...", "ExportVideo",
		kMsgMenuAction);
	session->AddItem(exportMenu);
	session->AddSeparatorItem();
	add_action(session, "Import Mixer Strips...", "ImportStrips",
		kMsgMenuAction);
	add_action(session, "Save Mixer Strips...", "ExportStrips", kMsgMenuAction);
	add_action(session, "Create Session Template...", "SaveTemplate",
		kMsgMenuAction);
	session->AddSeparatorItem();
	add_action(session, "Properties", "toggle-session-options-editor",
		kMsgMenuAction);
	add_action(session, "Loudness Assistant...", "LoudnessAssistant",
		kMsgMenuAction);
	BMenu* monitor = new BMenu("Monitor Section");
	add_action(monitor, "Use Monitor Section", "UseMonitorSection",
		kMsgMenuAction);
	add_action(monitor, "Mute", "monitor-cut-all", kMsgMenuAction);
	add_action(monitor, "Dim", "monitor-dim-all", kMsgMenuAction);
	add_action(monitor, "Mono", "monitor-mono", kMsgMenuAction);
	session->AddItem(monitor);
	BMenu* metadata = new BMenu("Metadata");
	add_action(metadata, "Edit Metadata...", "EditMetadata", kMsgMenuAction);
	add_action(metadata, "Import Metadata...", "ImportMetadata",
		kMsgMenuAction);
	session->AddItem(metadata);
	BMenu* cleanup = new BMenu("Clean-up");
	add_action(cleanup, "Bring all media into session folder",
		"bring-into-session", kMsgMenuAction);
	add_action(cleanup, "Rebuild Peak Files", "CleanupPeakFiles",
		kMsgMenuAction);
	add_action(cleanup, "Clean-up Unused Sources...", "CleanupUnusedSources",
		kMsgMenuAction);
	add_action(cleanup, "Clean-up Unused Regions...", "CleanupUnusedRegions",
		kMsgMenuAction);
	add_action(cleanup, "Flush Wastebasket", "FlushWastebasket",
		kMsgMenuAction);
	session->AddItem(cleanup);
	add_action(session, "Archive...", "Archive", kMsgMenuAction);
	session->AddSeparatorItem();
	add_action(session, "Lock", "lock", kMsgMenuAction);
	session->AddSeparatorItem();
	add_action(session, "Quit", "Quit", B_QUIT_REQUESTED, 'Q');
	fMenu->AddItem(session);

	// Lane 3: Ardour's Edit menu. Cut, Copy, and Paste use the clip clipboard.
	// Split/Separate uses the cut line. Preferences opens the options window.
	BMenu* edit = new BMenu("Edit");
	add_action(edit, "Undo", "undo", kMsgUndo, 'Z');
	add_action(edit, "Redo", "redo", kMsgRedo, 'Z', B_COMMAND_KEY | B_SHIFT_KEY);
	edit->AddSeparatorItem();
	add_action(edit, "Undo Selection Change", "undo-last-selection-op",
		kMsgMenuAction);
	add_action(edit, "Redo Selection Change", "redo-last-selection-op",
		kMsgMenuAction);
	edit->AddSeparatorItem();
	add_action(edit, "Cut", "editor-cut", kMsgMenuAction, 'X');
	add_action(edit, "Copy", "editor-copy", kMsgMenuAction, 'C');
	add_action(edit, "Paste", "editor-paste", kMsgMenuAction, 'V');
	edit->AddSeparatorItem();
	add_action(edit, "Cut/Paste Range Section to Playhead", "cut-paste-section",
		kMsgMenuAction);
	add_action(edit, "Copy/Paste Range Section to Playhead",
		"copy-paste-section", kMsgMenuAction);
	add_action(edit, "Delete Range Section", "delete-section", kMsgMenuAction);
	edit->AddSeparatorItem();
	BMenu* select = new BMenu("Select");
	add_action(select, "Select All Objects", "select-all-objects", kMsgMenuAction);
	add_action(select, "Select All Tracks", "select-all-tracks", kMsgMenuAction);
	add_action(select, "Select All Visible Lanes", "select-all-visible-lanes",
		kMsgMenuAction);
	add_action(select, "Deselect All", "deselect-all", kMsgMenuAction);
	add_action(select, "Invert Selection", "invert-selection", kMsgMenuAction);
	select->AddSeparatorItem();
	add_action(select, "Set Range to Loop Range", "select-loop-range",
		kMsgMenuAction);
	add_action(select, "Set Range to Punch Range", "select-punch-range",
		kMsgMenuAction);
	add_action(select, "Set Range to Selected Regions", "select-from-regions",
		kMsgMenuAction);
	select->AddSeparatorItem();
	add_action(select, "Add Range Marker from Selection",
		"add-range-marker-from-selection", kMsgMenuAction);
	select->AddSeparatorItem();
	add_action(select, "Select All After Edit Point",
		"select-all-after-edit-cursor", kMsgMenuAction);
	add_action(select, "Select All Before Edit Point",
		"select-all-before-edit-cursor", kMsgMenuAction);
	add_action(select, "Select All Overlapping Edit Range",
		"select-all-between-cursors", kMsgMenuAction);
	add_action(select, "Select All Inside Edit Range",
		"select-all-within-cursors", kMsgMenuAction);
	add_action(select, "Select All in Punch Range", "select-all-in-punch-range",
		kMsgMenuAction);
	add_action(select, "Select All in Loop Range", "select-all-in-loop-range",
		kMsgMenuAction);
	select->AddSeparatorItem();
	add_action(select, "Move Range Start to Previous Region Boundary",
		"move-range-start-to-previous-region-boundary", kMsgMenuAction);
	add_action(select, "Move Range Start to Next Region Boundary",
		"move-range-start-to-next-region-boundary", kMsgMenuAction);
	add_action(select, "Move Range End to Previous Region Boundary",
		"move-range-end-to-previous-region-boundary", kMsgMenuAction);
	add_action(select, "Move Range End to Next Region Boundary",
		"move-range-end-to-next-region-boundary", kMsgMenuAction);
	select->AddSeparatorItem();
	add_action(select, "Start Range", "start-range", kMsgMenuAction);
	add_action(select, "Finish Range", "finish-range", kMsgMenuAction);
	select->AddSeparatorItem();
	add_action(select, "Select Next Track or Bus", "select-next-route",
		kMsgMenuAction);
	add_action(select, "Select Previous Track or Bus", "select-prev-route",
		kMsgMenuAction);
	edit->AddItem(select);
	edit->AddSeparatorItem();
	add_action(edit, "Delete", "editor-delete", kMsgDeleteClip);
	add_action(edit, "Crop", "editor-crop", kMsgMenuAction);
	add_action(edit, "Split/Separate", "split-region", kMsgCut);
	BMenu* separate = new BMenu("Separate");
	add_action(separate, "Separate Under", "separate-under-region",
		kMsgMenuAction);
	add_action(separate, "Separate Using Loop Range", "separate-from-loop",
		kMsgMenuAction);
	add_action(separate, "Separate Using Punch Range", "separate-from-punch",
		kMsgMenuAction);
	edit->AddItem(separate);
	BMenu* consolidate = new BMenu("Consolidate");
	add_action(consolidate, "Consolidate Range", "editor-consolidate",
		kMsgMenuAction);
	add_action(consolidate, "Consolidate Range (with processing)",
		"editor-consolidate-with-processing", kMsgMenuAction);
	add_action(consolidate, "Combine", "combine-regions", kMsgMenuAction);
	add_action(consolidate, "Uncombine", "uncombine-regions", kMsgMenuAction);
	edit->AddItem(consolidate);
	BMenu* align = new BMenu("Align");
	add_action(align, "Align Start", "align-regions-start", kMsgMenuAction);
	add_action(align, "Align Start Relative", "align-regions-start-relative",
		kMsgMenuAction);
	add_action(align, "Align End", "align-regions-end", kMsgMenuAction);
	add_action(align, "Align End Relative", "align-regions-end-relative",
		kMsgMenuAction);
	add_action(align, "Align Sync", "align-regions-sync", kMsgMenuAction);
	add_action(align, "Align Sync Relative", "align-regions-sync-relative",
		kMsgMenuAction);
	edit->AddItem(align);
	BMenu* fade = new BMenu("Fade");
	add_action(fade, "Fade Range Selection", "editor-fade-range", kMsgMenuAction);
	add_action(fade, "Set Fade In Length", "set-fade-in-length", kMsgMenuAction);
	add_action(fade, "Fade In", "toggle-region-fade-in", kMsgMenuAction);
	add_action(fade, "Set Fade Out Length", "set-fade-out-length",
		kMsgMenuAction);
	add_action(fade, "Fade Out", "toggle-region-fade-out", kMsgMenuAction);
	edit->AddItem(fade);
	edit->AddSeparatorItem();
	BMenu* analyze = new BMenu("Analyze");
	add_action(analyze, "Spectral Analysis", "editor-analyze-spectrum",
		kMsgMenuAction);
	add_action(analyze, "Loudness Analysis", "editor-analyze-loudness",
		kMsgMenuAction);
	add_action(analyze, "Loudness Assistant", "editor-loudness-assistant",
		kMsgMenuAction);
	edit->AddItem(analyze);
	edit->AddSeparatorItem();
	add_action(edit, "Tag Last Capture", "tag-last-capture", kMsgMenuAction);
	add_action(edit, "Remove Last Capture", "remove-last-capture",
		kMsgMenuAction);
	edit->AddSeparatorItem();
	BMenu* editPoint = new BMenu("Edit Point");
	add_action(editPoint, "Change Edit Point", "cycle-edit-point",
		kMsgMenuAction);
	add_action(editPoint, "Change Edit Point Including Marker",
		"cycle-edit-point-with-marker", kMsgMenuAction);
	edit->AddItem(editPoint);
	BMenu* markerClick = new BMenu("Marker Interaction");
	add_action(markerClick, "Next Marker Click Mode",
		"cycle-marker-click-behavior", kMsgMenuAction);
	add_action(markerClick, "Marker Click Only Selects",
		"marker-click-select-only", kMsgMenuAction);
	add_action(markerClick, "Locate to Marker on Click", "marker-click-locate",
		kMsgMenuAction);
	add_action(markerClick, "Locate To Marker When Transport Is Not Rolling",
		"marker-click-locate-when-stopped", kMsgMenuAction);
	edit->AddItem(markerClick);
	add_action(edit, "Toggle Snap", "cycle-snap-mode", kMsgMenuAction);
	BMenu* grid = new BMenu("Snap Grid");
	BMenu* quantize = new BMenu("Global Quantization");
	add_action(quantize, "1 bar", "set-global-quantization-1-bar",
		kMsgMenuAction);
	add_action(quantize, "1/4 Note", "set-global-quantization-quarter-note",
		kMsgMenuAction);
	add_action(quantize, "1/8 Note", "set-global-quantization-eighth-note",
		kMsgMenuAction);
	add_action(quantize, "1/16 Note", "set-global-quantization-sixteenth-note",
		kMsgMenuAction);
	add_action(quantize, "1/32 Note",
		"set-global-quantization-thirtysecond-note", kMsgMenuAction);
	add_action(quantize, "1/64 Note", "set-global-quantization-sixtyfourth-note",
		kMsgMenuAction);
	add_action(quantize, "1/128 Note",
		"set-global-quantization-onetwentyeighth-note", kMsgMenuAction);
	grid->AddItem(quantize);
	grid->AddSeparatorItem();
	add_action(grid, "Previous Quantize Grid Choice", "prev-grid-choice",
		kMsgMenuAction);
	add_action(grid, "Next Quantize Grid Choice", "next-grid-choice",
		kMsgMenuAction);
	grid->AddSeparatorItem();
	add_action(grid, "No Grid", "grid-type-none", kMsgMenuAction);
	add_action(grid, "Bar", "grid-type-bar", kMsgMenuAction);
	add_action(grid, "1/4 Note", "grid-type-beat", kMsgMenuAction);
	add_action(grid, "1/8 Note", "grid-type-halves", kMsgMenuAction);
	add_action(grid, "1/16 Note", "grid-type-quarters", kMsgMenuAction);
	add_action(grid, "1/32 Note", "grid-type-eighths", kMsgMenuAction);
	add_action(grid, "1/64 Note", "grid-type-asixteenthbeat", kMsgMenuAction);
	add_action(grid, "1/128 Note", "grid-type-thirtyseconds", kMsgMenuAction);
	BMenu* triplets = new BMenu("Triplets");
	add_action(triplets, "1/3 (8th triplet)", "grid-type-thirds", kMsgMenuAction);
	add_action(triplets, "1/6 (16th triplet)", "grid-type-sixths",
		kMsgMenuAction);
	add_action(triplets, "1/12 (32nd triplet)", "grid-type-twelfths",
		kMsgMenuAction);
	add_action(triplets, "1/24 (64th triplet)", "grid-type-twentyfourths",
		kMsgMenuAction);
	grid->AddItem(triplets);
	BMenu* quintuplets = new BMenu("Quintuplets");
	add_action(quintuplets, "1/5 (8th quintuplet)", "grid-type-fifths",
		kMsgMenuAction);
	add_action(quintuplets, "1/10 (16th quintuplet)", "grid-type-tenths",
		kMsgMenuAction);
	add_action(quintuplets, "1/20 (32nd quintuplet)", "grid-type-twentieths",
		kMsgMenuAction);
	grid->AddItem(quintuplets);
	BMenu* septuplets = new BMenu("Septuplets");
	add_action(septuplets, "1/7 (8th septuplet)", "grid-type-sevenths",
		kMsgMenuAction);
	add_action(septuplets, "1/14 (16th septuplet)", "grid-type-fourteenths",
		kMsgMenuAction);
	add_action(septuplets, "1/28 (32nd septuplet)", "grid-type-twentyeighths",
		kMsgMenuAction);
	grid->AddItem(septuplets);
	add_action(grid, "Timecode", "grid-type-timecode", kMsgMenuAction);
	add_action(grid, "MinSec", "grid-type-minsec", kMsgMenuAction);
	add_action(grid, "CD Frames", "grid-type-cdframe", kMsgMenuAction);
	edit->AddItem(grid);
	edit->AddSeparatorItem();
	BMenu* tempo = new BMenu("Tempo");
	add_action(tempo, "Set Tempo from Region = Bar", "set-tempo-from-region",
		kMsgMenuAction);
	add_action(tempo, "Set Tempo from Edit Range = Bar",
		"set-tempo-from-edit-range", kMsgMenuAction);
	edit->AddItem(tempo);
	add_action(edit, "Smart Mode", "set-mouse-mode-object-range", kMsgMenuAction);
	add_action(edit, "Show Automation", "show-touched-automation",
		kMsgMenuAction);
	edit->AddSeparatorItem();
	add_action(edit, "Preferences", "menu-show-preferences", kMsgOptions);
	fMenu->AddItem(edit);

	// Lane 4: Ardour's Region menu. Mute toggles the selected clip.
	// Remove deletes it. The rest wait for the backend.
	BMenu* region = new BMenu("Region");
	add_action(region, "Insert Region from Source List",
		"insert-region-from-source-list", kMsgMenuAction);
	add_action(region, "Play Selected Regions", "play-selected-regions",
		kMsgMenuAction);
	add_action(region, "Tag Selected Regions", "tag-selected-regions",
		kMsgMenuAction);
	region->AddSeparatorItem();
	add_action(region, "Group Selected Regions", "group-selected-regions",
		kMsgMenuAction);
	add_action(region, "Ungroup Selected Regions", "ungroup-selected-regions",
		kMsgMenuAction);
	region->AddSeparatorItem();
	add_action(region, "Loop", "loop-region", kMsgMenuAction);
	add_action(region, "Rename...", "rename-region", kMsgMenuAction);
	add_action(region, "Loudness Analysis...", "loudness-analyze-region",
		kMsgMenuAction);
	add_action(region, "Spectral Analysis...", "spectral-analyze-region",
		kMsgMenuAction);
	BMenu* regionEdit = new BMenu("Edit");
	add_action(regionEdit, "Edit in separate window...",
		"edit-region-dedicated-window", kMsgMenuAction);
	regionEdit->AddSeparatorItem();
	add_action(regionEdit, "Combine", "combine-regions", kMsgMenuAction);
	add_action(regionEdit, "Uncombine", "uncombine-regions", kMsgMenuAction);
	add_action(regionEdit, "Pitch Shift...", "pitch-shift-region",
		kMsgMenuAction);
	add_action(regionEdit, "Split at Percussion Onsets",
		"split-region-at-transients", kMsgMenuAction);
	add_action(regionEdit, "Make Mono Regions", "split-multichannel-region",
		kMsgMenuAction);
	add_action(regionEdit, "Close Gaps", "close-region-gaps", kMsgMenuAction);
	add_action(regionEdit, "Place Transient", "place-transient", kMsgMenuAction);
	add_action(regionEdit, "Rhythm Ferret...", "show-rhythm-ferret",
		kMsgMenuAction);
	add_action(regionEdit, "Strip Silence...", "strip-region-silence",
		kMsgMenuAction);
	add_action(regionEdit, "Reverse", "reverse-region", kMsgMenuAction);
	region->AddItem(regionEdit);
	BMenu* layering = new BMenu("Layering");
	add_action(layering, "Raise to Top", "raise-region-to-top", kMsgMenuAction);
	add_action(layering, "Raise", "raise-region", kMsgMenuAction);
	add_action(layering, "Lower", "lower-region", kMsgMenuAction);
	add_action(layering, "Lower to Bottom", "lower-region-to-bottom",
		kMsgMenuAction);
	region->AddItem(layering);
	BMenu* regionMidi = new BMenu("MIDI");
	add_action(regionMidi, "Transpose...", "transpose-region", kMsgMenuAction);
	add_action(regionMidi, "Insert Patch Change...", "insert-patch-change",
		kMsgMenuAction);
	add_action(regionMidi, "Quantize...", "quantize-region", kMsgMenuAction);
	add_action(regionMidi, "Legatize", "legatize-region", kMsgMenuAction);
	add_action(regionMidi, "Remove Overlap", "remove-overlap", kMsgMenuAction);
	add_action(regionMidi, "Transform...", "transform-region", kMsgMenuAction);
	add_action(regionMidi, "Unlink all selected regions", "fork-region",
		kMsgMenuAction);
	add_action(regionMidi, "Unlink from unselected",
		"fork-regions-from-unselected", kMsgMenuAction);
	add_action(regionMidi, "Deinterlace Into Layers", "deinterlace-midi",
		kMsgMenuAction);
	add_action(regionMidi, "List Editor...", "show-region-list-editor",
		kMsgMenuAction);
	region->AddItem(regionMidi);
	BMenu* gain = new BMenu("Gain");
	add_action(gain, "Opaque", "toggle-opaque-region", kMsgMenuAction);
	add_action(gain, "Mute", "toggle-region-mute", kMsgMenuAction);
	add_action(gain, "Normalize...", "normalize-region", kMsgMenuAction);
	add_action(gain, "Boost Gain", "boost-region-gain", kMsgMenuAction);
	add_action(gain, "Cut Gain", "cut-region-gain", kMsgMenuAction);
	add_action(gain, "Reset Gain", "reset-region-gain", kMsgMenuAction);
	add_action(gain, "Reset Envelope", "reset-region-gain-envelopes",
		kMsgMenuAction);
	add_action(gain, "Invert Polarity", "toggle-region-polarity",
		kMsgMenuAction);
	add_action(gain, "Envelope Active", "toggle-region-gain-envelope-active",
		kMsgMenuAction);
	region->AddItem(gain);
	BMenu* position = new BMenu("Position");
	add_action(position, "Move to Original Position", "naturalize-region",
		kMsgMenuAction);
	add_action(position, "Snap Position to Grid", "snap-regions-to-grid",
		kMsgMenuAction);
	position->AddSeparatorItem();
	add_action(position, "Align Start", "align-regions-start", kMsgMenuAction);
	add_action(position, "Align End", "align-regions-end", kMsgMenuAction);
	add_action(position, "Align Sync", "align-regions-sync", kMsgMenuAction);
	add_action(position, "Align Start Relative", "align-regions-start-relative",
		kMsgMenuAction);
	position->AddSeparatorItem();
	add_action(position, "Lock (toggle)", "toggle-region-lock", kMsgMenuAction);
	add_action(position, "Lock to Video", "toggle-region-video-lock",
		kMsgMenuAction);
	add_action(position, "Set Sync Position", "set-region-sync-position",
		kMsgMenuAction);
	add_action(position, "Remove Sync", "remove-region-sync", kMsgMenuAction);
	position->AddSeparatorItem();
	add_action(position, "Nudge Later", "nudge-forward", kMsgMenuAction);
	add_action(position, "Nudge Earlier", "nudge-backward", kMsgMenuAction);
	add_action(position, "Nudge Later by Capture Offset",
		"nudge-forward-by-capture-offset", kMsgMenuAction);
	add_action(position, "Nudge Earlier by Capture Offset",
		"nudge-backward-by-capture-offset", kMsgMenuAction);
	position->AddSeparatorItem();
	add_action(position, "Sequence Regions", "sequence-regions", kMsgMenuAction);
	region->AddItem(position);
	BMenu* regionMarkers = new BMenu("Markers");
	add_action(regionMarkers, "Add Region Cue Marker", "add-region-cue-marker",
		kMsgMenuAction);
	add_action(regionMarkers, "Clear Region Cue Markers",
		"clear-region-cue-markers", kMsgMenuAction);
	regionMarkers->AddSeparatorItem();
	add_action(regionMarkers, "Convert Region Cue Markers to CD Markers",
		"make-region-markers-cd", kMsgMenuAction);
	add_action(regionMarkers, "Convert Region Cue Markers to Location Markers",
		"make-region-markers-global", kMsgMenuAction);
	region->AddItem(regionMarkers);
	BMenu* trim = new BMenu("Trim");
	add_action(trim, "Trim Start at Edit Point", "trim-front", kMsgMenuAction);
	add_action(trim, "Trim End at Edit Point", "trim-back", kMsgMenuAction);
	add_action(trim, "Trim to Loop", "trim-region-to-loop", kMsgMenuAction);
	add_action(trim, "Trim to Punch", "trim-region-to-punch", kMsgMenuAction);
	add_action(trim, "Trim to Previous", "trim-to-previous-region",
		kMsgMenuAction);
	add_action(trim, "Trim to Next", "trim-to-next-region", kMsgMenuAction);
	region->AddItem(trim);
	BMenu* ranges = new BMenu("Ranges");
	add_action(ranges, "Set Loop Range", "set-loop-from-region", kMsgMenuAction);
	add_action(ranges, "Set Punch", "set-punch-from-region", kMsgMenuAction);
	add_action(ranges, "Add Single Range Marker",
		"add-range-marker-from-region", kMsgMenuAction);
	add_action(ranges, "Add Range Marker Per Region",
		"add-range-markers-from-region", kMsgMenuAction);
	add_action(ranges, "Set Range Selection", "set-selection-from-region",
		kMsgMenuAction);
	region->AddItem(ranges);
	BMenu* fades = new BMenu("Fades");
	add_action(fades, "Fade In", "toggle-region-fade-in", kMsgMenuAction);
	add_action(fades, "Fade Out", "toggle-region-fade-out", kMsgMenuAction);
	add_action(fades, "Fades", "toggle-region-fades", kMsgMenuAction);
	region->AddItem(fades);
	BMenu* duplicate = new BMenu("Duplicate");
	add_action(duplicate, "Duplicate", "duplicate-region", kMsgMenuAction);
	add_action(duplicate, "Multi-Duplicate...", "multi-duplicate-region",
		kMsgMenuAction);
	add_action(duplicate, "Fill Track", "region-fill-track", kMsgMenuAction);
	region->AddItem(duplicate);
	add_action(region, "Export...", "export-region", kMsgMenuAction);
	add_action(region, "Bounce (without processing)",
		"bounce-regions-unprocessed", kMsgMenuAction);
	add_action(region, "Bounce (with processing)", "bounce-regions-processed",
		kMsgMenuAction);
	region->AddSeparatorItem();
	add_action(region, "Remove", "remove-region", kMsgDeleteClip);
	fMenu->AddItem(region);

	// Studio One's Song menu. Setup opens the song window. The export
	// commands do not write a file.
	BMenu* song = new BMenu("Song");
	add_action(song, "Song Setup...", "song-setup", kMsgSongSetup, '.');
	song->AddSeparatorItem();
	add_action(song, "Import Song Data...", "import-song-data", kMsgMenuAction);
	song->AddSeparatorItem();
	add_action(song, "Export Mixdown...", "export-mixdown", kMsgMenuAction, 'E');
	add_action(song, "Export Stems...", "export-stems", kMsgMenuAction, 'E',
		B_COMMAND_KEY | B_SHIFT_KEY);
	song->AddSeparatorItem();
	add_action(song, "Add to Project", "add-to-project", kMsgMenuAction);
	add_action(song, "Update Mastering File", "update-mastering-file",
		kMsgMenuAction);
	song->AddSeparatorItem();
	add_action(song, "Print Score...", "print-score", kMsgMenuAction);
	song->AddSeparatorItem();
	add_action(song, "Remove Unused Files", "remove-unused-files",
		kMsgMenuAction);
	add_action(song, "Copy External Files", "copy-external-files",
		kMsgMenuAction);
	fMenu->AddItem(song);

	// Lane 5: Ardour's Track menu. Mixbus-only items are omitted.
	// Import stays on Session, where stock Ardour puts it.
	BMenu* track = new BMenu("Track");
	add_action(track, "Add New Track, Bus, VCA or Foldback...", "AddTrackBus",
		kMsgAddTrackBus);
	add_action(track, "Find Display Track/Bus...",
		"find-and-display-stripable", kMsgMenuAction);
	add_action(track, "Duplicate Tracks/Busses...", "duplicate-routes",
		kMsgMenuAction);
	track->AddSeparatorItem();
	add_action(track, "Toggle Record Enable", "track-record-enable-toggle",
		kMsgMenuAction);
	add_action(track, "Toggle Solo", "track-solo-toggle", kMsgMenuAction);
	add_action(track, "Toggle Mute", "track-mute-toggle", kMsgMenuAction);
	BMenu* playlists = new BMenu("Playlists");
	add_action(playlists, "Show Playlist Selector", "show-plist-selector",
		kMsgMenuAction);
	playlists->AddSeparatorItem();
	add_action(playlists, "New Playlist For All Tracks",
		"new-playlists-for-all-tracks", kMsgMenuAction);
	add_action(playlists, "New Playlist For Rec-Armed Tracks",
		"new-playlists-for-armed-tracks", kMsgMenuAction);
	add_action(playlists, "New Playlist For Selected Tracks",
		"new-playlists-for-selected-tracks", kMsgMenuAction);
	playlists->AddSeparatorItem();
	add_action(playlists, "Copy Playlist For All Tracks",
		"copy-playlists-for-all-tracks", kMsgMenuAction);
	add_action(playlists, "Copy Playlist For Rec-Armed Tracks",
		"copy-playlists-for-armed-tracks", kMsgMenuAction);
	add_action(playlists, "Copy Playlist For Selected Tracks",
		"copy-playlists-for-selected-tracks", kMsgMenuAction);
	track->AddItem(playlists);
	track->AddSeparatorItem();
	add_action(track, "Insert Time", "insert-time", kMsgMenuAction);
	add_action(track, "Remove Time", "remove-time", kMsgMenuAction);
	add_action(track, "Remove Gaps", "remove-gaps", kMsgMenuAction);
	track->AddSeparatorItem();
	add_action(track, "Move Selected Tracks Up", "move-selected-tracks-up",
		kMsgMenuAction);
	add_action(track, "Move Selected Tracks Down", "move-selected-tracks-down",
		kMsgMenuAction);
	BMenu* height = new BMenu("Height");
	add_action(height, "Fit Selection (Vertical)", "fit-selection",
		kMsgMenuAction);
	add_action(height, "Largest", "track-height-largest", kMsgMenuAction);
	add_action(height, "Larger", "track-height-larger", kMsgMenuAction);
	add_action(height, "Large", "track-height-large", kMsgMenuAction);
	add_action(height, "Normal", "track-height-normal", kMsgMenuAction);
	add_action(height, "Small", "track-height-small", kMsgMenuAction);
	track->AddItem(height);
	track->AddSeparatorItem();
	add_action(track, "Toggle Active", "toggle-track-active", kMsgMenuAction);
	add_action(track, "Remove Selected Track(s)", "remove-track",
		kMsgMenuAction);
	fMenu->AddItem(track);

	// Lane 2: Ardour's Transport menu. The disabled skip-playback item
	// and the second Follow Range entry in ardour.menus.in are omitted.
	BMenu* transport = new BMenu("Transport");
	add_action(transport, "Start/Stop", "ToggleRoll", kMsgPlay);
	BMenu* play = new BMenu("Play");
	add_action(play, "Play Selection", "PlaySelection", kMsgMenuAction);
	add_action(play, "Solo Selection", "solo-selection", kMsgMenuAction);
	add_action(play, "Play w/Preroll", "PlayPreroll", kMsgMenuAction);
	add_action(play, "Start/Continue/Stop", "ToggleRollMaybe", kMsgMenuAction);
	add_action(play, "Play from Edit Point and Return",
		"play-from-edit-point-and-return", kMsgMenuAction);
	add_action(play, "Play Loop Range", "Loop", kMsgMenuAction);
	transport->AddItem(play);
	add_action(transport, "Start Recording", "record-roll", kMsgMenuAction);
	add_action(transport, "Stop and Forget Capture", "ToggleRollForgetCapture",
		kMsgMenuAction);
	add_action(transport, "Enable Record", "Record", kMsgMenuAction);
	add_action(transport, "Record w/Preroll", "RecordPreroll", kMsgMenuAction);
	add_action(transport, "Record w/Count-In", "RecordCountIn", kMsgMenuAction);
	transport->AddSeparatorItem();
	add_action(transport, "Forward", "Forward", kMsgMenuAction);
	add_action(transport, "Rewind", "Rewind", kMsgRewind);
	add_action(transport, "Transition to Roll", "TransitionToRoll",
		kMsgMenuAction);
	add_action(transport, "Transition to Reverse", "TransitionToReverse",
		kMsgMenuAction);
	transport->AddSeparatorItem();
	add_action(transport, "Set Loop from Selection", "set-loop-from-edit-range",
		kMsgMenuAction);
	add_action(transport, "Set Punch from Selection",
		"set-punch-from-edit-range", kMsgMenuAction);
	add_action(transport, "Set Session Start/End from Selection",
		"set-session-from-edit-range", kMsgMenuAction);
	BMenu* playhead = new BMenu("Playhead");
	add_action(playhead, "Playhead to Mouse", "set-playhead", kMsgMenuAction);
	add_action(playhead, "Playhead to Active Mark", "playhead-to-edit",
		kMsgMenuAction);
	add_action(playhead, "Center Playhead", "center-playhead", kMsgMenuAction);
	playhead->AddSeparatorItem();
	add_action(playhead, "Nudge Playhead Forward", "nudge-playhead-forward",
		kMsgMenuAction);
	add_action(playhead, "Nudge Playhead Backward", "nudge-playhead-backward",
		kMsgMenuAction);
	playhead->AddSeparatorItem();
	add_action(playhead, "Move to Next Transient", "tab-to-transient-forwards",
		kMsgMenuAction);
	add_action(playhead, "Move to Previous Transient",
		"tab-to-transient-backwards", kMsgMenuAction);
	playhead->AddSeparatorItem();
	add_action(playhead, "Playhead to Next Grid", "playhead-forward-to-grid",
		kMsgMenuAction);
	add_action(playhead, "Playhead to Previous Grid",
		"playhead-backward-to-grid", kMsgMenuAction);
	playhead->AddSeparatorItem();
	add_action(playhead, "Playhead to Next Region Boundary",
		"playhead-to-next-region-boundary", kMsgMenuAction);
	add_action(playhead, "Playhead to Previous Region Boundary",
		"playhead-to-previous-region-boundary", kMsgMenuAction);
	add_action(playhead, "Playhead to Next Region Boundary (No Track Selection)",
		"playhead-to-next-region-boundary-noselection", kMsgMenuAction);
	add_action(playhead, "Playhead to Previous Region Boundary (No Track Selection)",
		"playhead-to-previous-region-boundary-noselection", kMsgMenuAction);
	add_action(playhead, "Playhead to Next Region Sync",
		"playhead-to-next-region-sync", kMsgMenuAction);
	add_action(playhead, "Playhead to Previous Region Sync",
		"playhead-to-previous-region-sync", kMsgMenuAction);
	playhead->AddSeparatorItem();
	add_action(playhead, "Jump to Next Mark", "jump-forward-to-mark",
		kMsgMenuAction);
	add_action(playhead, "Jump to Previous Mark", "jump-backward-to-mark",
		kMsgMenuAction);
	playhead->AddSeparatorItem();
	add_action(playhead, "Jump to Loop Start", "jump-to-loop-start",
		kMsgMenuAction);
	add_action(playhead, "Jump to Loop End", "jump-to-loop-end", kMsgMenuAction);
	playhead->AddSeparatorItem();
	add_action(playhead, "Go to Zero", "GotoZero", kMsgRewind);
	add_action(playhead, "Go to Start", "GotoStart", kMsgMenuAction);
	add_action(playhead, "Go to End", "GotoEnd", kMsgMenuAction);
	add_action(playhead, "Go to Wall Clock", "GotoWallClock", kMsgMenuAction);
	transport->AddItem(playhead);
	BMenu* activeMark = new BMenu("Active Mark");
	add_action(activeMark, "To Next Region Boundary",
		"selected-marker-to-next-region-boundary", kMsgMenuAction);
	add_action(activeMark, "To Previous Region Boundary",
		"selected-marker-to-previous-region-boundary", kMsgMenuAction);
	add_action(activeMark, "To Next Region Sync",
		"edit-cursor-to-next-region-sync", kMsgMenuAction);
	add_action(activeMark, "To Previous Region Sync",
		"edit-cursor-to-previous-region-sync", kMsgMenuAction);
	transport->AddItem(activeMark);
	BMenu* markers = new BMenu("Markers");
	add_action(markers, "Add Mark from Playhead", "add-location-from-playhead",
		kMsgMenuAction);
	add_action(markers, "Remove Mark at Playhead",
		"remove-location-from-playhead", kMsgMenuAction);
	add_action(markers, "Toggle Mark at Playhead",
		"toggle-location-at-playhead", kMsgMenuAction);
	markers->AddSeparatorItem();
	for (int mark = 1; mark <= 9; mark++) {
		char label[32];
		char action[32];
		snprintf(label, sizeof(label), "Locate to Mark %d", mark);
		snprintf(action, sizeof(action), "goto-mark-%d", mark);
		add_action(markers, label, action, kMsgMenuAction);
	}
	markers->AddSeparatorItem();
	add_action(markers, "Set Session Start from Playhead",
		"set-session-start-from-playhead", kMsgMenuAction);
	add_action(markers, "Set Session End from Playhead",
		"set-session-end-from-playhead", kMsgMenuAction);
	transport->AddItem(markers);
	BMenu* cues = new BMenu("Cues");
	static const char* kCueLetters[] = {
		"A", "B", "C", "D", "E", "F", "G", "H"
	};
	for (int cue = 0; cue < 8; cue++) {
		char label[32];
		char action[32];
		snprintf(label, sizeof(label), "Trigger Cue %s", kCueLetters[cue]);
		snprintf(action, sizeof(action), "trigger-cue-%d", cue);
		add_action(cues, label, action, kMsgMenuAction);
	}
	transport->AddItem(cues);
	transport->AddSeparatorItem();
	add_action(transport, "Time Master", "ToggleTimeMaster", kMsgMenuAction);
	add_action(transport, "Punch In/Out", "TogglePunch", kMsgMenuAction);
	add_action(transport, "Punch In", "TogglePunchIn", kMsgMenuAction);
	add_action(transport, "Punch Out", "TogglePunchOut", kMsgMenuAction);
	add_action(transport, "Auto Input", "ToggleAutoInput", kMsgMenuAction);
	add_action(transport, "Follow Range", "ToggleFollowEdits", kMsgMenuAction);
	add_action(transport, "Auto Play", "ToggleAutoPlay", kMsgMenuAction);
	add_action(transport, "Auto Return", "ToggleAutoReturn", kMsgMenuAction);
	add_action(transport, "Click", "ToggleClick", kMsgMenuAction);
	add_action(transport, "Follow Playhead", "toggle-follow-playhead",
		kMsgMenuAction);
	add_action(transport, "Stationary Playhead", "toggle-stationary-playhead",
		kMsgMenuAction);
	add_action(transport, "Use External Positional Sync Source",
		"ToggleExternalSync", kMsgMenuAction);
	add_action(transport, "Panic (Send MIDI all-notes-off)", "panic",
		kMsgMenuAction);
	fMenu->AddItem(transport);

	// Lane 6: Ardour's View menu. Show Editor Mixer toggles the console.
	BMenu* view = new BMenu("View");
	add_action(view, "Maximise Editor Space", "ToggleMaximalEditor",
		kMsgMenuAction);
	add_action(view, "Maximise Mixer Space", "ToggleMaximalMixer",
		kMsgMenuAction);
	view->AddSeparatorItem();
	BMenu* layers = new BMenu("Region Layers");
	add_action(layers, "Stacked layer display", "layer-display-stacked",
		kMsgMenuAction);
	add_action(layers, "Overlaid layer display", "layer-display-overlaid",
		kMsgMenuAction);
	view->AddItem(layers);
	BMenu* automation = new BMenu("Automation");
	add_action(automation, "Show Automation",
		"toggle-all-existing-automation", kMsgMenuAction);
	add_action(automation, "Add Gain Point", "auto-point", kMsgMenuAction);
	add_action(automation, "Add Pan Point", "auto-point-pan", kMsgMenuAction);
	add_action(automation, "Add Plugin Point", "auto-point-plugin",
		kMsgMenuAction);
	view->AddItem(automation);
	view->AddSeparatorItem();
	BMenu* primary = new BMenu("Primary Clock");
	add_action(primary, "Focus On Clock", "focus-on-clock", kMsgMenuAction);
	add_action(primary, "Timecode", "primary-clock-timecode", kMsgMenuAction);
	add_action(primary, "Bars Beats", "primary-clock-bbt", kMsgMenuAction);
	add_action(primary, "Minutes Seconds", "primary-clock-minsec",
		kMsgMenuAction);
	add_action(primary, "Samples", "primary-clock-samples", kMsgMenuAction);
	view->AddItem(primary);
	BMenu* secondary = new BMenu("Secondary Clock");
	add_action(secondary, "Timecode", "secondary-clock-timecode",
		kMsgMenuAction);
	add_action(secondary, "Bars Beats", "secondary-clock-bbt", kMsgMenuAction);
	add_action(secondary, "Minutes Seconds", "secondary-clock-minsec",
		kMsgMenuAction);
	add_action(secondary, "Samples", "secondary-clock-samples", kMsgMenuAction);
	view->AddItem(secondary);
	BMenu* rulers = new BMenu("Rulers");
	add_action(rulers, "Mins:Secs", "toggle-minsec-ruler", kMsgMenuAction);
	add_action(rulers, "Timecode", "toggle-timecode-ruler", kMsgMenuAction);
	add_action(rulers, "Samples", "toggle-samples-ruler", kMsgMenuAction);
	add_action(rulers, "Bars:Beats", "toggle-bbt-ruler", kMsgMenuAction);
	rulers->AddSeparatorItem();
	add_action(rulers, "Time Signature", "toggle-meter-ruler", kMsgMenuAction);
	add_action(rulers, "Tempo", "toggle-tempo-ruler", kMsgMenuAction);
	add_action(rulers, "Range Markers", "toggle-range-ruler", kMsgMenuAction);
	add_action(rulers, "Arrangement", "toggle-arrangement-ruler",
		kMsgMenuAction);
	add_action(rulers, "Location Markers", "toggle-marker-ruler",
		kMsgMenuAction);
	rulers->AddSeparatorItem();
	add_action(rulers, "Video Timeline", "toggle-video-ruler", kMsgMenuAction);
	view->AddItem(rulers);
	view->AddSeparatorItem();
	BMenu* zoom = new BMenu("Zoom");
	add_action(zoom, "Zoom In", "temporal-zoom-in", kMsgMenuAction);
	add_action(zoom, "Zoom Out", "temporal-zoom-out", kMsgMenuAction);
	add_action(zoom, "Zoom to Session", "zoom-to-session", kMsgMenuAction);
	add_action(zoom, "Zoom to Extents", "zoom-to-extents", kMsgMenuAction);
	add_action(zoom, "Zoom to Selection", "zoom-to-selection", kMsgMenuAction);
	add_action(zoom, "Zoom to Selection (Horizontal)",
		"zoom-to-selection-horiz", kMsgMenuAction);
	add_action(zoom, "Fit Selection (Vertical)", "fit-selection",
		kMsgMenuAction);
	add_action(zoom, "Toggle Zoom State", "toggle-zoom", kMsgMenuAction);
	add_action(zoom, "Expand Track Height", "expand-tracks", kMsgMenuAction);
	add_action(zoom, "Shrink Track Height", "shrink-tracks", kMsgMenuAction);
	view->AddItem(zoom);
	BMenu* focus = new BMenu("Zoom Focus");
	add_action(focus, "Left", "zoom-focus-left", kMsgMenuAction);
	add_action(focus, "Right", "zoom-focus-right", kMsgMenuAction);
	add_action(focus, "Center", "zoom-focus-center", kMsgMenuAction);
	add_action(focus, "Playhead", "zoom-focus-playhead", kMsgMenuAction);
	add_action(focus, "Mouse", "zoom-focus-mouse", kMsgMenuAction);
	add_action(focus, "Edit point", "zoom-focus-edit", kMsgMenuAction);
	add_action(focus, "Next Zoom Focus", "cycle-zoom-focus", kMsgMenuAction);
	view->AddItem(focus);
	BMenu* scroll = new BMenu("Scroll");
	add_action(scroll, "Scroll Tracks Down", "scroll-tracks-down",
		kMsgMenuAction);
	add_action(scroll, "Scroll Tracks Up", "scroll-tracks-up", kMsgMenuAction);
	add_action(scroll, "Scroll Forward", "scroll-forward", kMsgMenuAction);
	add_action(scroll, "Scroll Backward", "scroll-backward", kMsgMenuAction);
	view->AddItem(scroll);
	view->AddSeparatorItem();
	BMenu* video = new BMenu("Video Monitor");
	add_action(video, "Original Size", "zoom-vmon-100", kMsgMenuAction);
	add_action(video, "Letterbox", "toggle-vmon-letterbox", kMsgMenuAction);
	video->AddSeparatorItem();
	add_action(video, "Always on Top", "toggle-vmon-ontop", kMsgMenuAction);
	add_action(video, "Fullscreen", "toggle-vmon-fullscreen", kMsgMenuAction);
	video->AddSeparatorItem();
	add_action(video, "Timecode", "toggle-vmon-timecode", kMsgMenuAction);
	add_action(video, "Frame number", "toggle-vmon-frame", kMsgMenuAction);
	add_action(video, "Timecode Background", "toggle-vmon-osdbg",
		kMsgMenuAction);
	view->AddItem(video);
	view->AddSeparatorItem();
	BMenu* saved = new BMenu("Editor Views");
	for (int state = 1; state <= 12; state++) {
		char saveLabel[32];
		char gotoLabel[32];
		char saveAction[32];
		char gotoAction[32];
		snprintf(saveLabel, sizeof(saveLabel), "Save View %d", state);
		snprintf(gotoLabel, sizeof(gotoLabel), "Go to View %d", state);
		snprintf(saveAction, sizeof(saveAction), "save-visual-state-%d", state);
		snprintf(gotoAction, sizeof(gotoAction), "goto-visual-state-%d", state);
		add_action(saved, saveLabel, saveAction, kMsgMenuAction);
		add_action(saved, gotoLabel, gotoAction, kMsgMenuAction);
	}
	view->AddItem(saved);
	view->AddSeparatorItem();
	fTipsItem = add_action(view, "Tool Tips", "toggle-tool-tips",
		kMsgMenuAction);
	fTipsItem->SetMarked(true);
	fMixerItem = add_action(view, "Show Editor Mixer", "show-editor-mixer",
		kMsgToggleMixer);
	fMixerItem->SetMarked(true);
	add_action(view, "Show Editor List", "show-editor-list", kMsgMenuAction);
	add_action(view, "Show Editor Properties Box", "show-editor-props",
		kMsgMenuAction);
	add_action(view, "Show Summary", "ToggleSummary", kMsgMenuAction);
	add_action(view, "Show Vertical Summary", "ToggleVerticalSummary",
		kMsgMenuAction);
	add_action(view, "Show Group Tabs", "ToggleGroupTabs", kMsgMenuAction);
	add_action(view, "Show Marker Lines", "show-marker-lines", kMsgMenuAction);
	view->AddSeparatorItem();
	add_action(view, "Cue Page: Show Sidebar List", "ToggleTriggerList",
		kMsgMenuAction);
	add_action(view, "Cue Page: Show Properties Bottom", "ToggleTriggerProps",
		kMsgMenuAction);
	view->AddSeparatorItem();
	add_action(view, "Mixer: Show Sidebar List", "ToggleMixerList",
		kMsgMenuAction);
	add_action(view, "Mixer: Show VCAs", "ToggleVCAPane", kMsgMenuAction);
	add_action(view, "Mixer: Show Monitor Section", "ToggleMonitorSection",
		kMsgMenuAction);
	add_action(view, "Mixer: Show Foldback Strip", "ToggleFoldbackStrip",
		kMsgMenuAction);
	fMenu->AddItem(view);

	// Lane 7: Ardour's Window menu. Editor Hide is left unwired so the
	// main window stays up. Audio/MIDI Setup and Preferences > Show open
	// the options window.
	BMenu* window = new BMenu("Window");
	add_action(window, "Audio/MIDI Setup", "toggle-audio-midi-setup",
		kMsgOptions);
	window->AddSeparatorItem();
	BMenu* editorMenu = new BMenu("Editor");
	add_action(editorMenu, "Show Editor", "show-editor", kMsgMenuAction);
	add_action(editorMenu, "Hide", "hide-editor", kMsgMenuAction);
	add_action(editorMenu, "Attach", "attach-editor", kMsgMenuAction);
	add_action(editorMenu, "Detach", "detach-editor", kMsgMenuAction);
	window->AddItem(editorMenu);
	BMenu* mixerMenu = new BMenu("Mixer");
	add_action(mixerMenu, "Show Mixer", "show-mixer", kMsgMenuAction);
	add_action(mixerMenu, "Hide", "hide-mixer", kMsgMenuAction);
	add_action(mixerMenu, "Attach", "attach-mixer", kMsgMenuAction);
	add_action(mixerMenu, "Detach", "detach-mixer", kMsgMenuAction);
	window->AddItem(mixerMenu);
	BMenu* recorderMenu = new BMenu("Recorder");
	add_action(recorderMenu, "Show Recorder", "show-recorder", kMsgMenuAction);
	add_action(recorderMenu, "Hide", "hide-recorder", kMsgMenuAction);
	add_action(recorderMenu, "Attach", "attach-recorder", kMsgMenuAction);
	add_action(recorderMenu, "Detach", "detach-recorder", kMsgMenuAction);
	window->AddItem(recorderMenu);
	BMenu* cueMenu = new BMenu("Cue Grid");
	add_action(cueMenu, "Show Cues", "show-trigger", kMsgMenuAction);
	add_action(cueMenu, "Hide", "hide-trigger", kMsgMenuAction);
	add_action(cueMenu, "Attach", "attach-trigger", kMsgMenuAction);
	add_action(cueMenu, "Detach", "detach-trigger", kMsgMenuAction);
	window->AddItem(cueMenu);
	BMenu* prefsMenu = new BMenu("Preferences");
	add_action(prefsMenu, "Show", "show-preferences", kMsgOptions);
	add_action(prefsMenu, "Hide", "hide-preferences", kMsgMenuAction);
	add_action(prefsMenu, "Attach", "attach-preferences", kMsgMenuAction);
	add_action(prefsMenu, "Detach", "detach-preferences", kMsgMenuAction);
	window->AddItem(prefsMenu);
	add_action(window, "Meterbridge", "toggle-meterbridge", kMsgMenuAction);
	add_action(window, "Realtime Analyzer", "toggle-rtawindow", kMsgMenuAction);
	add_action(window, "Locations", "toggle-locations", kMsgMenuAction);
	add_action(window, "Big Clock", "toggle-big-clock", kMsgMenuAction);
	add_action(window, "Transport Controls", "toggle-big-transport",
		kMsgMenuAction);
	add_action(window, "Virtual Keyboard", "toggle-virtual-keyboard",
		kMsgMenuAction);
	add_action(window, "Library Downloader", "toggle-library-downloader",
		kMsgMenuAction);
	window->AddSeparatorItem();
	add_action(window, "Video Monitor", "ToggleJadeo", kMsgMenuAction);
	window->AddSeparatorItem();
	add_action(window, "Audio Connections", "toggle-audio-connection-manager",
		kMsgMenuAction);
	add_action(window, "MIDI Connections", "toggle-midi-connection-manager",
		kMsgMenuAction);
	window->AddSeparatorItem();
	add_action(window, "Tracks and Busses", "toggle-inspector", kMsgMenuAction);
	add_action(window, "Bundle Manager", "toggle-bundle-manager",
		kMsgMenuAction);
	window->AddSeparatorItem();
	add_action(window, "Plugin Manager", "toggle-plugin-manager",
		kMsgMenuAction);
	add_action(window, "I/O Plugins", "toggle-io-plugins", kMsgMenuAction);
	window->AddSeparatorItem();
	add_action(window, "Scripting", "toggle-luawindow", kMsgMenuAction);
	add_action(window, "Templates", "ManageTemplates", kMsgMenuAction);
	add_action(window, "Transport Masters", "toggle-transport-masters",
		kMsgMenuAction);
	add_action(window, "Keyboard Shortcuts", "toggle-key-editor",
		kMsgMenuAction);
	window->AddSeparatorItem();
	add_action(window, "Plugin DSP Load", "toggle-plugin-dsp-load",
		kMsgMenuAction);
	add_action(window, "Performance Meters", "toggle-dsp-statistics",
		kMsgMenuAction);
	window->AddSeparatorItem();
	add_action(window, "MIDI Tracer", "NewMIDITracer", kMsgMenuAction);
	add_action(window, "Log", "toggle-log-window", kMsgMenuAction);
	fMenu->AddItem(window);

	// Lane 8: Ardour's Help menu. About opens a notice. The web links
	// keep their action names and do not open a page.
	BMenu* help = new BMenu("Help");
	add_action(help, "About", "toggle-about", kMsgMenuAction);
	add_action(help, "Chat", "chat", kMsgMenuAction);
	add_action(help, "Tutorial", "tutorial", kMsgMenuAction);
	add_action(help, "Reference", "reference", kMsgMenuAction);
	add_action(help, "User Forums", "forums", kMsgMenuAction);
	add_action(help, "How to Report a Bug", "howto-report", kMsgMenuAction);
	add_action(help, "Report a Bug", "tracker", kMsgMenuAction);
	add_action(help, "Website", "website", kMsgMenuAction);
	add_action(help, "Development", "website-dev", kMsgMenuAction);
	fMenu->AddItem(help);

	set_menu_targets(fMenu, this);
}

void
MainWindow::Show()
{
	// Layout while this thread still holds the lock taken in the constructor.
	// BWindow::Show() starts the window thread and drops that lock.
	// Painting happens on that thread. A fill sent outside an update is
	// clipped away while the show's update is still pending.
	Relayout();
	if (fArrange != NULL)
		fArrange->MakeFocus(true);
	BWindow::Show();
	PostMessage(kMsgPaint);
}

void
MainWindow::SyncPaint()
{
	// Finish the show update on the window thread, then ask for a fresh one.
	EnableUpdates();
	Sync();
	if (NeedsUpdate()) {
		BMessage update(_UPDATE_);
		BWindow::DispatchMessage(&update, this);
	}

	Relayout();
	InvalidateSong();
	Sync();
	UpdateIfNeeded();
}

float
MainWindow::MenuHeight() const
{
	float height = fMenu != NULL ? fMenu->Bounds().Height() : 22;
	if (height < 8)
		height = 22;
	return height;
}

void
MainWindow::Relayout()
{
	float width = Bounds().Width();
	float height = Bounds().Height();
	float menuH = MenuHeight();
	const float transportH = 64;
	const float trackW = 196;
	const float inspectorW = 268;
	bool docked = fMixerOpen && !fMixerDetached;
	float splitH = docked ? 6 : 0;

	fMenu->MoveTo(0, 0);
	fMenu->ResizeTo(width, menuH);

	float y = menuH;
	fTransport->MoveTo(0, y);
	fTransport->ResizeTo(width, transportH);
	y += transportH;

	float bodyH = height - y;
	if (bodyH < 80)
		bodyH = 80;

	float mixerH = 0;
	if (docked) {
		mixerH = fMixerHeight;
		if (mixerH < 120)
			mixerH = 120;
		if (bodyH - mixerH - splitH < 160)
			mixerH = bodyH - splitH - 160;
		if (mixerH < 90)
			mixerH = 90;
		fMixerHeight = mixerH;
	}
	float arrangeH = bodyH - mixerH - splitH;
	if (docked) {
		// A second automation lane keeps its 56 px. The mixer gives up
		// a little height so the lane is not clipped. The saved split
		// stays put for the next time the lanes are closed.
		float stack = fSong.rulerHeight + 12.f;
		for (int i = 0; i < (int)fSong.tracks.size(); i++)
			stack += fSong.TrackExtent(i);
		float slack = arrangeH - stack;
		if (slack < 6.f) {
			float take = 6.f - slack;
			if (mixerH - take < 120.f)
				take = mixerH - 120.f;
			if (take > 0.f) {
				mixerH -= take;
				arrangeH = bodyH - mixerH - splitH;
			}
		}
	}
	if (arrangeH < 40)
		arrangeH = 40;

	float arrangeW = width - trackW - inspectorW;
	if (arrangeW < 160)
		arrangeW = 160;

	fTracks->MoveTo(0, y);
	fTracks->ResizeTo(trackW, arrangeH);
	fArrange->MoveTo(trackW, y);
	fArrange->ResizeTo(arrangeW, arrangeH);
	fInspector->MoveTo(trackW + arrangeW, y);
	fInspector->ResizeTo(width - trackW - arrangeW, bodyH);

	if (docked) {
		fSplit->MoveTo(0, y + arrangeH);
		fSplit->ResizeTo(trackW + arrangeW, splitH);
		fMixer->MoveTo(0, y + arrangeH + splitH);
		fMixer->ResizeTo(trackW + arrangeW, mixerH);
		if (fSplit->IsHidden())
			fSplit->Show();
		if (fMixer->IsHidden())
			fMixer->Show();
	} else if (!fMixerDetached) {
		if (!fSplit->IsHidden())
			fSplit->Hide();
		if (!fMixer->IsHidden())
			fMixer->Hide();
	} else if (!fSplit->IsHidden()) {
		fSplit->Hide();
	}
}

void
MainWindow::FrameResized(float newWidth, float newHeight)
{
	(void)newWidth;
	(void)newHeight;
	Relayout();
	BWindow::FrameResized(newWidth, newHeight);
}

bool
MainWindow::QuitRequested()
{
	plugin_editors_shutdown();
	delete fPluginRunner;
	fPluginRunner = NULL;
	delete fRunner;
	fRunner = NULL;
	if (fMixerWindow != NULL) {
		fMixerWindow->AllowQuit();
		fMixer = NULL;
		fMixerWindow->PostMessage(B_QUIT_REQUESTED);
		fMixerWindow = NULL;
		fMixerDetached = false;
	}
	be_app->PostMessage(B_QUIT_REQUESTED);
	return true;
}

static int
track_named(const Song& song, const char* name)
{
	if (name == NULL || name[0] == '\0')
		return -1;
	for (int i = 0; i < (int)song.tracks.size(); i++) {
		if (song.tracks[(size_t)i].name == name)
			return i;
	}
	return -1;
}

// index is tracks.size() for the master strip. Arrange lanes stay below that.
static Track*
strip_named(Song& song, const char* name, int* index)
{
	int found = track_named(song, name);
	if (found >= 0) {
		if (index != NULL)
			*index = found;
		return &song.tracks[(size_t)found];
	}
	if (name != NULL && song.hasMaster && song.master.name == name) {
		if (index != NULL)
			*index = (int)song.tracks.size();
		return &song.master;
	}
	if (index != NULL)
		*index = -1;
	return NULL;
}

void
MainWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgPaint:
			SyncPaint();
			break;
		case kMsgInvalidate:
			InvalidateSong();
			break;
		case kMsgAttachMixer:
			AttachMixer();
			break;
		case kMsgConsoleDrop:
		{
			BPoint where;
			if (message->FindPoint("where", &where) == B_OK)
				EndConsoleDrag(where);
			break;
		}
		case kMsgPluginPump:
			plugin_editors_pump();
			plugin_sync_transport(fPlaying, fSong);
			engine_keep_clean();
			SyncDirty();
			if (fMixer != NULL && !fMixer->IsHidden()) {
				if (fMixerDetached && fMixerWindow != NULL)
					fMixerWindow->PostMessage(kMsgMeters);
				else
					fMixer->PumpMeters();
			}
			{
				// The pump is 40 ms. The corner only needs a fresh sample
				// a few times a second.
				static int loadTick = 0;
				if (++loadTick >= 10 && fTransport != NULL) {
					loadTick = 0;
					float cpu = 0;
					int latency = 0;
					int xruns = 0;
					if (engine_pipeline(&cpu, &latency, &xruns))
						fTransport->SetPipeline(cpu, latency, xruns);
				}
			}
			break;
		case kMsgTick:
			if (!fPlaying)
				break;
			{
			float previous = fSong.playhead;
			if (engine_ok()) {
				float next = (float)engine_playhead_beats();
				if (fSong.loop && next + 0.5f < previous)
					fprintf(stderr, "engine: loop wrap %.2f\n", next);
				fSong.playhead = next;
			} else {
				fSong.playhead += fSong.bpm / 60.f * 0.05f;
				if (fSong.loop && fSong.playhead >= fSong.loopEnd)
					fSong.playhead = fSong.loopStart;
				else if (fSong.playhead > fSong.SongBeats() + 8)
					fSong.playhead = 0;
			}
			if (fArrange != NULL && fSong.followPlayhead) {
				float head = fSong.playhead * fSong.beatWidth;
				float viewW = fArrange->Bounds().Width();
				float target = fScrollX;
				if (head - fScrollX > viewW - 48)
					target = head - viewW * 0.3f;
				else if (head - fScrollX < 0)
					target = head;
				if (target != fScrollX)
					SetScrollX(target);
			}
			InvalidatePlayhead(previous, fSong.playhead);
			}
			break;
		case kMsgPlay:
			TogglePlay();
			break;
		case kMsgEngine:
			UpdateTitle();
			LoadArrangement();
			InvalidateSong();
			break;
		case kMsgStop:
			Stop();
			break;
		case kMsgRewind:
			Rewind();
			break;
		case kMsgToggleMixer:
			SetMixerOpen(!fMixerOpen);
			break;
		case kMsgAddTrack:
			AddTrack();
			break;
		case kMsgNewSession:
			if (!ActivateDialog(fNewDialog)) {
				BString parent = parent_folder(fSessionFolder);
				fNewDialog = show_new_session(BMessenger(this), Frame(),
					parent.String());
			}
			break;
		case kMsgOpenSession:
			ShowOpenPanel();
			break;
		case kMsgRecentSession:
			if (!ActivateDialog(fRecentDialog))
				fRecentDialog = show_recent_sessions(BMessenger(this), Frame());
			break;
		case B_SAVE_REQUESTED:
		case kMsgSaveSession:
			if (engine_ok() && !engine_save())
				break;
			MarkClean();
			break;
		case kMsgSaveAs:
			if (!ActivateDialog(fSaveAsDialog)) {
				BString parent = parent_folder(fSessionFolder);
				fSaveAsDialog = show_save_as(BMessenger(this), Frame(),
					fSessionName.String(), parent.String());
			}
			break;
		case kMsgRenameSession:
			if (!ActivateDialog(fPromptDialog)) {
				fPromptDialog = show_prompt(BMessenger(this), Frame(),
					"Rename Session", "New session name",
					fSessionName.String(), 0);
			}
			break;
		case kMsgSnapshotStay:
		case kMsgSnapshotSwitch:
			if (!ActivateDialog(fPromptDialog)) {
				bool switchTo = message->what == kMsgSnapshotSwitch;
				char stamp[32];
				time_t now = time(NULL);
				struct tm local;
				localtime_r(&now, &local);
				strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H.%M.%S", &local);
				fPromptDialog = show_prompt(BMessenger(this), Frame(),
					switchTo ? "Snapshot and switch" : "Take Snapshot",
					switchTo ? "New session name" : "Name of new snapshot",
					switchTo ? fSessionName.String() : stamp,
					switchTo ? 2 : 1);
			}
			break;
		case kMsgAddTrackBus:
			if (!ActivateDialog(fAddDialog))
				fAddDialog = show_add_route(BMessenger(this), Frame(), fSong);
			break;
		case kMsgImportAudio:
			ShowImportPanel();
			break;
		case kMsgProperties:
			if (!ActivateDialog(fPropertiesDialog)) {
				fPropertiesDialog = show_properties(BMessenger(this), Frame(),
					fSessionName.String(), fSong.bpm, fSong.beatTime);
			}
			break;
		case kMsgSongSetup:
			if (!ActivateDialog(fSongDialog))
				fSongDialog = show_song_setup(BMessenger(this), Frame(), fSong);
			break;
		case kMsgOptions:
			if (!ActivateDialog(fOptionsDialog))
				fOptionsDialog = show_options(BMessenger(this), Frame(), fSong);
			break;
		case kMsgRemoveInsert:
		{
			int32 index = -1;
			int32 slot = -1;
			message->FindInt32("track", &index);
			message->FindInt32("slot", &slot);
			RemoveInsert(index, slot);
			break;
		}
		case kMsgOpenInstrument:
		{
			int32 track = -1;
			message->FindInt32("track", &track);
			if (track < 0 || track >= (int)fSong.tracks.size())
				break;
			const Track& item = fSong.tracks[track];
			fSong.selectedTrack = track;
			const Effect* effect = fSong.FindEffect(item.insert[0].String());
			if (effect != NULL)
				show_instrument_window(effect, item.name.String());
			InvalidateSong();
			break;
		}
		case kMsgOpenMidi:
		{
			int32 track = -1;
			message->FindInt32("track", &track);
			if (track < 0 || track >= (int)fSong.tracks.size())
				break;
			fSong.selectedTrack = track;
			// Rebuilding the window quits it. A second click, or pressing
			// play, has to leave the same editor up.
			if (fMidiDialog != NULL && fMidiTrack == (int)track) {
				fMidiDialog->Activate(true);
				NotifyMidiHead(fPlaying);
				break;
			}
			if (fMidiDialog != NULL)
				fMidiDialog->PostMessage(B_QUIT_REQUESTED);
			float width = fSong.beatWidth;
			if (width < 4.f)
				width = 16.f;
			float view = width > 0.f ? fScrollX / width : 0.f;
			fMidiDialog = show_midi_editor(BMessenger(this), Frame(), fSong,
				(int)track, width, view, fSong.playhead);
			fMidiTrack = fMidiDialog != NULL ? (int)track : -1;
			InvalidateSong();
			break;
		}
		case kMsgOpenChosen:
		{
			entry_ref ref;
			if (message->FindRef("refs", &ref) != B_OK)
				break;
			BString name(ref.name);
			if (name.Length() > 7
				&& strcmp(name.String() + name.Length() - 7, ".ardour") == 0)
				name.Truncate(name.Length() - 7);
			BEntry entry(&ref, true);
			BPath path;
			BString folder;
			if (entry.GetPath(&path) == B_OK) {
				BPath parent;
				if (path.GetParent(&parent) == B_OK)
					folder = parent.Path();
			}
			OpenSession(name.String(), folder.String());
			break;
		}
		case kMsgImportChosen:
		{
			std::vector<BString> paths;
			const char* one = message->FindString("path");
			if (one != NULL && one[0] != '\0')
				paths.push_back(one);
			entry_ref ref;
			for (int32 i = 0; message->FindRef("refs", i, &ref) == B_OK; i++) {
				BEntry entry(&ref, true);
				BPath path;
				if (entry.GetPath(&path) != B_OK || path.Path()[0] == '\0')
					continue;
				paths.push_back(path.Path());
			}
			if (paths.empty())
				break;
			if (fPlaying)
				Stop();
			int track = SelectedAudioTrack();
			float beat = fSong.Snap(fSong.playhead);
			bool added = false;
			for (size_t i = 0; i < paths.size(); i++) {
				BString full = paths[i];
				BString leaf(full);
				int32 slash = leaf.FindLast('/');
				if (slash >= 0)
					leaf.Remove(0, slash + 1);
				if (leaf.Length() == 0)
					continue;
				bool exists = false;
				for (size_t n = 0; n < fSong.pool.size(); n++) {
					if (fSong.pool[n].folder == kFolderMedia
						&& fSong.pool[n].name == leaf) {
						if (fSong.pool[n].path.Length() == 0)
							fSong.pool[n].path = full;
						exists = true;
						break;
					}
				}
				if (!exists) {
					if (!added)
						PushUndo();
					PoolItem item;
					item.name = leaf;
					item.folder = kFolderMedia;
					item.audio = true;
					item.path = full;
					fSong.pool.push_back(item);
					added = true;
				}
				if (track < 0)
					continue;
				EnginePlacement placed;
				if (!engine_import_file(full.String(),
					fSong.tracks[(size_t)track].name.String(), beat, &placed))
					continue;
				if (!added)
					PushUndo();
				AddPlacedClip(track, beat, placed);
				added = true;
			}
			if (added) {
				if (fInspector != NULL)
					fInspector->ShowFiles();
				NoteDirty();
				InvalidateSong();
			}
			break;
		}
		case kMsgSessionResult:
		{
			const char* name = message->FindString("name");
			const char* folder = message->FindString("folder");
			bool beat = false;
			message->FindBool("beat", &beat);
			if (name == NULL || name[0] == '\0' || folder == NULL
				|| folder[0] == '\0')
				break;
			if (fPlaying)
				Stop();
			if (!engine_new_session(folder, name))
				break;
			plugin_editors_shutdown();
			fSong.beatTime = beat;
			LoadArrangement();
			InvalidateSong();
			break;
		}
		case kMsgOpenResult:
		{
			const char* name = message->FindString("name");
			const char* folder = message->FindString("folder");
			OpenSession(name, folder);
			break;
		}
		case kMsgSaveAsResult:
		{
			const char* name = message->FindString("name");
			const char* folder = message->FindString("folder");
			bool switchTo = true;
			bool empty = false;
			bool copyMedia = true;
			bool copyExternal = false;
			message->FindBool("switch", &switchTo);
			message->FindBool("empty", &empty);
			message->FindBool("copyMedia", &copyMedia);
			message->FindBool("copyExternal", &copyExternal);
			if (name == NULL || name[0] == '\0' || folder == NULL
				|| folder[0] == '\0')
				break;
			if (fPlaying)
				Stop();
			bool ok = false;
			if (empty && switchTo) {
				ok = engine_new_session(folder, name);
				if (ok)
					plugin_editors_shutdown();
			} else {
				ok = engine_save_copy(folder, name, switchTo ? 1 : 0,
					empty ? 0 : (copyMedia ? 1 : 0),
					empty ? 0 : (copyExternal ? 1 : 0),
					empty ? 0 : 1);
			}
			if (!ok)
				break;
			if (switchTo)
				LoadArrangement();
			else
				SyncDirty();
			InvalidateSong();
			break;
		}
		case kMsgPromptResult:
		{
			const char* name = message->FindString("name");
			int32 kind = 0;
			message->FindInt32("kind", &kind);
			if (name == NULL || name[0] == '\0')
				break;
			if (fPlaying)
				Stop();
			if (kind == 1) {
				// Stay writes the snapshot and keeps this name.
				if (!engine_save_snapshot(name, 0))
					break;
				if (engine_dirty())
					SyncDirty();
				else
					MarkClean();
			} else if (kind == 2) {
				if (!engine_save_snapshot(name, 1))
					break;
				LoadArrangement();
				if (engine_dirty())
					SyncDirty();
			} else {
				if (!engine_rename_session(name))
					break;
				LoadArrangement();
				if (engine_dirty())
					SyncDirty();
			}
			InvalidateSong();
			break;
		}
		case kMsgSetFader:
		{
			const char* name = message->FindString("name");
			if (name == NULL || name[0] == '\0') {
				int index = fSong.selectedTrack;
				if (index < 0 || index >= (int)fSong.tracks.size())
					break;
				name = fSong.tracks[(size_t)index].name.String();
			}
			float pos = 0.5f;
			if (message->FindFloat("pos", &pos) != B_OK) {
				const char* text = message->FindString("pos");
				if (text != NULL && text[0] != '\0')
					pos = strtof(text, NULL);
			}
			float kept = engine_set_gain(name, pos);
			for (size_t i = 0; i < fSong.tracks.size(); i++) {
				if (fSong.tracks[i].name == name) {
					fSong.tracks[i].fader = kept;
					break;
				}
			}
			if (fSong.master.name == name)
				fSong.master.fader = kept;
			NoteDirty();
			InvalidateSong();
			break;
		}
		case kMsgSetInsert:
		{
			const char* name = message->FindString("name");
			const char* effect = message->FindString("effect");
			int32 slot = 0;
			message->FindInt32("slot", &slot);
			int index = -1;
			Track* held = strip_named(fSong, name, &index);
			if (held == NULL || slot < 0 || slot > 3)
				break;
			Track& track = *held;
			if (effect == NULL)
				effect = "";
			const Effect* chosen = fSong.FindEffect(effect);
			if (chosen != NULL && chosen->instrument) {
				if (index < 0 || index >= (int)fSong.tracks.size())
					break;
				if (prepare_midi_track(track) == 0)
					break;
			}
			track.insert[slot] = effect;
			track.insertOn[slot] = true;
			for (int knob = 0; knob < 3; knob++)
				track.knob[slot][knob] = 0.5f;
			if (index >= 0 && index < (int)fSong.tracks.size())
				fSong.selectedTrack = index;
			plugin_apply_chain(index, fSong);
			NoteDirty();
			InvalidateSong();
			break;
		}
		case kMsgSetInsertParam:
		{
			const char* name = message->FindString("name");
			int32 slot = 0;
			int32 knob = 0;
			message->FindInt32("slot", &slot);
			message->FindInt32("index", &knob);
			float pos = 0.5f;
			if (message->FindFloat("pos", &pos) != B_OK) {
				const char* text = message->FindString("pos");
				if (text != NULL && text[0] != '\0')
					pos = strtof(text, NULL);
			}
			int index = -1;
			Track* held = strip_named(fSong, name, &index);
			if (held == NULL || slot < 0 || slot > 3 || knob < 0 || knob > 2)
				break;
			Track& track = *held;
			if (track.insert[slot].Length() == 0)
				break;
			if (pos < 0.f)
				pos = 0.f;
			if (pos > 1.f)
				pos = 1.f;
			track.knob[slot][knob] = pos;
			const Effect* found = fSong.FindEffect(track.insert[slot].String());
			const char* label = "param";
			if (found != NULL && knob < found->paramCount
				&& found->paramName[knob].Length() > 0)
				label = found->paramName[knob].String();
			bool heard = plugin_set_insert_param(track.name.String(),
				track.insert[slot].String(), (int)knob, pos);
			if (heard) {
				fprintf(stderr, "plugin: param %s on %s %s %.2f\n",
					label, track.name.String(),
					track.insert[slot].String(), pos);
			}
			NoteDirty();
			InvalidateSong();
			break;
		}
		case kMsgSetRec:
		{
			const char* name = message->FindString("name");
			int32 on = 1;
			message->FindInt32("on", &on);
			if (name == NULL || name[0] == '\0')
				break;
			int index = track_named(fSong, name);
			if (index >= 0) {
				Track& track = fSong.tracks[(size_t)index];
				bool was = track.rec;
				track.rec = on != 0;
				if (!engine_set_rec(track.name.String(), track.rec ? 1 : 0))
					track.rec = was;
				fSong.selectedTrack = index;
			} else
				engine_set_rec(name, on != 0 ? 1 : 0);
			InvalidateSong();
			break;
		}
		case kMsgSetSend:
		{
			const char* name = message->FindString("name");
			const char* dest = message->FindString("dest");
			int32 slot = 0;
			message->FindInt32("slot", &slot);
			if (name == NULL || name[0] == '\0')
				break;
			if (dest == NULL)
				dest = "Off";
			int index = track_named(fSong, name);
			if (index >= 0 && slot >= 0 && slot < 2) {
				Track& track = fSong.tracks[(size_t)index];
				BString was = track.send[slot];
				track.send[slot] = (dest[0] == '\0' || strcmp(dest, "Off") == 0)
					? "" : dest;
				if (!engine_set_send(track.name.String(), (int)slot,
					track.send[slot].String()))
					track.send[slot] = was;
				fSong.selectedTrack = index;
			} else
				engine_set_send(name, (int)slot, dest);
			InvalidateSong();
			break;
		}
		case kMsgSetInsertPower:
		{
			const char* name = message->FindString("name");
			int32 slot = 0;
			int32 on = 1;
			message->FindInt32("slot", &slot);
			message->FindInt32("on", &on);
			int index = -1;
			Track* held = strip_named(fSong, name, &index);
			if (held == NULL || slot < 0 || slot > 3)
				break;
			Track& track = *held;
			if (track.insert[slot].Length() == 0)
				break;
			track.insertOn[slot] = on != 0;
			plugin_apply_bypass(index, fSong);
			NoteDirty();
			InvalidateSong();
			break;
		}
		case kMsgAddRouteResult:
		{
			int32 type = 0;
			int32 count = 1;
			int32 position = 3;
			message->FindInt32("type", &type);
			message->FindInt32("count", &count);
			message->FindInt32("position", &position);
			const char* name = message->FindString("name");
			const char* instrument = message->FindString("instrument");
			int32 channels = 2;
			message->FindInt32("channels", &channels);
			InsertTracks((int)position, (int)count,
				name != NULL ? name : "Audio", (int)type, instrument,
				(int)channels);
			break;
		}
		case kMsgPropertiesResult:
		{
			PushUndo();
			float bpm = fSong.bpm;
			bool beat = fSong.beatTime;
			message->FindFloat("bpm", &bpm);
			message->FindBool("beat", &beat);
			if (bpm < 20.f)
				bpm = 20.f;
			if (bpm > 320.f)
				bpm = 320.f;
			fSong.bpm = bpm;
			fSong.beatTime = beat;
			ApplyTimeline();
			NoteDirty();
			InvalidateSong();
			break;
		}
		case kMsgSongSetupResult:
		{
			PushUndo();
			float bpm = fSong.bpm;
			int32 beats = fSong.beatsPerBar;
			int32 unit = fSong.beatUnit;
			int32 bars = fSong.lengthBars;
			bool beat = fSong.beatTime;
			message->FindFloat("bpm", &bpm);
			message->FindInt32("beats", &beats);
			message->FindInt32("unit", &unit);
			message->FindInt32("bars", &bars);
			message->FindBool("beat", &beat);
			const char* key = message->FindString("key");
			if (bpm < 20.f)
				bpm = 20.f;
			if (bpm > 320.f)
				bpm = 320.f;
			if (beats < 1)
				beats = 1;
			if (beats > 12)
				beats = 12;
			if (unit != 2 && unit != 4 && unit != 8 && unit != 16)
				unit = 4;
			if (bars < 1)
				bars = 1;
			if (bars > 1024)
				bars = 1024;
			fSong.bpm = bpm;
			fSong.beatsPerBar = (int)beats;
			fSong.beatUnit = (int)unit;
			fSong.lengthBars = (int)bars;
			fSong.beatTime = beat;
			ApplyTimeline();
			if (key != NULL && key[0] != '\0')
				fSong.keySignature = key;
			const char* title = message->FindString("title");
			if (title != NULL && title[0] != '\0'
				&& strchr(title, '/') == NULL && strchr(title, ':') == NULL
				&& strcmp(title, ".") != 0 && strcmp(title, "..") != 0) {
				fSessionName = title;
				UpdateTitle();
			}
			if (message->HasString("artist")) {
				const char* artist = message->FindString("artist");
				fSong.artist = artist != NULL ? artist : "";
			}
			if (message->HasString("album")) {
				const char* album = message->FindString("album");
				fSong.album = album != NULL ? album : "";
			}
			if (message->HasString("genre")) {
				const char* genre = message->FindString("genre");
				fSong.genre = genre != NULL ? genre : "";
			}
			if (message->HasString("year")) {
				const char* year = message->FindString("year");
				fSong.year = year != NULL ? year : "";
			}
			if (message->HasString("copy")) {
				const char* copy = message->FindString("copy");
				fSong.copyright = copy != NULL ? copy : "";
			}
			if (message->HasString("i_name"))
				read_routes(message, "i_name", "i_st", "i_l", "i_r", 1,
					&fSong.inputs);
			if (message->HasString("o_name"))
				read_routes(message, "o_name", "o_st", "o_l", "o_r", 3,
					&fSong.outputs);
			NoteDirty();
			InvalidateSong();
			break;
		}
		case kMsgIoDefault:
			read_routes(message, "i_name", "i_st", "i_l", "i_r", 1,
				&fSong.defaultInputs);
			read_routes(message, "o_name", "o_st", "o_l", "o_r", 3,
				&fSong.defaultOutputs);
			break;
		case kMsgOptionsResult:
		{
			bool autostart = fSong.autostartEngine;
			bool copyImports = fSong.copyImports;
			bool backup = fSong.periodicBackup;
			bool release = fSong.deviceReleased;
			bool buffered = fSong.bufferedIo;
			bool emphasis = fSong.metroEmphasis;
			bool recordOnly = fSong.metroRecordOnly;
			bool scan = fSong.scanPlugins;
			message->FindBool("autostart", &autostart);
			message->FindBool("copyImports", &copyImports);
			message->FindBool("backup", &backup);
			message->FindBool("release", &release);
			message->FindBool("buffered", &buffered);
			message->FindBool("emphasis", &emphasis);
			message->FindBool("recordonly", &recordOnly);
			message->FindBool("scan", &scan);
			fSong.autostartEngine = autostart;
			fSong.copyImports = copyImports;
			fSong.periodicBackup = backup;
			fSong.deviceReleased = release;
			fSong.bufferedIo = buffered;
			fSong.metroEmphasis = emphasis;
			fSong.metroRecordOnly = recordOnly;
			fSong.scanPlugins = scan;
			int32 recent = fSong.recentCount;
			int32 undo = fSong.undoDepth;
			int32 rate = fSong.sampleRate;
			int32 block = fSong.blockSize;
			int32 inLatency = fSong.inputLatency;
			int32 outLatency = fSong.outputLatency;
			int32 periods = fSong.periods;
			int32 monitor = fSong.monitorModel;
			int32 scale = fSong.guiScale;
			message->FindInt32("recent", &recent);
			message->FindInt32("undo", &undo);
			message->FindInt32("rate", &rate);
			message->FindInt32("block", &block);
			message->FindInt32("inlat", &inLatency);
			message->FindInt32("outlat", &outLatency);
			message->FindInt32("periods", &periods);
			message->FindInt32("monitor", &monitor);
			message->FindInt32("scale", &scale);
			fSong.recentCount = clamp_int((int)recent, 1, 100);
			fSong.undoDepth = clamp_int((int)undo, 1, 10000);
			fSong.sampleRate = allowed_rate((int)rate) ? (int)rate : 48000;
			fSong.blockSize = allowed_block((int)block) ? (int)block : 256;
			fSong.inputLatency = clamp_int((int)inLatency, 0, 99999);
			fSong.outputLatency = clamp_int((int)outLatency, 0, 99999);
			fSong.periods = periods == 3 ? 3 : 2;
			fSong.monitorModel = clamp_int((int)monitor, 0, 2);
			if (scale != 100 && scale != 125 && scale != 150 && scale != 200)
				scale = 100;
			fSong.guiScale = (int)scale;
			const char* device = message->FindString("device");
			const char* parent = message->FindString("parent");
			const char* audioSearch = message->FindString("asearch");
			const char* midiSearch = message->FindString("msearch");
			const char* vst = message->FindString("vst");
			if (device != NULL && device[0] != '\0')
				fSong.audioDevice = device;
			if (parent != NULL && parent[0] != '\0')
				fSong.sessionParent = parent;
			if (audioSearch != NULL)
				fSong.audioSearch = audioSearch;
			if (midiSearch != NULL)
				fSong.midiSearch = midiSearch;
			if (vst != NULL)
				fSong.vstPath = vst;
			fSong.ScanPlugins();
			InvalidateSong();
			bool replaceDevices = false;
			message->FindBool("replaceDevices", &replaceDevices);
			if (replaceDevices)
				read_devices(message, &fSong.devices);
			break;
		}
		case kMsgAddNote:
		{
			int32 track = -1;
			int32 pitch = 60;
			int32 velocity = 96;
			float start = 0;
			float length = 1;
			bool ok = false;
			int32 channel = 0;
			message->FindInt32("track", &track);
			message->FindInt32("pitch", &pitch);
			message->FindInt32("velocity", &velocity);
			message->FindInt32("channel", &channel);
			message->FindFloat("start", &start);
			message->FindFloat("length", &length);
			if (track >= 0 && track < (int)fSong.tracks.size()
				&& pitch >= 0 && pitch <= 127) {
				if (length <= 0.f)
					length = 1.f;
				if (start < 0.f)
					start = 0.f;
				ok = engine_add_midi_note(
					fSong.tracks[(size_t)track].name.String(),
					(int)pitch, start, length,
					clamp_int((int)velocity, 1, 127), (int)channel);
				if (ok) {
					float scroll = fScrollX;
					ReloadKept();
					SetScrollX(scroll);
				}
			}
			if (message->IsSourceWaiting()) {
				BMessage reply(B_REPLY);
				reply.AddBool("ok", ok);
				message->SendReply(&reply);
			}
			break;
		}
		case kMsgDeleteNote:
		{
			int32 track = -1;
			int32 pitch = -1;
			float start = 0;
			bool ok = false;
			message->FindInt32("track", &track);
			message->FindInt32("pitch", &pitch);
			message->FindFloat("start", &start);
			if (track >= 0 && track < (int)fSong.tracks.size()) {
				ok = engine_delete_midi_note(
					fSong.tracks[(size_t)track].name.String(),
					(int)pitch, start);
				if (ok) {
					float scroll = fScrollX;
					ReloadKept();
					SetScrollX(scroll);
				}
			}
			if (message->IsSourceWaiting()) {
				BMessage reply(B_REPLY);
				reply.AddBool("ok", ok);
				message->SendReply(&reply);
			}
			break;
		}
		case kMsgMoveNote:
		{
			int32 track = -1;
			int32 pitch = -1;
			int32 newPitch = -1;
			float start = 0;
			float newStart = 0;
			float newLength = 1;
			bool ok = false;
			message->FindInt32("track", &track);
			message->FindInt32("pitch", &pitch);
			message->FindInt32("newPitch", &newPitch);
			message->FindFloat("start", &start);
			message->FindFloat("newStart", &newStart);
			message->FindFloat("newLength", &newLength);
			if (track >= 0 && track < (int)fSong.tracks.size()) {
				ok = engine_move_midi_note(
					fSong.tracks[(size_t)track].name.String(),
					(int)pitch, start, (int)newPitch, newStart, newLength);
				if (ok) {
					float scroll = fScrollX;
					ReloadKept();
					SetScrollX(scroll);
				}
			}
			if (message->IsSourceWaiting()) {
				BMessage reply(B_REPLY);
				reply.AddBool("ok", ok);
				message->SendReply(&reply);
			}
			break;
		}
		case kMsgMidiVelocity:
		{
			int32 track = -1;
			int32 pitch = -1;
			int32 velocity = 96;
			float start = 0;
			bool ok = false;
			message->FindInt32("track", &track);
			message->FindInt32("pitch", &pitch);
			message->FindInt32("velocity", &velocity);
			message->FindFloat("start", &start);
			if (track >= 0 && track < (int)fSong.tracks.size()) {
				ok = engine_set_midi_velocity(
					fSong.tracks[(size_t)track].name.String(),
					(int)pitch, start, clamp_int((int)velocity, 1, 127));
				if (ok) {
					float scroll = fScrollX;
					ReloadKept();
					SetScrollX(scroll);
				}
			}
			if (message->IsSourceWaiting()) {
				BMessage reply(B_REPLY);
				reply.AddBool("ok", ok);
				message->SendReply(&reply);
			}
			break;
		}
		case kMsgDialogClosed:
		{
			void* ptr = NULL;
			if (message->FindPointer("window", &ptr) != B_OK)
				break;
			if (ptr == fNewDialog)
				fNewDialog = NULL;
			else if (ptr == fRecentDialog)
				fRecentDialog = NULL;
			else if (ptr == fSaveAsDialog)
				fSaveAsDialog = NULL;
			else if (ptr == fPromptDialog)
				fPromptDialog = NULL;
			else if (ptr == fAddDialog)
				fAddDialog = NULL;
			else if (ptr == fPropertiesDialog)
				fPropertiesDialog = NULL;
			else if (ptr == fSongDialog)
				fSongDialog = NULL;
			else if (ptr == fOptionsDialog)
				fOptionsDialog = NULL;
			else if (ptr == fMidiDialog) {
				fMidiDialog = NULL;
				fMidiTrack = -1;
			}
			else if (ptr == fConnectionDialog)
				fConnectionDialog = NULL;
			break;
		}
		case kMsgUndo:
			Undo();
			break;
		case kMsgRedo:
			Redo();
			break;
		case kMsgCut:
			Cut();
			break;
		case kMsgMenuAction:
			HandleMenuAction(message->FindString("action"), message);
			break;
		case kMsgDeleteClip:
			DeleteSelectedClip();
			break;
		case kMsgToggleInput:
			ToggleInput();
			break;
		case kMsgToggleLoop:
			fSong.loop = !fSong.loop;
			ApplyLoop();
			break;
		default:
			BWindow::MessageReceived(message);
			break;
	}
}

void
MainWindow::DispatchMessage(BMessage* message, BHandler* handler)
{
	if (message->what == B_KEY_DOWN) {
		int32 modifiers = message->FindInt32("modifiers");
		const char* bytes = message->FindString("bytes");
		if (bytes != NULL && (modifiers & B_COMMAND_KEY) != 0) {
			char key = bytes[0];
			if (key == 'x' || key == 'X') {
				CutSelection();
				return;
			}
			if (key == 'c' || key == 'C') {
				CopySelection();
				return;
			}
			if (key == 'v' || key == 'V') {
				PasteClipboard();
				return;
			}
		}
		if (bytes != NULL && (modifiers & B_COMMAND_KEY) == 0) {
			unsigned char key = (unsigned char)bytes[0];
			if (key == B_SPACE) {
				TogglePlay();
				return;
			}
			if (key == B_HOME) {
				Rewind();
				return;
			}
			if (key == B_LEFT_ARROW) {
				Nudge(-1);
				return;
			}
			if (key == B_RIGHT_ARROW) {
				Nudge(1);
				return;
			}
			if (key == B_UP_ARROW) {
				if (fSong.selectedTrack > 0)
					fSong.selectedTrack--;
				InvalidateSong();
				return;
			}
			if (key == B_DOWN_ARROW) {
				if (fSong.selectedTrack + 1 < (int)fSong.tracks.size())
					fSong.selectedTrack++;
				InvalidateSong();
				return;
			}
			if (key == B_DELETE) {
				DeleteSelectedClip();
				return;
			}
		}
	}
	BWindow::DispatchMessage(message, handler);
}

Song&
MainWindow::GetSong()
{
	return fSong;
}

float
MainWindow::ScrollX() const
{
	return fScrollX;
}

void
MainWindow::SetScrollX(float x)
{
	if (x < 0)
		x = 0;
	if (fArrange != NULL) {
		float maxScroll = fArrange->MaxScroll();
		if (x > maxScroll)
			x = maxScroll;
	}
	fScrollX = x;
	if (!IsHidden() && fArrange != NULL)
		fArrange->Invalidate();
}

void
MainWindow::InvalidateSong()
{
	if (find_thread(NULL) != Thread()) {
		if (fMixerDetached && fMixer != NULL && fMixer->Window() != NULL
			&& fMixer->Window()->Thread() == find_thread(NULL))
			fMixer->Invalidate();
		PostMessage(kMsgInvalidate);
		return;
	}

	if (IsHidden())
		return;

	Relayout();

	BView* views[] = {
		fMenu, fTransport, fTracks, fArrange, fInspector, fSplit, NULL
	};
	for (int i = 0; views[i] != NULL; i++) {
		if (!views[i]->IsHidden())
			views[i]->Invalidate();
	}
	if (!fMixerDetached && fMixer != NULL && !fMixer->IsHidden())
		fMixer->Invalidate();
	else if (fMixerDetached && fMixerWindow != NULL)
		fMixerWindow->PostMessage(kMsgInvalidate);
}

void
MainWindow::InvalidateArrange()
{
	if (find_thread(NULL) != Thread()) {
		PostMessage(kMsgInvalidate);
		return;
	}
	if (IsHidden())
		return;
	if (fArrange != NULL && !fArrange->IsHidden())
		fArrange->Invalidate();
	if (fTracks != NULL && !fTracks->IsHidden())
		fTracks->Invalidate();
	if (fTransport != NULL && !fTransport->IsHidden())
		fTransport->Invalidate();
	NotifyMidiHead(false);
}

void
MainWindow::InvalidatePlayhead(float fromBeat, float toBeat)
{
	if (find_thread(NULL) != Thread())
		return;
	NotifyMidiHead(fPlaying);
	if (IsHidden())
		return;
	if (fArrange != NULL && !fArrange->IsHidden()) {
		float height = fArrange->Bounds().Height();
		float fromX = fromBeat * fSong.beatWidth - fScrollX;
		float toX = toBeat * fSong.beatWidth - fScrollX;
		fArrange->Invalidate(BRect(fromX - 8, 0, fromX + 8, height));
		if (fabsf(toX - fromX) > 0.5f)
			fArrange->Invalidate(BRect(toX - 8, 0, toX + 8, height));
	}
	if (fTransport != NULL && !fTransport->IsHidden())
		fTransport->InvalidateClock();
}

void
MainWindow::NotifyMidiHead(bool follow)
{
	if (fMidiDialog == NULL)
		return;
	BMessage head(kMsgMidiHead);
	head.AddFloat("beat", fSong.playhead);
	head.AddBool("follow", follow && fPlaying);
	fMidiDialog->PostMessage(&head);
}

void
MainWindow::InvalidateMixer()
{
	if (fMixerDetached) {
		if (fMixerWindow != NULL)
			fMixerWindow->PostMessage(kMsgInvalidate);
		return;
	}
	if (find_thread(NULL) != Thread()) {
		PostMessage(kMsgInvalidate);
		return;
	}
	if (fMixer != NULL && !fMixer->IsHidden())
		fMixer->Invalidate();
}

bool
MainWindow::IsPlaying() const
{
	return fPlaying;
}

void
MainWindow::Play()
{
	if (fPlaying)
		return;
	TogglePlay();
	fprintf(stderr, "transport: play\n");
}

void
MainWindow::Pause()
{
	if (!fPlaying)
		return;
	Stop();
	fprintf(stderr, "transport: pause %.2f\n", fSong.playhead);
}

void
MainWindow::TogglePlay()
{
	if (fPlaying) {
		Stop();
		return;
	}
	if (engine_ok())
		engine_roll();
	fPlaying = true;
	plugin_sync_transport(true, fSong);
	if (fRunner == NULL) {
		BMessage tick(kMsgTick);
		fRunner = new BMessageRunner(BMessenger(this), &tick, 50000);
		if (fRunner->InitCheck() != B_OK) {
			delete fRunner;
			fRunner = NULL;
			fPlaying = false;
		}
	}
	if (fTransport != NULL)
		fTransport->InvalidateRoll();
}

void
MainWindow::Stop()
{
	if (engine_ok())
		engine_stop();
	fPlaying = false;
	plugin_sync_transport(false, fSong);
	delete fRunner;
	fRunner = NULL;
	if (fTransport != NULL)
		fTransport->InvalidateRoll();
	InvalidatePlayhead(fSong.playhead, fSong.playhead);
	if (engine_record_finished()) {
		LoadArrangement();
		SyncDirty();
		InvalidateSong();
	}
}

void
MainWindow::Rewind()
{
	float previous = fSong.playhead;
	if (engine_ok())
		engine_goto_zero();
	fSong.playhead = 0;
	SetScrollX(0);
	InvalidatePlayhead(previous, 0);
	fprintf(stderr, "transport: start\n");
}

void
MainWindow::Seek(int direction)
{
	Nudge(direction < 0 ? -1.f : 1.f);
	fprintf(stderr, "transport: seek %d %.2f\n",
		direction < 0 ? -1 : 1, fSong.playhead);
}

void
MainWindow::GoToEnd()
{
	float end = 0;
	if (fSong.lengthBars > 0 && fSong.beatsPerBar > 0)
		end = (float)fSong.lengthBars * (float)fSong.beatsPerBar;
	if (engine_ok())
		engine_goto_end();
	float previous = fSong.playhead;
	fSong.playhead = end;
	if (fArrange != NULL) {
		float head = end * fSong.beatWidth;
		float viewW = fArrange->Bounds().Width();
		SetScrollX(head - viewW + 64.f);
	}
	InvalidatePlayhead(previous, fSong.playhead);
	fprintf(stderr, "transport: end %.2f\n", end);
}

Drag&
MainWindow::GetDrag()
{
	return fDrag;
}

void
MainWindow::EndDrag(BPoint screen)
{
	Drag drag = fDrag;
	fDrag = Drag();
	if (!drag.moved && ui_past_threshold(screen, drag.origin))
		drag.moved = true;
	Hit hit = HitTest(screen);

	if (drag.kind == kDragInstrument && drag.moved && hit.track >= 0
		&& hit.track < (int)fSong.tracks.size()
		&& (hit.area == kHitTrack || hit.area == kHitArrange)) {
		Track& track = fSong.tracks[hit.track];
		const Effect* chosen = fSong.FindEffect(drag.name.String());
		if (chosen == NULL || !chosen->instrument
			|| prepare_midi_track(track) == 0) {
			fprintf(stderr, "engine: insert %s on %s refused, instrument\n",
				drag.name.String(), track.name.String());
		} else {
		PushUndo();
		bool present = false;
		for (int slot = 0; slot < 4; slot++) {
			if (track.insert[slot] == drag.name)
				present = true;
		}
		if (!present) {
			for (int slot = 3; slot > 0; slot--) {
				track.insert[slot] = track.insert[slot - 1];
				track.insertOn[slot] = track.insertOn[slot - 1];
				for (int knob = 0; knob < 3; knob++)
					track.knob[slot][knob] = track.knob[slot - 1][knob];
			}
			track.insert[0] = drag.name;
			track.insertOn[0] = true;
			for (int knob = 0; knob < 3; knob++)
				track.knob[0][knob] = 0.5f;
		}
		fSong.selectedTrack = hit.track;
		NoteDirty();
		plugin_apply_chain(hit.track, fSong);
		}
	} else if (drag.kind == kDragFile && drag.moved && hit.area == kHitArrange
		&& hit.track >= 0 && hit.track < (int)fSong.tracks.size()) {
		const char* path = NULL;
		for (size_t n = 0; n < fSong.pool.size(); n++) {
			if (fSong.pool[n].name == drag.name && fSong.pool[n].path.Length() > 0) {
				path = fSong.pool[n].path.String();
				break;
			}
		}
		if (path == NULL) {
			fprintf(stderr, "engine: import refused, no path\n");
		} else if (fSong.tracks[(size_t)hit.track].midi) {
			fprintf(stderr, "engine: import refused, midi\n");
		} else {
			if (fPlaying)
				Stop();
			float beat = fSong.Snap(hit.beat);
			EnginePlacement placed;
			if (engine_import_file(path,
				fSong.tracks[(size_t)hit.track].name.String(), beat, &placed)) {
				PushUndo();
				AddPlacedClip(hit.track, beat, placed);
				NoteDirty();
			}
		}
	} else if (drag.kind == kDragEffect && drag.moved && hit.slot >= 0
		&& hit.track >= 0) {
		bool lane = hit.track < (int)fSong.tracks.size();
		bool master = fSong.hasMaster
			&& hit.track == (int)fSong.tracks.size()
			&& hit.area == kHitMixerInsert;
		if (lane || master) {
			PushUndo();
			Track& track = lane ? fSong.tracks[(size_t)hit.track] : fSong.master;
			if (lane && (hit.area == kHitInspectorSend || hit.area == kHitMixerSend)
				&& hit.slot < 2)
				track.send[hit.slot] = drag.name;
			else if ((hit.area == kHitInspectorInsert || hit.area == kHitMixerInsert)
				&& hit.slot < 4) {
				track.insert[hit.slot] = drag.name;
				track.insertOn[hit.slot] = true;
				for (int knob = 0; knob < 3; knob++)
					track.knob[hit.slot][knob] = 0.5f;
			}
			NoteDirty();
			plugin_apply_chain(hit.track, fSong);
		}
	} else if ((drag.kind == kDragClip || drag.kind == kDragTrimStart
			|| drag.kind == kDragTrimEnd || drag.kind == kDragAuto
			|| drag.kind == kDragAutoDraw) && drag.moved) {
		NoteDirty();
		engine_sync_arrangement(fSong);
	}

	if (drag.kind == kDragClip || drag.kind == kDragTrimStart
		|| drag.kind == kDragTrimEnd || drag.kind == kDragCutLine
		|| drag.kind == kDragRange || drag.kind == kDragArrangeScroll
		|| drag.kind == kDragAuto || drag.kind == kDragAutoDraw)
		InvalidateArrange();
	else
		InvalidateSong();
}

Hit
MainWindow::HitTest(BPoint screen) const
{
	if (fTracks != NULL && !fTracks->IsHidden()) {
		BPoint local = fTracks->ConvertFromScreen(screen);
		if (fTracks->Bounds().Contains(local)) {
			int track = fTracks->IndexAt(local);
			if (track >= 0) {
				Hit hit;
				hit.area = kHitTrack;
				hit.track = track;
				return hit;
			}
		}
	}
	if (fArrange != NULL && !fArrange->IsHidden()) {
		BPoint local = fArrange->ConvertFromScreen(screen);
		if (fArrange->Bounds().Contains(local))
			return fArrange->HitAt(local);
	}
	if (fInspector != NULL && !fInspector->IsHidden()) {
		BPoint local = fInspector->ConvertFromScreen(screen);
		Hit hit = fInspector->HitAt(local);
		if (hit.area != kHitNone)
			return hit;
	}
	if (fMixer != NULL && !fMixer->IsHidden()) {
		if (fMixerDetached && fMixerWindow != NULL) {
			if (fMixerWindow->Lock()) {
				BPoint local = fMixer->ConvertFromScreen(screen);
				Hit hit = fMixer->HitAt(local);
				fMixerWindow->Unlock();
				if (hit.area != kHitNone)
					return hit;
			}
		} else {
			BPoint local = fMixer->ConvertFromScreen(screen);
			Hit hit = fMixer->HitAt(local);
			if (hit.area != kHitNone)
				return hit;
		}
	}
	return Hit();
}

void
MainWindow::SetMixerHeight(float h)
{
	fMixerOpen = true;
	fMixerHeight = h;
	if (fMixerItem != NULL)
		fMixerItem->SetMarked(true);
	Relayout();
}

float
MainWindow::MixerHeight() const
{
	return fMixerHeight;
}

bool
MainWindow::MixerOpen() const
{
	return fMixerOpen;
}

void
MainWindow::SetMixerOpen(bool open)
{
	fMixerOpen = open;
	if (fMixerItem != NULL)
		fMixerItem->SetMarked(open);
	if (fMixerDetached && fMixerWindow != NULL) {
		if (fMixerWindow->Lock()) {
			if (open && fMixerWindow->IsHidden())
				fMixerWindow->Show();
			else if (!open && !fMixerWindow->IsHidden())
				fMixerWindow->Hide();
			fMixerWindow->Unlock();
		}
		return;
	}
	Relayout();
}

bool
MainWindow::MixerDetached() const
{
	return fMixerDetached;
}

void
MainWindow::DetachMixer(BPoint origin)
{
	if (fMixerDetached || fMixer == NULL || fMixerWindow != NULL)
		return;

	float width = fMixer->Bounds().Width();
	float height = fMixer->Bounds().Height();
	if (width < 360)
		width = 360;
	if (height < 220)
		height = 220;

	fMixer->RemoveSelf();
	fMixerDetached = true;
	fMixerOpen = true;
	if (fMixerItem != NULL)
		fMixerItem->SetMarked(true);

	BRect frame(origin.x, origin.y, origin.x + width, origin.y + height);
	BScreen screen;
	if (screen.IsValid()) {
		BRect desk = screen.Frame();
		if (frame.Width() > desk.Width() - 8)
			frame.right = frame.left + desk.Width() - 8;
		if (frame.Height() > desk.Height() - 48)
			frame.bottom = frame.top + desk.Height() - 48;
		if (frame.right > desk.right - 4)
			frame.OffsetBy(desk.right - 4 - frame.right, 0);
		if (frame.bottom > desk.bottom - 32)
			frame.OffsetBy(0, desk.bottom - 32 - frame.bottom);
		if (frame.left < desk.left + 4)
			frame.OffsetBy(desk.left + 4 - frame.left, 0);
		if (frame.top < desk.top + 8)
			frame.OffsetBy(0, desk.top + 8 - frame.top);
	}

	fMixerWindow = new MixerWindow(frame, fMixer, this);
	fMixerWindow->Show();
	Relayout();
	InvalidateSong();
}

void
MainWindow::MoveDetachedMixer(BPoint origin)
{
	if (fMixerWindow != NULL)
		fMixerWindow->MoveTo(origin);
}

bool
MainWindow::DockContains(BPoint screen) const
{
	BRect frame = Frame();
	return BRect(frame.left, frame.bottom - 120, frame.right,
		frame.bottom).Contains(screen);
}

void
MainWindow::EndConsoleDrag(BPoint screen)
{
	if (find_thread(NULL) != Thread()) {
		BMessage message(kMsgConsoleDrop);
		message.AddPoint("where", screen);
		PostMessage(&message);
		return;
	}

	fDrag = Drag();
	if (fMixerDetached && DockContains(screen))
		AttachMixer();
}

void
MainWindow::AttachMixer()
{
	if (!fMixerDetached)
		return;

	MixerWindow* window = fMixerWindow;
	fMixerWindow = NULL;
	fMixerDetached = false;
	if (window != NULL && window->Lock()) {
		if (fMixer != NULL && fMixer->Window() == window)
			fMixer->RemoveSelf();
		window->Unlock();
	}
	if (fMixer != NULL && fMixer->Window() == NULL)
		AddChild(fMixer);
	fMixerOpen = true;
	if (fMixerItem != NULL)
		fMixerItem->SetMarked(true);
	Relayout();
	InvalidateSong();
	if (window != NULL) {
		window->AllowQuit();
		window->PostMessage(B_QUIT_REQUESTED);
	}
}

void
MainWindow::AddTrack()
{
	char name[32];
	snprintf(name, sizeof(name), "Audio %d", (int)fSong.tracks.size() + 1);
	InsertTracks(3, 1, name, 0, NULL, 2);
}

void
MainWindow::UpdateTitle()
{
	fSong.sessionName = fSessionName;
	BString title(fSessionName);
	if (fDirty)
		title << "*";
	if (engine_ok()) {
		const char* backend = engine_backend();
		if (backend == NULL || backend[0] == '\0')
			backend = "Dummy";
		title << " - MediaWerks [" << backend << "]";
	}
	else
		title << " - MediaWerks";
	SetTitle(title.String());
}

void
MainWindow::NoteDirty()
{
	if (fDirty)
		return;
	fDirty = true;
	UpdateTitle();
}

void
MainWindow::RemoveInsert(int index, int slot)
{
	Track* track = NULL;
	if (index >= 0 && index < (int)fSong.tracks.size())
		track = &fSong.tracks[index];
	else if (fSong.hasMaster && index == (int)fSong.tracks.size())
		track = &fSong.master;
	if (track == NULL || slot < 0 || slot >= 4)
		return;
	if (track->insert[slot].Length() == 0)
		return;
	PushUndo();
	BString name = track->insert[slot];
	const Effect* removed = fSong.FindEffect(name.String());
	bool removedInstrument = removed != NULL && removed->instrument;
	bool sessionTrack = index >= 0 && index < (int)fSong.tracks.size();
	if (!sessionTrack)
		plugin_dismiss(track->name.String(), name.String());
	for (int i = slot; i < 3; i++) {
		track->insert[i] = track->insert[i + 1];
		track->insertOn[i] = track->insertOn[i + 1];
		for (int knob = 0; knob < 3; knob++)
			track->knob[i][knob] = track->knob[i + 1][knob];
	}
	track->insert[3].SetTo("");
	track->insertOn[3] = true;
	for (int knob = 0; knob < 3; knob++)
		track->knob[3][knob] = 0.5f;
	if (removedInstrument) {
		const Effect* head = fSong.FindEffect(track->insert[0].String());
		if (head == NULL || !head->instrument)
			track->midi = false;
	}
	if (fMixer != NULL)
		fMixer->NoteInsertRemoved(index, slot);
	if (index >= 0 && index < (int)fSong.tracks.size())
		fSong.selectedTrack = index;
	plugin_apply_chain(index, fSong);
	NoteDirty();
	InvalidateSong();
}

void
MainWindow::PushUndo()
{
	if (fSuspendUndo)
		return;
	fRedo.clear();
	fUndo.push_back(fSong);
	int limit = fSong.undoDepth;
	if (limit < 1)
		limit = 1;
	if (limit > 200)
		limit = 200;
	while ((int)fUndo.size() > limit) {
		fUndo.erase(fUndo.begin());
		if (fCleanUndo > 0)
			fCleanUndo--;
		else
			fCleanLost = true;
	}
}

void
MainWindow::ReloadRegionBeats()
{
	for (size_t i = 0; i < fSong.clips.size(); i++) {
		Clip& clip = fSong.clips[i];
		if (clip.regionId.Length() == 0)
			continue;
		double start = clip.startBeat;
		double length = clip.lengthBeats;
		double offset = clip.offsetBeats;
		double source = clip.sourceBeats;
		if (!engine_region_beats(clip.regionId.String(), &start, &length,
			&offset, &source))
			continue;
		clip.startBeat = (float)start;
		clip.lengthBeats = (float)length;
		clip.offsetBeats = (float)offset;
		clip.sourceBeats = (float)source;
	}
}

void
MainWindow::ApplyTimeline()
{
	int wrote = engine_set_timeline(fSong.bpm, fSong.beatsPerBar, fSong.beatUnit);
	if (wrote == 2)
		ReloadRegionBeats();
	fSong.bpm = (float)engine_bpm();
}

void
MainWindow::ApplyLoop()
{
	if (fSong.loopEnd <= fSong.loopStart + 0.01f)
		fSong.loop = false;
	if (!engine_set_loop(fSong.loop ? 1 : 0, fSong.loopStart, fSong.loopEnd))
		fSong.loop = false;
	InvalidateSong();
}

void
MainWindow::ApplyHistory(const Song& state)
{
	fSuspendUndo = true;
	fSong = state;
	if (fSong.sessionName.Length() > 0)
		fSessionName = fSong.sessionName;
	fSuspendUndo = false;
	for (int i = 0; i < (int)fSong.tracks.size(); i++)
		plugin_apply_chain(i, fSong);
	if (fSong.hasMaster)
		plugin_apply_chain((int)fSong.tracks.size(), fSong);
	if (engine_set_timeline(fSong.bpm, fSong.beatsPerBar, fSong.beatUnit) == 2)
		ReloadRegionBeats();
	engine_sync_arrangement(fSong);
	ApplyLoop();
	reload_marks(fSong);
	SyncDirty();
	InvalidateSong();
}

void
MainWindow::Undo()
{
	if (fUndo.empty())
		return;
	fRedo.push_back(fSong);
	Song state = fUndo.back();
	fUndo.pop_back();
	ApplyHistory(state);
}

void
MainWindow::Redo()
{
	if (fRedo.empty())
		return;
	fUndo.push_back(fSong);
	Song state = fRedo.back();
	fRedo.pop_back();
	ApplyHistory(state);
}

bool
MainWindow::CanUndo() const
{
	return !fUndo.empty();
}

bool
MainWindow::CanRedo() const
{
	return !fRedo.empty();
}

void
MainWindow::CommitEdit()
{
	NoteDirty();
	engine_sync_arrangement(fSong);
	InvalidateSong();
}

void
MainWindow::Cut()
{
	float beat = fSong.Snap(fSong.cutBeat);
	fSong.cutBeat = beat;
	bool hit = false;
	for (size_t i = 0; i < fSong.clips.size(); i++) {
		const Clip& clip = fSong.clips[i];
		float end = clip.startBeat + clip.lengthBeats;
		if (beat >= clip.startBeat + 0.05f && beat <= end - 0.05f)
			hit = true;
	}
	if (!hit) {
		InvalidateSong();
		return;
	}
	PushUndo();
	fSong.SplitAt(beat);
	CommitEdit();
}

static float
coeff_to_db(float coeff)
{
	if (coeff < 1e-15f)
		return -120.f;
	return 20.f * log10f(coeff);
}

static float
db_to_coeff(float db)
{
	if (db <= -318.8f)
		return 0.f;
	return powf(10.f, db * 0.05f);
}

void
MainWindow::AdjustRegionGain(const char* action)
{
	int index = fSong.selectedClip;
	if (index < 0 || index >= (int)fSong.clips.size() || action == NULL)
		return;
	Clip& clip = fSong.clips[(size_t)index];
	if (clip.regionId.Length() == 0) {
		fprintf(stderr, "arrange: region gain refused %s\n",
			clip.name.String());
		return;
	}

	Song before = fSong;
	bool changed = false;
	if (strcmp(action, "boost-region-gain") == 0
		|| strcmp(action, "cut-region-gain") == 0) {
		float sign = clip.scaleAmplitude < 0.f ? -1.f : 1.f;
		float mag = fabsf(clip.scaleAmplitude);
		if (mag < 1e-8f)
			mag = 1e-8f;
		float db = coeff_to_db(mag);
		db += strcmp(action, "boost-region-gain") == 0 ? 1.f : -1.f;
		clip.scaleAmplitude = sign * db_to_coeff(db);
		changed = true;
	} else if (strcmp(action, "reset-region-gain") == 0) {
		if (clip.scaleAmplitude != 1.f) {
			clip.scaleAmplitude = 1.f;
			changed = true;
		}
	} else if (strcmp(action, "toggle-region-polarity") == 0) {
		if (clip.scaleAmplitude == 0.f)
			clip.scaleAmplitude = -1.f;
		else
			clip.scaleAmplitude = -clip.scaleAmplitude;
		changed = true;
	} else if (strcmp(action, "toggle-region-fade-in") == 0) {
		clip.fadeIn = !clip.fadeIn;
		changed = true;
	} else if (strcmp(action, "toggle-region-fade-out") == 0) {
		clip.fadeOut = !clip.fadeOut;
		changed = true;
	} else if (strcmp(action, "normalize-region") == 0) {
		float scale = clip.scaleAmplitude;
		if (!engine_normalize_region(clip.regionId.String(), &scale)) {
			fprintf(stderr, "arrange: region gain refused %s\n",
				clip.name.String());
			return;
		}
		clip.scaleAmplitude = scale;
		changed = true;
	}
	if (changed)
		ApplyEdit(before);
}

void
MainWindow::CopySelection()
{
	int index = fSong.selectedClip;
	if (index < 0 || index >= (int)fSong.clips.size())
		return;
	fClipboard = fSong.clips[(size_t)index];
	fHasClipboard = true;
	fprintf(stderr, "arrange: copy %s\n", fClipboard.name.String());
}

void
MainWindow::CutSelection()
{
	int index = fSong.selectedClip;
	if (index < 0 || index >= (int)fSong.clips.size())
		return;
	fClipboard = fSong.clips[(size_t)index];
	fHasClipboard = true;
	fprintf(stderr, "arrange: cut %s\n", fClipboard.name.String());
	DeleteSelectedClip();
}

void
MainWindow::PasteClipboard(float beat)
{
	if (!fHasClipboard)
		return;
	Clip clip = fClipboard;
	int track = fSong.selectedTrack;
	if (track < 0 || track >= (int)fSong.tracks.size())
		track = clip.track;
	if (track < 0 || track >= (int)fSong.tracks.size())
		return;
	clip.track = track;
	float start = beat >= 0.f ? fSong.Snap(beat) : fSong.Snap(fSong.playhead);
	if (start < 0)
		start = 0;
	clip.startBeat = start;
	fprintf(stderr, "arrange: paste %s at %.2f on %s\n",
		clip.name.String(), start,
		fSong.tracks[(size_t)track].name.String());
	Song before = fSong;
	fSong.clips.push_back(clip);
	fSong.selectedTrack = track;
	fSong.selectedClip = (int)fSong.clips.size() - 1;
	ApplyEdit(before);
}

void
MainWindow::ClearArrangement()
{
	PushUndo();
	fSuspendUndo = true;
	fSong.tracks.clear();
	fSong.clips.clear();
	fSong.sections.clear();
	fSong.pool.clear();
	fSong.playhead = 0;
	fSong.cutBeat = 0;
	fSong.beatsPerBar = 4;
	fSong.beatUnit = 4;
	fSong.lengthBars = 32;
	fSong.keySignature = "C";
	fSong.notes.clear();
	fSong.marks.clear();
	fSong.artist = "";
	fSong.album = "";
	fSong.genre = "";
	fSong.year = "";
	fSong.copyright = "";
	fSong.ResetIo();
	fSong.selectedTrack = -1;
	fSong.selectedClip = -1;
	fSong.hasMaster = false;
	fScrollX = 0;
	InsertTracks(3, 1, "Audio 1", 0, NULL, 2);
	fSuspendUndo = false;
}

void
MainWindow::LoadArrangement(bool keep)
{
	float heldHead = fSong.playhead;
	bool heldLoop = fSong.loop;
	BString heldTrack;
	BString heldClip;
	if (keep) {
		if (fSong.selectedTrack >= 0
			&& fSong.selectedTrack < (int)fSong.tracks.size())
			heldTrack = fSong.tracks[(size_t)fSong.selectedTrack].name;
		if (fSong.selectedClip >= 0
			&& fSong.selectedClip < (int)fSong.clips.size())
			heldClip = fSong.clips[(size_t)fSong.selectedClip].regionId;
	}
	if (!engine_ok())
		return;
	char snap[128];
	char folder[512];
	snap[0] = '\0';
	folder[0] = '\0';
	if (engine_session_info(folder, (int)sizeof(folder), snap, (int)sizeof(snap))) {
		if (snap[0] != '\0')
			fSessionName = snap;
		if (folder[0] != '\0')
			fSessionFolder = folder;
	}
	int tracks = engine_track_count();

	if (!keep) {
		fUndo.clear();
		fRedo.clear();
	}
	fSong.tracks.clear();
	fSong.clips.clear();
	fSong.sections.clear();
	fSong.notes.clear();
	fSong.autos.clear();
	fSong.marks.clear();
	if (!keep) {
		fSong.playhead = 0;
		fSong.loop = false;
	}
	fSong.selectedTrack = tracks > 0 ? 0 : -1;
	fSong.selectedClip = -1;
	fSong.bpm = (float)engine_bpm();
	if (fSong.bpm < 1.f)
		fSong.bpm = 120.f;
	int rate = engine_sample_rate();
	if (rate > 0)
		fSong.sampleRate = rate;
	if (!keep)
		fScrollX = 0;

	const rgb_color colors[] = {
		ui_rgb(36, 150, 170),
		ui_rgb(196, 112, 48),
		ui_rgb(46, 140, 86),
		ui_rgb(126, 92, 176),
		ui_rgb(186, 84, 112)
	};
	bool stereo = false;
	for (int i = 0; i < tracks; i++) {
		EngineTrack info;
		if (!engine_track(i, &info))
			continue;
		Track track;
		track.name = info.name[0] != '\0' ? info.name : "Audio";
		track.color = colors[i % 5];
		track.fader = kFaderUnity;
		track.pan = 0;
		track.mute = false;
		track.solo = false;
		track.rec = false;
		track.input = false;
		EngineStrip strip;
		if (engine_strip(i, &strip)) {
			track.fader = strip.fader;
			track.pan = strip.pan;
			track.mute = strip.mute != 0;
			track.solo = strip.solo != 0;
			track.rec = strip.rec != 0;
			track.input = strip.input != 0;
		}
		track.midi = info.midi != 0;
		track.channels = info.channels;
		track.output = "Master";
		char wired[32];
		engine_output_label(track.name.String(), wired, (int)sizeof(wired));
		if (wired[0] != '\0')
			track.output = wired;
		track.bus = info.bus != 0;
		if (track.channels == 2)
			stereo = true;
		for (int slot = 0; slot < 4; slot++) {
			for (int knob = 0; knob < 3; knob++)
				track.knob[slot][knob] = 0.5f;
			if (info.insert[slot][0] == '\0')
				continue;
			track.insert[slot] = info.insert[slot];
			track.insertOn[slot] = info.insert_on[slot] != 0;
			for (int knob = 0; knob < 3; knob++)
				track.knob[slot][knob] = info.knob[slot][knob];
			fprintf(stderr, "ui: insert %s %d %s %.2f %s\n",
				track.name.String(), slot, track.insert[slot].String(),
				track.knob[slot][0],
				track.insertOn[slot] ? "on" : "bypassed");
		}
		for (int slot = 0; slot < 2; slot++) {
			if (info.send[slot][0] == '\0')
				continue;
			track.send[slot] = info.send[slot];
			fprintf(stderr, "ui: send %s %d %s\n",
				track.name.String(), slot + 1, track.send[slot].String());
		}
		fSong.tracks.push_back(track);
	}

	int regions = engine_region_count();
	for (int i = 0; i < regions; i++) {
		EngineRegion region;
		if (!engine_region(i, &region))
			continue;
		if (region.track < 0 || region.track >= (int)fSong.tracks.size())
			continue;
		Clip clip;
		clip.track = region.track;
		clip.startBeat = (float)region.start_beats;
		clip.lengthBeats = (float)region.length_beats;
		if (clip.lengthBeats < 0.05f)
			clip.lengthBeats = 0.05f;
		clip.name = region.name[0] != '\0' ? region.name : "Audio";
		clip.color = fSong.tracks[region.track].color;
		clip.audio = region.channels > 0;
		clip.muted = region.muted != 0;
		clip.regionId = region.id;
		clip.scaleAmplitude = region.scale == 0.f ? 1.f : region.scale;
		clip.fadeIn = region.fade_in != 0;
		clip.fadeOut = region.fade_out != 0;
		clip.channels = region.channels > 0 ? region.channels : 1;
		clip.offsetBeats = (float)region.offset_beats;
		clip.sourceBeats = (float)region.source_beats;
		clip.waveBeats = 0;
		clip.peakId = peaks_load(region.path[0],
			region.path[1][0] != '\0' ? region.path[1] : NULL);
		if (clip.peakId >= 0) {
			int stored = peaks_channels(clip.peakId);
			if (stored == 1 || stored == 2)
				clip.channels = stored;
		}
		fSong.clips.push_back(clip);
		fSong.selectedTrack = clip.track;
		fSong.selectedClip = (int)fSong.clips.size() - 1;
	}
	if (stereo)
		fSong.trackHeight = 72.f;
	float beats = fSong.SongBeats();
	int per = fSong.beatsPerBar > 0 ? fSong.beatsPerBar : 4;
	int bars = (int)ceilf(beats / (float)per);
	if (bars < 1)
		bars = 1;
	fSong.lengthBars = bars;
	fSong.cutBeat = fSong.Snap(8);
	fSong.master = Track();
	fSong.master.name = "Master";
	fSong.master.bus = true;
	fSong.master.channels = 2;
	fSong.master.fader = kFaderUnity;
	fSong.master.color = ui_rgb(210, 176, 64);
	fSong.master.output = "HDMI";
	EngineStrip master;
	if (engine_master(&master)) {
		if (master.name[0] != '\0')
			fSong.master.name = master.name;
		fSong.master.fader = master.fader;
		fSong.master.pan = master.pan;
		fSong.master.mute = master.mute != 0;
		fSong.master.solo = master.solo != 0;
	}
	EngineTrack masterChain;
	if (engine_master_chain(&masterChain)) {
		for (int slot = 0; slot < 4; slot++) {
			if (masterChain.insert[slot][0] == '\0')
				continue;
			fSong.master.insert[slot] = masterChain.insert[slot];
			fSong.master.insertOn[slot] = masterChain.insert_on[slot] != 0;
			for (int knob = 0; knob < 3; knob++)
				fSong.master.knob[slot][knob] = masterChain.knob[slot][knob];
			fprintf(stderr, "ui: insert %s %d %s %.2f %s\n",
				fSong.master.name.String(), slot,
				fSong.master.insert[slot].String(),
				fSong.master.knob[slot][0],
				fSong.master.insertOn[slot] ? "on" : "bypassed");
		}
	}
	fSong.LoadHardwareOutputs();
	char wired[32];
	engine_output_label(fSong.master.name.String(), wired, (int)sizeof(wired));
	if (wired[0] != '\0')
		fSong.master.output = wired;
	int notes = engine_note_count();
	for (int i = 0; i < notes; i++) {
		EngineNote item;
		if (!engine_note(i, &item))
			continue;
		if (item.track < 0 || item.track >= (int)fSong.tracks.size())
			continue;
		MidiNote note;
		note.track = item.track;
		note.pitch = item.pitch;
		note.startBeat = item.start;
		note.lengthBeats = item.length;
		note.velocity = item.velocity;
		fSong.notes.push_back(note);
	}
	int autos = engine_auto_count();
	for (int i = 0; i < autos; i++) {
		EngineAuto item;
		if (!engine_auto(i, &item))
			continue;
		if (item.track < 0 || item.track >= (int)fSong.tracks.size())
			continue;
		AutoPoint point;
		point.track = item.track;
		point.kind = item.kind;
		point.slot = item.slot;
		point.param = item.param;
		point.beat = item.beat;
		point.value = item.value;
		fSong.autos.push_back(point);
	}
	reload_marks(fSong);
	fSong.hasMaster = true;
	if (keep) {
		fSong.playhead = heldHead;
		fSong.loop = heldLoop;
		if (heldTrack.Length() > 0) {
			for (int i = 0; i < (int)fSong.tracks.size(); i++) {
				if (fSong.tracks[(size_t)i].name == heldTrack) {
					fSong.selectedTrack = i;
					break;
				}
			}
		}
		if (heldClip.Length() > 0) {
			for (int i = 0; i < (int)fSong.clips.size(); i++) {
				if (fSong.clips[(size_t)i].regionId == heldClip) {
					fSong.selectedClip = i;
					fSong.selectedTrack = fSong.clips[(size_t)i].track;
					break;
				}
			}
		}
		SyncDirty();
	} else
		MarkClean();
	fprintf(stderr, "ui: notes %d autos %d\n",
		(int)fSong.notes.size(), (int)fSong.autos.size());
	fprintf(stderr, "ui: arrangement %d tracks %d clips height %.0f\n",
		(int)fSong.tracks.size(), (int)fSong.clips.size(), fSong.trackHeight);
}

void
MainWindow::ReloadKept()
{
	LoadArrangement(true);
	InvalidateSong();
}

int
MainWindow::SelectedAudioTrack()
{
	int track = fSong.selectedTrack;
	if (track >= 0 && track < (int)fSong.tracks.size()) {
		if (!fSong.tracks[(size_t)track].midi)
			return track;
		fprintf(stderr, "engine: import refused, midi\n");
		return -1;
	}
	for (int i = 0; i < (int)fSong.tracks.size(); i++) {
		if (!fSong.tracks[(size_t)i].midi)
			return i;
	}
	fprintf(stderr, "engine: import refused\n");
	return -1;
}

void
MainWindow::AddPlacedClip(int track, float beat, const EnginePlacement& placed)
{
	if (track < 0 || track >= (int)fSong.tracks.size())
		return;
	Clip clip;
	clip.track = track;
	clip.startBeat = beat;
	clip.lengthBeats = (float)placed.length_beats;
	if (clip.lengthBeats < 0.05f)
		clip.lengthBeats = 0.05f;
	clip.name = placed.name[0] != '\0' ? placed.name : "Audio";
	ui_strip_wav(clip.name);
	clip.color = fSong.tracks[(size_t)track].color;
	clip.audio = true;
	clip.channels = placed.channels > 0 ? placed.channels : 1;
	if (clip.channels > 2)
		clip.channels = 2;
	clip.regionId = placed.id;
	clip.offsetBeats = 0;
	clip.sourceBeats = (float)placed.source_beats;
	if (clip.sourceBeats < clip.lengthBeats)
		clip.sourceBeats = clip.lengthBeats;
	clip.peakId = peaks_load(placed.path[0],
		placed.path[1][0] != '\0' ? placed.path[1] : NULL);
	if (clip.peakId >= 0) {
		int stored = peaks_channels(clip.peakId);
		if (stored == 1 || stored == 2)
			clip.channels = stored;
	}
	fSong.clips.push_back(clip);
	fSong.selectedTrack = track;
	fSong.selectedClip = (int)fSong.clips.size() - 1;
}

void
MainWindow::BakeAutoShape(int shape, float start)
{
	int track = fSong.selectedTrack;
	if (track < 0 || track >= (int)fSong.tracks.size())
		return;
	if (shape < 1 || shape > 4)
		shape = 1;
	if (start < 0.f)
		start = fSong.playhead < 0.f ? 0.f : fSong.playhead;
	const float span = 4.f;
	fSong.showAuto = true;
	fSong.autoShape = shape;
	AutoLane lane;
	lane.kind = 0;
	fSong.RevealLane(track, lane);
	PushUndo();
	for (int i = (int)fSong.autos.size() - 1; i >= 0; i--) {
		const AutoPoint& point = fSong.autos[(size_t)i];
		if (point.track != track || point.kind != 0)
			continue;
		if (point.beat + 0.001f < start || point.beat - 0.001f > start + span)
			continue;
		fSong.autos.erase(fSong.autos.begin() + i);
	}
	const char* label = "line";
	int count = 0;
	if (shape == 4) {
		label = "bend";
		float beats[3] = { start, start + span * 0.5f, start + span };
		float values[3] = { 0.40f, 0.88f, 0.40f };
		for (int i = 0; i < 3; i++) {
			AutoPoint point;
			point.track = track;
			point.kind = 0;
			point.beat = beats[i];
			point.value = values[i];
			fSong.autos.push_back(point);
			count++;
		}
	} else {
		const int steps = 9;
		for (int i = 0; i < steps; i++) {
			float t = (float)i / (float)(steps - 1);
			float value = 0.2f + 0.7f * t;
			if (shape == 2) {
				label = "parabola";
				value = 4.f * t * (1.f - t);
			} else if (shape == 3) {
				label = "sine";
				value = 0.5f + 0.35f * sinf(6.2831853f * t);
			}
			if (value < 0.f)
				value = 0.f;
			if (value > 1.f)
				value = 1.f;
			AutoPoint point;
			point.track = track;
			point.kind = 0;
			point.beat = start + span * t;
			point.value = value;
			fSong.autos.push_back(point);
			count++;
		}
	}
	fprintf(stderr, "ui: auto shape %s %d\n", label, count);
	CommitEdit();
}

void
MainWindow::AddAutoPoint(int track, float beat, float value, int kind)
{
	if (track < 0 || track >= (int)fSong.tracks.size())
		return;
	if (kind < 0 || kind > 2)
		kind = 0;
	if (beat < 0.f)
		beat = 0.f;
	AutoLane lane;
	lane.kind = kind;
	fSong.RevealLane(track, lane);
	if (kind == 1) {
		if (value < -1.f)
			value = -1.f;
		if (value > 1.f)
			value = 1.f;
	} else {
		if (value < 0.f)
			value = 0.f;
		if (value > 1.f)
			value = 1.f;
	}
	PushUndo();
	AutoPoint point;
	point.track = track;
	point.kind = kind;
	point.slot = kind == 2 ? lane.slot : 0;
	point.param = kind == 2 ? lane.param : 0;
	point.beat = beat;
	point.value = value;
	fSong.autos.push_back(point);
	fprintf(stderr, "ui: auto %d kind %d %.2f %.2f\n", track, kind, beat, value);
	CommitEdit();
}

void
MainWindow::PaintClip(int track, float beat)
{
	if (track < 0 || track >= (int)fSong.tracks.size())
		return;
	if (fSong.tracks[(size_t)track].midi) {
		fprintf(stderr, "engine: paint refused, midi\n");
		return;
	}
	double beats = fSong.beatsPerBar > 0 ? (double)fSong.beatsPerBar : 1.0;
	Song before = fSong;
	EnginePlacement placed;
	if (!engine_paint(fSong.tracks[(size_t)track].name.String(), beat, beats,
		&placed))
		return;
	AddPlacedClip(track, beat, placed);
	ApplyEdit(before);
}

void
MainWindow::CombineClip(int index)
{
	if (index < 0 || index >= (int)fSong.clips.size())
		return;
	int next = fSong.NextOnTrack(index);
	if (next < 0)
		return;
	const Clip& head = fSong.clips[(size_t)index];
	const Clip& tail = fSong.clips[(size_t)next];
	if (head.regionId.Length() == 0 || tail.regionId.Length() == 0) {
		fprintf(stderr, "engine: combine refused\n");
		return;
	}
	Song before = fSong;
	EnginePlacement placed;
	if (!engine_combine_regions(head.regionId.String(), tail.regionId.String(),
		&placed))
		return;
	float start = head.startBeat < tail.startBeat ? head.startBeat : tail.startBeat;
	int track = head.track;
	int hi = index > next ? index : next;
	int lo = index < next ? index : next;
	fSong.clips.erase(fSong.clips.begin() + hi);
	fSong.clips.erase(fSong.clips.begin() + lo);
	AddPlacedClip(track, start, placed);
	ApplyEdit(before);
}

void
MainWindow::InsertTracks(int position, int count, const char* name, int type,
	const char* instrument, int channels)
{
	if (count < 1)
		count = 1;
	if (count > 32)
		count = 32;
	if (name == NULL || name[0] == '\0')
		name = "Audio";
	bool wantInstrument = instrument != NULL && instrument[0] != '\0'
		&& strcmp(instrument, "None") != 0;
	if (wantInstrument && type != 1 && type != 3) {
		fprintf(stderr, "engine: route refused, instrument\n");
		return;
	}
	if (type < 0 || type > 5) {
		fprintf(stderr, "engine: route refused\n");
		return;
	}
	if (type == 0 || type == 2 || type == 5) {
		if (channels < 1)
			channels = 2;
		else if (channels > 2)
			channels = 2;
	}
	if (fPlaying)
		Stop();
	const char* relative = NULL;
	if (fSong.selectedTrack >= 0
		&& fSong.selectedTrack < (int)fSong.tracks.size())
		relative = fSong.tracks[(size_t)fSong.selectedTrack].name.String();
	bool added = false;
	if (type == 1)
		added = engine_add_midi_track(name, count, position, relative, instrument);
	else if (type == 3)
		added = engine_add_midi_bus(name, count, position, relative, instrument);
	else if (type == 4)
		added = engine_add_vca(name, count, position, relative);
	else if (type == 5)
		added = engine_add_foldback(name, channels, count, position, relative);
	else
		added = engine_add_audio_route(name, channels, count, type == 2 ? 1 : 0,
			position, relative);
	if (!added)
		return;
	LoadArrangement();
	int picked = track_named(fSong, name);
	const char* stem = name;
	char stemBuf[96];
	if (picked < 0 && name != NULL) {
		const char* pct = strchr(name, '%');
		if (pct != NULL) {
			size_t n = (size_t)(pct - name);
			if (n >= sizeof(stemBuf))
				n = sizeof(stemBuf) - 1;
			memcpy(stemBuf, name, n);
			stemBuf[n] = '\0';
			while (n > 0 && stemBuf[n - 1] == ' ')
				stemBuf[--n] = '\0';
			stem = stemBuf;
		}
	}
	if (picked < 0 && stem != NULL && stem[0] != '\0') {
		size_t length = strlen(stem);
		for (int i = 0; i < (int)fSong.tracks.size(); i++) {
			const char* got = fSong.tracks[(size_t)i].name.String();
			if (strncmp(got, stem, length) == 0)
				picked = i;
		}
	}
	if (picked >= 0)
		fSong.selectedTrack = picked;
	InvalidateSong();
}

void
MainWindow::OpenSession(const char* name, const char* folder)
{
	if (name == NULL || name[0] == '\0' || folder == NULL || folder[0] == '\0')
		return;
	if (fPlaying)
		Stop();
	if (!engine_open_session(folder, name))
		return;
	plugin_editors_shutdown();
	LoadArrangement();
	InvalidateSong();
}

void
MainWindow::ShowOpenPanel()
{
	if (fOpenPanel == NULL) {
		static SessionRefFilter filter;
		entry_ref start;
		BEntry entry("/data/sandboxes/ardour/home");
		BMessenger self(this);
		BMessage* chosen = new BMessage(kMsgOpenChosen);
		if (entry.GetRef(&start) == B_OK) {
			fOpenPanel = new BFilePanel(B_OPEN_PANEL, &self, &start,
				B_FILE_NODE, false, chosen, &filter);
		} else {
			fOpenPanel = new BFilePanel(B_OPEN_PANEL, &self, NULL, B_FILE_NODE,
				false, chosen, &filter);
		}
		fOpenPanel->Window()->SetTitle("Open Session");
	}
	fOpenPanel->Show();
}

void
MainWindow::ShowImportPanel()
{
	if (fImportPanel == NULL) {
		entry_ref start;
		BEntry entry("/data/sandboxes/ardour/home");
		BMessenger self(this);
		BMessage* chosen = new BMessage(kMsgImportChosen);
		if (entry.GetRef(&start) == B_OK) {
			fImportPanel = new BFilePanel(B_OPEN_PANEL, &self, &start,
				B_FILE_NODE, true, chosen);
		} else {
			fImportPanel = new BFilePanel(B_OPEN_PANEL, &self, NULL,
				B_FILE_NODE, true, chosen);
		}
		fImportPanel->Window()->SetTitle("Import Audio");
	}
	fImportPanel->Show();
}

bool
MainWindow::ActivateDialog(BWindow* window)
{
	if (window == NULL)
		return false;
	if (!window->Lock())
		return false;
	window->Activate(true);
	window->Unlock();
	return true;
}

void
MainWindow::Nudge(float direction)
{
	float step = fSong.snapBeats > 0 ? (float)fSong.snapBeats : 1.f;
	SetPlayhead(fSong.playhead + direction * step);
}

void
MainWindow::SetPlayhead(float beat, bool locate)
{
	if (beat < 0)
		beat = 0;
	float previous = fSong.playhead;
	fSong.playhead = beat;
	if (locate && engine_ok())
		engine_locate_beats(beat);
	if (fArrange != NULL) {
		float head = beat * fSong.beatWidth;
		float viewW = fArrange->Bounds().Width();
		float target = fScrollX;
		if (head - fScrollX > viewW - 48.f)
			target = head - viewW * 0.3f;
		else if (head - fScrollX < 48.f)
			target = head - 48.f;
		if (target < 0)
			target = 0;
		if (target != fScrollX)
			SetScrollX(target);
	}
	InvalidatePlayhead(previous, beat);
}

void
MainWindow::ApplyEdit(const Song& before)
{
	Song edited = fSong;
	fSong = before;
	PushUndo();
	fSong = edited;
	CommitEdit();
}

void
MainWindow::MarkClean()
{
	fCleanUndo = fUndo.size();
	fCleanLost = false;
	fDirty = false;
	UpdateTitle();
}

void
MainWindow::SyncDirty()
{
	bool dirty = fCleanLost || fUndo.size() != fCleanUndo;
	if (engine_ok() && engine_dirty())
		dirty = true;
	if (dirty == fDirty)
		return;
	fDirty = dirty;
	UpdateTitle();
}

void
MainWindow::DeleteSelectedClip()
{
	if (fSong.selectedClip < 0
		|| fSong.selectedClip >= (int)fSong.clips.size())
		return;
	PushUndo();
	fSong.clips.erase(fSong.clips.begin() + fSong.selectedClip);
	fSong.selectedClip = -1;
	CommitEdit();
}

void
MainWindow::ToggleInput()
{
	if (fSong.selectedTrack < 0
		|| fSong.selectedTrack >= (int)fSong.tracks.size())
		return;
	Track& track = fSong.tracks[fSong.selectedTrack];
	track.input = !track.input;
	if (!engine_set_monitor(track.name.String(), track.input ? 1 : 0))
		track.input = !track.input;
	InvalidateSong();
}
