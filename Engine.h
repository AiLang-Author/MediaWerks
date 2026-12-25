#ifndef ARDOUR_UI_ENGINE_H
#define ARDOUR_UI_ENGINE_H

#include <memory>

// libardour. Playback uses ALSA pcm "default" (PipeWire). Dummy is the fallback.

namespace ARDOUR { class Plugin; }

void engine_prepare();
bool engine_start(const char* session_dir, const char* snapshot);
void engine_shutdown();

bool engine_ok();
const char* engine_status();
const char* engine_detail();
// "HDMI" when ALSA default is running, "Dummy" otherwise.
const char* engine_backend();

void engine_roll();
void engine_stop();
void engine_goto_zero();
void engine_goto_end();
void engine_locate_beats(double beats);
bool engine_rolling();
double engine_playhead_beats();
double engine_bpm();

// One tempo and one meter at the start of the map. Returns 2 when the
// map changed, 1 when it already matched, and 0 when the write failed.
int engine_set_timeline(double bpm, int beats_per_bar, int beat_unit);
// Beat positions of one region after the current map. Source is the
// file length in beats at that same constant tempo.
bool engine_region_beats(const char* id, double* start, double* length,
	double* offset, double* source);
// Writes the auto-loop range and turns engine looping on or off.
// Turning it on starts playback at the brace when transport is stopped.
// False when the range is empty.
bool engine_set_loop(int on, double start_beat, double end_beat);
int engine_sample_rate();
// DSP load is a percent. latency_us is the reported I/O delay when the
// backend publishes one, otherwise the audio callback period. xruns is
// the session count. False when the engine is not up.
bool engine_pipeline(float* cpu, int* latency_us, int* xruns);

// Plain copies of the audio tracks and playlist regions. Filled once
// when the session is ready. Master is not an arrange lane.

struct EngineTrack {
	char	name[96];
	int		channels;
	int		midi;
	// 1 for a strip with no playlist: audio bus, MIDI bus, foldback, or VCA.
	int		bus;
	// The first four plugin inserts already on the route. Empty slots
	// stay empty. knob is normalized 0..1. insert_on is the processor.
	char	insert[4][64];
	float	knob[4][3];
	int		insert_on[4];
	// First two aux sends, by target route name. Empty means Off.
	char	send[2][96];
};

struct EngineRegion {
	int		track;
	char	name[96];
	int		channels;
	double	start_beats;
	double	length_beats;
	double	offset_beats;
	double	source_beats;
	char	path[2][512];
	char	id[32];
	int		muted;
	// scale is linear region gain. Negative means inverted polarity.
	float	scale;
	int		fade_in;
	int		fade_out;
};

int engine_track_count();
bool engine_track(int index, EngineTrack* out);

// Live strip. fader is the Studio One position (0.75 is 0 dB). pan is
// -1..1. mute and solo are the route's own buttons, not solo-mute.
// rec is the record-enable control. input is the monitor button.
struct EngineStrip {
	char	name[96];
	float	fader;
	float	pan;
	int		mute;
	int		solo;
	int		rec;
	int		input;
};

bool engine_strip(int index, EngineStrip* out);
bool engine_master(EngineStrip* out);
// Inserts already on the master bus. False when the session has no master.
bool engine_master_chain(EngineTrack* out);

// Gain and pan return the position the engine kept. Mute and solo return
// false when the route will not take the change, so the button can stay put.
// A change marks the session dirty. Save writes the live copy, not the
// original test session.
float engine_set_gain(const char* name, float position);
float engine_set_pan(const char* name, float pan);
bool engine_set_mute(const char* name, int on);
bool engine_set_solo(const char* name, int on);
// on selects MonitorInput. Off selects MonitorDisk. This does not open
// a capture device and does not change the ALSA input.
bool engine_set_monitor(const char* name, int on);
// Writes rec_enable_control. A bus or the master has none, and the
// call returns false so the button can stay put. Arming a track with
// no input connects system:capture when that port exists, otherwise
// another route's output. The ALSA input device stays closed: the
// default capture device does not finish configuring.
bool engine_set_rec(const char* name, int on);
// Session record plus roll. Stop ends the take and the next
// engine_record_finished() reloads the new region.
bool engine_begin_record();
int engine_record_finished();
// Send slot 0 or 1 to another route. An empty dest or "Off" removes
// that slot. This does not create a bus. False when the route refuses.
bool engine_set_send(const char* name, int slot, const char* dest);
// A fatal engine error used to park the calling thread. The handler
// runs instead, then the process exits so the window does not stay up.
typedef void (*EngineCrashFn)(const char* text);
void engine_set_crash_handler(EngineCrashFn fn);
bool engine_save();
bool engine_dirty();

// Directory and snapshot name of the session that is open.
bool engine_session_info(char* dir, int dirSize, char* snap, int snapSize);
// Writes name.ardour next to the current snapshot. switch_to 0 keeps
// the current name. switch_to 1 makes that name the current snapshot.
// False when the name is illegal or the write fails.
bool engine_save_snapshot(const char* name, int switch_to);
// Copies this session into parent/name. switch_to 0 stays here.
// switch_to 1 keeps working in the copy. Refuses the original test
// session and a folder that already exists.
bool engine_save_copy(const char* parent, const char* name, int switch_to,
	int copy_media, int copy_external, int include_media);
// Renames the session directory. Refuses home/live, because the next
// launch opens that folder, and refuses the original test session.
bool engine_rename_session(const char* name);
// Closes the current session and opens dir/snap on the running engine.
// The sound card stays up. Refuses the original test session.
bool engine_open_session(const char* dir, const char* snap);
// Creates parent/name and opens it. Does not clear the original test
// session. Refuses a folder that already exists.
bool engine_new_session(const char* parent, const char* name);

// Audio inputs of one route. other is the live connection, or the
// remembered hardware connection when nothing is patched right now.
struct EngineInput {
	char	port[48];
	char	other[160];
};

int engine_inputs(const char* name, EngineInput* out, int max);

// One end a port can connect to. id is empty for Off, otherwise the
// full port name. current is the live connection, not a saved one.
struct EngineEnd {
	char	id[160];
	char	label[96];
	int		current;
};

// Sources for one audio input. The first row is Off. Other rows are
// outputs of other routes, then physical capture ports if the backend
// has published any. Capture stays off, so those ports are usually absent.
int engine_input_choices(const char* name, int channel, EngineEnd* out, int max);
// other_port empty, or "Off", drops the live connections on that input.
bool engine_set_input(const char* name, int channel, const char* other_port);

// "Master", "HDMI", or "Off". A track can take Master or Off. The master
// bus can take HDMI or Off. HDMI is the existing system:playback ports.
// This does not open a device and does not enable capture.
bool engine_set_output(const char* name, const char* which);
void engine_output_label(const char* name, char* dest, int size);

// 0..1 on the same scale as the fader. 0 when the route is silent.
float engine_meter(const char* name);

// Mute and solo land on the process thread, which marks the session
// dirty. A read-only mount cannot be saved, so drop that flag there.
// A writable session keeps it until Save.
void engine_keep_clean();

// One effect the strip wants on a route. uid and path are what the
// scanner stored. An empty uid is normal for LV2: the URI is the path.
struct EnginePlug {
	char	name[64];
	char	path[512];
	char	uid[40];
	int		format;
};

// Put these plugs, in order, on the named route, before the fader.
// An empty list clears them. Each one is an Ardour plugin insert, so
// Save writes it. A plug Ardour cannot instantiate is left off and logged.
void engine_set_inserts(const char* track, const EnginePlug* plugs, int count);
// name is the insert that was actually added. enabled 0 deactivates that
// processor. A name the engine skipped does not move the next insert.
bool engine_set_insert_enabled(const char* track, const char* name, int enabled);
// index is the nth input control, normalized 0..1. False when that
// insert is not on the route.
bool engine_set_insert_param(const char* track, const char* name, int index,
	float norm);
// The processor already on this route. Empty when that insert is not
// loaded. Opening its editor does not remove it from the route.
std::shared_ptr<ARDOUR::Plugin> engine_insert_plugin(const char* track,
	const char* name);
// Writes the first normalized input controls. 0 when the insert is absent.
int engine_insert_params(const char* track, const char* name, float* out, int max);
int engine_region_count();
bool engine_region(int index, EngineRegion* out);

// The arrange is the picture. This writes it onto the playlists: move,
// trim, split, mute, delete, region gain, fades, and a drag onto another
// audio track. A clip with an empty region id is left alone. This does not save.
class Song;
void engine_sync_arrangement(Song& song);

// Peak-normalize the region to just under 0 dB. scale_out receives the
// gain the region kept. False when the region is missing or silent.
bool engine_normalize_region(const char* id, float* scale_out);

// One region just placed on a playlist. path is the copied source.
struct EnginePlacement {
	char	id[32];
	char	name[96];
	double	length_beats;
	double	source_beats;
	char	path[2][512];
	int		channels;
};

// Copies path into the open session and places one whole-file region
// on that audio track at beat. A MIDI file is refused. False when the
// track is missing or the read fails.
bool engine_import_file(const char* path, const char* track, double beat,
	EnginePlacement* out);
// Bounces two regions on the same audio playlist into one new source.
// The two old regions leave the playlist. False when either id is
// missing or they are not on the same track.
bool engine_combine_regions(const char* id_a, const char* id_b,
	EnginePlacement* out);
// Bounce one region to a new source. processing 0 reads the playlist.
// processing 1 runs through the track outputs. The result stays off the
// playlist. False when the region is missing.
bool engine_bounce_region(const char* id, int processing, EnginePlacement* out);
// Write the region's audio into the session export folder. A region that
// already is its whole source is reported and not written again.
bool engine_export_region(const char* id, char* path_out, int path_size);
// Bounce a beat range on one audio track. replace 1 cuts that range and
// puts a non-whole-file copy back (consolidate). processing 1 refuses
// when the bounced channel count would not fit the track.
bool engine_bounce_range(const char* track, double start_beat, double end_beat,
	int processing, int replace, EnginePlacement* out);
// Split a compound audio region back into the pieces it was made from.
bool engine_uncombine_region(const char* id);
// Shift later regions on that audio track. Markers and the tempo map stay.
bool engine_insert_time(const char* track, double beat, double length);
// Cut a span and close the gap on that audio track.
bool engine_remove_time(const char* track, double beat, double length);
// copy 0 makes an empty playlist, 1 copies the current one. which 0 is
// the named track, 1 is every audio track, 2 is record-armed audio tracks.
bool engine_playlist(const char* track, int copy, int which);
// Set the session tempo so this span is one bar. The meter stays.
bool engine_tempo_from_bar(double start_beat, double end_beat);
// op 0 lock, 1 opaque, 2 sync at beat, 3 clear sync, 4 raise, 5 lower,
// 6 top, 7 bottom, 8 move to the original position, 9 reset the envelope.
bool engine_region_op(const char* id, int op, double beat);
// times copies follow the region. fill 1 repeats until the session end,
// and stops after 32 copies.
bool engine_repeat_region(const char* id, int times, int fill);
// Pack the track's regions so each one starts where the previous ends.
bool engine_sequence_track(const char* track);
// Split regions on that track where this beat range crosses them.
bool engine_separate_range(const char* track, double start_beat, double end_beat);
// op 0 copies the span to `to`, 1 moves it, 2 deletes it. Every playlist.
bool engine_section(double start_beat, double end_beat, double to_beat, int op);
// Locate back by the preroll and roll. The return sample is `beat`.
bool engine_play_preroll(double beat);
// Roll at start_beat and return to return_beat when that roll stops.
bool engine_roll_return(double start_beat, double return_beat);
// Solo that track and unsolo the others. roll 1 starts playback.
bool engine_solo_selection(const char* track, int roll, double start_beat,
	double end_beat);
bool engine_midi_panic();

// Adds count audio tracks, or buses when bus is set. position is
// 0 first, 1 before relative, 2 after relative, and 3 at the end.
// Inputs are not auto-connected, so a new track does not open capture.
// MIDI and an instrument are not created here.
bool engine_add_audio_route(const char* name, int channels, int count,
	int bus, int position, const char* relative);
// Removes that track, bus, or VCA. Master is refused.
bool engine_remove_route(const char* name);

// One MIDI note on a track, in timeline beats.
struct EngineNote {
	int		track;
	int		pitch;
	float	start;
	float	length;
	int		velocity;
};

// One automation point. kind 0 is gain as a fader position, kind 1 is
// pan (-1..1), kind 2 is plugin knob slot/param (0..1).
struct EngineAuto {
	int		track;
	int		kind;
	int		slot;
	int		param;
	float	beat;
	float	value;
};

int engine_note_count();
bool engine_note(int index, EngineNote* out);
int engine_auto_count();
bool engine_auto(int index, EngineAuto* out);

// MIDI track. instrument is a scanned plugin name, or NULL / "None".
// An unknown name is refused and the track is not created.
// The input is not auto-connected.
bool engine_add_midi_track(const char* name, int count, int position,
	const char* relative, const char* instrument = 0);
// MIDI bus. The instrument rule matches a MIDI track. Input stays disconnected.
bool engine_add_midi_bus(const char* name, int count, int position,
	const char* relative, const char* instrument = 0);
// VCA strip. It is not a route. A name containing %n is numbered.
bool engine_add_vca(const char* name, int count, int position,
	const char* relative);
// Foldback bus. Channels are 1 or 2. Neither side is auto-connected.
bool engine_add_foldback(const char* name, int channels, int count,
	int position, const char* relative);
// 1 when the named route is already a MIDI track. 2 when an empty audio
// track was replaced by a MIDI track of the same name and order. 0 when
// the route is missing, is a bus, or still holds audio.
int engine_ensure_midi_track(const char* name);
bool engine_add_midi_note(const char* track, int pitch, float start,
	float length, int velocity, int channel = 0);
bool engine_delete_midi_note(const char* track, int pitch, float start);
// Moves the note that starts at start. Pitch, start, and length can all change.
bool engine_move_midi_note(const char* track, int pitch, float start,
	int new_pitch, float new_start, float new_length);
// Sets velocity on the note that starts at start. Pitch and time stay put.
bool engine_set_midi_velocity(const char* track, int pitch, float start,
	int velocity);
// op 0 transpose by amount semitones, 1 quantize to beats, 2 legato,
// 3 remove overlap on the same pitch.
bool engine_edit_midi(const char* track, int op, float amount);
// A program change on channel 0. bank is 0. The beat is on the timeline.
bool engine_midi_patch(const char* track, float beat, int program);
// Reflect note start times inside the region. One command, so the swap is atomic.
bool engine_midi_transform(const char* track);
// A new MIDI source for the region, so later edits do not change the original.
bool engine_midi_unlink(const char* track);
// One channel stays on the region. Each other channel becomes its own region.
// A single channel is a no-op. This does not write the session file.
bool engine_midi_deinterlace(const char* track);
bool engine_rename_region(const char* id, const char* name);
// on 1 groups every region on the track. on 0 clears that group.
bool engine_group_regions(const char* track, int on);
// Move the region so its sync point meets the beat. No sync point uses the start.
bool engine_align_sync(const char* id, double beat);
// Fade in and out, about a quarter beat, and turn both fades on.
bool engine_set_fades(const char* id, double beats);
// Split at the first interior onsets. The count is capped.
bool engine_split_transients(const char* id);
// Replace one stereo region with a left and a right region at the same time.
bool engine_make_mono(const char* id);
// The next onset on that region's playlist. False when there is none.
bool engine_tab_transient(const char* id, double fromBeat, int direction,
	double* outBeat);
bool engine_place_transient(const char* id, double beat);
// which 0 moves the session start to the beat. which 1 moves the end.
// The session file is not written.
bool engine_session_mark(int which, double beat);
// Counts only. Nothing is deleted.
bool engine_report_sources();
bool engine_report_regions();
bool engine_report_wastebasket();
bool engine_rebuild_peaks(const char* id);

bool engine_auto_add(const char* track, int kind, float beat, float value,
	int slot = 0, int param = 0);

// mode 0 is one mix of every audio track. mode 1 is the same mix under
// the given name. mode 2 is one file per audio track. The wav lands in
// the session export folder. path_out receives the first file.
bool engine_export(int mode, const char* name, char* path_out, int path_size);

// Replaces the region with a new source. Pitch is semitones (0 reverses).
bool engine_render_region(const char* id, float semitones, int reverse,
	EnginePlacement* out);
// Trims leading and trailing silence. scale_out is unused; the length
// comes back through the arrangement reload.
bool engine_strip_silence(const char* id);
// Integrated loudness of the region file, in LUFS. False when it is silent.
bool engine_loudness(const char* id, float* lufs, float* peak_hz);

bool engine_click_toggle();
bool engine_set_punch(double start_beat, double end_beat, int on);

// A location mark, in timeline order. beat is where it sits.
struct EngineMark {
	char	name[64];
	float	beat;
};

int engine_mark_count();
bool engine_mark(int index, EngineMark* out);
// Adds a mark at the playhead. A mark already there is left in place.
bool engine_add_mark();
// Removes marks sitting on the playhead. Returns how many were removed.
int engine_remove_mark();
// number is 1-based, in timeline order. Locates the transport there.
bool engine_goto_mark(int number, float* beat_out);
// direction > 0 is the next mark, < 0 the previous. Locates there.
bool engine_jump_mark(int direction, float* beat_out);
bool engine_play_range(double start_beat, double end_beat);
// Prints the session name and sample rate through the Lua bindings.
bool engine_lua_routes();
// Writes a short tone and places it on the track. A MIDI track is refused.
bool engine_paint(const char* track, double beat, double beats,
	EnginePlacement* out);

#endif
