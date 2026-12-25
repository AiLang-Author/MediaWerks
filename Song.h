#ifndef ARDOUR_UI_SONG_H
#define ARDOUR_UI_SONG_H

#include <GraphicsDefs.h>
#include <Point.h>
#include <Rect.h>
#include <String.h>
#include <SupportDefs.h>
#include <vector>

// UI song model. Session IO and the Ardour engine stay in Engine.

struct Clip {
	int			track;
	float		startBeat;
	float		lengthBeats;
	BString		name;
	rgb_color	color;
	bool		audio;
	bool		muted;
	// 1 is one waveform lane, 2 is two stacked lanes. peakId indexes the
	// shared peak table (not copied by undo). offsetBeats is the source
	// position at startBeat. waveBeats > 0 limits the drawn audio so a
	// joined gap does not stretch the waveform. sourceBeats <= 0 means
	// the clip has no source limit (a painted clip).
	int			channels;
	int			peakId;
	float		offsetBeats;
	float		sourceBeats;
	float		waveBeats;
	// Linear region gain. 1 is unity. A negative value is the same gain
	// with polarity inverted. fadeIn and fadeOut are the region fades.
	float		scaleAmplitude;
	bool		fadeIn;
	bool		fadeOut;
	// Decimal Ardour region id. Empty means the clip is only a picture
	// (the paint tool) and has no playlist region.
	BString		regionId;

	Clip()
		:
		track(0),
		startBeat(0),
		lengthBeats(0),
		audio(true),
		muted(false),
		channels(1),
		peakId(-1),
		offsetBeats(0),
		sourceBeats(0),
		waveBeats(0),
		scaleAmplitude(1.f),
		fadeIn(false),
		fadeOut(false)
	{
		color.red = 128;
		color.green = 128;
		color.blue = 128;
		color.alpha = 255;
	}
};

// One automation lane under a track. Kind 0 is volume (fader position),
// 1 is pan (-1..1), 2 is one plugin knob (0..1) at slot/param.
struct AutoLane {
	int			kind;
	int			slot;
	int			param;

	AutoLane()
		: kind(0), slot(0), param(0) {}

	bool		Same(const AutoLane& other) const
	{
		if (kind != other.kind)
			return false;
		if (kind != 2)
			return true;
		return slot == other.slot && param == other.param;
	}
};

struct Track {
	BString		name;
	rgb_color	color;
	float		fader;
	float		pan;
	bool		mute;
	bool		solo;
	bool		rec;
	bool		input;
	bool		midi;
	int			channels;
	BString		insert[4];
	// insertOn is that plug's own power. chainOn is the Inserts header.
	// A plug is heard only when both are on. Both start on.
	bool		insertOn[4];
	bool		chainOn;
	float		knob[4][3];
	BString		send[2];
	// Main path. Arrange tracks sum to Master. The master bus names
	// the output it is showing (HDMI, and the other jacks on this machine).
	BString		output;
	bool		bus;
	// Empty means one Volume lane while automation is open. At most two.
	std::vector<AutoLane>	lanes;

	Track()
		:
		fader(0.78f),
		pan(0),
		mute(false),
		solo(false),
		rec(false),
		input(false),
		midi(false),
		channels(2),
		chainOn(true),
		output("Master"),
		bus(false)
	{
		color.red = 128;
		color.green = 128;
		color.blue = 128;
		color.alpha = 255;
		for (int slot = 0; slot < 4; slot++) {
			insertOn[slot] = true;
			for (int knobIndex = 0; knobIndex < 3; knobIndex++)
				knob[slot][knobIndex] = 0.5f;
		}
	}
};

// One plug-in scanned from the VST folder. path is the add-on file.
struct Effect {
	BString		name;
	BString		category;
	BString		path;
	BString		uid;
	bool		instrument;
	int			format;
	int			paramCount;
	BString		paramName[8];

	Effect()
		:
		instrument(false),
		format(0),
		paramCount(0)
	{
	}
};

// Session package, the way a Studio One song folder is laid out.
// Media receives imported audio. Clips and VST are shown from the song.
enum {
	kFolderMedia = 0,
	kFolderSamples,
	kFolderClips,
	kFolderVst,
	kFolderBounces,
	kFolderMixdown,
	kFolderCount,
	kFolderRoot = 100
};

struct PoolItem {
	BString		name;
	int			folder;
	bool		audio;
	// Full path of an imported file. A browser drop places this path.
	BString		path;

	PoolItem()
		: folder(kFolderMedia), audio(true) {}
};

struct Section {
	BString		name;
	float		startBeat;
	float		lengthBeats;
	rgb_color	color;
};

// One song input or output. left and right are hardware column indexes.
// Mono uses left and leaves right at -1. -1 is unassigned.
struct IoRow {
	BString		name;
	bool		stereo;
	int			left;
	int			right;

	IoRow()
		: stereo(false), left(-1), right(-1) {}
};

// A MIDI port on this computer. Manufacturer stays empty unless the
// port itself reports one.
struct MidiDevice {
	BString		name;
	BString		kind;
	BString		manufacturer;
	bool		receive;
	bool		send;
	uint16		channels;
	bool		filterAftertouch;
	bool		filterProgram;
	bool		filterPitch;
	bool		filterControl;
	bool		defaultInput;

	MidiDevice()
		:
		kind("Keyboard"),
		receive(true),
		send(true),
		channels(0xffff),
		filterAftertouch(false),
		filterProgram(false),
		filterPitch(false),
		filterControl(false),
		defaultInput(false) {}
};

struct AutoPoint {
	int			track;
	int			kind;
	int			slot;
	int			param;
	float		beat;
	float		value;

	AutoPoint()
		: track(0), kind(0), slot(0), param(0), beat(0), value(0.75f) {}

	bool		Matches(int trackIndex, const AutoLane& lane) const
	{
		if (track != trackIndex || kind != lane.kind)
			return false;
		if (kind == 2 && (slot != lane.slot || param != lane.param))
			return false;
		return true;
	}
};

inline float
lane_clamp(float value, float lo, float hi)
{
	if (value < lo)
		return lo;
	if (value > hi)
		return hi;
	return value;
}

// Drawing space is 0 at the bottom of the lane and 1 at the top.
inline float
lane_norm(const AutoLane& lane, float value)
{
	if (lane.kind == 1)
		return lane_clamp((value + 1.f) * 0.5f, 0.f, 1.f);
	return lane_clamp(value, 0.f, 1.f);
}

inline float
lane_value(const AutoLane& lane, float norm)
{
	norm = lane_clamp(norm, 0.f, 1.f);
	if (lane.kind == 1)
		return norm * 2.f - 1.f;
	return norm;
}

void		lane_format(const AutoLane& lane, float value, char* buf, int size);

// A location mark. beat is the timeline position. name is the session name.
struct Mark {
	BString		name;
	float		beat;

	Mark()
		: beat(0) {}
};

struct MidiNote {
	int			track;
	int			pitch;
	float		startBeat;
	float		lengthBeats;
	int			velocity;

	MidiNote()
		:
		track(0),
		pitch(60),
		startBeat(0),
		lengthBeats(1),
		velocity(96) {}
};

enum DragKind {
	kDragNone = 0,
	kDragClip,
	kDragEffect,
	kDragFile,
	kDragInstrument,
	kDragFader,
	kDragPan,
	kDragSplit,
	kDragArrangeScroll,
	kDragConsole,
	kDragChain,
	kDragKnob,
	kDragRange,
	kDragCutLine,
	kDragTrimStart,
	kDragTrimEnd,
	kDragAuto,
	kDragAutoDraw
};

// Tools on the upper bar. Pointer moves clips. Splice joins.
// Cut is not a tool. It is a command that slices at cutBeat.
enum {
	kToolPointer = 0,
	kToolRange,
	kToolSplice,
	kToolErase,
	kToolPaint,
	kToolMute,
	kToolListen
};

enum {
	kHitNone = 0,
	kHitArrange,
	kHitInspectorInsert,
	kHitInspectorSend,
	kHitMixerInsert,
	kHitMixerSend,
	kHitTrack
};

struct Hit {
	int		area;
	int		track;
	int		slot;
	float	beat;

	Hit()
		: area(kHitNone), track(-1), slot(-1), beat(0) {}
};

struct Drag {
	DragKind	kind;
	int			index;
	float		grab;
	BPoint		origin;
	BString		name;
	bool		moved;
	bool		audio;
	Hit			hover;

	Drag()
		: kind(kDragNone), index(-1), grab(0), moved(false), audio(true) {}
};

class Song {
public:
	Song();

	std::vector<Track>		tracks;
	std::vector<Clip>		clips;
	std::vector<Section>	sections;
	std::vector<Effect>		effects;
	std::vector<PoolItem>	pool;
	BString		sessionName;

	float		playhead;
	float		cutBeat;
	float		bpm;
	int			beatsPerBar;
	float		beatWidth;
	float		trackHeight;
	float		rulerHeight;
	float		snapBeats;
	bool		loop;
	float		loopStart;
	float		loopEnd;
	int			selectedTrack;
	int			selectedClip;
	int			tool;
	bool		rangeOn;
	float		rangeStart;
	float		rangeEnd;
	// Automation lanes under each arrange track. The header picks Volume,
	// Pan, or a plugin knob. A second lane can stack under the first.
	bool		showAuto;
	// 0 is freehand paint. 1 line, 2 parabola, 3 sine, 4 bend.
	int			autoShape;
	// 0 min:sec, 1 bars, 2 samples, 3 timecode at 30 fps.
	int			clockMode;
	bool		showMarkers;
	bool		followPlayhead;
	// Last arrange beat under the pointer. -1 until the mouse moves.
	float		pointerBeat;
	struct EditorView {
		bool	used;
		float	beatWidth;
		float	scroll;
		float	trackHeight;
		int		clockMode;

		EditorView()
			: used(false), beatWidth(16.f), scroll(0.f), trackHeight(72.f),
				clockMode(0) {}
	};
	EditorView	views[12];
	bool		beatTime;
	int			beatUnit;
	int			lengthBars;
	BString		keySignature;

	BString		artist;
	BString		album;
	BString		genre;
	BString		year;
	BString		copyright;

	BString		audioDevice;
	// Console bus. Not an arrange lane. hardwareOutputs are display names
	// read from the machine; picking one does not open a card.
	bool		hasMaster;
	Track		master;
	BString		masterOutputId;
	std::vector<BString>	hardwareOutputs;
	std::vector<BString>	hardwareIds;
	int			sampleRate;
	int			blockSize;
	int			inputLatency;
	int			outputLatency;
	int			periods;
	bool		deviceReleased;
	bool		autostartEngine;
	bool		copyImports;
	int			recentCount;
	int			undoDepth;
	bool		periodicBackup;
	bool		bufferedIo;
	int			monitorModel;
	bool		metroEmphasis;
	bool		metroRecordOnly;
	bool		scanPlugins;
	int			guiScale;
	BString		sessionParent;
	BString		audioSearch;
	BString		midiSearch;
	BString		vstPath;

	std::vector<IoRow>		inputs;
	std::vector<IoRow>		outputs;
	std::vector<IoRow>		defaultInputs;
	std::vector<IoRow>		defaultOutputs;
	std::vector<MidiDevice>	devices;
	std::vector<MidiNote>	notes;
	std::vector<AutoPoint>	autos;
	std::vector<Mark>		marks;

	void		ResetIo();
	void		ScanMidiPorts();
	void		LoadHardwareOutputs();
	void		ScanPlugins();
	const Effect*	FindEffect(const char* name) const;

	float		SongBeats() const;
	float		Snap(float beat) const;
	void		CycleSnap();
	const char*	SnapName() const;
	int			TrackAt(float y) const;
	// One lane is 56 px. Closed automation is 0.
	float		AutoLaneHeight() const;
	int			LaneCount(int track) const;
	float		TrackExtent(int index) const;
	float		TrackTop(int index) const;
	AutoLane	LaneSpec(int track, int lane) const;
	int			LaneIndex(int track, const AutoLane& lane) const;
	bool		LaneBounds(int track, int lane, float* top, float* bottom) const;
	// lane receives the lane under the clip row. False on the clip row.
	bool		AutoLaneAt(float y, int* track, int* lane, float* top,
					float* bottom) const;
	// No points holds the fader, the pan knob, or the plugin knob.
	float		ValueAt(int track, const AutoLane& lane, float beat) const;
	float		VolumeAt(int track, float beat) const;
	const char*	LaneLabel(int track, const AutoLane& lane, char* buf,
					int size) const;
	void		SetLane(int track, int lane, const AutoLane& spec);
	void		AddLane(int track);
	void		RemoveLane(int track, int lane);
	void		RevealLane(int track, const AutoLane& spec);
	int			ClipAt(int track, float beat) const;
	int			SplitAt(float beat);
	// Trim and move keep the source offset with the audio. A false return
	// means the clip did not change. Splice joins the next clip on the
	// same track. CloseGaps pulls later clips back across silence.
	bool		TrimStart(int index, float beat);
	bool		TrimEnd(int index, float beat);
	bool		MoveClip(int index, float startBeat);
	int			NextOnTrack(int index) const;
	bool		SpliceNext(int index);
	int			CloseGaps(int track);
	int			DuplicateClip(int index);
	// track < 0 searches every track. -1 means there is no edge that way.
	float		RegionBoundary(int track, float beat, bool forward) const;
	const char*	Clock() const;
	const char*	Bars() const;

private:
	mutable char	fClock[32];
	mutable char	fBars[32];
};

class Studio {
public:
	virtual				~Studio() {}
	virtual Song&		GetSong() = 0;
	virtual float		ScrollX() const = 0;
	virtual void		SetScrollX(float x) = 0;
	virtual void		InvalidateSong() = 0;
	virtual void		InvalidateArrange() = 0;
	virtual void		InvalidateMixer() = 0;
	virtual bool		IsPlaying() const = 0;
	virtual void		TogglePlay() = 0;
	// Play starts the transport. Pause stops and leaves the playhead.
	virtual void		Play() = 0;
	virtual void		Pause() = 0;
	virtual void		Stop() = 0;
	virtual void		Rewind() = 0;
	// direction < 0 seeks back one snap. direction > 0 seeks forward.
	virtual void		Seek(int direction) = 0;
	virtual void		GoToEnd() = 0;
	virtual Drag&		GetDrag() = 0;
	virtual void		EndDrag(BPoint screen) = 0;
	virtual Hit			HitTest(BPoint screen) const = 0;
	virtual void		SetMixerHeight(float h) = 0;
	virtual float		MixerHeight() const = 0;
	virtual bool		MixerOpen() const = 0;
	virtual void		SetMixerOpen(bool open) = 0;
	virtual bool		MixerDetached() const = 0;
	virtual void		DetachMixer(BPoint origin) = 0;
	virtual void		MoveDetachedMixer(BPoint origin) = 0;
	virtual void		EndConsoleDrag(BPoint screen) = 0;
	virtual void		AddTrack() = 0;
	virtual void		PushUndo() = 0;
	virtual void		Undo() = 0;
	virtual void		Redo() = 0;
	virtual bool		CanUndo() const = 0;
	virtual bool		CanRedo() const = 0;
	virtual void		CommitEdit() = 0;
	virtual void		Cut() = 0;
	virtual void		CombineClip(int index) = 0;
	virtual void		AddAutoPoint(int track, float beat, float value,
							int kind = 0) {}
	// Samples a line, parabola, sine, or bend into the volume lane.
	virtual void		BakeAutoShape(int shape, float start) {}
	virtual void		PaintClip(int track, float beat) {}
};

rgb_color	ui_rgb(uint8 r, uint8 g, uint8 b);
rgb_color	ui_mix(rgb_color c, uint8 toward, float t);

#endif
