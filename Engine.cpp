#include "Engine.h"
#include "FaderScale.h"
#include "PluginHost.h"
#include "Vst3Bridge.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <glib.h>
#include <glibmm.h>
#include <limits.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <dirent.h>

#include "pbd/error.h"
#include "pbd/stateful_diff_command.h"
#include "pbd/event_loop.h"
#include "pbd/failed_constructor.h"
#include "pbd/receiver.h"

#include "ardour/ardour.h"
#include "ardour/audio_track.h"
#include "ardour/audio_backend.h"
#include "ardour/audioengine.h"
#include "ardour/audioregion.h"
#include "ardour/audiosource.h"
#include "ardour/audiofilesource.h"
#include "ardour/dB.h"
#include "ardour/file_source.h"
#include "ardour/filename_extensions.h"
#include "ardour/gain_control.h"
#include "ardour/import_status.h"
#include "ardour/interthread_info.h"
#include "ardour/internal_send.h"
#include "ardour/playlist_source.h"
#include "ardour/io.h"
#include "ardour/location.h"
#include "ardour/audio_buffer.h"
#include "ardour/buffer_set.h"
#include "ardour/meter.h"
#include "ardour/monitor_control.h"
#include "ardour/mute_control.h"
#include "ardour/playlist.h"
#include "ardour/plugin.h"
#include "ardour/plugin_insert.h"
#include "ardour/plugin_manager.h"
#include "ardour/port.h"
#include "ardour/processor.h"
#include "ardour/region.h"
#include "ardour/region_factory.h"
#include "ardour/route.h"
#include "ardour/session.h"
#include "ardour/session_event.h"
#include "ardour/solo_control.h"
#include "ardour/automation_control.h"
#include "ardour/automation_list.h"
#include "ardour/lufs_meter.h"
#include "ardour/luabindings.h"
#include "ardour/midi_model.h"
#include "ardour/midi_region.h"
#include "ardour/midi_track.h"
#include "ardour/rc_configuration.h"
#include "ardour/session_directory.h"
#include "ardour/session_object.h"
#include "ardour/chan_count.h"
#include "ardour/midi_source.h"
#include "ardour/plugin.h"
#include "ardour/track.h"
#include "ardour/vca.h"
#include "ardour/vca_manager.h"
#include "ardour/vst_types.h"

#include "evoral/Note.h"
#include "evoral/PatchChange.h"
#include "lua/luastate.h"

#include <sndfile.h>
#include "rubberband/rubberband-c.h"

#include "pbd/controllable.h"
#include "pbd/id.h"
#include "pbd/xml++.h"

#include "evoral/Parameter.h"

#include "temporal/tempo.h"

#include "Song.h"

// libardour references these. They stay empty so no plugin editor is opened.
int vstfx_init(void*) { return 0; }
void vstfx_exit() {}
void vstfx_destroy_editor(VSTState*) {}

struct PlugLane {
	std::shared_ptr<ARDOUR::AutomationControl> control;
	ARDOUR::ParameterDescriptor desc;
};

static bool plugin_lane(const std::shared_ptr<ARDOUR::Route>& route,
	int slot, int param, PlugLane* out, bool create);

namespace {

const char* kConfigHome = "/data/sandboxes/ardour/ui-home/.config";
const char* kCacheHome = "/data/sandboxes/ardour/ui-home/.cache";
const char* kDataHome = "/data/sandboxes/ardour/ui-home/.local/share";
const char* kTmp = "/data/sandboxes/ardour/tmp";
const char* kDll = "/data/sandboxes/ardour/prefix/lib/ardour9";
const char* kData = "/data/sandboxes/ardour/prefix/share/ardour9";
const char* kConfig = "/data/sandboxes/ardour/prefix/etc/ardour9";
const char* kLocale = "/data/sandboxes/ardour/prefix/share/locale";
const char* kRealSession = "/data/sandboxes/ardour/home/test";
const char* kLiveSession = "/data/sandboxes/ardour/home/live";

enum {
	kIdle = 0,
	kStarting = 1,
	kReady = 2,
	kDown = 3
};

EngineCrashFn gCrash = NULL;
std::atomic<int> gCrashOnce(0);

class LogReceiver : public Receiver {
protected:
	void receive(Transmitter::Channel channel, const char* text)
	{
		const char* prefix = NULL;
		switch (channel) {
			case Transmitter::Debug:
			case Transmitter::Info:
				return;
			case Transmitter::Warning:
				prefix = "engine warning: ";
				break;
			case Transmitter::Error:
				prefix = "engine error: ";
				break;
			case Transmitter::Fatal:
				prefix = "engine fatal: ";
				break;
			case Transmitter::Throw:
				prefix = "engine throw: ";
				break;
		}
		if (channel == Transmitter::Fatal) {
			// deliver() sigsuspends after this returns, which left the
			// window thread parked and the window on screen.
			fprintf(stderr, "engine fatal: %s\n", text != NULL ? text : "");
			fflush(stderr);
			if (gCrash != NULL && gCrashOnce.fetch_add(1) == 0)
				gCrash(text != NULL ? text : "");
			fflush(stderr);
			_exit(1);
		}
		if (prefix != NULL && text != NULL)
			fprintf(stderr, "%s%s\n", prefix, text);
	}
};

class UiLoop : public sigc::trackable, public PBD::EventLoop {
public:
	UiLoop()
		:
		PBD::EventLoop("ardour-ui")
	{
		fThread = g_thread_self();
	}

	bool call_slot(InvalidationRecord*, const std::function<void()>& slot)
	{
		if (g_thread_self() == fThread && slot)
			slot();
		return true;
	}

	PBD::RWLock& slot_invalidation_rwlock() { return fLock; }

private:
	GThread* fThread;
	PBD::RWLock fLock;
};

LogReceiver gLog;
UiLoop* gLoop = NULL;
ARDOUR::Session* gSession = NULL;
bool gInited = false;
bool gListening = false;
std::mutex gMu;
std::atomic<int> gPhase(kIdle);
std::string gStatus = "Engine is not connected.";
std::string gDetail = "Ardour UI prototype. The engine is not connected.";
std::string gBackend = "Dummy";
std::vector<EngineTrack> gTracks;
EngineTrack gMasterChain;
std::vector<EngineRegion> gRegions;
std::vector<EngineNote> gNotes;
std::vector<EngineAuto> gAutos;
std::atomic<int> gRecording(0);
std::atomic<int> gRecorded(0);
double gBpm = 120;
int gRate = 48000;

void reset_bound_inserts();
void take_route_inserts(const std::shared_ptr<ARDOUR::Route>& route,
	EngineTrack* info);
void take_route_sends(const std::shared_ptr<ARDOUR::Route>& route,
	EngineTrack* info);

void
copy_text(char* dest, size_t size, const std::string& text)
{
	if (dest == NULL || size == 0)
		return;
	snprintf(dest, size, "%s", text.c_str());
}

double
beats_at_sample(ARDOUR::samplepos_t sample)
{
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (!map)
		return 0;
	Temporal::Beats beats = map->quarters_at_sample(sample);
	return Temporal::DoubleableBeats(beats).to_double();
}

double
samples_to_beats(double samples)
{
	if (gRate < 1 || gBpm < 1)
		return 0;
	return samples * gBpm / (60.0 * (double)gRate);
}

// A MIDI bus is constructed as DataType::AUDIO and then given MIDI ports,
// so data_type() does not mark it. The presentation flag does.
bool
arrange_route(const std::shared_ptr<ARDOUR::Route>& route, int* midi, int* bus)
{
	if (!route)
		return false;
	std::shared_ptr<ARDOUR::Track> asTrack
		= std::dynamic_pointer_cast<ARDOUR::Track>(route);
	ARDOUR::PresentationInfo::Flag flags = route->presentation_info().flags();
	bool midiBus = !asTrack
		&& (flags & ARDOUR::PresentationInfo::MidiBus) != 0;
	bool foldback = !asTrack
		&& (flags & ARDOUR::PresentationInfo::FoldbackBus) != 0;
	bool audioBus = !asTrack
		&& (flags & ARDOUR::PresentationInfo::AudioBus) != 0;
	if (!asTrack && !audioBus && !midiBus && !foldback)
		return false;
	if (midi != NULL) {
		bool isMidi = midiBus
			|| (asTrack && route->data_type() != ARDOUR::DataType::AUDIO);
		*midi = isMidi ? 1 : 0;
	}
	if (bus != NULL)
		*bus = asTrack ? 0 : 1;
	return true;
}

void
collect_arrangement(ARDOUR::Session* session, int rate)
{
	gTracks.clear();
	gRegions.clear();
	gNotes.clear();
	gAutos.clear();
	memset(&gMasterChain, 0, sizeof(gMasterChain));
	reset_bound_inserts();
	gRate = rate > 0 ? rate : 48000;
	double b0 = beats_at_sample(0);
	double b1 = beats_at_sample((ARDOUR::samplepos_t)gRate);
	gBpm = (b1 - b0) * 60.0;
	if (gBpm < 1.0 || gBpm > 999.0)
		gBpm = 120.0;

	if (session == NULL)
		return;

	struct Ordered {
		int order;
		std::shared_ptr<ARDOUR::Route> route;
		std::shared_ptr<ARDOUR::VCA> vca;
	};
	std::vector<Ordered> ordered;
	std::shared_ptr<ARDOUR::RouteList const> list = session->get_routes();
	if (list) {
		for (auto const& route : *list) {
			if (!route)
				continue;
			if (route->is_master() || route->is_auditioner() || route->is_monitor())
				continue;
			if (!arrange_route(route, NULL, NULL))
				continue;
			Ordered item;
			item.order = (int)route->presentation_info().order();
			item.route = route;
			ordered.push_back(item);
		}
	}
	ARDOUR::VCAList vcas = session->vca_manager().vcas();
	for (auto const& vca : vcas) {
		if (!vca)
			continue;
		Ordered item;
		item.order = (int)vca->presentation_info().order();
		item.vca = vca;
		ordered.push_back(item);
	}
	std::sort(ordered.begin(), ordered.end(),
		[](const Ordered& a, const Ordered& b) { return a.order < b.order; });

	for (size_t t = 0; t < ordered.size(); t++) {
		if (ordered[t].vca && !ordered[t].route) {
			EngineTrack info;
			memset(&info, 0, sizeof(info));
			copy_text(info.name, sizeof(info.name), ordered[t].vca->name());
			info.bus = 1;
			info.channels = 0;
			gTracks.push_back(info);
			continue;
		}
		std::shared_ptr<ARDOUR::Route> route = ordered[t].route;
		int midi = 0;
		int bus = 0;
		if (!arrange_route(route, &midi, &bus))
			continue;
		std::shared_ptr<ARDOUR::Track> track
			= std::dynamic_pointer_cast<ARDOUR::Track>(route);
		EngineTrack info;
		memset(&info, 0, sizeof(info));
		copy_text(info.name, sizeof(info.name), route->name());
		info.midi = midi;
		info.bus = bus;
		int channels = (int)route->n_outputs().n_audio();
		if (channels < 1)
			channels = 1;
		if (channels > 2)
			channels = 2;
		if (info.midi)
			channels = 0;
		info.channels = channels;
		take_route_inserts(route, &info);
		take_route_sends(route, &info);
		int trackIndex = (int)gTracks.size();
		gTracks.push_back(info);

		if (!track)
			continue;
		if (info.midi) {
			std::shared_ptr<ARDOUR::Playlist> playlist = track->playlist();
			std::shared_ptr<ARDOUR::RegionList> regions = playlist
				? playlist->region_list() : std::shared_ptr<ARDOUR::RegionList>();
			if (!regions)
				continue;
			for (auto const& region : *regions) {
				if (!region || region->whole_file()
					|| region->length().samples() <= 0)
					continue;
				EngineRegion out;
				memset(&out, 0, sizeof(out));
				out.track = trackIndex;
				copy_text(out.name, sizeof(out.name), region->name());
				out.start_beats = samples_to_beats(
					(double)region->position().samples());
				out.length_beats = samples_to_beats(
					(double)region->length().samples());
				if (out.length_beats < 0.01)
					out.length_beats = 0.01;
				out.channels = 0;
				copy_text(out.id, sizeof(out.id), region->id().to_s());
				gRegions.push_back(out);
				std::shared_ptr<ARDOUR::MidiRegion> midi
					= std::dynamic_pointer_cast<ARDOUR::MidiRegion>(region);
				std::shared_ptr<ARDOUR::MidiModel> model = midi
					? midi->model() : std::shared_ptr<ARDOUR::MidiModel>();
				if (!model)
					continue;
				double origin = Temporal::DoubleableBeats(
					region->start().beats()).to_double();
				for (auto const& note : model->notes()) {
					if (!note)
						continue;
					EngineNote item;
					memset(&item, 0, sizeof(item));
					item.track = trackIndex;
					item.pitch = note->note();
					item.velocity = note->velocity();
					double at = Temporal::DoubleableBeats(
						note->time()).to_double();
					item.start = (float)(out.start_beats + (at - origin));
					item.length = (float)Temporal::DoubleableBeats(
						note->length()).to_double();
					if (item.length < 0.05f)
						item.length = 0.05f;
					gNotes.push_back(item);
				}
			}
			continue;
		}
		std::shared_ptr<ARDOUR::Playlist> playlist = track->playlist();
		if (!playlist)
			continue;
		std::shared_ptr<ARDOUR::RegionList> regions = playlist->region_list();
		if (!regions)
			continue;
		bool partial = false;
		for (auto const& region : *regions) {
			if (region && !region->whole_file() && region->length().samples() > 0)
				partial = true;
		}
		for (auto const& region : *regions) {
			if (!region || region->length().samples() <= 0)
				continue;
			if (partial && region->whole_file())
				continue;
			EngineRegion out;
			memset(&out, 0, sizeof(out));
			out.track = trackIndex;
			copy_text(out.name, sizeof(out.name), region->name());
			ARDOUR::samplepos_t position = region->position().samples();
			ARDOUR::samplecnt_t length = region->length().samples();
			ARDOUR::samplepos_t offset = region->start().samples();
			out.start_beats = samples_to_beats((double)position);
			out.length_beats = samples_to_beats((double)length);
			out.offset_beats = samples_to_beats((double)offset);
			if (out.length_beats < 0.01)
				out.length_beats = 0.01;

			ARDOUR::samplecnt_t sourceLength = offset + length;
			const ARDOUR::SourceList& sources = region->sources();
			int n = (int)sources.size();
			if (n < 1)
				n = channels;
			if (n > 2)
				n = 2;
			out.channels = n > 0 ? n : 1;
			for (int c = 0; c < out.channels && c < 2; c++) {
				if ((size_t)c >= sources.size() || !sources[(size_t)c])
					continue;
				std::shared_ptr<ARDOUR::AudioSource> audio
					= std::dynamic_pointer_cast<ARDOUR::AudioSource>(sources[(size_t)c]);
				if (audio && audio->readable_length_samples() > sourceLength)
					sourceLength = audio->readable_length_samples();
				std::shared_ptr<ARDOUR::FileSource> file
					= std::dynamic_pointer_cast<ARDOUR::FileSource>(sources[(size_t)c]);
				if (file)
					copy_text(out.path[c], sizeof(out.path[c]), file->path());
			}
			out.source_beats = samples_to_beats((double)sourceLength);
			if (out.source_beats < out.offset_beats + out.length_beats)
				out.source_beats = out.offset_beats + out.length_beats;
			copy_text(out.id, sizeof(out.id), region->id().to_s());
			out.muted = region->muted() ? 1 : 0;
			out.scale = 1.f;
			std::shared_ptr<ARDOUR::AudioRegion> audio
				= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
			if (audio) {
				out.scale = audio->scale_amplitude();
				out.fade_in = audio->fade_in_active() ? 1 : 0;
				out.fade_out = audio->fade_out_active() ? 1 : 0;
			}
			gRegions.push_back(out);
			fprintf(stderr,
				"engine: region %s track %d ch %d start %.2f len %.2f off %.2f src %.2f scale %.3f fade %d/%d\n",
				out.name, out.track, out.channels, out.start_beats,
				out.length_beats, out.offset_beats, out.source_beats,
				out.scale, out.fade_in, out.fade_out);
		}
	}
	for (size_t t = 0; t < ordered.size(); t++) {
		std::shared_ptr<ARDOUR::Route> route = ordered[t].route;
		int trackIndex = -1;
		for (size_t i = 0; i < gTracks.size(); i++) {
			if (route && route->name() == gTracks[i].name)
				trackIndex = (int)i;
		}
		if (trackIndex < 0 || !route)
			continue;
		std::shared_ptr<ARDOUR::AutomationControl> controls[2];
		controls[0] = route->gain_control();
		controls[1] = route->pan_azimuth_control();
		for (int kind = 0; kind < 2; kind++) {
			if (!controls[kind] || !controls[kind]->alist())
				continue;
			std::shared_ptr<ARDOUR::AutomationList> list = controls[kind]->alist();
			for (ARDOUR::AutomationList::const_iterator it = list->begin();
				it != list->end(); ++it) {
				if (*it == NULL)
					continue;
				EngineAuto point;
				memset(&point, 0, sizeof(point));
				point.track = trackIndex;
				point.kind = kind;
				point.beat = (float)samples_to_beats(
					(double)(*it)->when.samples());
				if (kind == 0)
					point.value = fader_pos_from_gain((float)(*it)->value);
				else
					point.value = (float)(((*it)->value * 2.0) - 1.0);
				gAutos.push_back(point);
			}
		}
		for (int slot = 0; slot < 4; slot++) {
			for (int param = 0; param < 3; param++) {
				PlugLane plug;
				if (!plugin_lane(route, slot, param, &plug, false)
					|| !plug.control->alist())
					continue;
				std::shared_ptr<ARDOUR::AutomationList> list
					= plug.control->alist();
				bool play = plug.control->automation_state() == ARDOUR::Play;
				if (!play && (int)list->size() < 2)
					continue;
				for (ARDOUR::AutomationList::const_iterator it = list->begin();
					it != list->end(); ++it) {
					if (*it == NULL)
						continue;
					EngineAuto point;
					memset(&point, 0, sizeof(point));
					point.track = trackIndex;
					point.kind = 2;
					point.slot = slot;
					point.param = param;
					point.beat = (float)samples_to_beats(
						(double)(*it)->when.samples());
					point.value = plug.desc.to_interface((float)(*it)->value);
					if (point.value < 0.f)
						point.value = 0.f;
					if (point.value > 1.f)
						point.value = 1.f;
					gAutos.push_back(point);
				}
			}
		}
	}
	if (session != NULL) {
		std::shared_ptr<ARDOUR::Route> master = session->master_out();
		if (master) {
			copy_text(gMasterChain.name, sizeof(gMasterChain.name),
				master->name());
			gMasterChain.bus = 1;
			int channels = (int)master->n_outputs().n_audio();
			if (channels < 1)
				channels = 1;
			if (channels > 2)
				channels = 2;
			gMasterChain.channels = channels;
			take_route_inserts(master, &gMasterChain);
		}
	}
	fprintf(stderr, "engine: arrangement %d tracks %d regions bpm %.2f\n",
		(int)gTracks.size(), (int)gRegions.size(), gBpm);
}

void
ensure_pool()
{
	if (!ARDOUR::SessionEvent::has_per_thread_pool())
		ARDOUR::SessionEvent::create_per_thread_pool("ardour-ui", 512);
}

void
mkdir_one(const char* path)
{
	if (path == NULL || path[0] == '\0')
		return;
	if (g_mkdir_with_parents(path, 0755) != 0)
		fprintf(stderr, "engine: cannot create %s\n", path);
}

bool
directory_is_readonly(const char* path)
{
	struct statvfs st;
	if (statvfs(path, &st) != 0)
		return false;
	return (st.f_flag & ST_RDONLY) != 0;
}

void
publish_failure(const std::string& text)
{
	gStatus = text;
	gDetail = text;
	gPhase.store(kIdle);
	fprintf(stderr, "engine: failed %s\n", text.c_str());
}

void
stop_engine()
{
	ARDOUR::AudioEngine* engine = ARDOUR::AudioEngine::instance();
	if (engine != NULL && engine->running())
		engine->stop();
}

void
log_master(ARDOUR::Session* session)
{
	if (session == NULL) {
		fprintf(stderr, "engine: no session\n");
		return;
	}
	std::shared_ptr<ARDOUR::Route> master = session->master_out();
	if (!master) {
		fprintf(stderr, "engine: no master bus\n");
		return;
	}
	const char* sides[2] = { "in", "out" };
	std::shared_ptr<ARDOUR::IO> io[2] = { master->input(), master->output() };
	for (int side = 0; side < 2; side++) {
		if (!io[side])
			continue;
		uint32_t n = io[side]->n_ports().n_audio();
		for (uint32_t i = 0; i < n; i++) {
			std::shared_ptr<ARDOUR::Port> port = io[side]->nth(i);
			if (!port)
				continue;
			std::vector<std::string> connected;
			port->get_connections(connected);
			fprintf(stderr, "engine: master %s %s ->", sides[side],
				port->name().c_str());
			if (connected.empty())
				fprintf(stderr, " (none)");
			for (size_t c = 0; c < connected.size(); c++)
				fprintf(stderr, " %s", connected[c].c_str());
			fprintf(stderr, "\n");
		}
	}
}

// ALSA "default" is the PipeWire plugin. The socket belongs to the
// signed-in user. ARDOUR_ALSA_DEVICE skips the hw card scan. Debug 512
// forces two channels. Never hw:1,11.
bool
start_alsa(ARDOUR::AudioEngine* engine, float rate)
{
	char runtime[64];
	const char* env = getenv("XDG_RUNTIME_DIR");
	if (env != NULL && env[0] != '\0')
		snprintf(runtime, sizeof(runtime), "%s", env);
	else
		snprintf(runtime, sizeof(runtime), "/run/user/%u",
			(unsigned)geteuid());
	setenv("XDG_RUNTIME_DIR", runtime, 0);
	setenv("PIPEWIRE_RUNTIME_DIR", runtime, 1);
	fprintf(stderr, "engine: pipewire runtime %s\n", runtime);
	setenv("ARDOUR_ALSA_DEVICE", "default", 1);
	setenv("ARDOUR_ALSA_DEBUG", "512", 1);

	std::shared_ptr<ARDOUR::AudioBackend> backend
		= engine->set_backend("ALSA", "ardour-ui", "");
	if (!backend) {
		fprintf(stderr, "engine: ALSA backend was not created\n");
		return false;
	}
	const std::string none = ARDOUR::AudioBackend::get_standard_device_name(
		ARDOUR::AudioBackend::DeviceNone);
	if (backend->set_input_device_name(none) != 0) {
		fprintf(stderr, "engine: ALSA input device was rejected\n");
		return false;
	}
	if (backend->set_output_device_name("default") != 0) {
		fprintf(stderr, "engine: ALSA output device was rejected\n");
		return false;
	}
	if (backend->set_midi_option(none) != 0) {
		fprintf(stderr, "engine: ALSA MIDI option was rejected\n");
		return false;
	}
	if (engine->set_sample_rate(rate) != 0) {
		fprintf(stderr, "engine: ALSA sample rate was rejected\n");
		return false;
	}
	if (engine->set_buffer_size(256) != 0)
		fprintf(stderr, "engine: ALSA kept its default buffer size\n");
	if (engine->current_backend_name() != "ALSA") {
		fprintf(stderr, "engine: backend is %s, wanted ALSA\n",
			engine->current_backend_name().c_str());
		return false;
	}
	if (engine->start() != 0) {
		fprintf(stderr, "engine: ALSA did not start: %s\n",
			engine->get_last_backend_error().c_str());
		return false;
	}
	fprintf(stderr, "engine: ALSA default started\n");
	return true;
}

bool
start_dummy(ARDOUR::AudioEngine* engine, float rate)
{
	unsetenv("ARDOUR_ALSA_DEVICE");
	unsetenv("ARDOUR_ALSA_DEBUG");
	stop_engine();
	if (!engine->set_backend("None (Dummy)", "ardour-ui", "")) {
		publish_failure("Dummy backend was not created.");
		return false;
	}
	if (engine->set_sample_rate(rate) != 0) {
		publish_failure("Cannot set the Dummy sample rate.");
		return false;
	}
	if (engine->set_buffer_size(256) != 0)
		fprintf(stderr, "engine: Dummy kept its default buffer size\n");
	if (engine->current_backend_name() != "Dummy") {
		publish_failure("Refusing backend " + engine->current_backend_name() + ".");
		return false;
	}
	if (engine->start() != 0) {
		publish_failure("Dummy engine did not start.");
		stop_engine();
		return false;
	}
	gBackend = "Dummy";
	fprintf(stderr, "engine: Dummy started\n");
	return true;
}

void
strip_slashes(char* path)
{
	if (path == NULL)
		return;
	size_t n = strlen(path);
	while (n > 1 && path[n - 1] == '/')
		path[--n] = '\0';
}

// realpath so a symlink or ".." cannot sneak into the golden tree.
// A path that does not exist yet is the resolved parent plus the leaf.
bool
resolve_path(const char* in, char* out, size_t outSize)
{
	if (in == NULL || in[0] == '\0' || out == NULL || outSize < 2)
		return false;
	char raw[PATH_MAX];
	snprintf(raw, sizeof(raw), "%s", in);
	strip_slashes(raw);
	char resolved[PATH_MAX];
	if (realpath(raw, resolved) != NULL) {
		snprintf(out, outSize, "%s", resolved);
		return true;
	}
	char parent[PATH_MAX];
	snprintf(parent, sizeof(parent), "%s", raw);
	char* slash = strrchr(parent, '/');
	if (slash == NULL || slash == parent)
		return false;
	*slash = '\0';
	const char* base = slash + 1;
	if (base[0] == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0)
		return false;
	if (realpath(parent, resolved) == NULL)
		return false;
	int wrote = snprintf(out, outSize, "%s/%s", resolved, base);
	return wrote > 0 && (size_t)wrote < outSize;
}

bool
same_path(const char* a, const char* b)
{
	char left[PATH_MAX];
	char right[PATH_MAX];
	if (resolve_path(a, left, sizeof(left)) && resolve_path(b, right, sizeof(right)))
		return strcmp(left, right) == 0;
	return a != NULL && b != NULL && strcmp(a, b) == 0;
}

bool
path_under(const char* path, const char* root)
{
	char left[PATH_MAX];
	char right[PATH_MAX];
	if (!resolve_path(path, left, sizeof(left)))
		return false;
	if (!resolve_path(root, right, sizeof(right)))
		return false;
	size_t n = strlen(right);
	if (strcmp(left, right) == 0)
		return true;
	return n > 0 && strncmp(left, right, n) == 0 && left[n] == '/';
}

bool
session_word(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return false;
	if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
		return false;
	if (strchr(name, '/') != NULL || strchr(name, ':') != NULL)
		return false;
	return ARDOUR::Session::session_name_is_legal(name).empty();
}

bool
child_dir(const char* parent, const char* name, char* out, size_t outSize)
{
	char base[PATH_MAX];
	if (!session_word(name) || !resolve_path(parent, base, sizeof(base)))
		return false;
	int wrote = snprintf(out, outSize, "%s/%s", base, name);
	return wrote > 0 && (size_t)wrote < outSize;
}

} // namespace

void
engine_set_crash_handler(EngineCrashFn fn)
{
	gCrash = fn;
}

void
engine_prepare()
{
	setenv("XDG_CONFIG_HOME", kConfigHome, 1);
	setenv("XDG_CACHE_HOME", kCacheHome, 1);
	setenv("XDG_DATA_HOME", kDataHome, 1);
	setenv("TMPDIR", kTmp, 1);
	setenv("ARDOUR_DLL_PATH", kDll, 1);
	setenv("ARDOUR_DATA_PATH", kData, 1);
	setenv("ARDOUR_CONFIG_PATH", kConfig, 1);
	setenv("VAMP_PATH", "/data/sandboxes/ardour/prefix/lib/ardour9/vamp", 1);
	setenv("LD_LIBRARY_PATH",
		"/data/sandboxes/ardour/prefix/lib/ardour9:"
		"/data/sandboxes/ardour/prefix/lib", 1);
	unsetenv("ARDOUR_ALSA_DEVICE");
	unsetenv("ARDOUR_ALSA_DEBUG");
	mkdir_one(kConfigHome);
	mkdir_one(kCacheHome);
	mkdir_one(kDataHome);
	mkdir_one(kTmp);
}

bool
engine_start(const char* session_dir, const char* snapshot)
{
	std::lock_guard<std::mutex> guard(gMu);
	if (gPhase.load() == kReady)
		return true;

	engine_prepare();
	gPhase.store(kStarting);
	gStatus = "Starting audio engine.";
	fprintf(stderr, "engine: starting\n");

	if (session_dir == NULL || snapshot == NULL || session_dir[0] == '\0') {
		publish_failure("Engine needs a session directory.");
		return false;
	}
	// home/test is the untouched original, including anything inside it.
	// The app opens home/live.
	if (strcmp(session_dir, kRealSession) == 0
		|| path_under(session_dir, kRealSession)) {
		publish_failure("Refusing to load the original test session.");
		return false;
	}

	if (!gListening) {
		gLog.listen_to(PBD::warning);
		gLog.listen_to(PBD::error);
		gLog.listen_to(PBD::fatal);
		gListening = true;
	}

	try {
		if (!gInited) {
			if (!ARDOUR::init(false, kLocale, false)) {
				publish_failure("ARDOUR::init failed.");
				return false;
			}
			gInited = true;
			gLoop = new UiLoop();
			PBD::EventLoop::set_event_loop_for_thread(gLoop);
		}
		ensure_pool();

		ARDOUR::AudioEngine* engine = ARDOUR::AudioEngine::create();
		if (engine == NULL) {
			publish_failure("AudioEngine::create failed.");
			return false;
		}

		std::string xml = Glib::build_filename(session_dir,
			std::string(snapshot) + ARDOUR::statefile_suffix);
		float rate = 0;
		ARDOUR::SampleFormat format;
		std::string version;
		if (ARDOUR::Session::get_info_from_path(xml, rate, format, version) != 0
			|| rate < 1.f) {
			publish_failure("Cannot read the session sample rate.");
			return false;
		}
		gBackend = "Dummy";
		if (start_alsa(engine, rate))
			gBackend = "HDMI";
		else if (!start_dummy(engine, rate))
			return false;

		ARDOUR::Session* session = new ARDOUR::Session(*engine, session_dir, snapshot);
		engine->set_session(session);
		gSession = session;
		fprintf(stderr, "engine: session writable %d mount %d\n",
			session->writable() ? 1 : 0,
			directory_is_readonly(session_dir) ? 1 : 0);

		std::string routes;
		int count = 0;
		std::shared_ptr<ARDOUR::RouteList const> list = session->get_routes();
		if (list) {
			for (auto const& route : *list) {
				if (!route)
					continue;
				if (count > 0)
					routes += ", ";
				routes += route->name();
				count++;
			}
		}

		char line[640];
		if (gBackend == "HDMI") {
			snprintf(line, sizeof(line),
				"Connected to libardour.\n"
				"Backend: ALSA default (PipeWire, HDMI)\n"
				"Session: %s (%s)\n"
				"Folder: %s\n"
				"Sample rate: %.0f\n"
				"Routes: %s\n"
				"Tracks sum through Master to system playback.",
				snapshot, session->writable() ? "writable" : "read-only",
				session_dir, rate, routes.c_str());
		} else {
			snprintf(line, sizeof(line),
				"Connected to libardour.\n"
				"Backend: None (Dummy)\n"
				"Session: %s (%s)\n"
				"Folder: %s\n"
				"Sample rate: %.0f\n"
				"Routes: %s\n"
				"The sound card is not opened.",
				snapshot, session->writable() ? "writable" : "read-only",
				session_dir, rate, routes.c_str());
		}
		gDetail = line;
		snprintf(line, sizeof(line),
			"%s ready, %s, %.0f Hz, %d routes, playhead %lld",
			gBackend.c_str(), snapshot, rate, count,
			(long long)session->transport_sample());
		gStatus = line;
		collect_arrangement(session, (int)rate);
		log_master(session);
		gPhase.store(kReady);
		fprintf(stderr, "engine: ready %s\n", gStatus.c_str());
		fprintf(stderr, "engine: routes %s\n", routes.c_str());
		return true;
	} catch (failed_constructor& err) {
		stop_engine();
		publish_failure(std::string("failed_constructor: ") + err.what());
	} catch (ARDOUR::SessionException& err) {
		stop_engine();
		publish_failure(std::string("Session: ") + err.what());
	} catch (std::exception& err) {
		stop_engine();
		publish_failure(std::string("exception: ") + err.what());
	} catch (...) {
		stop_engine();
		publish_failure("Unknown exception while starting the engine.");
	}
	return false;
}

void
engine_shutdown()
{
	std::lock_guard<std::mutex> guard(gMu);
	if (gPhase.load() == kIdle && !gInited)
		return;
	gPhase.store(kDown);
	// PluginInsert is a SessionHandleRef. Our extra shared_ptr has to
	// go before delete, or Destroyed logs that it outlived the session.
	reset_bound_inserts();
	if (gSession != NULL) {
		delete gSession;
		gSession = NULL;
	}
	stop_engine();
	if (gInited) {
		ARDOUR::cleanup();
		gInited = false;
	}
	gStatus = "Engine is not connected.";
	gPhase.store(kIdle);
	fprintf(stderr, "engine: stopped\n");
}

bool
engine_ok()
{
	return gPhase.load() == kReady && gSession != NULL;
}

const char*
engine_status()
{
	return gStatus.c_str();
}

const char*
engine_detail()
{
	return gDetail.c_str();
}

const char*
engine_backend()
{
	return gBackend.c_str();
}

void
engine_roll()
{
	if (gPhase.load() != kReady)
		return;
	std::lock_guard<std::mutex> guard(gMu);
	if (gSession == NULL || gSession->transport_rolling())
		return;
	ensure_pool();
	gSession->request_transport_speed(1.0, ARDOUR::TRS_UI);
	gSession->request_roll(ARDOUR::TRS_UI);
	fprintf(stderr, "engine: roll\n");
}

void
engine_stop()
{
	if (gPhase.load() != kReady)
		return;
	std::lock_guard<std::mutex> guard(gMu);
	if (gSession == NULL)
		return;
	ensure_pool();
	bool rolling = gSession->transport_rolling();
	bool take = gRecording.load() != 0 || gSession->get_record_enabled();
	if (!rolling && !take)
		return;
	if (rolling)
		gSession->request_stop(false, false, ARDOUR::TRS_UI);
	if (take)
		gSession->disable_record(false, true);
	if (take) {
		gRecording.store(0);
		gRecorded.store(1);
	}
	fprintf(stderr, "engine: stop\n");
}

void
engine_goto_zero()
{
	if (gPhase.load() != kReady)
		return;
	std::lock_guard<std::mutex> guard(gMu);
	if (gSession == NULL)
		return;
	ensure_pool();
	gSession->request_locate(0);
}

void
engine_locate_beats(double beats)
{
	if (gPhase.load() != kReady)
		return;
	std::lock_guard<std::mutex> guard(gMu);
	if (gSession == NULL)
		return;
	ensure_pool();
	if (beats <= 0.0) {
		gSession->request_locate(0);
		return;
	}
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (!map) {
		gSession->request_locate(0);
		return;
	}
	Temporal::Beats quarters = Temporal::Beats::from_double(beats);
	gSession->request_locate(map->sample_at(quarters));
}

void
engine_goto_end()
{
	if (gPhase.load() != kReady)
		return;
	std::lock_guard<std::mutex> guard(gMu);
	if (gSession == NULL)
		return;
	ensure_pool();
	gSession->goto_end();
}

bool
engine_rolling()
{
	if (gPhase.load() != kReady)
		return false;
	std::lock_guard<std::mutex> guard(gMu);
	return gSession != NULL && gSession->transport_rolling();
}

double
engine_bpm()
{
	return gBpm;
}

static void
refresh_bpm()
{
	double b0 = beats_at_sample(0);
	double b1 = beats_at_sample((ARDOUR::samplepos_t)gRate);
	gBpm = (b1 - b0) * 60.0;
	if (gBpm < 1.0 || gBpm > 999.0)
		gBpm = 120.0;
}

int
engine_set_timeline(double bpm, int beats_per_bar, int beat_unit)
{
	if (!engine_ok())
		return 0;
	if (bpm < 20.0)
		bpm = 20.0;
	if (bpm > 320.0)
		bpm = 320.0;
	if (beats_per_bar < 1)
		beats_per_bar = 1;
	if (beats_per_bar > 12)
		beats_per_bar = 12;
	if (beat_unit != 2 && beat_unit != 4 && beat_unit != 8 && beat_unit != 16)
		beat_unit = 4;
	ensure_pool();
	Temporal::TempoMap::SharedPtr current = Temporal::TempoMap::read();
	if (current) {
		double have = current->tempo_at(Temporal::timepos_t()).note_types_per_minute();
		Temporal::MeterPoint const& meter = current->meter_at(Temporal::timepos_t());
		if (fabs(have - bpm) < 0.05
			&& (int)meter.divisions_per_bar() == beats_per_bar
			&& (int)meter.note_value() == beat_unit)
			return 1;
	}
	try {
		Temporal::TempoMap::WritableSharedPtr map = Temporal::TempoMap::write_copy();
		if (!map)
			return 0;
		Temporal::TempoMap::set(map);
		map->set_tempo(Temporal::Tempo(bpm, 4), Temporal::timepos_t());
		map->set_meter(Temporal::Meter((int8_t)beats_per_bar, (int8_t)beat_unit),
			Temporal::timepos_t());
		Temporal::TempoMap::update(map);
	} catch (const std::exception& error) {
		Temporal::TempoMap::abort_update();
		fprintf(stderr, "engine: tempo failed %s\n", error.what());
		return 0;
	} catch (...) {
		Temporal::TempoMap::abort_update();
		fprintf(stderr, "engine: tempo failed\n");
		return 0;
	}
	refresh_bpm();
	fprintf(stderr, "engine: tempo %.2f meter %d/%d\n", gBpm,
		beats_per_bar, beat_unit);
	return 2;
}

bool
engine_region_beats(const char* id, double* start, double* length,
	double* offset, double* source)
{
	if (id == NULL || id[0] == '\0' || start == NULL || length == NULL
		|| offset == NULL || source == NULL || !engine_ok())
		return false;
	ensure_pool();
	try {
		std::shared_ptr<ARDOUR::Region> region
			= ARDOUR::RegionFactory::region_by_id(PBD::ID(id));
		if (!region)
			return false;
		ARDOUR::samplepos_t position = region->position().samples();
		ARDOUR::samplecnt_t span = region->length().samples();
		ARDOUR::samplepos_t skip = region->start().samples();
		*start = beats_at_sample(position);
		*length = beats_at_sample(position + span) - *start;
		if (*length < 0.01)
			*length = 0.01;
		*offset = beats_at_sample(skip);
		ARDOUR::samplecnt_t sourceLength = skip + span;
		const ARDOUR::SourceList& sources = region->sources();
		for (size_t c = 0; c < sources.size() && c < 2; c++) {
			std::shared_ptr<ARDOUR::AudioSource> audio
				= std::dynamic_pointer_cast<ARDOUR::AudioSource>(sources[c]);
			if (audio && audio->readable_length_samples() > sourceLength)
				sourceLength = audio->readable_length_samples();
		}
		*source = beats_at_sample(sourceLength);
		if (*source < *offset + *length)
			*source = *offset + *length;
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: region beats failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: region beats failed\n");
		return false;
	}
}

bool
engine_set_loop(int on, double start_beat, double end_beat)
{
	if (!engine_ok())
		return false;
	if (end_beat <= start_beat + 0.01)
		return false;
	ensure_pool();
	ARDOUR::Session* session = NULL;
	{
		std::lock_guard<std::mutex> lock(gMu);
		if (gPhase.load() != kReady || gSession == NULL)
			return false;
		session = gSession;
	}
	if (session->locations() == NULL)
		return false;
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (!map)
		return false;
	try {
		ARDOUR::samplepos_t start = map->sample_at(
			Temporal::Beats::from_double(start_beat < 0 ? 0 : start_beat));
		ARDOUR::samplepos_t end = map->sample_at(
			Temporal::Beats::from_double(end_beat));
		if (end <= start)
			return false;
		ARDOUR::Location* location = session->locations()->auto_loop_location();
		if (location == NULL) {
			location = new ARDOUR::Location(*session,
				Temporal::timepos_t(start), Temporal::timepos_t(end),
				"Loop", ARDOUR::Location::IsAutoLoop);
			session->locations()->add(location);
		} else {
			location->set(Temporal::timepos_t(start), Temporal::timepos_t(end));
		}
		session->set_auto_loop_location(location);
		session->request_play_loop(on != 0, true);
		fprintf(stderr, "engine: loop %s %.2f %.2f\n",
			on ? "on" : "off", start_beat, end_beat);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: loop failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: loop failed\n");
		return false;
	}
}

int
engine_sample_rate()
{
	return gRate;
}

bool
engine_pipeline(float* cpu, int* latency_us, int* xruns)
{
	if (cpu != NULL)
		*cpu = 0;
	if (latency_us != NULL)
		*latency_us = 0;
	if (xruns != NULL)
		*xruns = 0;
	ARDOUR::AudioEngine* engine = ARDOUR::AudioEngine::instance();
	if (engine == NULL)
		return false;
	float load = engine->get_dsp_load();
	int period = engine->usecs_per_cycle();
	int io = 0;
	int runs = 0;
	{
		std::lock_guard<std::mutex> guard(gMu);
		if (gPhase.load() == kReady && gSession != NULL) {
			runs = (int)gSession->get_xrun_count();
			double rate = (double)gSession->nominal_sample_rate();
			double samples = (double)gSession->io_latency();
			if (rate > 1.0 && samples > 0.0)
				io = (int)(samples * 1000000.0 / rate + 0.5);
		}
	}
	if (period < 0)
		period = 0;
	if (cpu != NULL)
		*cpu = load;
	if (latency_us != NULL)
		*latency_us = io > 0 ? io : period;
	if (xruns != NULL)
		*xruns = runs;
	return true;
}

int
engine_track_count()
{
	if (gPhase.load() != kReady)
		return 0;
	return (int)gTracks.size();
}

namespace {

struct BoundInsert {
	std::string track;
	std::string name;
	std::shared_ptr<ARDOUR::Processor> proc;
};

std::vector<BoundInsert> gInserts;

void
reset_bound_inserts()
{
	gInserts.clear();
}

void
drop_bound_inserts(const char* track)
{
	if (track == NULL)
		return;
	for (size_t i = 0; i < gInserts.size();) {
		if (gInserts[i].track == track)
			gInserts.erase(gInserts.begin() + (long)i);
		else
			i++;
	}
}

bool
path_has(const std::string& have, const char* want)
{
	if (want == NULL || want[0] == '\0')
		return false;
	if (have == want)
		return true;
	size_t n = strlen(want);
	if (have.size() < n || have.compare(0, n, want) != 0)
		return false;
	if (have.size() == n)
		return true;
	return have[n] == '/' || want[n - 1] == '/';
}

bool
plug_matches(const ARDOUR::PluginInfo& info, const EnginePlug& want)
{
	if (want.name[0] != '\0' && info.name != want.name)
		return false;
	bool uid = want.uid[0] != '\0';
	bool path = want.path[0] != '\0';
	if (!uid && !path)
		return false;
	if (uid && info.unique_id != want.uid)
		return false;
	if (path && !path_has(info.path, want.path) && info.unique_id != want.path)
		return false;
	return true;
}

const ARDOUR::PluginInfoList*
plugs_for(int format)
{
	ARDOUR::PluginManager& mgr = ARDOUR::PluginManager::instance();
	switch (format) {
		case kFormatLadspa:
			return &mgr.ladspa_plugin_info();
		case kFormatLv2:
			return &mgr.lv2_plugin_info();
		case kFormatVst2:
			return &mgr.lxvst_plugin_info();
		case kFormatVst3:
			return &mgr.vst3_plugin_info();
		default:
			return NULL;
	}
}

std::shared_ptr<ARDOUR::PluginInfo>
find_plug(const EnginePlug& want)
{
	const ARDOUR::PluginInfoList* list = plugs_for(want.format);
	if (list != NULL) {
		for (auto const& info : *list) {
			if (info && plug_matches(*info, want))
				return info;
		}
	}
	// The manager never scans /data/sandboxes/ardour/vst3. The bridge does.
	if (want.format == kFormatVst3)
		return vst3_plugin_info(want.name, want.path, want.uid);
	return std::shared_ptr<ARDOUR::PluginInfo>();
}

std::shared_ptr<ARDOUR::PluginInfo>
instrument_named(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return std::shared_ptr<ARDOUR::PluginInfo>();
	const int formats[] = {
		kFormatLv2, kFormatVst3, kFormatVst2, kFormatLadspa
	};
	for (int format : formats) {
		const ARDOUR::PluginInfoList* list = plugs_for(format);
		if (list == NULL)
			continue;
		for (auto const& info : *list) {
			if (!info || !info->is_instrument())
				continue;
			if (info->name == name)
				return info;
		}
	}
	return std::shared_ptr<ARDOUR::PluginInfo>();
}

bool
input_control(const std::shared_ptr<ARDOUR::Plugin>& plugin, int index,
	uint32_t* id, ARDOUR::ParameterDescriptor* desc)
{
	if (!plugin || index < 0)
		return false;
	int seen = 0;
	for (uint32_t n = 0; n < 128; n++) {
		bool ok = false;
		uint32_t which = plugin->nth_parameter(n, ok);
		if (!ok)
			return false;
		if (!plugin->parameter_is_input(which))
			continue;
		if (seen != index) {
			seen++;
			continue;
		}
		if (desc != NULL && plugin->get_parameter_descriptor(which, *desc) != 0)
			return false;
		if (id != NULL)
			*id = which;
		return true;
	}
	return false;
}

float
norm_of(const std::shared_ptr<ARDOUR::PluginInsert>& insert, int index)
{
	if (!insert)
		return 0.5f;
	std::shared_ptr<ARDOUR::Plugin> plugin = insert->plugin();
	uint32_t id = 0;
	ARDOUR::ParameterDescriptor desc;
	if (!input_control(plugin, index, &id, &desc))
		return 0.5f;
	std::shared_ptr<ARDOUR::AutomationControl> control
		= insert->automation_control(Evoral::Parameter(ARDOUR::PluginAutomation, 0, id));
	float real = control ? (float)control->get_value() : plugin->get_parameter(id);
	float norm = desc.to_interface(real);
	if (norm < 0.f)
		norm = 0.f;
	if (norm > 1.f)
		norm = 1.f;
	return norm;
}

bool
write_norm(const std::shared_ptr<ARDOUR::PluginInsert>& insert, int index, float norm)
{
	if (!insert)
		return false;
	if (norm < 0.f)
		norm = 0.f;
	if (norm > 1.f)
		norm = 1.f;
	std::shared_ptr<ARDOUR::Plugin> plugin = insert->plugin();
	uint32_t id = 0;
	ARDOUR::ParameterDescriptor desc;
	if (!input_control(plugin, index, &id, &desc))
		return false;
	std::shared_ptr<ARDOUR::AutomationControl> control
		= insert->automation_control(Evoral::Parameter(ARDOUR::PluginAutomation, 0, id));
	if (!control)
		return false;
	control->set_value(desc.from_interface(norm), PBD::Controllable::NoGroup);
	return true;
}

std::shared_ptr<ARDOUR::PluginInsert>
insert_named(const char* track, const char* name)
{
	if (track == NULL || name == NULL)
		return std::shared_ptr<ARDOUR::PluginInsert>();
	for (size_t i = 0; i < gInserts.size(); i++) {
		if (gInserts[i].track != track || gInserts[i].name != name)
			continue;
		return std::dynamic_pointer_cast<ARDOUR::PluginInsert>(gInserts[i].proc);
	}
	return std::shared_ptr<ARDOUR::PluginInsert>();
}

void
take_route_inserts(const std::shared_ptr<ARDOUR::Route>& route, EngineTrack* info)
{
	if (!route)
		return;
	int n = 0;
	std::string track = route->name();
	route->foreach_processor([&](std::weak_ptr<ARDOUR::Processor> weak) {
		if (n >= 4)
			return;
		std::shared_ptr<ARDOUR::Processor> proc = weak.lock();
		std::shared_ptr<ARDOUR::PluginInsert> insert
			= std::dynamic_pointer_cast<ARDOUR::PluginInsert>(proc);
		if (!insert)
			return;
		std::shared_ptr<ARDOUR::Plugin> plugin = insert->plugin();
		if (!plugin)
			return;
		std::string name = plugin->name();
		if (name.empty())
			return;
		if (info != NULL) {
			copy_text(info->insert[n], sizeof(info->insert[n]), name);
			info->insert_on[n] = insert->enabled() ? 1 : 0;
			for (int knob = 0; knob < 3; knob++)
				info->knob[n][knob] = norm_of(insert, knob);
			fprintf(stderr, "engine: insert %s on %s knobs %.2f %.2f %.2f %s\n",
				name.c_str(), track.c_str(),
				info->knob[n][0], info->knob[n][1], info->knob[n][2],
				info->insert_on[n] ? "on" : "bypassed");
		}
		BoundInsert bound;
		bound.track = track;
		bound.name = name;
		bound.proc = insert;
		gInserts.push_back(bound);
		n++;
	});
}

void
fill_aux_sends(const std::shared_ptr<ARDOUR::Route>& route,
	std::shared_ptr<ARDOUR::InternalSend>* out, int max)
{
	for (int i = 0; i < max; i++)
		out[i].reset();
	if (!route || max < 1)
		return;
	int n = 0;
	route->foreach_processor([&](std::weak_ptr<ARDOUR::Processor> weak) {
		if (n >= max)
			return;
		std::shared_ptr<ARDOUR::InternalSend> send
			= std::dynamic_pointer_cast<ARDOUR::InternalSend>(weak.lock());
		if (!send || send->role() != ARDOUR::Delivery::Aux)
			return;
		out[n++] = send;
	});
}

void
take_route_sends(const std::shared_ptr<ARDOUR::Route>& route, EngineTrack* info)
{
	if (!route || info == NULL)
		return;
	std::shared_ptr<ARDOUR::InternalSend> sends[2];
	fill_aux_sends(route, sends, 2);
	for (int slot = 0; slot < 2; slot++) {
		if (!sends[slot] || !sends[slot]->target_route())
			continue;
		copy_text(info->send[slot], sizeof(info->send[slot]),
			sends[slot]->target_route()->name());
		fprintf(stderr, "engine: send %s %d %s\n",
			route->name().c_str(), slot + 1, info->send[slot]);
	}
}

std::shared_ptr<ARDOUR::Route>
route_named(ARDOUR::Session* session, const std::string& name)
{
	if (session == NULL)
		return std::shared_ptr<ARDOUR::Route>();
	std::shared_ptr<ARDOUR::RouteList const> list = session->get_routes();
	if (!list)
		return std::shared_ptr<ARDOUR::Route>();
	for (auto const& route : *list) {
		if (!route)
			continue;
		if (route->is_master() || route->is_auditioner() || route->is_monitor())
			continue;
		if (route->name() == name)
			return route;
	}
	return std::shared_ptr<ARDOUR::Route>();
}

bool
route_takes_instrument(const std::shared_ptr<ARDOUR::Route>& route)
{
	if (!route)
		return false;
	ARDOUR::PresentationInfo::Flag flags = route->presentation_info().flags();
	if ((flags & ARDOUR::PresentationInfo::MidiTrack) != 0)
		return true;
	if ((flags & ARDOUR::PresentationInfo::MidiBus) != 0)
		return true;
	if (route->data_type() == ARDOUR::DataType::MIDI)
		return true;
	return route->n_inputs().n_midi() > 0;
}

std::shared_ptr<ARDOUR::Route>
route_for_control(ARDOUR::Session* session, const char* name)
{
	if (session == NULL || name == NULL || name[0] == '\0')
		return std::shared_ptr<ARDOUR::Route>();
	std::shared_ptr<ARDOUR::Route> master = session->master_out();
	if (master && master->name() == name)
		return master;
	return route_named(session, name);
}

ARDOUR::Session*
borrow_session()
{
	std::lock_guard<std::mutex> guard(gMu);
	if (gPhase.load() != kReady || gSession == NULL)
		return NULL;
	return gSession;
}

void
port_tail(const std::string& full, char* dest, size_t size)
{
	const char* text = full.c_str();
	const char* slash = strrchr(text, '/');
	if (slash != NULL && slash[1] != '\0')
		text = slash + 1;
	copy_text(dest, size, text);
}

void
append_other(const std::string& full, std::string* into)
{
	const char* text = full.c_str();
	if (strncmp(text, "ardour-ui:", 10) == 0)
		text += 10;
	if (!into->empty())
		*into += ", ";
	*into += text;
}

int
list_inputs(const std::shared_ptr<ARDOUR::Route>& route, EngineInput* out, int max)
{
	if (!route || out == NULL || max <= 0 || !route->input())
		return 0;
	std::shared_ptr<ARDOUR::PortSet const> ports = route->input()->ports();
	if (!ports)
		return 0;
	size_t n = ports->num_ports(ARDOUR::DataType::AUDIO);
	int count = 0;
	for (size_t i = 0; i < n && count < max; i++) {
		std::shared_ptr<ARDOUR::Port> port = ports->port(ARDOUR::DataType::AUDIO, i);
		if (!port)
			continue;
		port_tail(port->name(), out[count].port, sizeof(out[count].port));
		std::string others;
		std::vector<std::string> live;
		port->get_connections(live);
		if (!live.empty()) {
			for (size_t c = 0; c < live.size(); c++)
				append_other(live[c], &others);
		} else {
			XMLNode& state = port->get_state();
			const XMLNodeList& kids = state.children();
			for (XMLNodeList::const_iterator it = kids.begin(); it != kids.end(); ++it) {
				if ((*it)->name() != "ExtConnection")
					continue;
				std::string other;
				if (!(*it)->get_property("other", other) || other.empty())
					continue;
				append_other(other, &others);
			}
			delete &state;
		}
		if (others.empty())
			others = "not connected";
		copy_text(out[count].other, sizeof(out[count].other), others);
		count++;
	}
	return count;
}

std::shared_ptr<ARDOUR::Port>
audio_port(const std::shared_ptr<ARDOUR::IO>& io, int channel)
{
	if (!io || channel < 0)
		return std::shared_ptr<ARDOUR::Port>();
	std::shared_ptr<ARDOUR::PortSet> ports = io->ports();
	if (!ports)
		return std::shared_ptr<ARDOUR::Port>();
	if ((uint32_t)channel >= ports->num_ports(ARDOUR::DataType::AUDIO))
		return std::shared_ptr<ARDOUR::Port>();
	return ports->port(ARDOUR::DataType::AUDIO, (uint32_t)channel);
}

int
set_port_other(const std::shared_ptr<ARDOUR::IO>& io,
	const std::shared_ptr<ARDOUR::Port>& port, const std::string& other)
{
	if (!io || !port)
		return -1;
	std::vector<std::string> live;
	port->get_connections(live);
	bool already = false;
	for (size_t i = 0; i < live.size(); i++) {
		if (!other.empty() && live[i] == other) {
			already = true;
			continue;
		}
		if (io->disconnect(port, live[i]) != 0) {
			fprintf(stderr, "engine: disconnect %s from %s failed\n",
				port->name().c_str(), live[i].c_str());
		}
	}
	if (other.empty() || already)
		return 0;
	int rc = io->connect(port, other);
	if (rc != 0) {
		fprintf(stderr, "engine: connect %s to %s failed %d\n",
			port->name().c_str(), other.c_str(), rc);
	}
	return rc;
}

void
output_label_of(const std::shared_ptr<ARDOUR::Route>& route, char* dest, size_t size)
{
	copy_text(dest, size, "Off");
	if (!route || !route->output())
		return;
	std::shared_ptr<ARDOUR::PortSet const> ports = route->output()->ports();
	if (!ports)
		return;
	uint32_t n = ports->num_ports(ARDOUR::DataType::AUDIO);
	bool any = false;
	bool all_master = n > 0;
	bool all_hdmi = n > 0;
	for (uint32_t i = 0; i < n; i++) {
		std::shared_ptr<ARDOUR::Port> port = ports->port(ARDOUR::DataType::AUDIO, i);
		if (!port)
			continue;
		std::vector<std::string> live;
		port->get_connections(live);
		if (live.empty()) {
			all_master = false;
			all_hdmi = false;
			continue;
		}
		any = true;
		for (size_t c = 0; c < live.size(); c++) {
			if (live[c].find("Master/audio_in") == std::string::npos)
				all_master = false;
			if (live[c].find("system:playback_") == std::string::npos)
				all_hdmi = false;
		}
	}
	if (!any)
		copy_text(dest, size, "Off");
	else if (all_master)
		copy_text(dest, size, "Master");
	else if (all_hdmi)
		copy_text(dest, size, "HDMI");
	else
		copy_text(dest, size, "Custom");
}

bool
playback_port(int index, std::string* name)
{
	ARDOUR::AudioEngine* engine = ARDOUR::AudioEngine::instance();
	if (engine == NULL || name == NULL || index < 0)
		return false;
	std::vector<std::string> sinks;
	ARDOUR::PortFlags flags = (ARDOUR::PortFlags)(ARDOUR::IsInput | ARDOUR::IsPhysical);
	engine->get_ports("", ARDOUR::DataType::AUDIO, flags, sinks);
	std::vector<std::string> play;
	for (size_t i = 0; i < sinks.size(); i++) {
		if (sinks[i].find("playback_") != std::string::npos)
			play.push_back(sinks[i]);
	}
	std::sort(play.begin(), play.end());
	if (index >= (int)play.size())
		return false;
	*name = play[(size_t)index];
	return true;
}

void
log_ports(const char* name, const std::shared_ptr<ARDOUR::IO>& io, const char* side)
{
	if (io == NULL)
		return;
	std::shared_ptr<ARDOUR::PortSet const> ports = io->ports();
	if (!ports)
		return;
	size_t n = ports->num_ports(ARDOUR::DataType::AUDIO);
	for (size_t i = 0; i < n; i++) {
		std::shared_ptr<ARDOUR::Port> port = ports->port(ARDOUR::DataType::AUDIO, i);
		if (!port)
			continue;
		std::vector<std::string> connected;
		port->get_connections(connected);
		fprintf(stderr, "engine: ports %s %s %u %s ->",
			name, side, (unsigned)(i + 1), port->name().c_str());
		if (connected.empty())
			fprintf(stderr, " (none)");
		for (size_t c = 0; c < connected.size(); c++)
			fprintf(stderr, " %s", connected[c].c_str());
		fprintf(stderr, "\n");
	}
}

void
fill_strip(const std::shared_ptr<ARDOUR::Route>& route, EngineStrip* out)
{
	memset(out, 0, sizeof(*out));
	out->fader = kFaderUnity;
	if (!route)
		return;
	copy_text(out->name, sizeof(out->name), route->name());
	std::shared_ptr<ARDOUR::GainControl> gain = route->gain_control();
	if (gain)
		out->fader = fader_pos_from_gain((float)gain->get_value());
	std::shared_ptr<ARDOUR::AutomationControl> pan = route->pan_azimuth_control();
	if (pan)
		out->pan = (float)((pan->get_value() * 2.0) - 1.0);
	if (route->mute_control())
		out->mute = route->mute_control()->muted_by_self() ? 1 : 0;
	if (route->solo_control())
		out->solo = route->solo_control()->self_soloed() ? 1 : 0;
	std::shared_ptr<ARDOUR::Track> track
		= std::dynamic_pointer_cast<ARDOUR::Track>(route);
	if (track && track->rec_enable_control())
		out->rec = track->rec_enable_control()->get_value() >= 0.5 ? 1 : 0;
	if (route->monitoring_control()) {
		out->input = route->monitoring_control()->monitoring_choice()
			== ARDOUR::MonitorInput ? 1 : 0;
	}
	fprintf(stderr,
		"engine: strip %s fader %.2f (%+.1f dB) pan %.2f mute %d solo %d rec %d monitor %d\n",
		out->name, out->fader, fader_db(out->fader), out->pan,
		out->mute, out->solo, out->rec, out->input);
	log_ports(out->name, route->input(), "in");
	log_ports(out->name, route->output(), "out");
	EngineInput inputs[8];
	int nIn = list_inputs(route, inputs, 8);
	for (int i = 0; i < nIn; i++) {
		fprintf(stderr, "engine: input %s %s -> %s\n",
			out->name, inputs[i].port, inputs[i].other);
	}
}

void
log_gain_step(const char* name, double coeff)
{
	float db = coeff <= 0.0000001 ? -90.f : fader_db(fader_pos_from_gain((float)coeff));
	int step = (int)lroundf(db * 2.f);
	struct Slot {
		char name[96];
		int step;
		int used;
	};
	static Slot slots[16];
	for (int i = 0; i < 16; i++) {
		if (!slots[i].used || strcmp(slots[i].name, name) != 0)
			continue;
		if (slots[i].step == step)
			return;
		slots[i].step = step;
		fprintf(stderr, "engine: gain %s %+.1f dB\n", name, db);
		return;
	}
	for (int i = 0; i < 16; i++) {
		if (slots[i].used)
			continue;
		slots[i].used = 1;
		snprintf(slots[i].name, sizeof(slots[i].name), "%s", name);
		slots[i].step = step;
		fprintf(stderr, "engine: gain %s %+.1f dB\n", name, db);
		return;
	}
}

} // namespace

void
engine_set_inserts(const char* track, const EnginePlug* plugs, int count)
{
	if (track == NULL || track[0] == '\0')
		return;
	if (count < 0)
		count = 0;
	if (count > 4)
		count = 4;
	if (plugs == NULL)
		count = 0;

	std::vector<EnginePlug> wanted;
	for (int i = 0; i < count; i++) {
		if (plugs[i].name[0] == '\0')
			continue;
		if (plugs[i].format == kFormatClap)
			continue;
		wanted.push_back(plugs[i]);
	}

	std::vector<std::string> current;
	for (size_t i = 0; i < gInserts.size(); i++) {
		if (gInserts[i].track == track)
			current.push_back(gInserts[i].name);
	}
	bool same = current.size() == wanted.size();
	for (size_t i = 0; same && i < wanted.size(); i++) {
		if (current[i] != wanted[i].name)
			same = false;
	}
	if (same)
		return;

	ensure_pool();
	ARDOUR::Session* session = NULL;
	std::shared_ptr<ARDOUR::Route> route;
	{
		std::lock_guard<std::mutex> guard(gMu);
		if (gPhase.load() != kReady || gSession == NULL)
			return;
		session = gSession;
		// route_named skips the master bus. Effects on Master still have
		// to land on that route, ahead of its fader.
		route = route_for_control(session, track);
	}
	if (!route) {
		if (!wanted.empty()) {
			fprintf(stderr, "engine: no route named %s, insert not heard\n",
				track);
		}
		return;
	}

	struct KeptNorm {
		std::string name;
		float norm[8];
		int count;
	};
	std::vector<KeptNorm> keptNorm;
	for (size_t i = 0; i < gInserts.size(); i++) {
		if (gInserts[i].track != track)
			continue;
		std::shared_ptr<ARDOUR::PluginInsert> insert
			= std::dynamic_pointer_cast<ARDOUR::PluginInsert>(gInserts[i].proc);
		if (!insert)
			continue;
		KeptNorm kept;
		kept.name = gInserts[i].name;
		kept.count = 0;
		for (int knob = 0; knob < 8; knob++) {
			uint32_t id = 0;
			if (!input_control(insert->plugin(), knob, &id, NULL))
				break;
			kept.norm[knob] = norm_of(insert, knob);
			kept.count++;
		}
		if (kept.count > 0)
			keptNorm.push_back(kept);
	}

	for (size_t i = 0; i < gInserts.size();) {
		if (gInserts[i].track != track) {
			i++;
			continue;
		}
		int removed = route->remove_processor(gInserts[i].proc, NULL, true);
		if (removed != 0) {
			fprintf(stderr, "engine: remove insert %s on %s failed %d\n",
				gInserts[i].name.c_str(), track, removed);
		}
		gInserts.erase(gInserts.begin() + (long)i);
	}

	Temporal::TempoMap::fetch();
	for (size_t i = 0; i < wanted.size(); i++) {
		const EnginePlug& want = wanted[i];
		std::shared_ptr<ARDOUR::PluginInfo> info = find_plug(want);
		if (!info) {
			fprintf(stderr, "engine: insert %s on %s unknown (%s)\n",
				want.name, track, want.path[0] != '\0' ? want.path : want.uid);
			continue;
		}
		if (info->is_instrument() && !route_takes_instrument(route)) {
			fprintf(stderr, "engine: insert %s on %s refused, instrument\n",
				want.name, track);
			continue;
		}
		std::shared_ptr<ARDOUR::Plugin> plug;
		try {
			plug = info->load(*session);
		} catch (std::exception& err) {
			fprintf(stderr, "engine: insert %s on %s did not load (%s)\n",
				want.name, track, err.what());
			continue;
		} catch (...) {
			plug.reset();
		}
		if (!plug) {
			fprintf(stderr, "engine: insert %s on %s did not load\n",
				want.name, track);
			continue;
		}
		// The file fallback starts at one channel so the route is not
		// marked as a generator. The module's own buses replace that.
		if (info->creator == "VST3") {
			info->n_inputs = plug->input_streams();
			info->n_outputs = plug->output_streams();
		}
		std::shared_ptr<ARDOUR::PluginInsert> insert(
			new ARDOUR::PluginInsert(*session, *route, plug));
		int added = route->add_processor(insert, ARDOUR::PreFader, NULL, true);
		if (added != 0) {
			fprintf(stderr, "engine: insert %s on %s failed %d\n",
				want.name, track, added);
			continue;
		}
		BoundInsert bound;
		bound.track = track;
		bound.name = want.name;
		bound.proc = insert;
		gInserts.push_back(bound);
		for (size_t k = 0; k < keptNorm.size(); k++) {
			if (keptNorm[k].name != want.name)
				continue;
			for (int knob = 0; knob < keptNorm[k].count; knob++)
				write_norm(insert, knob, keptNorm[k].norm[knob]);
			break;
		}
		fprintf(stderr, "engine: insert %s on %s\n", want.name, track);
	}

	for (size_t i = 0; i < current.size(); i++) {
		bool kept = false;
		for (size_t n = 0; n < gInserts.size(); n++) {
			if (gInserts[n].track == track && gInserts[n].name == current[i])
				kept = true;
		}
		if (!kept)
			plugin_release_insert(track, current[i].c_str());
	}
}

bool
engine_set_insert_enabled(const char* track, const char* name, int enabled)
{
	if (track == NULL || track[0] == '\0' || name == NULL || name[0] == '\0')
		return false;
	std::shared_ptr<ARDOUR::PluginInsert> insert = insert_named(track, name);
	if (!insert)
		return false;
	bool want = enabled != 0;
	if (insert->enabled() == want)
		return true;
	insert->enable(want);
	fprintf(stderr, "engine: insert %s on %s %s\n",
		name, track, want ? "on" : "bypassed");
	return true;
}

bool
engine_set_insert_param(const char* track, const char* name, int index, float norm)
{
	if (track == NULL || name == NULL || name[0] == '\0' || index < 0)
		return false;
	std::shared_ptr<ARDOUR::PluginInsert> insert = insert_named(track, name);
	if (!insert)
		return false;
	return write_norm(insert, index, norm);
}

std::shared_ptr<ARDOUR::Plugin>
engine_insert_plugin(const char* track, const char* name)
{
	if (track == NULL || track[0] == '\0' || name == NULL || name[0] == '\0')
		return std::shared_ptr<ARDOUR::Plugin>();
	std::lock_guard<std::mutex> guard(gMu);
	if (gPhase.load() != kReady)
		return std::shared_ptr<ARDOUR::Plugin>();
	std::shared_ptr<ARDOUR::PluginInsert> insert = insert_named(track, name);
	if (!insert || insert->get_count() < 1)
		return std::shared_ptr<ARDOUR::Plugin>();
	return insert->plugin(0);
}

int
engine_insert_params(const char* track, const char* name, float* out, int max)
{
	if (out == NULL || max <= 0)
		return 0;
	std::shared_ptr<ARDOUR::PluginInsert> insert = insert_named(track, name);
	if (!insert)
		return 0;
	int count = max;
	if (count > 8)
		count = 8;
	int got = 0;
	for (int i = 0; i < count; i++) {
		uint32_t id = 0;
		if (!input_control(insert->plugin(), i, &id, NULL))
			break;
		out[i] = norm_of(insert, i);
		got++;
	}
	return got;
}

bool
engine_strip(int index, EngineStrip* out)
{
	if (out == NULL || gPhase.load() != kReady)
		return false;
	if (index < 0 || index >= (int)gTracks.size())
		return false;
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return false;
	std::shared_ptr<ARDOUR::Route> route = route_named(session, gTracks[(size_t)index].name);
	if (!route)
		return false;
	fill_strip(route, out);
	return true;
}

bool
engine_master(EngineStrip* out)
{
	if (out == NULL)
		return false;
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return false;
	std::shared_ptr<ARDOUR::Route> master = session->master_out();
	if (!master)
		return false;
	fill_strip(master, out);
	return true;
}

bool
engine_master_chain(EngineTrack* out)
{
	if (out == NULL || gPhase.load() != kReady)
		return false;
	if (gMasterChain.name[0] == '\0')
		return false;
	*out = gMasterChain;
	return true;
}

int
engine_inputs(const char* name, EngineInput* out, int max)
{
	if (out == NULL || max <= 0)
		return 0;
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return 0;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	if (!route)
		return 0;
	return list_inputs(route, out, max);
}

int
engine_input_choices(const char* name, int channel, EngineEnd* out, int max)
{
	if (out == NULL || max <= 0 || channel < 0)
		return 0;
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return 0;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	if (!route)
		return 0;
	std::shared_ptr<ARDOUR::Port> ours = audio_port(route->input(), channel);
	if (!ours)
		return 0;

	std::vector<std::string> live;
	ours->get_connections(live);
	int count = 0;
	memset(&out[0], 0, sizeof(out[0]));
	copy_text(out[0].label, sizeof(out[0].label), "Off");
	out[0].current = live.empty() ? 1 : 0;
	count = 1;

	std::shared_ptr<ARDOUR::RouteList const> routes = session->get_routes();
	if (routes) {
		for (ARDOUR::RouteList::const_iterator it = routes->begin();
			it != routes->end() && count < max; ++it) {
			std::shared_ptr<ARDOUR::Route> other = *it;
			if (!other || other->name() == route->name())
				continue;
			std::shared_ptr<ARDOUR::Port> src = audio_port(other->output(), channel);
			if (!src)
				continue;
			EngineEnd& row = out[count];
			memset(&row, 0, sizeof(row));
			copy_text(row.id, sizeof(row.id), src->name());
			copy_text(row.label, sizeof(row.label), other->name());
			for (size_t c = 0; c < live.size(); c++) {
				if (live[c] == src->name())
					row.current = 1;
			}
			count++;
		}
	}

	ARDOUR::AudioEngine* engine = ARDOUR::AudioEngine::instance();
	if (engine != NULL && count < max) {
		std::vector<std::string> caps;
		ARDOUR::PortFlags flags = (ARDOUR::PortFlags)(ARDOUR::IsOutput | ARDOUR::IsPhysical);
		engine->get_ports("", ARDOUR::DataType::AUDIO, flags, caps);
		std::sort(caps.begin(), caps.end());
		for (size_t i = 0; i < caps.size() && count < max; i++) {
			bool seen = false;
			for (int row = 0; row < count; row++) {
				if (caps[i] == out[row].id)
					seen = true;
			}
			if (seen)
				continue;
			EngineEnd& row = out[count];
			memset(&row, 0, sizeof(row));
			copy_text(row.id, sizeof(row.id), caps[i]);
			const char* label = caps[i].c_str();
			if (strncmp(label, "system:", 7) == 0)
				label += 7;
			copy_text(row.label, sizeof(row.label), label);
			for (size_t c = 0; c < live.size(); c++) {
				if (live[c] == caps[i])
					row.current = 1;
			}
			count++;
		}
	}
	return count;
}

bool
engine_set_input(const char* name, int channel, const char* other_port)
{
	ensure_pool();
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return false;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	if (!route)
		return false;
	std::shared_ptr<ARDOUR::Port> port = audio_port(route->input(), channel);
	if (!port)
		return false;
	std::string dest = other_port != NULL ? other_port : "";
	if (dest == "Off")
		dest.clear();
	if (!dest.empty()) {
		ARDOUR::AudioEngine* engine = ARDOUR::AudioEngine::instance();
		if (engine == NULL || !engine->get_port_by_name(dest)) {
			fprintf(stderr, "engine: input %s no port %s\n",
				route->name().c_str(), dest.c_str());
			return false;
		}
		std::shared_ptr<ARDOUR::Port> self = audio_port(route->output(), channel);
		if (self && self->name() == dest)
			return false;
	}
	int rc = set_port_other(route->input(), port, dest);
	fprintf(stderr, "engine: input %s %s -> %s\n",
		route->name().c_str(), port->name().c_str(),
		dest.empty() ? "(none)" : dest.c_str());
	log_ports(route->name().c_str(), route->input(), "in");
	return rc == 0;
}

bool
engine_set_output(const char* name, const char* which)
{
	ensure_pool();
	if (which == NULL)
		return false;
	bool want_master = strcmp(which, "Master") == 0;
	bool want_hdmi = strcmp(which, "HDMI") == 0;
	bool want_off = strcmp(which, "Off") == 0;
	if (!want_master && !want_hdmi && !want_off)
		return false;
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return false;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	if (!route || !route->output())
		return false;
	if (want_master && route->is_master())
		return false;
	if (want_hdmi && !route->is_master())
		return false;

	std::shared_ptr<ARDOUR::PortSet> ports = route->output()->ports();
	uint32_t n = ports ? ports->num_ports(ARDOUR::DataType::AUDIO) : 0;
	if (n == 0)
		return false;
	std::vector<std::string> dest(n);
	if (want_master) {
		std::shared_ptr<ARDOUR::Route> master = session->master_out();
		if (!master)
			return false;
		for (uint32_t i = 0; i < n; i++) {
			std::shared_ptr<ARDOUR::Port> in = audio_port(master->input(), (int)i);
			if (!in)
				return false;
			dest[i] = in->name();
		}
	} else if (want_hdmi) {
		for (uint32_t i = 0; i < n; i++) {
			if (!playback_port((int)i, &dest[i]))
				return false;
		}
	}

	bool ok = true;
	for (uint32_t i = 0; i < n; i++) {
		std::shared_ptr<ARDOUR::Port> port = ports->port(ARDOUR::DataType::AUDIO, i);
		if (set_port_other(route->output(), port, dest[i]) != 0)
			ok = false;
	}
	char label[32];
	output_label_of(route, label, sizeof(label));
	fprintf(stderr, "engine: output %s -> %s (%s)\n",
		route->name().c_str(), which, label);
	log_ports(route->name().c_str(), route->output(), "out");
	if (want_master || want_off) {
		std::shared_ptr<ARDOUR::Route> master = session->master_out();
		if (master)
			log_ports(master->name().c_str(), master->input(), "in");
	}
	return ok;
}

void
engine_output_label(const char* name, char* dest, int size)
{
	if (dest == NULL || size <= 0)
		return;
	dest[0] = '\0';
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	if (!route)
		return;
	output_label_of(route, dest, (size_t)size);
}

bool
engine_save()
{
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return false;
	if (!session->writable()) {
		fprintf(stderr, "engine: save refused, session is read-only\n");
		return false;
	}
	int rc = session->save_state("");
	fprintf(stderr, "engine: save %d\n", rc);
	return rc == 0;
}

bool
engine_dirty()
{
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return false;
	return session->dirty();
}

bool
engine_session_info(char* dir, int dirSize, char* snap, int snapSize)
{
	if (dir != NULL && dirSize > 0)
		dir[0] = '\0';
	if (snap != NULL && snapSize > 0)
		snap[0] = '\0';
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return false;
	if (dir != NULL && dirSize > 0)
		snprintf(dir, (size_t)dirSize, "%s", session->path().c_str());
	if (snap != NULL && snapSize > 0)
		snprintf(snap, (size_t)snapSize, "%s", session->snap_name().c_str());
	return true;
}

static bool
restore_session(ARDOUR::AudioEngine* audio, const std::string& dir,
	const std::string& snap)
{
	try {
		gSession = new ARDOUR::Session(*audio, dir, snap);
		return gSession != NULL;
	} catch (failed_constructor& err) {
		fprintf(stderr, "engine: restore failed %s\n", err.what());
	} catch (ARDOUR::SessionException& err) {
		fprintf(stderr, "engine: restore failed %s\n", err.what());
	} catch (std::exception& err) {
		fprintf(stderr, "engine: restore failed %s\n", err.what());
	} catch (...) {
		fprintf(stderr, "engine: restore failed\n");
	}
	gSession = NULL;
	return false;
}

// Drops the current session and installs the one make() returns.
// make() runs with no session installed. On a throw or a NULL, the
// previous session is opened again. The audio device stays running.
template <typename Make>
static bool
exchange_session(Make make, const char* tag)
{
	ARDOUR::AudioEngine* audio = ARDOUR::AudioEngine::instance();
	if (audio == NULL || !audio->running()) {
		fprintf(stderr, "engine: %s refused, engine down\n", tag);
		return false;
	}
	std::lock_guard<std::mutex> guard(gMu);
	if (gPhase.load() != kReady || gSession == NULL) {
		fprintf(stderr, "engine: %s refused, not ready\n", tag);
		return false;
	}
	ensure_pool();
	if (gSession->transport_rolling())
		gSession->request_stop(false, false, ARDOUR::TRS_UI);
	std::string oldDir = gSession->path();
	std::string oldSnap = gSession->snap_name();
	gPhase.store(kStarting);
	gInserts.clear();
	delete gSession;
	gSession = NULL;
	try {
		gSession = make(audio);
	} catch (failed_constructor& err) {
		fprintf(stderr, "engine: %s failed %s\n", tag, err.what());
		gSession = NULL;
	} catch (ARDOUR::SessionException& err) {
		fprintf(stderr, "engine: %s failed %s\n", tag, err.what());
		gSession = NULL;
	} catch (std::exception& err) {
		fprintf(stderr, "engine: %s failed %s\n", tag, err.what());
		gSession = NULL;
	} catch (...) {
		fprintf(stderr, "engine: %s failed\n", tag);
		gSession = NULL;
	}
	if (gSession == NULL) {
		if (!restore_session(audio, oldDir, oldSnap)) {
			gTracks.clear();
			gRegions.clear();
			gPhase.store(kIdle);
			gStatus = "Engine is not connected.";
			fprintf(stderr, "engine: %s restore failed\n", tag);
			return false;
		}
		collect_arrangement(gSession, gRate > 0 ? gRate : 48000);
		gPhase.store(kReady);
		fprintf(stderr, "engine: %s restored %s\n", tag, oldSnap.c_str());
		return false;
	}
	int rate = (int)audio->sample_rate();
	if (rate < 1)
		rate = gRate > 0 ? gRate : 48000;
	collect_arrangement(gSession, rate);
	char line[240];
	snprintf(line, sizeof(line), "%s ready, %s",
		gBackend.c_str(), gSession->snap_name().c_str());
	gStatus = line;
	gPhase.store(kReady);
	return true;
}

bool
engine_save_snapshot(const char* name, int switch_to)
{
	if (!session_word(name)) {
		fprintf(stderr, "engine: snapshot refused\n");
		return false;
	}
	std::lock_guard<std::mutex> guard(gMu);
	if (gPhase.load() != kReady || gSession == NULL) {
		fprintf(stderr, "engine: snapshot refused, not ready\n");
		return false;
	}
	if (!gSession->writable()) {
		fprintf(stderr, "engine: snapshot refused, session is read-only\n");
		return false;
	}
	// switch_to_snapshot asserts when the name is the current snapshot.
	bool same = gSession->snap_name() == name;
	if (switch_to && same) {
		fprintf(stderr, "engine: snapshot refused %s\n", name);
		return false;
	}
	int rc;
	if (!switch_to && same)
		rc = gSession->save_state("");
	else
		rc = gSession->save_state(name, false, switch_to != 0);
	fprintf(stderr, "engine: snapshot %s %s %d\n", name,
		switch_to ? "switch" : "stay", rc);
	if (rc == 0 && switch_to)
		collect_arrangement(gSession, gRate > 0 ? gRate : 48000);
	return rc == 0;
}

bool
engine_save_copy(const char* parent, const char* name, int switch_to,
	int copy_media, int copy_external, int include_media)
{
	char dest[PATH_MAX];
	if (!child_dir(parent, name, dest, sizeof(dest))) {
		fprintf(stderr, "engine: save-as refused\n");
		return false;
	}
	if (path_under(dest, kRealSession)) {
		fprintf(stderr, "engine: save-as refused %s\n", dest);
		return false;
	}
	if (Glib::file_test(dest, Glib::FILE_TEST_EXISTS)) {
		fprintf(stderr, "engine: save-as refused, exists %s\n", dest);
		return false;
	}
	std::lock_guard<std::mutex> guard(gMu);
	if (gPhase.load() != kReady || gSession == NULL) {
		fprintf(stderr, "engine: save-as refused, not ready\n");
		return false;
	}
	if (!gSession->writable()) {
		fprintf(stderr, "engine: save-as refused, session is read-only\n");
		return false;
	}
	ensure_pool();
	if (gSession->transport_rolling())
		gSession->request_stop(false, false, ARDOUR::TRS_UI);
	ARDOUR::Session::SaveAs spec;
	spec.new_parent_folder = Glib::path_get_dirname(dest);
	spec.new_name = name;
	spec.switch_to = switch_to != 0;
	spec.include_media = include_media != 0;
	spec.copy_media = copy_media != 0;
	spec.copy_external = copy_external != 0;
	int rc = gSession->save_as(spec);
	const char* folder = spec.final_session_folder_name.empty()
		? dest : spec.final_session_folder_name.c_str();
	if (rc != 0) {
		fprintf(stderr, "engine: save-as failed %s\n",
			spec.failure_message.c_str());
	}
	fprintf(stderr, "engine: save-as %s %s %d\n", folder,
		switch_to ? "switch" : "stay", rc);
	if (rc == 0 && switch_to)
		collect_arrangement(gSession, gRate > 0 ? gRate : 48000);
	return rc == 0;
}

bool
engine_rename_session(const char* name)
{
	if (!session_word(name)) {
		fprintf(stderr, "engine: rename refused\n");
		return false;
	}
	std::lock_guard<std::mutex> guard(gMu);
	if (gPhase.load() != kReady || gSession == NULL) {
		fprintf(stderr, "engine: rename refused, not ready\n");
		return false;
	}
	std::string current = gSession->path();
	// Session::rename renames the directory. home/live is the folder
	// the next launch opens. home/test is the untouched original.
	if (current == kLiveSession || same_path(current.c_str(), kLiveSession)
		|| current == kRealSession || path_under(current.c_str(), kRealSession)) {
		fprintf(stderr, "engine: rename refused %s\n", current.c_str());
		return false;
	}
	std::string before = current;
	int rc = gSession->rename(name);
	std::string after = gSession->path();
	bool changed = !same_path(before.c_str(), after.c_str());
	fprintf(stderr, "engine: rename %s %d\n", after.c_str(), rc);
	if (rc != 0 || !changed)
		return false;
	collect_arrangement(gSession, gRate > 0 ? gRate : 48000);
	return true;
}

bool
engine_open_session(const char* dir, const char* snap)
{
	if (!session_word(snap) || dir == NULL || dir[0] == '\0') {
		fprintf(stderr, "engine: open refused\n");
		return false;
	}
	char folder[PATH_MAX];
	if (!resolve_path(dir, folder, sizeof(folder))) {
		fprintf(stderr, "engine: open refused\n");
		return false;
	}
	if (strcmp(folder, kRealSession) == 0 || path_under(folder, kRealSession)) {
		fprintf(stderr, "engine: open refused %s\n", folder);
		return false;
	}
	std::string xml = Glib::build_filename(folder,
		std::string(snap) + ARDOUR::statefile_suffix);
	if (!Glib::file_test(xml, Glib::FILE_TEST_IS_REGULAR)) {
		fprintf(stderr, "engine: open refused, missing %s\n", xml.c_str());
		return false;
	}
	float rate = 0;
	ARDOUR::SampleFormat format;
	std::string version;
	if (ARDOUR::Session::get_info_from_path(xml, rate, format, version) != 0
		|| rate < 1.f) {
		fprintf(stderr, "engine: open refused, unreadable %s\n", xml.c_str());
		return false;
	}
	ARDOUR::AudioEngine* audio = ARDOUR::AudioEngine::instance();
	if (audio != NULL && fabs((double)audio->sample_rate() - (double)rate) > 1.0) {
		fprintf(stderr, "engine: open refused, rate %.0f\n", rate);
		return false;
	}
	std::string folderStr(folder);
	std::string snapStr(snap);
	bool ok = exchange_session([&](ARDOUR::AudioEngine* engine) -> ARDOUR::Session* {
		return new ARDOUR::Session(*engine, folderStr, snapStr);
	}, "open");
	if (!ok || gSession == NULL)
		return false;
	fprintf(stderr, "engine: open %s %s tracks %d regions %d\n",
		gSession->snap_name().c_str(), gSession->path().c_str(),
		(int)gTracks.size(), (int)gRegions.size());
	return true;
}

bool
engine_new_session(const char* parent, const char* name)
{
	char dest[PATH_MAX];
	if (!child_dir(parent, name, dest, sizeof(dest))) {
		fprintf(stderr, "engine: new refused\n");
		return false;
	}
	if (strcmp(dest, kRealSession) == 0 || path_under(dest, kRealSession)) {
		fprintf(stderr, "engine: new refused %s\n", dest);
		return false;
	}
	if (Glib::file_test(dest, Glib::FILE_TEST_EXISTS)) {
		fprintf(stderr, "engine: new refused, exists %s\n", dest);
		return false;
	}
	std::string destStr(dest);
	std::string nameStr(name);
	bool ok = exchange_session([&](ARDOUR::AudioEngine* engine) -> ARDOUR::Session* {
		ARDOUR::Session* session = NULL;
		try {
			ARDOUR::BusProfile profile;
			profile.master_out_channels = 2;
			session = new ARDOUR::Session(*engine, destStr, nameStr, &profile,
				"", false, 0);
			int rc = session->save_state(nameStr);
			if (rc != 0) {
				fprintf(stderr, "engine: new failed save %d\n", rc);
				delete session;
				return NULL;
			}
			fprintf(stderr, "engine: new %s\n", session->path().c_str());
			return session;
		} catch (...) {
			delete session;
			throw;
		}
	}, "new");
	return ok && gSession != NULL;
}

float
engine_set_gain(const char* name, float position)
{
	ensure_pool();
	if (position < 0.f)
		position = 0.f;
	if (position > 1.f)
		position = 1.f;
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return position;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	if (!route || !route->gain_control())
		return position;

	double want = gain_from_fader(position);
	std::shared_ptr<ARDOUR::GainControl> gain = route->gain_control();
	double applied = want;
	if (applied < gain->lower())
		applied = gain->lower();
	if (applied > gain->upper())
		applied = gain->upper();
	if (fabs(gain->get_value() - applied) > 0.0001)
		gain->set_value(applied, PBD::Controllable::NoGroup);
	// mastervolume is the LAN amp. It stays inactive unless
	// use-master-volume is on. Keep it with the audible fader.
	if (route->is_master() && route->volume_control()) {
		std::shared_ptr<ARDOUR::GainControl> volume = route->volume_control();
		double master = applied;
		if (master < volume->lower())
			master = volume->lower();
		if (master > volume->upper())
			master = volume->upper();
		if (fabs(volume->get_value() - master) > 0.0001)
			volume->set_value(master, PBD::Controllable::NoGroup);
	}
	log_gain_step(route->name().c_str(), applied);
	if (fabs(applied - want) < 0.0001)
		return position;
	return fader_pos_from_gain((float)applied);
}

float
engine_set_pan(const char* name, float pan)
{
	ensure_pool();
	if (pan < -1.f)
		pan = -1.f;
	if (pan > 1.f)
		pan = 1.f;
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return pan;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	std::shared_ptr<ARDOUR::AutomationControl> control;
	if (route)
		control = route->pan_azimuth_control();
	if (!control) {
		static char warned[8][96];
		static int nwarn = 0;
		const char* label = name != NULL ? name : "";
		bool seen = false;
		for (int i = 0; i < nwarn; i++) {
			if (strcmp(warned[i], label) == 0)
				seen = true;
		}
		if (!seen && nwarn < 8) {
			snprintf(warned[nwarn], sizeof(warned[0]), "%s", label);
			nwarn++;
			fprintf(stderr, "engine: pan %s has no azimuth\n", label);
		}
		return pan;
	}
	double azimuth = ((double)pan + 1.0) / 2.0;
	if (azimuth < control->lower())
		azimuth = control->lower();
	if (azimuth > control->upper())
		azimuth = control->upper();
	if (fabs(control->get_value() - azimuth) > 0.0001)
		control->set_value(azimuth, PBD::Controllable::NoGroup);
	float shown = (float)((control->get_value() * 2.0) - 1.0);
	int step = (int)lroundf(shown * 20.f);
	struct Slot {
		char name[96];
		int step;
		int used;
	};
	static Slot slots[8];
	const char* label = route->name().c_str();
	for (int i = 0; i < 8; i++) {
		if (!slots[i].used || strcmp(slots[i].name, label) != 0)
			continue;
		if (slots[i].step == step)
			return shown;
		slots[i].step = step;
		fprintf(stderr, "engine: pan %s %.2f\n", label, shown);
		return shown;
	}
	for (int i = 0; i < 8; i++) {
		if (slots[i].used)
			continue;
		slots[i].used = 1;
		snprintf(slots[i].name, sizeof(slots[i].name), "%s", label);
		slots[i].step = step;
		fprintf(stderr, "engine: pan %s %.2f\n", label, shown);
		break;
	}
	return shown;
}

bool
engine_set_mute(const char* name, int on)
{
	// Mute is a realtime control. set_value queues a SessionEvent, and
	// that allocation fatals on a thread that has no event pool.
	ensure_pool();
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return true;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	if (!route || !route->mute_control())
		return false;
	bool want = on != 0;
	if (route->mute_control()->muted_by_self() == want)
		return true;
	route->mute_control()->set_value(want ? 1.0 : 0.0, PBD::Controllable::NoGroup);
	fprintf(stderr, "engine: mute %s %d\n", route->name().c_str(), want ? 1 : 0);
	return true;
}

bool
engine_set_solo(const char* name, int on)
{
	ensure_pool();
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return true;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	if (!route || !route->can_solo() || !route->solo_control()) {
		fprintf(stderr, "engine: %s cannot solo\n", name != NULL ? name : "");
		return false;
	}
	bool want = on != 0;
	if (route->solo_control()->self_soloed() == want)
		return true;
	route->solo_control()->set_value(want ? 1.0 : 0.0, PBD::Controllable::NoGroup);
	fprintf(stderr, "engine: solo %s %d\n", route->name().c_str(), want ? 1 : 0);
	return true;
}

bool
engine_set_rec(const char* name, int on)
{
	// Record enable queues a realtime SessionEvent, same as mute.
	ensure_pool();
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return true;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	std::shared_ptr<ARDOUR::Track> track
		= std::dynamic_pointer_cast<ARDOUR::Track>(route);
	if (!track || !track->rec_enable_control()) {
		fprintf(stderr, "engine: rec refused %s\n",
			name != NULL ? name : "");
		return false;
	}
	bool want = on != 0;
	std::shared_ptr<ARDOUR::AutomationControl> control
		= track->rec_enable_control();
	bool held = (control->get_value() >= 0.5) == want;
	if (!held)
		control->set_value(want ? 1.0 : 0.0, PBD::Controllable::NoGroup);
	std::string device = "none";
	size_t capture = 0;
	ARDOUR::AudioEngine* audio = ARDOUR::AudioEngine::instance();
	std::vector<std::string> caps;
	if (audio != NULL) {
		std::shared_ptr<ARDOUR::AudioBackend> backend = audio->current_backend();
		if (backend && !backend->input_device_name().empty())
			device = backend->input_device_name();
		std::vector<std::string> inputs;
		audio->get_physical_inputs(ARDOUR::DataType::AUDIO, inputs);
		capture = inputs.size();
		ARDOUR::PortFlags flags = (ARDOUR::PortFlags)(
			ARDOUR::IsOutput | ARDOUR::IsPhysical);
		audio->get_ports("", ARDOUR::DataType::AUDIO, flags, caps);
		std::sort(caps.begin(), caps.end());
	}
	if (want && route->input()) {
		uint32_t n = route->n_inputs().n_audio();
		if (n > 2)
			n = 2;
		for (uint32_t ch = 0; ch < n; ch++) {
			std::shared_ptr<ARDOUR::Port> port = audio_port(route->input(),
				(int)ch);
			if (!port)
				continue;
			std::vector<std::string> live;
			port->get_connections(live);
			if (!live.empty())
				continue;
			std::vector<std::string> captures;
			for (size_t i = 0; i < caps.size(); i++) {
				if (caps[i].find("capture_") != std::string::npos)
					captures.push_back(caps[i]);
			}
			std::string dest;
			if (ch < captures.size())
				dest = captures[ch];
			if (dest.empty()) {
				std::shared_ptr<ARDOUR::RouteList const> routes
					= session->get_routes();
				if (routes) {
					for (auto const& other : *routes) {
						if (!other || other == route || other->is_master()
							|| other->is_monitor() || other->is_auditioner())
							continue;
						if (other->data_type() != ARDOUR::DataType::AUDIO)
							continue;
						std::shared_ptr<ARDOUR::Port> src
							= audio_port(other->output(), (int)ch);
						if (!src)
							continue;
						dest = src->name();
						break;
					}
				}
			}
			if (dest.empty())
				continue;
			set_port_other(route->input(), port, dest);
			fprintf(stderr, "engine: rec source %s -> %s\n",
				port->name().c_str(), dest.c_str());
		}
	}
	fprintf(stderr, "engine: rec %s %d input %s capture %zu%s\n",
		route->name().c_str(), want ? 1 : 0, device.c_str(), capture,
		held ? " held" : "");
	return true;
}

bool
engine_set_send(const char* name, int slot, const char* dest)
{
	if (slot < 0 || slot > 1)
		return false;
	ensure_pool();
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return true;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	if (!route) {
		fprintf(stderr, "engine: send refused %s\n",
			name != NULL ? name : "");
		return false;
	}
	bool off = dest == NULL || dest[0] == '\0' || strcmp(dest, "Off") == 0;
	std::shared_ptr<ARDOUR::Route> target;
	if (!off) {
		target = route_for_control(session, dest);
		if (!target || target == route || target->is_monitor()
			|| target->is_auditioner() || route->is_monitor()
			|| route->is_auditioner()) {
			fprintf(stderr, "engine: send refused %s -> %s\n",
				route->name().c_str(), dest);
			return false;
		}
	}
	std::shared_ptr<ARDOUR::InternalSend> sends[2];
	fill_aux_sends(route, sends, 2);
	if (!off && sends[slot] && sends[slot]->target_route() == target) {
		fprintf(stderr, "engine: send %s %d %s\n",
			route->name().c_str(), slot + 1, target->name().c_str());
		return true;
	}
	for (int other = 0; other < 2 && !off; other++) {
		if (other == slot || !sends[other])
			continue;
		if (sends[other]->target_route() != target)
			continue;
		fprintf(stderr, "engine: send refused %s duplicate %s\n",
			route->name().c_str(), target->name().c_str());
		return false;
	}
	std::shared_ptr<ARDOUR::Processor> before;
	if (!off) {
		if (slot == 0 && sends[1])
			before = sends[1];
		else
			before = route->before_processor_for_placement(ARDOUR::PreFader);
	}
	if (sends[slot]) {
		int removed = route->remove_processor(sends[slot], NULL, true);
		if (removed != 0) {
			fprintf(stderr, "engine: send %s %d remove failed %d\n",
				route->name().c_str(), slot + 1, removed);
			return false;
		}
	}
	if (off) {
		fprintf(stderr, "engine: send %s %d off\n",
			route->name().c_str(), slot + 1);
		return true;
	}
	Temporal::TempoMap::fetch();
	session->add_internal_send(target, before, route);
	fill_aux_sends(route, sends, 2);
	bool landed = false;
	for (int i = 0; i < 2; i++) {
		if (sends[i] && sends[i]->target_route() == target)
			landed = true;
	}
	if (!landed) {
		fprintf(stderr, "engine: send refused %s -> %s\n",
			route->name().c_str(), target->name().c_str());
		return false;
	}
	fprintf(stderr, "engine: send %s %d %s\n",
		route->name().c_str(), slot + 1, target->name().c_str());
	return true;
}

bool
engine_set_monitor(const char* name, int on)
{
	ensure_pool();
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return true;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	if (!route || !route->monitoring_control())
		return false;
	// Disk is the playback monitor. Input hears the track input. Neither
	// choice opens the ALSA capture device.
	int choice = on ? (int)ARDOUR::MonitorInput : (int)ARDOUR::MonitorDisk;
	std::shared_ptr<ARDOUR::MonitorControl> control = route->monitoring_control();
	if ((int)control->monitoring_choice() == choice)
		return true;
	control->set_value((double)choice, PBD::Controllable::NoGroup);
	fprintf(stderr, "engine: monitor %s %s\n", route->name().c_str(),
		on ? "input" : "disk");
	return true;
}

float
engine_meter(const char* name)
{
	ARDOUR::Session* session = borrow_session();
	if (session == NULL)
		return 0.f;
	std::shared_ptr<ARDOUR::Route> route = route_for_control(session, name);
	if (!route || !route->peak_meter())
		return 0.f;
	std::shared_ptr<ARDOUR::PeakMeter> meter = route->peak_meter();
	ARDOUR::ChanCount streams = meter->input_streams();
	uint32_t midi = streams.n_midi();
	uint32_t audio = streams.n_audio();
	if (audio > 2)
		audio = 2;
	float db = -1.0e30f;
	bool any = false;
	for (uint32_t i = 0; i < audio; i++) {
		float level = meter->meter_level(midi + i, ARDOUR::MeterPeak);
		if (level > db) {
			db = level;
			any = true;
		}
	}
	if (!any)
		return 0.f;
	return fader_pos_from_db(db);
}

void
engine_keep_clean()
{
	ARDOUR::Session* session = borrow_session();
	if (session == NULL || session->writable())
		return;
	if (session->dirty())
		session->unset_dirty(false);
}

bool
engine_track(int index, EngineTrack* out)
{
	if (out == NULL || gPhase.load() != kReady)
		return false;
	if (index < 0 || index >= (int)gTracks.size())
		return false;
	*out = gTracks[(size_t)index];
	return true;
}

int
engine_region_count()
{
	if (gPhase.load() != kReady)
		return 0;
	return (int)gRegions.size();
}

bool
engine_region(int index, EngineRegion* out)
{
	if (out == NULL || gPhase.load() != kReady)
		return false;
	if (index < 0 || index >= (int)gRegions.size())
		return false;
	*out = gRegions[(size_t)index];
	return true;
}

double
engine_playhead_beats()
{
	if (gPhase.load() != kReady)
		return 0;
	std::lock_guard<std::mutex> guard(gMu);
	if (gSession == NULL)
		return 0;
	// use() asserts a thread-local map. The window thread has never fetched one.
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (!map)
		return 0;
	Temporal::Beats beats = map->quarters_at_sample(gSession->transport_sample());
	return Temporal::DoubleableBeats(beats).to_double();
}

static const int64_t kRegionSlack = 64;

static ARDOUR::samplepos_t
beat_samples(const Temporal::TempoMap::SharedPtr& map, double beats)
{
	if (!map)
		return 0;
	if (beats < 0)
		beats = 0;
	return map->sample_at(Temporal::Beats::from_double(beats));
}

static ARDOUR::samplecnt_t
beat_span(const Temporal::TempoMap::SharedPtr& map, double beats)
{
	ARDOUR::samplepos_t zero = beat_samples(map, 0);
	ARDOUR::samplepos_t at = beat_samples(map, beats);
	if (at < zero)
		return 0;
	return at - zero;
}

static bool
samples_near(int64_t a, int64_t b)
{
	int64_t delta = a - b;
	if (delta < 0)
		delta = -delta;
	return delta <= kRegionSlack;
}

static std::shared_ptr<ARDOUR::Playlist>
playlist_named(ARDOUR::Session* session, const std::string& name)
{
	std::shared_ptr<ARDOUR::Route> route = route_named(session, name);
	std::shared_ptr<ARDOUR::Track> track
		= std::dynamic_pointer_cast<ARDOUR::Track>(route);
	if (!track || track->data_type() != ARDOUR::DataType::AUDIO)
		return std::shared_ptr<ARDOUR::Playlist>();
	return track->playlist();
}

static const char*
clip_label(const Clip& clip)
{
	if (clip.name.Length() > 0)
		return clip.name.String();
	return "region";
}

static void sync_automation(const Song& song);

void
engine_sync_arrangement(Song& song)
{
	if (!engine_ok())
		return;
	static int depth = 0;
	if (depth != 0)
		return;
	struct Guard {
		int& depth;
		explicit Guard(int& depth)
			:
			depth(depth)
		{
			depth++;
		}
		~Guard()
		{
			depth--;
		}
	} guard(depth);

	ensure_pool();

	ARDOUR::Session* session = NULL;
	{
		std::lock_guard<std::mutex> lock(gMu);
		if (gPhase.load() != kReady || gSession == NULL)
			return;
		session = gSession;
	}

	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (!map) {
		fprintf(stderr, "engine: arrange sync has no tempo map\n");
		return;
	}

	try {
		struct Want {
			int index;
			std::string id;
			std::string track;
			bool midi;
			bool routed;
			bool hold;
			ARDOUR::samplepos_t position;
			ARDOUR::samplecnt_t length;
			ARDOUR::samplepos_t offset;
			bool muted;
		};

		std::vector<Want> wants;
		for (int i = 0; i < (int)song.clips.size(); i++) {
			const Clip& clip = song.clips[(size_t)i];
			if (clip.regionId.Length() == 0)
				continue;
			Want want;
			want.index = i;
			want.id = clip.regionId.String();
			want.midi = false;
			want.routed = false;
			want.hold = false;
			want.track.clear();
			if (clip.track >= 0 && clip.track < (int)song.tracks.size()) {
				const Track& track = song.tracks[(size_t)clip.track];
				want.track = track.name.String();
				want.midi = track.midi;
			}
			want.position = beat_samples(map, clip.startBeat);
			want.length = beat_span(map, clip.lengthBeats);
			if (want.length < 1)
				want.length = 1;
			want.offset = beat_span(map, clip.offsetBeats);
			want.muted = clip.muted;
			wants.push_back(want);
		}

		for (size_t i = 0; i < wants.size(); i++) {
			Want& want = wants[i];
			const char* name = clip_label(song.clips[(size_t)want.index]);
			if (want.track.empty()) {
				fprintf(stderr, "engine: region %s track missing\n", name);
				continue;
			}
			if (want.midi) {
				fprintf(stderr, "engine: region %s track %s refused, midi\n",
					name, want.track.c_str());
				continue;
			}
			if (playlist_named(session, want.track))
				want.routed = true;
			else {
				fprintf(stderr, "engine: region %s track %s missing\n",
					name, want.track.c_str());
			}
		}

		std::map<std::string, std::vector<int> > groups;
		for (int i = 0; i < (int)wants.size(); i++)
			groups[wants[(size_t)i].id].push_back(i);

		for (auto& group : groups) {
			if (group.second.size() < 2)
				continue;
			std::shared_ptr<ARDOUR::Region> region
				= ARDOUR::RegionFactory::region_by_id(PBD::ID(group.first));
			if (!region) {
				fprintf(stderr, "engine: region %s missing\n",
					clip_label(song.clips[(size_t)wants[(size_t)group.second[0]].index]));
				continue;
			}

			bool split = false;
			int earlier = group.second[0];
			int later = group.second[0];
			if (group.second.size() == 2) {
				earlier = group.second[0];
				later = group.second[1];
				if (wants[(size_t)later].position < wants[(size_t)earlier].position) {
					int swap = earlier;
					earlier = later;
					later = swap;
				}
				const Want& head = wants[(size_t)earlier];
				const Want& tail = wants[(size_t)later];
				split = head.routed && tail.routed && head.track == tail.track
					&& samples_near(tail.offset, head.offset + head.length)
					&& samples_near(tail.position, head.position + (ARDOUR::samplepos_t)head.length);
			}

			if (split) {
				std::shared_ptr<ARDOUR::Playlist> playlist = region->playlist();
				ARDOUR::samplepos_t begin = region->position().samples();
				ARDOUR::samplepos_t end = begin + region->length().samples();
				ARDOUR::samplepos_t cut = wants[(size_t)later].position;
				bool inside = playlist && cut > begin && cut < end;
				std::set<std::string> before;
				if (inside) {
					std::shared_ptr<ARDOUR::RegionList> listed = playlist->region_list();
					if (listed) {
						for (auto const& item : *listed) {
							if (item)
								before.insert(item->id().to_s());
						}
					}
					playlist->split_region(region, Temporal::timepos_t(cut));
				}
				struct Born {
					std::string id;
					ARDOUR::samplepos_t position;
				};
				std::vector<Born> born;
				if (inside) {
					std::shared_ptr<ARDOUR::RegionList> listed = playlist->region_list();
					if (listed) {
						for (auto const& item : *listed) {
							if (!item)
								continue;
							std::string id = item->id().to_s();
							if (before.find(id) != before.end())
								continue;
							Born piece;
							piece.id = id;
							piece.position = item->position().samples();
							born.push_back(piece);
						}
					}
				}
				if (born.size() == 2) {
					if (born[1].position < born[0].position) {
						Born swap = born[0];
						born[0] = born[1];
						born[1] = swap;
					}
					song.clips[(size_t)wants[(size_t)earlier].index].regionId.SetTo(born[0].id.c_str());
					song.clips[(size_t)wants[(size_t)later].index].regionId.SetTo(born[1].id.c_str());
					wants[(size_t)earlier].id = born[0].id;
					wants[(size_t)later].id = born[1].id;
					fprintf(stderr, "engine: region %s split at %lld\n",
						clip_label(song.clips[(size_t)wants[(size_t)earlier].index]),
						(long long)cut);
				} else {
					wants[(size_t)earlier].hold = true;
					wants[(size_t)later].hold = true;
					fprintf(stderr, "engine: region %s split missed\n",
						clip_label(song.clips[(size_t)wants[(size_t)earlier].index]));
				}
				continue;
			}

			int keeper = group.second[0];
			int64_t best = -1;
			ARDOUR::samplepos_t rpos = region->position().samples();
			ARDOUR::samplepos_t roff = region->start().samples();
			for (size_t n = 0; n < group.second.size(); n++) {
				int index = group.second[n];
				const Want& want = wants[(size_t)index];
				if (!want.routed)
					continue;
				int64_t score = 0;
				int64_t dpos = (int64_t)want.position - (int64_t)rpos;
				int64_t doff = (int64_t)want.offset - (int64_t)roff;
				if (dpos < 0)
					dpos = -dpos;
				if (doff < 0)
					doff = -doff;
				score = dpos + doff;
				if (best < 0 || score < best) {
					best = score;
					keeper = index;
				}
			}
			for (size_t n = 0; n < group.second.size(); n++) {
				int index = group.second[n];
				if (index == keeper)
					continue;
				Want& want = wants[(size_t)index];
				if (!want.routed)
					continue;
				std::shared_ptr<ARDOUR::Playlist> dest
					= playlist_named(session, want.track);
				std::shared_ptr<ARDOUR::Region> copy
					= ARDOUR::RegionFactory::create(
						std::static_pointer_cast<const ARDOUR::Region>(region),
						true);
				if (!dest || !copy) {
					song.clips[(size_t)want.index].regionId.SetTo("");
					want.id.clear();
					want.routed = false;
					fprintf(stderr, "engine: region %s copy missed\n",
						clip_label(song.clips[(size_t)want.index]));
					continue;
				}
				dest->add_region(copy, Temporal::timepos_t(want.position), 1, false);
				std::string id = copy->id().to_s();
				song.clips[(size_t)want.index].regionId.SetTo(id.c_str());
				want.id = id;
				fprintf(stderr, "engine: region %s copy\n",
					clip_label(song.clips[(size_t)want.index]));
			}
		}

		std::set<std::string> referenced;
		for (size_t i = 0; i < song.clips.size(); i++) {
			if (song.clips[i].regionId.Length() > 0)
				referenced.insert(song.clips[i].regionId.String());
		}

		std::shared_ptr<ARDOUR::RouteList const> routes = session->get_routes();
		if (routes) {
			for (auto const& route : *routes) {
				if (!route)
					continue;
				if (route->is_master() || route->is_auditioner() || route->is_monitor())
					continue;
				std::shared_ptr<ARDOUR::Track> track
					= std::dynamic_pointer_cast<ARDOUR::Track>(route);
				if (!track || track->data_type() != ARDOUR::DataType::AUDIO)
					continue;
				std::shared_ptr<ARDOUR::Playlist> playlist = track->playlist();
				if (!playlist)
					continue;
				std::shared_ptr<ARDOUR::RegionList> listed = playlist->region_list();
				if (!listed)
					continue;
				std::vector<std::shared_ptr<ARDOUR::Region> > held;
				for (auto const& region : *listed) {
					if (region)
						held.push_back(region);
				}
				for (size_t i = 0; i < held.size(); i++) {
					std::shared_ptr<ARDOUR::Region> region = held[i];
					if (!region || region->whole_file())
						continue;
					if (referenced.find(region->id().to_s()) != referenced.end())
						continue;
					std::string name = region->name();
					playlist->remove_region(region);
					fprintf(stderr, "engine: region %s remove\n", name.c_str());
				}
			}
		}

		std::set<std::string> shaped;
		for (size_t i = 0; i < wants.size(); i++) {
			Want& want = wants[i];
			if (!want.routed || want.hold || want.id.empty())
				continue;
			if (!shaped.insert(want.id).second)
				continue;
			const Clip& clip = song.clips[(size_t)want.index];
			want.id = clip.regionId.String();
			if (want.id.empty())
				continue;
			std::shared_ptr<ARDOUR::Region> region
				= ARDOUR::RegionFactory::region_by_id(PBD::ID(want.id));
			if (!region) {
				fprintf(stderr, "engine: region %s missing\n", clip_label(clip));
				continue;
			}
			std::shared_ptr<ARDOUR::Playlist> dest = playlist_named(session, want.track);
			if (!dest)
				continue;
			std::shared_ptr<ARDOUR::Playlist> home = region->playlist();
			bool trackChange = false;
			if (!home) {
				dest->add_region(region, Temporal::timepos_t(want.position), 1, false);
				trackChange = true;
			} else if (home != dest) {
				home->remove_region(region);
				dest->add_region(region, Temporal::timepos_t(want.position), 1, false);
				trackChange = true;
			}

			bool trimmed = false;
			bool moved = false;
			ARDOUR::samplecnt_t curLen = region->length().samples();
			ARDOUR::samplepos_t curOff = region->start().samples();
			ARDOUR::samplepos_t curPos = region->position().samples();
			// Shorten first. set_start refuses when the new offset plus
			// the old length runs past the source.
			if (want.length < curLen && !samples_near((int64_t)want.length, (int64_t)curLen)) {
				region->set_length(Temporal::timecnt_t((ARDOUR::samplepos_t)want.length));
				trimmed = true;
			}
			if (!samples_near((int64_t)want.offset, (int64_t)curOff)) {
				region->set_start(Temporal::timepos_t(want.offset));
				trimmed = true;
			}
			curLen = region->length().samples();
			if (!samples_near((int64_t)want.length, (int64_t)curLen)) {
				region->set_length(Temporal::timecnt_t((ARDOUR::samplepos_t)want.length));
				trimmed = true;
			}
			curPos = region->position().samples();
			if (!samples_near((int64_t)want.position, (int64_t)curPos)) {
				region->set_position(Temporal::timepos_t(want.position));
				moved = true;
			}
			bool muteChange = region->muted() != want.muted;
			if (muteChange)
				region->set_muted(want.muted);

			const char* name = clip_label(clip);
			if (trackChange)
				fprintf(stderr, "engine: region %s track %s\n", name, want.track.c_str());
			if (moved) {
				fprintf(stderr, "engine: region %s move %lld\n", name,
					(long long)region->position().samples());
			}
			if (trimmed)
				fprintf(stderr, "engine: region %s trim\n", name);
			if (muteChange) {
				fprintf(stderr, "engine: region %s %s\n", name,
					want.muted ? "mute" : "unmute");
			}

			std::shared_ptr<ARDOUR::AudioRegion> audio
				= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
			if (!audio)
				continue;
			float wantScale = clip.scaleAmplitude;
			float curScale = audio->scale_amplitude();
			if (fabsf(wantScale - curScale) > 0.0001f) {
				audio->set_scale_amplitude(wantScale);
				float kept = audio->scale_amplitude();
				float db = accurate_coefficient_to_dB(fabsf(kept));
				fprintf(stderr, "engine: region %s gain %.3f (%+.1f dB)\n",
					name, kept, db);
			}
			if (clip.fadeIn && audio->fade_in_length().samples() < 1)
				audio->set_default_fade_in();
			if (audio->fade_in_active() != clip.fadeIn) {
				audio->set_fade_in_active(clip.fadeIn);
				fprintf(stderr, "engine: region %s fade-in %s\n", name,
					clip.fadeIn ? "on" : "off");
			}
			if (clip.fadeOut && audio->fade_out_length().samples() < 1)
				audio->set_default_fade_out();
			if (audio->fade_out_active() != clip.fadeOut) {
				audio->set_fade_out_active(clip.fadeOut);
				fprintf(stderr, "engine: region %s fade-out %s\n", name,
					clip.fadeOut ? "on" : "off");
			}
		}
		sync_automation(song);
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: arrange sync failed %s\n", error.what());
	} catch (...) {
		fprintf(stderr, "engine: arrange sync failed\n");
	}
}

bool
engine_normalize_region(const char* id, float* scale_out)
{
	if (id == NULL || id[0] == '\0' || scale_out == NULL || !engine_ok())
		return false;
	ensure_pool();
	{
		std::lock_guard<std::mutex> lock(gMu);
		if (gPhase.load() != kReady || gSession == NULL)
			return false;
	}
	try {
		std::shared_ptr<ARDOUR::Region> region
			= ARDOUR::RegionFactory::region_by_id(PBD::ID(id));
		std::shared_ptr<ARDOUR::AudioRegion> audio
			= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
		if (!audio)
			return false;
		double peak = audio->maximum_amplitude(NULL);
		if (peak < 0.0000001)
			return false;
		audio->normalize((float)peak, 0.f);
		*scale_out = audio->scale_amplitude();
		fprintf(stderr, "engine: region %s normalize %.3f\n",
			audio->name().c_str(), *scale_out);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: normalize failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: normalize failed\n");
		return false;
	}
}

static bool
midi_file_path(const char* path)
{
	if (path == NULL)
		return false;
	size_t n = strlen(path);
	if (n >= 5) {
		const char* tail = path + n - 5;
		if ((tail[0] == '.' )
			&& (tail[1] == 'm' || tail[1] == 'M')
			&& (tail[2] == 'i' || tail[2] == 'I')
			&& (tail[3] == 'd' || tail[3] == 'D')
			&& (tail[4] == 'i' || tail[4] == 'I'))
			return true;
	}
	if (n >= 4) {
		const char* tail = path + n - 4;
		if ((tail[0] == '.')
			&& (tail[1] == 'm' || tail[1] == 'M')
			&& (tail[2] == 'i' || tail[2] == 'I')
			&& (tail[3] == 'd' || tail[3] == 'D'))
			return true;
	}
	return false;
}

static std::string
import_leaf(const char* path)
{
	std::string leaf = path != NULL ? path : "";
	size_t slash = leaf.find_last_of('/');
	if (slash != std::string::npos)
		leaf = leaf.substr(slash + 1);
	size_t dot = leaf.find_last_of('.');
	if (dot != std::string::npos && dot > 0)
		leaf = leaf.substr(0, dot);
	if (leaf.empty())
		leaf = "audio";
	return leaf;
}

static void
fill_placement(const std::shared_ptr<ARDOUR::Region>& region, EnginePlacement* out)
{
	memset(out, 0, sizeof(*out));
	if (!region)
		return;
	copy_text(out->id, sizeof(out->id), region->id().to_s());
	copy_text(out->name, sizeof(out->name), region->name());
	ARDOUR::samplecnt_t length = region->length().samples();
	ARDOUR::samplepos_t offset = region->start().samples();
	out->length_beats = samples_to_beats((double)length);
	if (out->length_beats < 0.01)
		out->length_beats = 0.01;
	ARDOUR::samplecnt_t sourceLength = offset + length;
	const ARDOUR::SourceList& sources = region->sources();
	int channels = (int)sources.size();
	if (channels < 1)
		channels = 1;
	if (channels > 2)
		channels = 2;
	out->channels = channels;
	for (int c = 0; c < channels; c++) {
		if ((size_t)c >= sources.size() || !sources[(size_t)c])
			continue;
		std::shared_ptr<ARDOUR::AudioSource> audio
			= std::dynamic_pointer_cast<ARDOUR::AudioSource>(sources[(size_t)c]);
		if (audio && audio->readable_length_samples() > sourceLength)
			sourceLength = audio->readable_length_samples();
		std::shared_ptr<ARDOUR::FileSource> file
			= std::dynamic_pointer_cast<ARDOUR::FileSource>(sources[(size_t)c]);
		if (file)
			copy_text(out->path[c], sizeof(out->path[c]), file->path());
	}
	out->source_beats = samples_to_beats((double)sourceLength);
	if (out->source_beats < out->length_beats)
		out->source_beats = out->length_beats;
}

bool
engine_import_file(const char* path, const char* track, double beat,
	EnginePlacement* out)
{
	if (out != NULL)
		memset(out, 0, sizeof(*out));
	if (path == NULL || path[0] == '\0' || track == NULL || track[0] == '\0'
		|| out == NULL || !engine_ok()) {
		fprintf(stderr, "engine: import refused\n");
		return false;
	}
	if (midi_file_path(path)) {
		fprintf(stderr, "engine: import refused, midi\n");
		return false;
	}
	ensure_pool();
	ARDOUR::Session* session = NULL;
	{
		std::lock_guard<std::mutex> lock(gMu);
		if (gPhase.load() != kReady || gSession == NULL) {
			fprintf(stderr, "engine: import refused\n");
			return false;
		}
		session = gSession;
	}
	try {
		std::shared_ptr<ARDOUR::Playlist> playlist = playlist_named(session, track);
		if (!playlist) {
			fprintf(stderr, "engine: import refused %s\n", track);
			return false;
		}
		Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
		if (!map) {
			fprintf(stderr, "engine: import failed %s\n", path);
			return false;
		}
		if (beat < 0)
			beat = 0;
		ARDOUR::samplepos_t position = beat_samples(map, beat);

		std::set<std::string> before;
		std::shared_ptr<ARDOUR::RegionList> listed = playlist->region_list();
		if (listed) {
			for (auto const& item : *listed) {
				if (item)
					before.insert(item->id().to_s());
			}
		}

		ARDOUR::ImportStatus status;
		status.paths.push_back(path);
		status.quality = ARDOUR::SrcBest;
		status.freeze = false;
		status.replace_existing_source = false;
		status.split_midi_channels = false;
		status.import_markers = false;
		status.midi_track_name_source = ARDOUR::SMFTrackName;
		status.all_done = false;
		status.current = 0;
		status.total = 1;
		session->import_files(status);
		if (status.cancel || status.sources.empty()) {
			fprintf(stderr, "engine: import failed %s\n", path);
			return false;
		}

		ARDOUR::SourceList sources;
		for (auto const& source : status.sources) {
			if (!source || source->empty())
				continue;
			if (source->type() != ARDOUR::DataType::AUDIO)
				continue;
			sources.push_back(source);
		}
		if (sources.empty()) {
			fprintf(stderr, "engine: import failed %s\n", path);
			return false;
		}

		std::string regionName = import_leaf(path);
		int bump = 1;
		while (ARDOUR::RegionFactory::region_by_name(regionName)) {
			regionName = import_leaf(path) + "." + std::to_string(bump);
			bump++;
		}

		PBD::PropertyList plist;
		plist.add(ARDOUR::Properties::start, Temporal::timepos_t(Temporal::AudioTime));
		plist.add(ARDOUR::Properties::length, sources[0]->length());
		plist.add(ARDOUR::Properties::name, regionName);
		plist.add(ARDOUR::Properties::layer, 0);
		plist.add(ARDOUR::Properties::whole_file, true);
		plist.add(ARDOUR::Properties::external, true);
		plist.add(ARDOUR::Properties::opaque, true);
		std::shared_ptr<ARDOUR::Region> whole
			= ARDOUR::RegionFactory::create(sources, plist);
		if (!whole) {
			fprintf(stderr, "engine: import failed %s\n", path);
			return false;
		}
		playlist->add_region(whole, Temporal::timepos_t(position), 1, false);

		std::shared_ptr<ARDOUR::Region> placed;
		listed = playlist->region_list();
		if (listed) {
			for (auto const& item : *listed) {
				if (!item || item->whole_file())
					continue;
				if (before.find(item->id().to_s()) != before.end())
					continue;
				placed = item;
			}
		}
		if (!placed) {
			fprintf(stderr, "engine: import missed %s\n", path);
			return false;
		}
		fill_placement(placed, out);
		fprintf(stderr, "engine: import %s %s %s\n",
			out->name, track, out->id);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: import failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: import failed\n");
		return false;
	}
}

bool
engine_combine_regions(const char* id_a, const char* id_b, EnginePlacement* out)
{
	if (out != NULL)
		memset(out, 0, sizeof(*out));
	if (id_a == NULL || id_a[0] == '\0' || id_b == NULL || id_b[0] == '\0'
		|| out == NULL || !engine_ok()) {
		fprintf(stderr, "engine: combine refused\n");
		return false;
	}
	ensure_pool();
	{
		std::lock_guard<std::mutex> lock(gMu);
		if (gPhase.load() != kReady || gSession == NULL) {
			fprintf(stderr, "engine: combine refused\n");
			return false;
		}
	}
	try {
		std::shared_ptr<ARDOUR::Region> a
			= ARDOUR::RegionFactory::region_by_id(PBD::ID(id_a));
		std::shared_ptr<ARDOUR::Region> b
			= ARDOUR::RegionFactory::region_by_id(PBD::ID(id_b));
		std::shared_ptr<ARDOUR::Playlist> playlist = a ? a->playlist()
			: std::shared_ptr<ARDOUR::Playlist>();
		if (!a || !b || !playlist || b->playlist() != playlist
			|| playlist->data_type() != ARDOUR::DataType::AUDIO) {
			fprintf(stderr, "engine: combine refused\n");
			return false;
		}
		ARDOUR::RegionList list;
		list.push_back(a);
		list.push_back(b);
		// combine bounces on this thread. Region math calls TempoMap::use(),
		// which asserts unless this thread has fetched the map.
		Temporal::TempoMap::fetch();
		std::shared_ptr<ARDOUR::Region> born = playlist->combine(list,
			std::shared_ptr<ARDOUR::Track>());
		if (!born) {
			fprintf(stderr, "engine: combine failed\n");
			return false;
		}
		fill_placement(born, out);
		std::string source = out->path[0][0] != '\0' ? out->path[0] : born->name();
		if (!born->sources().empty() && born->sources()[0])
			source = born->sources()[0]->name();
		fprintf(stderr, "engine: combine %s source %s\n",
			born->name().c_str(), source.c_str());
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: combine failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: combine failed\n");
		return false;
	}
}

static ARDOUR::PresentationInfo::order_t
route_order(ARDOUR::Session* session, int position, const char* relative)
{
	ARDOUR::PresentationInfo::order_t order = ARDOUR::PresentationInfo::max_order;
	if (position == 0)
		return 0;
	if (position != 1 && position != 2)
		return order;
	std::shared_ptr<ARDOUR::Route> anchor = route_named(session,
		relative != NULL ? relative : "");
	if (!anchor)
		return order;
	order = anchor->presentation_info().order();
	if (position == 2 && order < ARDOUR::PresentationInfo::max_order)
		order = order + 1;
	return order;
}

static bool
take_instrument(const char* name, std::shared_ptr<ARDOUR::PluginInfo>* out)
{
	if (out == NULL)
		return false;
	out->reset();
	if (name == NULL || name[0] == '\0' || strcmp(name, "None") == 0)
		return true;
	*out = instrument_named(name);
	if (!*out) {
		fprintf(stderr, "engine: insert %s unknown\n", name);
		return false;
	}
	return true;
}

bool
engine_add_audio_route(const char* name, int channels, int count, int bus,
	int position, const char* relative)
{
	if (name == NULL || name[0] == '\0' || !engine_ok()) {
		fprintf(stderr, "engine: route refused\n");
		return false;
	}
	if (channels < 1)
		channels = 2;
	if (channels > 2)
		channels = 2;
	if (count < 1)
		count = 1;
	if (count > 32)
		count = 32;
	ensure_pool();
	ARDOUR::Session* session = NULL;
	{
		std::lock_guard<std::mutex> lock(gMu);
		if (gPhase.load() != kReady || gSession == NULL) {
			fprintf(stderr, "engine: route refused\n");
			return false;
		}
		session = gSession;
	}
	try {
		Temporal::TempoMap::fetch();
		ARDOUR::PresentationInfo::order_t order = route_order(session,
			position, relative);
		std::shared_ptr<ARDOUR::RouteGroup> group;
		std::string made;
		if (bus) {
			ARDOUR::RouteList routes = session->new_audio_route(channels,
				channels, group, (uint32_t)count, name,
				ARDOUR::PresentationInfo::AudioBus, order);
			if (routes.empty() || !routes.front()) {
				fprintf(stderr, "engine: route failed\n");
				return false;
			}
			made = routes.front()->name();
			fprintf(stderr, "engine: route %s bus\n", made.c_str());
		} else {
			ARDOUR::AudioTrackList tracks = session->new_audio_track(channels,
				channels, group, (uint32_t)count, name, order, ARDOUR::Normal,
				false, false);
			if (tracks.empty() || !tracks.front()) {
				fprintf(stderr, "engine: route failed\n");
				return false;
			}
			made = tracks.front()->name();
			fprintf(stderr, "engine: route %s track\n", made.c_str());
		}
		collect_arrangement(session, gRate);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: route failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: route failed\n");
		return false;
	}
}

bool
engine_remove_route(const char* name)
{
	if (name == NULL || name[0] == '\0' || !engine_ok()) {
		fprintf(stderr, "engine: route remove refused\n");
		return false;
	}
	ensure_pool();
	ARDOUR::Session* session = NULL;
	{
		std::lock_guard<std::mutex> lock(gMu);
		if (gPhase.load() != kReady || gSession == NULL) {
			fprintf(stderr, "engine: route remove refused\n");
			return false;
		}
		session = gSession;
	}
	try {
		std::shared_ptr<ARDOUR::Route> route = route_named(session, name);
		if (!route) {
			std::shared_ptr<ARDOUR::VCA> vca
				= session->vca_manager().vca_by_name(name);
			if (!vca) {
				fprintf(stderr, "engine: route remove refused %s\n", name);
				return false;
			}
			std::string kept = vca->name();
			session->vca_manager().remove_vca(vca);
			collect_arrangement(session, gRate);
			fprintf(stderr, "engine: route %s remove\n", kept.c_str());
			return true;
		}
		session->remove_route(route);
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: route %s remove\n", name);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: route remove failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: route remove failed\n");
		return false;
	}
}
static ARDOUR::Session*
ready_session()
{
	std::lock_guard<std::mutex> lock(gMu);
	if (gPhase.load() != kReady || gSession == NULL)
		return NULL;
	return gSession;
}

// The slot-th named plugin insert, matching take_route_inserts.
static std::shared_ptr<ARDOUR::PluginInsert>
insert_at_slot(const std::shared_ptr<ARDOUR::Route>& route, int slot)
{
	std::shared_ptr<ARDOUR::PluginInsert> found;
	if (!route || slot < 0 || slot > 3)
		return found;
	int seen = 0;
	route->foreach_processor([&](std::weak_ptr<ARDOUR::Processor> weak) {
		if (found || seen > slot)
			return;
		std::shared_ptr<ARDOUR::PluginInsert> insert
			= std::dynamic_pointer_cast<ARDOUR::PluginInsert>(weak.lock());
		if (!insert || !insert->plugin())
			return;
		const char* name = insert->plugin()->name();
		if (name == NULL || name[0] == '\0')
			return;
		if (seen == slot)
			found = insert;
		seen++;
	});
	return found;
}

// One input control on one plugin insert. create adds the automation
// control when a point is about to be written.
static bool
plugin_lane(const std::shared_ptr<ARDOUR::Route>& route, int slot, int param,
	PlugLane* out, bool create)
{
	if (!route || out == NULL || param < 0)
		return false;
	std::shared_ptr<ARDOUR::PluginInsert> insert = insert_at_slot(route, slot);
	if (!insert)
		return false;
	uint32_t id = 0;
	ARDOUR::ParameterDescriptor desc;
	if (!input_control(insert->plugin(), param, &id, &desc))
		return false;
	Evoral::Parameter which(ARDOUR::PluginAutomation, 0, id);
	std::shared_ptr<ARDOUR::AutomationControl> control = create
		? insert->automation_control(which, true)
		: insert->automation_control(which);
	if (!control || !control->alist())
		return false;
	out->control = control;
	out->desc = desc;
	return true;
}

static int
auto_points(const Song& song, int track, int kind, int slot, int param)
{
	AutoLane lane;
	lane.kind = kind;
	lane.slot = slot;
	lane.param = param;
	int count = 0;
	for (size_t i = 0; i < song.autos.size(); i++) {
		if (song.autos[i].Matches(track, lane))
			count++;
	}
	return count;
}

static void
sync_automation(const Song& song)
{
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return;
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (!map)
		return;
	for (int t = 0; t < (int)song.tracks.size(); t++) {
		std::shared_ptr<ARDOUR::Route> route = route_named(session,
			song.tracks[(size_t)t].name.String());
		if (!route)
			continue;
		std::shared_ptr<ARDOUR::AutomationControl> controls[2];
		controls[0] = route->gain_control();
		controls[1] = route->pan_azimuth_control();
		for (int kind = 0; kind < 2; kind++) {
			if (!controls[kind] || !controls[kind]->alist())
				continue;
			std::shared_ptr<ARDOUR::AutomationList> list = controls[kind]->alist();
			int count = auto_points(song, t, kind, 0, 0);
			if (count < 2) {
				if (controls[kind]->automation_state() != ARDOUR::Play)
					continue;
				list->clear();
				double manual = controls[kind]->get_value();
				if (kind == 0)
					manual = gain_from_fader(song.tracks[(size_t)t].fader);
				else {
					manual = ((double)song.tracks[(size_t)t].pan + 1.0) / 2.0;
				}
				list->add(Temporal::timepos_t((ARDOUR::samplepos_t)0), manual,
					false, false);
				controls[kind]->set_value(manual, PBD::Controllable::NoGroup);
				controls[kind]->set_automation_state(ARDOUR::Off);
				fprintf(stderr, "engine: auto %s %s off\n",
					route->name().c_str(), kind == 0 ? "gain" : "pan");
				continue;
			}
			list->clear();
			for (size_t i = 0; i < song.autos.size(); i++) {
				const AutoPoint& point = song.autos[i];
				if (point.track != t || point.kind != kind)
					continue;
				double value = point.value;
				if (kind == 0)
					value = gain_from_fader(point.value);
				else
					value = ((double)point.value + 1.0) / 2.0;
				ARDOUR::samplepos_t when = beat_samples(map, point.beat);
				list->add(Temporal::timepos_t(when), value, false, false);
			}
			controls[kind]->set_automation_state(ARDOUR::Play);
			fprintf(stderr, "engine: auto %s %s %d\n",
				route->name().c_str(), kind == 0 ? "gain" : "pan", count);
		}
		for (int slot = 0; slot < 4; slot++) {
			for (int param = 0; param < 3; param++) {
				int plugCount = auto_points(song, t, 2, slot, param);
				PlugLane plug;
				if (!plugin_lane(route, slot, param, &plug, plugCount >= 2)) {
					if (plugCount >= 2)
						fprintf(stderr, "engine: auto %s plugin none\n",
							route->name().c_str());
					continue;
				}
				std::shared_ptr<ARDOUR::AutomationList> list
					= plug.control->alist();
				if (plugCount < 2) {
					if (plug.control->automation_state() != ARDOUR::Play)
						continue;
					list->clear();
					float norm = song.tracks[(size_t)t].knob[slot][param];
					if (norm < 0.f)
						norm = 0.f;
					if (norm > 1.f)
						norm = 1.f;
					double manual = plug.desc.from_interface(norm);
					list->add(Temporal::timepos_t((ARDOUR::samplepos_t)0), manual,
						false, false);
					plug.control->set_value(manual, PBD::Controllable::NoGroup);
					plug.control->set_automation_state(ARDOUR::Off);
					fprintf(stderr, "engine: auto %s plugin off\n",
						route->name().c_str());
					continue;
				}
				list->clear();
				for (size_t i = 0; i < song.autos.size(); i++) {
					const AutoPoint& point = song.autos[i];
					if (point.track != t || point.kind != 2
						|| point.slot != slot || point.param != param)
						continue;
					float norm = point.value;
					if (norm < 0.f)
						norm = 0.f;
					if (norm > 1.f)
						norm = 1.f;
					double stored = plug.desc.from_interface(norm);
					ARDOUR::samplepos_t when = beat_samples(map, point.beat);
					list->add(Temporal::timepos_t(when), stored, false, false);
				}
				plug.control->set_automation_state(ARDOUR::Play);
				fprintf(stderr, "engine: auto %s plugin %d slot %d param %d\n",
					route->name().c_str(), plugCount, slot, param);
			}
		}
	}
}

int
engine_note_count()
{
	return (int)gNotes.size();
}

bool
engine_note(int index, EngineNote* out)
{
	if (out == NULL || index < 0 || index >= (int)gNotes.size())
		return false;
	*out = gNotes[(size_t)index];
	return true;
}

int
engine_auto_count()
{
	return (int)gAutos.size();
}

bool
engine_auto(int index, EngineAuto* out)
{
	if (out == NULL || index < 0 || index >= (int)gAutos.size())
		return false;
	*out = gAutos[(size_t)index];
	return true;
}

bool
engine_begin_record()
{
	if (!engine_ok())
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		session->maybe_enable_record(false);
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: record failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: record failed\n");
		return false;
	}
	gRecorded.store(0);
	gRecording.store(1);
	engine_roll();
	fprintf(stderr, "engine: record roll\n");
	return true;
}

int
engine_record_finished()
{
	if (gRecorded.exchange(0) == 0)
		return 0;
	usleep(400000);
	ARDOUR::Session* session = ready_session();
	if (session != NULL) {
		try {
			collect_arrangement(session, gRate);
		} catch (...) {
			fprintf(stderr, "engine: record reload failed\n");
		}
	}
	fprintf(stderr, "engine: record region %d\n", (int)gRegions.size());
	return 1;
}

static const double kPi = 3.141592653589793;

static std::shared_ptr<ARDOUR::MidiRegion>
midi_region_on(ARDOUR::Session* session, const std::shared_ptr<ARDOUR::Track>& track,
	double coverBeats, bool create)
{
	std::shared_ptr<ARDOUR::Playlist> playlist = track->playlist();
	if (!playlist)
		return std::shared_ptr<ARDOUR::MidiRegion>();
	std::shared_ptr<ARDOUR::RegionList> listed = playlist->region_list();
	std::shared_ptr<ARDOUR::MidiRegion> found;
	if (listed) {
		for (auto const& region : *listed) {
			if (!region || region->whole_file())
				continue;
			found = std::dynamic_pointer_cast<ARDOUR::MidiRegion>(region);
			if (found)
				break;
		}
	}
	if (found) {
		double pos = Temporal::DoubleableBeats(found->position().beats()).to_double();
		double len = Temporal::DoubleableBeats(found->length().beats()).to_double();
		if (pos + len < coverBeats) {
			Temporal::TempoMap::fetch();
			found->set_length(Temporal::timecnt_t(
				Temporal::Beats::from_double(coverBeats - pos)));
		}
		return found;
	}
	if (!create)
		return std::shared_ptr<ARDOUR::MidiRegion>();
	if (coverBeats < 4)
		coverBeats = 4;
	Temporal::TempoMap::fetch();
	std::shared_ptr<ARDOUR::MidiSource> src
		= session->create_midi_source_by_stealing_name(track);
	if (!src)
		return std::shared_ptr<ARDOUR::MidiRegion>();
	Temporal::Beats zero;
	Temporal::timepos_t start(zero);
	Temporal::timecnt_t length(Temporal::Beats::from_double(coverBeats));
	PBD::PropertyList whole;
	whole.add(ARDOUR::Properties::start, start);
	whole.add(ARDOUR::Properties::length, length);
	whole.add(ARDOUR::Properties::automatic, true);
	whole.add(ARDOUR::Properties::whole_file, true);
	whole.add(ARDOUR::Properties::name, src->name());
	whole.add(ARDOUR::Properties::opaque, true);
	std::shared_ptr<ARDOUR::Region> region
		= ARDOUR::RegionFactory::create(src, whole);
	if (!region)
		return std::shared_ptr<ARDOUR::MidiRegion>();
	PBD::PropertyList use;
	use.add(ARDOUR::Properties::name, region->name());
	region = ARDOUR::RegionFactory::create(region, use);
	if (!region)
		return std::shared_ptr<ARDOUR::MidiRegion>();
	region->set_position(start);
	playlist->add_region(region, start, 1.f, false);
	return std::dynamic_pointer_cast<ARDOUR::MidiRegion>(region);
}

bool
engine_add_midi_track(const char* name, int count, int position,
	const char* relative, const char* instrument)
{
	if (name == NULL || name[0] == '\0' || !engine_ok()) {
		fprintf(stderr, "engine: route refused, midi\n");
		return false;
	}
	if (count < 1)
		count = 1;
	if (count > 32)
		count = 32;
	std::shared_ptr<ARDOUR::PluginInfo> plug;
	if (!take_instrument(instrument, &plug))
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL) {
		fprintf(stderr, "engine: route refused, midi\n");
		return false;
	}
	try {
		Temporal::TempoMap::fetch();
		ARDOUR::PresentationInfo::order_t order = route_order(session,
			position, relative);
		std::shared_ptr<ARDOUR::RouteGroup> group;
		std::list<std::shared_ptr<ARDOUR::MidiTrack> > made
			= session->new_midi_track(
				ARDOUR::ChanCount(ARDOUR::DataType::MIDI, 1),
				ARDOUR::ChanCount(ARDOUR::DataType::MIDI, 1),
				true, plug, NULL, group, (uint32_t)count, name, order,
				ARDOUR::Normal, false);
		if (made.empty() || !made.front()) {
			fprintf(stderr, "engine: route failed\n");
			return false;
		}
		fprintf(stderr, "engine: route %s midi\n", made.front()->name().c_str());
		collect_arrangement(session, gRate);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: route failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: route failed\n");
		return false;
	}
}

bool
engine_add_midi_bus(const char* name, int count, int position,
	const char* relative, const char* instrument)
{
	if (name == NULL || name[0] == '\0' || !engine_ok()) {
		fprintf(stderr, "engine: route refused\n");
		return false;
	}
	if (count < 1)
		count = 1;
	if (count > 32)
		count = 32;
	std::shared_ptr<ARDOUR::PluginInfo> plug;
	if (!take_instrument(instrument, &plug))
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL) {
		fprintf(stderr, "engine: route refused\n");
		return false;
	}
	try {
		Temporal::TempoMap::fetch();
		ARDOUR::PresentationInfo::order_t order = route_order(session,
			position, relative);
		std::shared_ptr<ARDOUR::RouteGroup> group;
		ARDOUR::RouteList made = session->new_midi_route(group, (uint32_t)count,
			name, true, plug, NULL, ARDOUR::PresentationInfo::MidiBus, order);
		if (made.empty() || !made.front()) {
			fprintf(stderr, "engine: route failed\n");
			return false;
		}
		fprintf(stderr, "engine: route %s midi bus\n", made.front()->name().c_str());
		collect_arrangement(session, gRate);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: route failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: route failed\n");
		return false;
	}
}

bool
engine_add_vca(const char* name, int count, int position, const char* relative)
{
	if (name == NULL || name[0] == '\0' || !engine_ok()) {
		fprintf(stderr, "engine: route refused\n");
		return false;
	}
	if (count < 1)
		count = 1;
	if (count > 32)
		count = 32;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL) {
		fprintf(stderr, "engine: route refused\n");
		return false;
	}
	try {
		Temporal::TempoMap::fetch();
		ARDOUR::PresentationInfo::order_t order = route_order(session,
			position, relative);
		ARDOUR::VCAList made = session->vca_manager().create_vca(
			(uint32_t)count, name);
		if (made.empty() || !made.front()) {
			fprintf(stderr, "engine: route failed\n");
			return false;
		}
		if (order != ARDOUR::PresentationInfo::max_order) {
			ARDOUR::PresentationInfo::order_t at = order;
			for (auto const& vca : made) {
				if (!vca)
					continue;
				vca->set_presentation_order(at);
				if (at < ARDOUR::PresentationInfo::max_order)
					at = at + 1;
			}
		}
		fprintf(stderr, "engine: route %s vca\n", made.front()->name().c_str());
		collect_arrangement(session, gRate);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: route failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: route failed\n");
		return false;
	}
}

bool
engine_add_foldback(const char* name, int channels, int count, int position,
	const char* relative)
{
	if (name == NULL || name[0] == '\0' || !engine_ok()) {
		fprintf(stderr, "engine: route refused\n");
		return false;
	}
	if (channels < 1)
		channels = 2;
	if (channels > 2)
		channels = 2;
	if (count < 1)
		count = 1;
	if (count > 32)
		count = 32;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL) {
		fprintf(stderr, "engine: route refused\n");
		return false;
	}
	try {
		Temporal::TempoMap::fetch();
		ARDOUR::PresentationInfo::order_t order = route_order(session,
			position, relative);
		std::shared_ptr<ARDOUR::RouteGroup> group;
		ARDOUR::RouteList made = session->new_audio_route(channels, channels,
			group, (uint32_t)count, name, ARDOUR::PresentationInfo::FoldbackBus,
			order);
		if (made.empty() || !made.front()) {
			fprintf(stderr, "engine: route failed\n");
			return false;
		}
		fprintf(stderr, "engine: route %s foldback\n", made.front()->name().c_str());
		collect_arrangement(session, gRate);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: route failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: route failed\n");
		return false;
	}
}

static bool
track_holds_audio(const std::shared_ptr<ARDOUR::Track>& track)
{
	if (!track)
		return false;
	std::shared_ptr<ARDOUR::Playlist> playlist = track->playlist();
	if (!playlist)
		return false;
	if (playlist->data_type() == ARDOUR::DataType::MIDI)
		return false;
	std::shared_ptr<ARDOUR::RegionList> listed = playlist->region_list();
	if (!listed)
		return false;
	for (auto const& region : *listed) {
		if (region && region->length().samples() > 0)
			return true;
	}
	return false;
}

static void
restore_audio_track(ARDOUR::Session* session, const std::string& name,
	int channels, ARDOUR::PresentationInfo::order_t order)
{
	if (session == NULL || name.empty())
		return;
	try {
		Temporal::TempoMap::fetch();
		std::shared_ptr<ARDOUR::RouteGroup> group;
		session->new_audio_track(channels, channels, group, 1, name, order,
			ARDOUR::Normal, false, false);
		fprintf(stderr, "engine: midi track restored %s\n", name.c_str());
	} catch (...) {
		fprintf(stderr, "engine: midi track restore failed %s\n", name.c_str());
	}
}

int
engine_ensure_midi_track(const char* name)
{
	if (name == NULL || name[0] == '\0' || !engine_ok()) {
		fprintf(stderr, "engine: midi refused\n");
		return 0;
	}
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL) {
		fprintf(stderr, "engine: midi refused %s\n", name);
		return 0;
	}
	bool removed = false;
	int channels = 2;
	ARDOUR::PresentationInfo::order_t order = 0;
	std::string kept;
	try {
		std::shared_ptr<ARDOUR::Route> route = route_named(session, name);
		std::shared_ptr<ARDOUR::Track> asTrack
			= std::dynamic_pointer_cast<ARDOUR::Track>(route);
		if (!route || !asTrack) {
			fprintf(stderr, "engine: midi refused %s\n", name);
			return 0;
		}
		if (route->data_type() == ARDOUR::DataType::MIDI
			|| std::dynamic_pointer_cast<ARDOUR::MidiTrack>(route))
			return 1;
		if (track_holds_audio(asTrack)) {
			fprintf(stderr, "engine: midi refused %s, audio\n", name);
			return 0;
		}
		channels = (int)route->n_outputs().n_audio();
		if (channels < 1)
			channels = 2;
		if (channels > 2)
			channels = 2;
		order = route->presentation_info().order();
		kept = route->name();
		drop_bound_inserts(kept.c_str());
		session->remove_route(route);
		removed = true;
		route.reset();
		asTrack.reset();
		Temporal::TempoMap::fetch();
		std::shared_ptr<ARDOUR::RouteGroup> group;
		std::shared_ptr<ARDOUR::PluginInfo> plug;
		std::list<std::shared_ptr<ARDOUR::MidiTrack> > made
			= session->new_midi_track(
				ARDOUR::ChanCount(ARDOUR::DataType::MIDI, 1),
				ARDOUR::ChanCount(ARDOUR::DataType::MIDI, 1),
				true, plug, NULL, group, 1, kept, order,
				ARDOUR::Normal, false);
		if (made.empty() || !made.front()) {
			fprintf(stderr, "engine: midi track failed %s\n", kept.c_str());
			restore_audio_track(session, kept, channels, order);
			collect_arrangement(session, gRate);
			return 0;
		}
		fprintf(stderr, "engine: midi track %s\n", made.front()->name().c_str());
		collect_arrangement(session, gRate);
		return 2;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: midi failed %s\n", error.what());
		if (removed)
			restore_audio_track(session, kept, channels, order);
		if (session != NULL)
			collect_arrangement(session, gRate);
		return 0;
	} catch (...) {
		fprintf(stderr, "engine: midi failed\n");
		if (removed)
			restore_audio_track(session, kept, channels, order);
		if (session != NULL)
			collect_arrangement(session, gRate);
		return 0;
	}
}

static std::shared_ptr<ARDOUR::MidiRegion>
midi_region_named(ARDOUR::Session* session, const char* track, double cover,
	std::string* trackName)
{
	std::shared_ptr<ARDOUR::Route> route = route_named(session,
		track != NULL ? track : "");
	std::shared_ptr<ARDOUR::Track> asTrack
		= std::dynamic_pointer_cast<ARDOUR::Track>(route);
	if (!asTrack || route->data_type() != ARDOUR::DataType::MIDI) {
		fprintf(stderr, "engine: midi refused %s\n", track != NULL ? track : "");
		return std::shared_ptr<ARDOUR::MidiRegion>();
	}
	if (trackName != NULL)
		*trackName = route->name();
	return midi_region_on(session, asTrack, cover, cover > 0);
}

bool
engine_add_midi_note(const char* track, int pitch, float start, float length,
	int velocity, int channel)
{
	if (!engine_ok() || track == NULL)
		return false;
	if (pitch < 0 || pitch > 127)
		return false;
	if (length < 0.05f)
		length = 0.05f;
	if (start < 0.f)
		start = 0.f;
	if (velocity < 1)
		velocity = 1;
	if (velocity > 127)
		velocity = 127;
	if (channel < 0)
		channel = 0;
	if (channel > 15)
		channel = 15;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	if (engine_ensure_midi_track(track) == 0)
		return false;
	try {
		std::shared_ptr<ARDOUR::MidiRegion> region = midi_region_named(session,
			track, start + length + 1.f, NULL);
		std::shared_ptr<ARDOUR::MidiModel> model = region ? region->model()
			: std::shared_ptr<ARDOUR::MidiModel>();
		if (!model) {
			fprintf(stderr, "engine: midi refused %s\n", track);
			return false;
		}
		double pos = Temporal::DoubleableBeats(region->position().beats()).to_double();
		double origin = Temporal::DoubleableBeats(region->start().beats()).to_double();
		double at = origin + ((double)start - pos);
		if (at < 0)
			at = 0;
		typedef Evoral::Sequence<Temporal::Beats>::NotePtr NotePtr;
		NotePtr note(new Evoral::Note<Temporal::Beats>((uint8_t)channel,
			Temporal::Beats::from_double(at),
			Temporal::Beats::from_double(length),
			(uint8_t)pitch, (uint8_t)velocity));
		ARDOUR::MidiModel::NoteDiffCommand* cmd = model->new_note_diff_command("add");
		cmd->add(note);
		model->apply_diff_command_only(cmd);
		delete cmd;
		collect_arrangement(session, gRate);
		if (channel == 0)
			fprintf(stderr, "engine: midi note %s %d %.2f\n", track, pitch, start);
		else
			fprintf(stderr, "engine: midi note %s %d %.2f ch %d\n",
				track, pitch, start, channel);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: midi failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: midi failed\n");
		return false;
	}
}

bool
engine_delete_midi_note(const char* track, int pitch, float start)
{
	if (!engine_ok() || track == NULL)
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		std::shared_ptr<ARDOUR::MidiRegion> region = midi_region_named(session,
			track, 0, NULL);
		std::shared_ptr<ARDOUR::MidiModel> model = region ? region->model()
			: std::shared_ptr<ARDOUR::MidiModel>();
		if (!model)
			return false;
		double pos = Temporal::DoubleableBeats(region->position().beats()).to_double();
		double origin = Temporal::DoubleableBeats(region->start().beats()).to_double();
		typedef Evoral::Sequence<Temporal::Beats>::NotePtr NotePtr;
		NotePtr hit;
		for (auto const& note : model->notes()) {
			if (!note || note->note() != pitch)
				continue;
			double at = pos + (Temporal::DoubleableBeats(note->time()).to_double() - origin);
			if (fabs(at - start) < 0.05) {
				hit = note;
				break;
			}
		}
		if (!hit)
			return false;
		ARDOUR::MidiModel::NoteDiffCommand* cmd = model->new_note_diff_command("delete");
		cmd->remove(hit);
		model->apply_diff_command_only(cmd);
		delete cmd;
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: midi delete %s %d %.2f\n", track, pitch, start);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: midi failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: midi failed\n");
		return false;
	}
}

bool
engine_move_midi_note(const char* track, int pitch, float start,
	int newPitch, float newStart, float newLength)
{
	if (!engine_ok() || track == NULL)
		return false;
	if (pitch < 0 || pitch > 127 || newPitch < 0 || newPitch > 127)
		return false;
	if (newLength < 0.05f)
		newLength = 0.05f;
	if (start < 0.f)
		start = 0.f;
	if (newStart < 0.f)
		newStart = 0.f;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		std::shared_ptr<ARDOUR::MidiRegion> region = midi_region_named(session,
			track, newStart + newLength + 1.f, NULL);
		std::shared_ptr<ARDOUR::MidiModel> model = region ? region->model()
			: std::shared_ptr<ARDOUR::MidiModel>();
		if (!model)
			return false;
		double pos = Temporal::DoubleableBeats(region->position().beats()).to_double();
		double origin = Temporal::DoubleableBeats(region->start().beats()).to_double();
		typedef Evoral::Sequence<Temporal::Beats>::NotePtr NotePtr;
		NotePtr hit;
		for (auto const& note : model->notes()) {
			if (!note || note->note() != pitch)
				continue;
			double at = pos + (Temporal::DoubleableBeats(note->time()).to_double() - origin);
			if (fabs(at - start) < 0.05) {
				hit = note;
				break;
			}
		}
		if (!hit)
			return false;
		double at = origin + ((double)newStart - pos);
		if (at < 0)
			at = 0;
		double oldAt = Temporal::DoubleableBeats(hit->time()).to_double();
		double oldLen = Temporal::DoubleableBeats(hit->length()).to_double();
		ARDOUR::MidiModel::NoteDiffCommand* cmd = model->new_note_diff_command("move");
		bool changed = false;
		if (newPitch != (int)hit->note()) {
			cmd->change(hit, ARDOUR::MidiModel::NoteDiffCommand::NoteNumber,
				(uint8_t)newPitch);
			changed = true;
		}
		if (fabs(at - oldAt) > 0.001) {
			cmd->change(hit, ARDOUR::MidiModel::NoteDiffCommand::StartTime,
				Temporal::Beats::from_double(at));
			changed = true;
		}
		if (fabs((double)newLength - oldLen) > 0.001) {
			cmd->change(hit, ARDOUR::MidiModel::NoteDiffCommand::Length,
				Temporal::Beats::from_double(newLength));
			changed = true;
		}
		if (!changed) {
			delete cmd;
			return true;
		}
		model->apply_diff_command_only(cmd);
		delete cmd;
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: midi move %s %d %.2f -> %d %.2f %.2f\n",
			track, pitch, start, newPitch, newStart, newLength);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: midi failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: midi failed\n");
		return false;
	}
}

bool
engine_set_midi_velocity(const char* track, int pitch, float start, int velocity)
{
	if (!engine_ok() || track == NULL)
		return false;
	if (pitch < 0 || pitch > 127)
		return false;
	if (velocity < 1)
		velocity = 1;
	if (velocity > 127)
		velocity = 127;
	if (start < 0.f)
		start = 0.f;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		std::shared_ptr<ARDOUR::MidiRegion> region = midi_region_named(session,
			track, 0, NULL);
		std::shared_ptr<ARDOUR::MidiModel> model = region ? region->model()
			: std::shared_ptr<ARDOUR::MidiModel>();
		if (!model)
			return false;
		double pos = Temporal::DoubleableBeats(region->position().beats()).to_double();
		double origin = Temporal::DoubleableBeats(region->start().beats()).to_double();
		typedef Evoral::Sequence<Temporal::Beats>::NotePtr NotePtr;
		NotePtr hit;
		for (auto const& note : model->notes()) {
			if (!note || note->note() != pitch)
				continue;
			double at = pos + (Temporal::DoubleableBeats(note->time()).to_double() - origin);
			if (fabs(at - start) < 0.05) {
				hit = note;
				break;
			}
		}
		if (!hit)
			return false;
		if ((int)hit->velocity() == velocity)
			return true;
		ARDOUR::MidiModel::NoteDiffCommand* cmd = model->new_note_diff_command("velocity");
		cmd->change(hit, ARDOUR::MidiModel::NoteDiffCommand::Velocity,
			(uint8_t)velocity);
		model->apply_diff_command_only(cmd);
		delete cmd;
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: midi velocity %s %d %.2f %d\n",
			track, pitch, start, velocity);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: midi failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: midi failed\n");
		return false;
	}
}

bool
engine_edit_midi(const char* track, int op, float amount)
{
	if (!engine_ok() || track == NULL)
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		std::string name;
		std::shared_ptr<ARDOUR::MidiRegion> region = midi_region_named(session,
			track, 0, &name);
		std::shared_ptr<ARDOUR::MidiModel> model = region ? region->model()
			: std::shared_ptr<ARDOUR::MidiModel>();
		if (!model) {
			fprintf(stderr, "engine: midi refused %s\n", track);
			return false;
		}
		typedef Evoral::Sequence<Temporal::Beats>::NotePtr NotePtr;
		std::vector<NotePtr> notes;
		for (auto const& note : model->notes()) {
			if (note)
				notes.push_back(note);
		}
		if (notes.empty()) {
			fprintf(stderr, "engine: midi empty %s\n", name.c_str());
			return false;
		}
		std::sort(notes.begin(), notes.end(),
			[](const NotePtr& a, const NotePtr& b) { return a->time() < b->time(); });
		ARDOUR::MidiModel::NoteDiffCommand* cmd = model->new_note_diff_command("edit");
		if (op == 0) {
			int shift = (int)lroundf(amount);
			if (shift == 0)
				shift = 1;
			for (size_t i = 0; i < notes.size(); i++) {
				int next = (int)notes[i]->note() + shift;
				if (next < 0)
					next = 0;
				if (next > 127)
					next = 127;
				cmd->change(notes[i], ARDOUR::MidiModel::NoteDiffCommand::NoteNumber,
					(uint8_t)next);
			}
			fprintf(stderr, "engine: midi transpose %s %+d\n", name.c_str(), shift);
		} else if (op == 1) {
			double grid = amount > 0.01f ? amount : 1.0;
			double pos = Temporal::DoubleableBeats(region->position().beats()).to_double();
			double origin = Temporal::DoubleableBeats(region->start().beats()).to_double();
			for (size_t i = 0; i < notes.size(); i++) {
				double at = pos + (Temporal::DoubleableBeats(notes[i]->time()).to_double()
					- origin);
				double snapped = floor((at / grid) + 0.5) * grid;
				double source = origin + (snapped - pos);
				if (source < 0)
					source = 0;
				cmd->change(notes[i], ARDOUR::MidiModel::NoteDiffCommand::StartTime,
					Temporal::Beats::from_double(source));
			}
			fprintf(stderr, "engine: midi quantize %s %.3f\n", name.c_str(), grid);
		} else if (op == 2) {
			for (size_t i = 0; i + 1 < notes.size(); i++) {
				double len = Temporal::DoubleableBeats(
					notes[i + 1]->time() - notes[i]->time()).to_double();
				if (len < 0.05)
					len = 0.05;
				cmd->change(notes[i], ARDOUR::MidiModel::NoteDiffCommand::Length,
					Temporal::Beats::from_double(len));
			}
			fprintf(stderr, "engine: midi legato %s\n", name.c_str());
		} else if (op == 3) {
			std::vector<size_t> byPitch[128];
			for (size_t i = 0; i < notes.size(); i++) {
				int pitch = (int)notes[i]->note();
				if (pitch < 0 || pitch > 127)
					continue;
				byPitch[pitch].push_back(i);
			}
			int shortened = 0;
			int removed = 0;
			for (int pitch = 0; pitch < 128; pitch++) {
				std::vector<size_t>& group = byPitch[pitch];
				if (group.size() < 2)
					continue;
				std::sort(group.begin(), group.end(),
					[&](size_t a, size_t b) {
						if (notes[a]->time() < notes[b]->time())
							return true;
						if (notes[b]->time() < notes[a]->time())
							return false;
						return a < b;
					});
				for (size_t g = 0; g + 1 < group.size(); g++) {
					NotePtr earlier = notes[group[g]];
					NotePtr next = notes[group[g + 1]];
					double start = Temporal::DoubleableBeats(earlier->time()).to_double();
					double len = Temporal::DoubleableBeats(earlier->length()).to_double();
					double nextStart = Temporal::DoubleableBeats(next->time()).to_double();
					if (start + len <= nextStart + 0.0001)
						continue;
					double keep = nextStart - start;
					// A stub shorter than a tick is the note that lost. Drop it.
					if (keep < 0.05) {
						cmd->remove(earlier);
						removed++;
					} else {
						cmd->change(earlier, ARDOUR::MidiModel::NoteDiffCommand::Length,
							Temporal::Beats::from_double(keep));
						shortened++;
					}
				}
			}
			fprintf(stderr, "engine: midi overlap %s short %d drop %d\n",
				name.c_str(), shortened, removed);
			if (shortened == 0 && removed == 0) {
				delete cmd;
				return true;
			}
		} else {
			delete cmd;
			fprintf(stderr, "engine: midi refused %s\n", name.c_str());
			return false;
		}
		model->apply_diff_command_only(cmd);
		delete cmd;
		collect_arrangement(session, gRate);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: midi failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: midi failed\n");
		return false;
	}
}

static std::shared_ptr<ARDOUR::Region> region_id(const char* id);

static int
drop_other_channels(const std::shared_ptr<ARDOUR::MidiModel>& model, int keep)
{
	if (!model)
		return 0;
	typedef Evoral::Sequence<Temporal::Beats>::NotePtr NotePtr;
	std::vector<NotePtr> drop;
	for (auto const& note : model->notes()) {
		if (note && (int)note->channel() != keep)
			drop.push_back(note);
	}
	if (drop.empty())
		return 0;
	ARDOUR::MidiModel::NoteDiffCommand* cmd = model->new_note_diff_command("channel");
	for (size_t i = 0; i < drop.size(); i++)
		cmd->remove(drop[i]);
	model->apply_diff_command_only(cmd);
	delete cmd;
	return (int)drop.size();
}

static int
count_dir_files(const std::string& path)
{
	DIR* dir = opendir(path.c_str());
	if (dir == NULL)
		return 0;
	int count = 0;
	while (struct dirent* entry = readdir(dir)) {
		if (entry->d_name[0] == '\0' || entry->d_name[0] == '.')
			continue;
		count++;
	}
	closedir(dir);
	return count;
}

bool
engine_midi_patch(const char* track, float beat, int program)
{
	if (!engine_ok() || track == NULL)
		return false;
	if (program < 0)
		program = 1;
	if (program > 127)
		program = 127;
	if (beat < 0.f)
		beat = 0.f;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		std::string name;
		std::shared_ptr<ARDOUR::MidiRegion> region = midi_region_named(session,
			track, beat, &name);
		std::shared_ptr<ARDOUR::MidiModel> model = region ? region->model()
			: std::shared_ptr<ARDOUR::MidiModel>();
		if (!model) {
			fprintf(stderr, "engine: midi refused %s\n", track);
			return false;
		}
		double pos = Temporal::DoubleableBeats(region->position().beats()).to_double();
		double origin = Temporal::DoubleableBeats(region->start().beats()).to_double();
		double at = origin + ((double)beat - pos);
		if (at < 0)
			at = 0;
		typedef Evoral::Sequence<Temporal::Beats>::PatchChangePtr PatchPtr;
		PatchPtr patch(new Evoral::PatchChange<Temporal::Beats>(
			Temporal::Beats::from_double(at), 0, (uint8_t)program, 0));
		ARDOUR::MidiModel::PatchChangeDiffCommand* cmd
			= model->new_patch_change_diff_command("patch");
		cmd->add(patch);
		model->apply_diff_command_only(cmd);
		delete cmd;
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: midi patch %s %d %.2f\n", name.c_str(), program, beat);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: midi failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: midi failed\n");
		return false;
	}
}

bool
engine_midi_transform(const char* track)
{
	if (!engine_ok() || track == NULL)
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		std::string name;
		std::shared_ptr<ARDOUR::MidiRegion> region = midi_region_named(session,
			track, 0, &name);
		std::shared_ptr<ARDOUR::MidiModel> model = region ? region->model()
			: std::shared_ptr<ARDOUR::MidiModel>();
		if (!model) {
			fprintf(stderr, "engine: midi refused %s\n", track);
			return false;
		}
		typedef Evoral::Sequence<Temporal::Beats>::NotePtr NotePtr;
		std::vector<NotePtr> notes;
		for (auto const& note : model->notes()) {
			if (note)
				notes.push_back(note);
		}
		if (notes.size() < 2) {
			fprintf(stderr, "engine: midi transform reverse 0\n");
			return true;
		}
		double first = Temporal::DoubleableBeats(notes[0]->time()).to_double();
		double last = first;
		for (size_t i = 1; i < notes.size(); i++) {
			double at = Temporal::DoubleableBeats(notes[i]->time()).to_double();
			if (at < first)
				first = at;
			if (at > last)
				last = at;
		}
		if (last - first < 0.001) {
			fprintf(stderr, "engine: midi transform reverse 0\n");
			return true;
		}
		ARDOUR::MidiModel::NoteDiffCommand* cmd = model->new_note_diff_command("reverse");
		int changed = 0;
		for (size_t i = 0; i < notes.size(); i++) {
			double at = Temporal::DoubleableBeats(notes[i]->time()).to_double();
			double next = first + last - at;
			if (fabs(next - at) < 0.001)
				continue;
			cmd->change(notes[i], ARDOUR::MidiModel::NoteDiffCommand::StartTime,
				Temporal::Beats::from_double(next));
			changed++;
		}
		if (changed == 0) {
			delete cmd;
			fprintf(stderr, "engine: midi transform reverse 0\n");
			return true;
		}
		model->apply_diff_command_only(cmd);
		delete cmd;
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: midi transform reverse %d\n", changed);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: midi failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: midi failed\n");
		return false;
	}
}

bool
engine_midi_unlink(const char* track)
{
	if (!engine_ok() || track == NULL)
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		Temporal::TempoMap::fetch();
		std::shared_ptr<ARDOUR::Route> route = route_named(session, track);
		std::shared_ptr<ARDOUR::MidiTrack> midi
			= std::dynamic_pointer_cast<ARDOUR::MidiTrack>(route);
		std::string name;
		std::shared_ptr<ARDOUR::MidiRegion> region = midi_region_named(session,
			track, 0, &name);
		if (!midi || !region || !region->playlist()) {
			fprintf(stderr, "engine: midi refused %s\n", track);
			return false;
		}
		std::shared_ptr<ARDOUR::MidiSource> source
			= session->create_midi_source_by_stealing_name(midi);
		if (!source) {
			fprintf(stderr, "engine: midi refused %s\n", track);
			return false;
		}
		std::shared_ptr<ARDOUR::MidiRegion> copy = region->clone(source);
		if (!copy) {
			fprintf(stderr, "engine: midi refused %s\n", track);
			return false;
		}
		copy->set_whole_file(false);
		region->playlist()->replace_region(region, copy, region->position());
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: midi unlink %s\n", copy->name().c_str());
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: midi failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: midi failed\n");
		return false;
	}
}

bool
engine_midi_deinterlace(const char* track)
{
	if (!engine_ok() || track == NULL)
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		Temporal::TempoMap::fetch();
		std::shared_ptr<ARDOUR::Route> route = route_named(session, track);
		std::shared_ptr<ARDOUR::MidiTrack> midi
			= std::dynamic_pointer_cast<ARDOUR::MidiTrack>(route);
		std::string name;
		std::shared_ptr<ARDOUR::MidiRegion> region = midi_region_named(session,
			track, 0, &name);
		std::shared_ptr<ARDOUR::MidiModel> model = region ? region->model()
			: std::shared_ptr<ARDOUR::MidiModel>();
		if (!midi || !model || !region->playlist()) {
			fprintf(stderr, "engine: midi refused %s\n", track);
			return false;
		}
		bool seen[16];
		memset(seen, 0, sizeof(seen));
		int channels = 0;
		for (auto const& note : model->notes()) {
			if (!note)
				continue;
			int channel = (int)note->channel();
			if (channel < 0 || channel > 15 || seen[channel])
				continue;
			seen[channel] = true;
			channels++;
		}
		if (channels <= 1) {
			fprintf(stderr, "engine: midi deinterlace %s channels 1\n", name.c_str());
			return true;
		}
		int keep = 0;
		for (int i = 0; i < 16; i++) {
			if (seen[i]) {
				keep = i;
				break;
			}
		}
		std::shared_ptr<ARDOUR::Playlist> playlist = region->playlist();
		Temporal::timepos_t position = region->position();
		int made = 0;
		for (int channel = 0; channel < 16; channel++) {
			if (!seen[channel] || channel == keep)
				continue;
			std::shared_ptr<ARDOUR::MidiSource> source
				= session->create_midi_source_by_stealing_name(midi);
			if (!source)
				continue;
			std::shared_ptr<ARDOUR::MidiRegion> copy = region->clone(source);
			if (!copy || !copy->model())
				continue;
			drop_other_channels(copy->model(), channel);
			copy->set_whole_file(false);
			// auto_partition records an undo command and would split the
			// region we are about to keep. Stack the channel copy instead.
			playlist->add_region(copy, position, 1.0f, false);
			made++;
		}
		drop_other_channels(model, keep);
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: midi deinterlace %s channels %d\n",
			name.c_str(), channels);
		(void)made;
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: midi failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: midi failed\n");
		return false;
	}
}

bool
engine_rename_region(const char* id, const char* name)
{
	if (!engine_ok() || name == NULL || name[0] == '\0') {
		fprintf(stderr, "engine: rename refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	if (session == NULL || !region) {
		fprintf(stderr, "engine: rename refused\n");
		return false;
	}
	ensure_pool();
	try {
		region->set_name(name);
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: rename %s\n", region->name().c_str());
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: rename failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: rename failed\n");
		return false;
	}
}

bool
engine_group_regions(const char* track, int on)
{
	if (!engine_ok() || track == NULL || track[0] == '\0') {
		fprintf(stderr, "engine: group refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Route> route = session ? route_named(session, track)
		: std::shared_ptr<ARDOUR::Route>();
	std::shared_ptr<ARDOUR::Track> held
		= std::dynamic_pointer_cast<ARDOUR::Track>(route);
	if (session == NULL || !held || !held->playlist()) {
		fprintf(stderr, "engine: group refused\n");
		return false;
	}
	ensure_pool();
	try {
		std::shared_ptr<ARDOUR::RegionList> listed = held->playlist()->region_list();
		std::vector<std::shared_ptr<ARDOUR::Region> > regions;
		if (listed) {
			for (auto const& region : *listed) {
				if (!region || region->whole_file())
					continue;
				regions.push_back(region);
			}
		}
		if (regions.empty()) {
			fprintf(stderr, "engine: group refused\n");
			return false;
		}
		if (on) {
			static uint64_t nextGroup = 2;
			uint64_t id = nextGroup;
			nextGroup += 2;
			uint64_t stored = id;
			for (size_t i = 0; i < regions.size(); i++) {
				regions[i]->set_region_group(id, true);
				stored = regions[i]->region_group();
			}
			fprintf(stderr, "engine: group %llu %d\n",
				(unsigned long long)stored, (int)regions.size());
		} else {
			for (size_t i = 0; i < regions.size(); i++)
				regions[i]->unset_region_group(true);
			fprintf(stderr, "engine: ungroup %d\n", (int)regions.size());
		}
		collect_arrangement(session, gRate);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: group failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: group failed\n");
		return false;
	}
}

bool
engine_align_sync(const char* id, double beat)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: align refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	if (session == NULL || !region) {
		fprintf(stderr, "engine: align refused\n");
		return false;
	}
	ensure_pool();
	// Moving a region emits RangesMoved. Automation-follows-regions then
	// records an undo command, which asserts unless a transaction is open.
	session->begin_reversible_command("align");
	try {
		Temporal::TempoMap::fetch();
		Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
		ARDOUR::samplepos_t head = beat_samples(map, beat);
		ARDOUR::samplepos_t anchor = region->position_sample();
		const char* how = "fallback";
		if (region->sync_marked()) {
			anchor = region->sync_position().samples();
			how = "sync";
		}
		int64_t next = (int64_t)region->position_sample()
			+ ((int64_t)head - (int64_t)anchor);
		if (next < 0)
			next = 0;
		region->clear_changes();
		region->set_position(Temporal::timepos_t((ARDOUR::samplepos_t)next));
		session->add_command(new PBD::StatefulDiffCommand(region));
		session->commit_reversible_command();
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: align %s %s\n", how, region->name().c_str());
		return true;
	} catch (const std::exception& error) {
		session->abort_reversible_command();
		fprintf(stderr, "engine: align failed %s\n", error.what());
		return false;
	} catch (...) {
		session->abort_reversible_command();
		fprintf(stderr, "engine: align failed\n");
		return false;
	}
}

bool
engine_set_fades(const char* id, double beats)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: fade refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	std::shared_ptr<ARDOUR::AudioRegion> audio
		= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
	if (session == NULL || !audio) {
		fprintf(stderr, "engine: fade refused\n");
		return false;
	}
	if (beats < 0.05)
		beats = 0.25;
	ensure_pool();
	try {
		Temporal::TempoMap::fetch();
		Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
		ARDOUR::samplecnt_t length = beat_span(map, beats);
		if (length < 64)
			length = 64;
		ARDOUR::samplecnt_t room = audio->length_samples() / 4;
		if (room > 64 && length > room)
			length = room;
		audio->set_fade_in_length(length);
		audio->set_fade_out_length(length);
		audio->set_fade_in_active(true);
		audio->set_fade_out_active(true);
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: fade %s %lld\n", audio->name().c_str(),
			(long long)length);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: fade failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: fade failed\n");
		return false;
	}
}

bool
engine_split_transients(const char* id)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: transients refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	std::shared_ptr<ARDOUR::AudioRegion> audio
		= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
	if (session == NULL || !audio || !audio->playlist()) {
		fprintf(stderr, "engine: transients refused\n");
		return false;
	}
	ensure_pool();
	try {
		Temporal::TempoMap::fetch();
		ARDOUR::AnalysisFeatureList features;
		audio->get_transients(features);
		ARDOUR::samplepos_t start = audio->position_sample();
		ARDOUR::samplepos_t end = start + audio->length_samples();
		ARDOUR::samplepos_t edge = 64;
		std::vector<ARDOUR::samplepos_t> cuts;
		for (auto sample : features) {
			if (sample <= start + edge || sample >= end - edge)
				continue;
			cuts.push_back(sample);
		}
		std::sort(cuts.begin(), cuts.end());
		if (cuts.size() > 8)
			cuts.resize(8);
		std::shared_ptr<ARDOUR::Playlist> playlist = audio->playlist();
		for (int i = (int)cuts.size() - 1; i >= 0; i--)
			playlist->split(Temporal::timepos_t(cuts[(size_t)i]));
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: transients %d split %d\n",
			(int)features.size(), (int)cuts.size());
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: transients failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: transients failed\n");
		return false;
	}
}

bool
engine_make_mono(const char* id)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: mono refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	std::shared_ptr<ARDOUR::AudioRegion> audio
		= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
	if (session == NULL || !audio || !audio->playlist()) {
		fprintf(stderr, "engine: mono refused\n");
		return false;
	}
	ensure_pool();
	try {
		Temporal::TempoMap::fetch();
		std::vector<std::shared_ptr<ARDOUR::Region> > pieces;
		audio->separate_by_channel(pieces);
		if (pieces.size() < 2) {
			fprintf(stderr, "engine: mono refused %s\n", audio->name().c_str());
			return false;
		}
		std::shared_ptr<ARDOUR::Playlist> playlist = audio->playlist();
		Temporal::timepos_t position = audio->position();
		std::string name = audio->name();
		playlist->remove_region(region);
		int added = 0;
		for (size_t i = 0; i < pieces.size(); i++) {
			if (!pieces[i])
				continue;
			pieces[i]->set_whole_file(false);
			playlist->add_region(pieces[i], position);
			added++;
		}
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: mono %s %d\n", name.c_str(), added);
		return added > 0;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: mono failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: mono failed\n");
		return false;
	}
}

bool
engine_tab_transient(const char* id, double fromBeat, int direction, double* outBeat)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: transient refused\n");
		return false;
	}
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	if (!region || !region->playlist()) {
		fprintf(stderr, "engine: transient refused\n");
		return false;
	}
	ensure_pool();
	try {
		Temporal::TempoMap::fetch();
		Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
		ARDOUR::samplepos_t from = beat_samples(map, fromBeat);
		int dir = direction < 0 ? -1 : 1;
		ARDOUR::samplepos_t next = region->playlist()->find_next_transient(
			Temporal::timepos_t(from), dir);
		if (next < 0) {
			fprintf(stderr, "engine: transient none\n");
			return false;
		}
		double beat = beats_at_sample(next);
		if (outBeat != NULL)
			*outBeat = beat;
		fprintf(stderr, "engine: transient %.2f\n", beat);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: transient failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: transient failed\n");
		return false;
	}
}

bool
engine_place_transient(const char* id, double beat)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: transient refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	std::shared_ptr<ARDOUR::AudioRegion> audio
		= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
	if (session == NULL || !audio) {
		fprintf(stderr, "engine: transient refused\n");
		return false;
	}
	ensure_pool();
	try {
		Temporal::TempoMap::fetch();
		Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
		audio->add_transient(beat_samples(map, beat));
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: transient placed %.2f\n", beat);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: transient failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: transient failed\n");
		return false;
	}
}

bool
engine_session_mark(int which, double beat)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: session range refused\n");
		return false;
	}
	if (beat < 0)
		beat = 0;
	ARDOUR::Session* session = ready_session();
	if (session == NULL) {
		fprintf(stderr, "engine: session range refused\n");
		return false;
	}
	ensure_pool();
	try {
		Temporal::TempoMap::fetch();
		Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
		ARDOUR::samplepos_t start = session->current_start_sample();
		ARDOUR::samplepos_t end = session->current_end_sample();
		ARDOUR::samplepos_t at = beat_samples(map, beat);
		if (which == 0)
			start = at;
		else
			end = at;
		if (end <= start) {
			fprintf(stderr, "engine: session range refused\n");
			return false;
		}
		session->set_session_extents(Temporal::timepos_t(start),
			Temporal::timepos_t(end));
		fprintf(stderr, "engine: session range %.2f %.2f\n",
			beats_at_sample(start), beats_at_sample(end));
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: session range failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: session range failed\n");
		return false;
	}
}

bool
engine_report_sources()
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: unused refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	if (session == NULL) {
		fprintf(stderr, "engine: unused refused\n");
		return false;
	}
	int total = 0;
	int unused = 0;
	session->foreach_source([&](std::shared_ptr<ARDOUR::Source> source) {
		if (!source)
			return;
		total++;
		if (!source->used())
			unused++;
	});
	fprintf(stderr, "engine: unused %d of %d\n", unused, total);
	return true;
}

bool
engine_report_regions()
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: unused regions refused\n");
		return false;
	}
	const ARDOUR::RegionFactory::RegionMap& regions = ARDOUR::RegionFactory::regions();
	int total = 0;
	int loose = 0;
	for (auto const& item : regions) {
		if (!item.second)
			continue;
		total++;
		if (!item.second->playlist())
			loose++;
	}
	fprintf(stderr, "engine: unused regions %d of %d, kept\n", loose, total);
	return true;
}

bool
engine_report_wastebasket()
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: wastebasket refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	if (session == NULL) {
		fprintf(stderr, "engine: wastebasket refused\n");
		return false;
	}
	int files = count_dir_files(session->session_directory().dead_path());
	fprintf(stderr, "engine: wastebasket %d files, kept\n", files);
	return true;
}

bool
engine_rebuild_peaks(const char* id)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: peaks refused\n");
		return false;
	}
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	std::shared_ptr<ARDOUR::AudioRegion> audio
		= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
	if (!audio) {
		fprintf(stderr, "engine: peaks refused\n");
		return false;
	}
	try {
		std::shared_ptr<ARDOUR::AudioSource> source = audio->audio_source(0);
		std::shared_ptr<ARDOUR::AudioFileSource> file
			= std::dynamic_pointer_cast<ARDOUR::AudioFileSource>(source);
		if (!file) {
			fprintf(stderr, "engine: peaks refused\n");
			return false;
		}
		int built = file->setup_peakfile();
		fprintf(stderr, "engine: peaks %s %d\n", audio->name().c_str(), built);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: peaks failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: peaks failed\n");
		return false;
	}
}

bool
engine_auto_add(const char* track, int kind, float beat, float value,
	int slot, int param)
{
	if (!engine_ok() || track == NULL || kind < 0 || kind > 2)
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	std::shared_ptr<ARDOUR::Route> route = route_named(session, track);
	if (!route)
		return false;
	if (kind == 2) {
		PlugLane plug;
		if (slot < 0 || slot > 3)
			slot = 0;
		if (param < 0 || param > 2)
			param = 0;
		if (!plugin_lane(route, slot, param, &plug, true)) {
			fprintf(stderr, "engine: auto refused, plugin\n");
			return false;
		}
		float norm = value;
		if (norm < 0.f)
			norm = 0.f;
		if (norm > 1.f)
			norm = 1.f;
		Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
		if (!map)
			return false;
		double stored = plug.desc.from_interface(norm);
		plug.control->alist()->add(Temporal::timepos_t(beat_samples(map, beat)),
			stored, false, false);
		if ((int)plug.control->alist()->size() >= 2)
			plug.control->set_automation_state(ARDOUR::Play);
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: auto add %s %d %.2f\n", track, kind, value);
		return true;
	}
	std::shared_ptr<ARDOUR::AutomationControl> control = kind == 0
		? route->gain_control() : route->pan_azimuth_control();
	if (!control || !control->alist())
		return false;
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (!map)
		return false;
	double stored = value;
	if (kind == 0)
		stored = gain_from_fader(value);
	else
		stored = ((double)value + 1.0) / 2.0;
	control->alist()->add(Temporal::timepos_t(beat_samples(map, beat)), stored,
		false, false);
	if ((int)control->alist()->size() >= 2)
		control->set_automation_state(ARDOUR::Play);
	collect_arrangement(session, gRate);
	fprintf(stderr, "engine: auto add %s %d %.2f\n", track, kind, value);
	return true;
}

static std::string
export_leaf(const std::string& text)
{
	std::string out;
	for (size_t i = 0; i < text.size() && out.size() < 48; i++) {
		char c = text[i];
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || c == '-' || c == '_')
			out.push_back(c);
		else if (c == ' ')
			out.push_back('_');
	}
	if (out.empty())
		out = "mix";
	return out;
}

struct MixPiece {
	SNDFILE*	file[2];
	int			channels;
	int64_t		start;
	int64_t		offset;
	int64_t		length;
	float		scale;
};

static void
close_pieces(std::vector<MixPiece>& pieces)
{
	for (size_t i = 0; i < pieces.size(); i++) {
		for (int c = 0; c < 2; c++) {
			if (pieces[i].file[c] != NULL)
				sf_close(pieces[i].file[c]);
		}
	}
}

static bool
write_mix(const std::vector<MixPiece>& pieces, const std::string& path,
	int64_t frames, int rate)
{
	SF_INFO info;
	memset(&info, 0, sizeof(info));
	info.samplerate = rate > 0 ? rate : 48000;
	info.channels = 2;
	info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
	SNDFILE* out = sf_open(path.c_str(), SFM_WRITE, &info);
	if (out == NULL) {
		fprintf(stderr, "engine: export failed %s\n", path.c_str());
		return false;
	}
	const int chunk = 16384;
	std::vector<float> left((size_t)chunk);
	std::vector<float> right((size_t)chunk);
	std::vector<float> readBuf((size_t)chunk * 2);
	std::vector<float> interleaved((size_t)chunk * 2);
	for (int64_t pos = 0; pos < frames; pos += chunk) {
		int n = chunk;
		if (pos + n > frames)
			n = (int)(frames - pos);
		std::fill(left.begin(), left.begin() + n, 0.f);
		std::fill(right.begin(), right.begin() + n, 0.f);
		for (size_t p = 0; p < pieces.size(); p++) {
			const MixPiece& piece = pieces[p];
			if (piece.file[0] == NULL)
				continue;
			if (pos + n <= piece.start || pos >= piece.start + piece.length)
				continue;
			int64_t from = pos > piece.start ? pos : piece.start;
			int64_t to = pos + n;
			if (to > piece.start + piece.length)
				to = piece.start + piece.length;
			int64_t skip = from - pos;
			int count = (int)(to - from);
			sf_count_t at = (sf_count_t)(piece.offset + (from - piece.start));
			if (sf_seek(piece.file[0], at, SEEK_SET) < 0)
				continue;
			sf_count_t got = sf_readf_float(piece.file[0], readBuf.data(), count);
			for (sf_count_t i = 0; i < got; i++) {
				float sample = readBuf[(size_t)i] * piece.scale;
				left[(size_t)(skip + i)] += sample;
				if (piece.channels < 2)
					right[(size_t)(skip + i)] += sample;
			}
			if (piece.channels > 1 && piece.file[1] != NULL) {
				if (sf_seek(piece.file[1], at, SEEK_SET) < 0)
					continue;
				got = sf_readf_float(piece.file[1], readBuf.data(), count);
				for (sf_count_t i = 0; i < got; i++)
					right[(size_t)(skip + i)] += readBuf[(size_t)i] * piece.scale;
			}
		}
		for (int i = 0; i < n; i++) {
			interleaved[(size_t)i * 2] = left[(size_t)i];
			interleaved[(size_t)i * 2 + 1] = right[(size_t)i];
		}
		sf_writef_float(out, interleaved.data(), n);
	}
	sf_close(out);
	fprintf(stderr, "engine: export %s\n", path.c_str());
	return true;
}

bool
engine_export(int mode, const char* name, char* path_out, int path_size)
{
	if (path_out != NULL && path_size > 0)
		path_out[0] = '\0';
	if (!engine_ok())
		return false;
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	std::string dir = session->session_directory().export_path();
	if (dir.empty() || g_mkdir_with_parents(dir.c_str(), 0755) != 0) {
		fprintf(stderr, "engine: export failed\n");
		return false;
	}
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (!map)
		return false;
	int64_t cap = (int64_t)gRate * 180;
	if (cap < 1)
		cap = 48000 * 180;
	struct Group {
		std::string name;
		std::vector<MixPiece> pieces;
		int64_t frames;
	};
	std::vector<Group> groups;
	try {
		std::shared_ptr<ARDOUR::RouteList const> routes = session->get_routes();
		if (!routes)
			return false;
		for (auto const& route : *routes) {
			if (!route || route->is_master() || route->is_monitor()
				|| route->is_auditioner())
				continue;
			std::shared_ptr<ARDOUR::Track> track
				= std::dynamic_pointer_cast<ARDOUR::Track>(route);
			if (!track || track->data_type() != ARDOUR::DataType::AUDIO)
				continue;
			std::shared_ptr<ARDOUR::Playlist> playlist = track->playlist();
			if (!playlist)
				continue;
			std::shared_ptr<ARDOUR::RegionList> listed = playlist->region_list();
			if (!listed)
				continue;
			Group group;
			group.name = route->name();
			group.frames = 0;
			for (auto const& region : *listed) {
				if (!region || region->whole_file() || region->muted())
					continue;
				std::shared_ptr<ARDOUR::AudioRegion> audio
					= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
				if (!audio)
					continue;
				MixPiece piece;
				memset(&piece, 0, sizeof(piece));
				piece.start = audio->position().samples();
				piece.offset = audio->start().samples();
				piece.length = audio->length().samples();
				piece.scale = audio->scale_amplitude();
				const ARDOUR::SourceList& sources = audio->sources();
				int opened = 0;
				for (size_t c = 0; c < sources.size() && opened < 2; c++) {
					std::shared_ptr<ARDOUR::FileSource> file
						= std::dynamic_pointer_cast<ARDOUR::FileSource>(sources[c]);
					if (!file)
						continue;
					SF_INFO info;
					memset(&info, 0, sizeof(info));
					piece.file[opened] = sf_open(file->path().c_str(), SFM_READ, &info);
					if (piece.file[opened] != NULL)
						opened++;
				}
				piece.channels = opened;
				if (opened < 1)
					continue;
				if (piece.start + piece.length > group.frames)
					group.frames = piece.start + piece.length;
				group.pieces.push_back(piece);
			}
			if (!group.pieces.empty())
				groups.push_back(group);
		}
	} catch (const std::exception& error) {
		for (size_t i = 0; i < groups.size(); i++)
			close_pieces(groups[i].pieces);
		fprintf(stderr, "engine: export failed %s\n", error.what());
		return false;
	}
	if (groups.empty()) {
		fprintf(stderr, "engine: export failed\n");
		return false;
	}
	bool wrote = false;
	std::string first;
	if (mode == 2) {
		for (size_t i = 0; i < groups.size(); i++) {
			int64_t frames = groups[i].frames;
			if (frames > cap)
				frames = cap;
			std::string path = dir + "/" + export_leaf(groups[i].name) + ".wav";
			if (write_mix(groups[i].pieces, path, frames, gRate)) {
				if (first.empty())
					first = path;
				wrote = true;
			}
		}
	} else {
		Group mix;
		mix.frames = 0;
		for (size_t i = 0; i < groups.size(); i++) {
			mix.pieces.insert(mix.pieces.end(), groups[i].pieces.begin(),
				groups[i].pieces.end());
			if (groups[i].frames > mix.frames)
				mix.frames = groups[i].frames;
			groups[i].pieces.clear();
		}
		int64_t frames = mix.frames;
		if (frames > cap)
			frames = cap;
		std::string leaf = session->name() + "-mix";
		if (mode == 1 && name != NULL && name[0] != '\0')
			leaf = name;
		std::string path = dir + "/" + export_leaf(leaf) + ".wav";
		wrote = write_mix(mix.pieces, path, frames, gRate);
		if (wrote)
			first = path;
		close_pieces(mix.pieces);
	}
	for (size_t i = 0; i < groups.size(); i++)
		close_pieces(groups[i].pieces);
	if (path_out != NULL && path_size > 0)
		snprintf(path_out, (size_t)path_size, "%s", first.c_str());
	return wrote;
}

struct HeldPcm {
	std::vector<float> ch[2];
	int channels;
	int rate;
	int64_t offset;
	int64_t position;
	int frames;
	std::string track;
	std::shared_ptr<ARDOUR::Region> region;
};

static bool
hold_region(const char* id, HeldPcm* out, int maxFrames)
{
	out->ch[0].clear();
	out->ch[1].clear();
	out->channels = 0;
	out->rate = 0;
	out->offset = 0;
	out->position = 0;
	out->frames = 0;
	out->track.clear();
	out->region.reset();
	std::shared_ptr<ARDOUR::Region> region
		= ARDOUR::RegionFactory::region_by_id(PBD::ID(id));
	std::shared_ptr<ARDOUR::AudioRegion> audio
		= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
	if (!audio) {
		fprintf(stderr, "engine: region missing\n");
		return false;
	}
	out->region = region;
	out->offset = audio->start().samples();
	out->position = audio->position().samples();
	int64_t length = audio->length().samples();
	if (length < 1)
		return false;
	if (maxFrames > 0 && length > maxFrames)
		length = maxFrames;
	const ARDOUR::SourceList& sources = audio->sources();
	int opened = 0;
	SNDFILE* files[2] = { NULL, NULL };
	for (size_t c = 0; c < sources.size() && opened < 2; c++) {
		std::shared_ptr<ARDOUR::FileSource> file
			= std::dynamic_pointer_cast<ARDOUR::FileSource>(sources[c]);
		if (!file)
			continue;
		SF_INFO info;
		memset(&info, 0, sizeof(info));
		files[opened] = sf_open(file->path().c_str(), SFM_READ, &info);
		if (files[opened] == NULL)
			continue;
		if (opened == 0 && info.samplerate > 0)
			out->rate = info.samplerate;
		out->ch[opened].resize((size_t)length);
		sf_seek(files[opened], (sf_count_t)out->offset, SEEK_SET);
		sf_count_t got = sf_readf_float(files[opened], out->ch[opened].data(),
			(sf_count_t)length);
		if (got < length)
			out->ch[opened].resize((size_t)got);
		opened++;
	}
	for (int c = 0; c < 2; c++) {
		if (files[c] != NULL)
			sf_close(files[c]);
	}
	if (opened < 1 || out->ch[0].empty())
		return false;
	out->channels = opened;
	out->frames = (int)out->ch[0].size();
	if (opened > 1 && (int)out->ch[1].size() < out->frames)
		out->frames = (int)out->ch[1].size();
	std::shared_ptr<ARDOUR::Playlist> playlist = region->playlist();
	ARDOUR::Session* session = ready_session();
	if (session != NULL && playlist) {
		std::shared_ptr<ARDOUR::RouteList const> routes = session->get_routes();
		if (routes) {
			for (auto const& route : *routes) {
				std::shared_ptr<ARDOUR::Track> track
					= std::dynamic_pointer_cast<ARDOUR::Track>(route);
				if (track && track->playlist() == playlist)
					out->track = route->name();
			}
		}
	}
	return !out->track.empty();
}

static bool
write_held(const HeldPcm& pcm, const std::string& path)
{
	SF_INFO info;
	memset(&info, 0, sizeof(info));
	info.samplerate = pcm.rate > 0 ? pcm.rate : gRate;
	info.channels = pcm.channels > 1 ? 2 : 1;
	info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
	SNDFILE* out = sf_open(path.c_str(), SFM_WRITE, &info);
	if (out == NULL)
		return false;
	std::vector<float> frame((size_t)info.channels);
	for (int i = 0; i < pcm.frames; i++) {
		frame[0] = pcm.ch[0][(size_t)i];
		if (info.channels > 1)
			frame[1] = pcm.ch[1][(size_t)i];
		sf_writef_float(out, frame.data(), 1);
	}
	sf_close(out);
	return true;
}

static bool
pitch_held(HeldPcm* pcm, float semitones)
{
	if (fabsf(semitones) < 0.01f)
		return true;
	double scale = pow(2.0, (double)semitones / 12.0);
	unsigned channels = pcm->channels > 1 ? 2 : 1;
	RubberBandState rb = rubberband_new((unsigned)(pcm->rate > 0 ? pcm->rate : gRate),
		channels,
		RubberBandOptionProcessOffline | RubberBandOptionPitchHighConsistency
			| RubberBandOptionThreadingNever,
		1.0, scale);
	if (rb == NULL)
		return false;
	const unsigned block = 1024;
	int pos = 0;
	while (pos < pcm->frames) {
		unsigned n = block;
		if (pos + (int)n > pcm->frames)
			n = (unsigned)(pcm->frames - pos);
		float* in[2];
		in[0] = pcm->ch[0].data() + pos;
		in[1] = channels > 1 ? pcm->ch[1].data() + pos : in[0];
		rubberband_study(rb, in, n, pos + (int)n >= pcm->frames ? 1 : 0);
		pos += (int)n;
	}
	std::vector<float> shifted[2];
	pos = 0;
	while (pos < pcm->frames) {
		unsigned n = block;
		if (pos + (int)n > pcm->frames)
			n = (unsigned)(pcm->frames - pos);
		float* in[2];
		in[0] = pcm->ch[0].data() + pos;
		in[1] = channels > 1 ? pcm->ch[1].data() + pos : in[0];
		rubberband_process(rb, in, n, pos + (int)n >= pcm->frames ? 1 : 0);
		pos += (int)n;
		int avail = 0;
		while ((avail = rubberband_available(rb)) > 0) {
			unsigned take = (unsigned)avail;
			if (take > 4096)
				take = 4096;
			float buf[2][4096];
			float* outp[2] = { buf[0], buf[1] };
			unsigned got = rubberband_retrieve(rb, outp, take);
			shifted[0].insert(shifted[0].end(), buf[0], buf[0] + got);
			if (channels > 1)
				shifted[1].insert(shifted[1].end(), buf[1], buf[1] + got);
		}
	}
	rubberband_delete(rb);
	if (shifted[0].empty())
		return false;
	pcm->ch[0].swap(shifted[0]);
	if (channels > 1)
		pcm->ch[1].swap(shifted[1]);
	pcm->frames = (int)pcm->ch[0].size();
	return true;
}

bool
engine_render_region(const char* id, float semitones, int reverse, EnginePlacement* out)
{
	if (out != NULL)
		memset(out, 0, sizeof(*out));
	if (id == NULL || id[0] == '\0' || out == NULL || !engine_ok())
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	HeldPcm pcm;
	if (!hold_region(id, &pcm, 8000000))
		return false;
	if (reverse) {
		std::reverse(pcm.ch[0].begin(), pcm.ch[0].begin() + pcm.frames);
		if (pcm.channels > 1)
			std::reverse(pcm.ch[1].begin(), pcm.ch[1].begin() + pcm.frames);
	}
	if (!reverse && fabsf(semitones) < 0.01f)
		semitones = 1.f;
	if (fabsf(semitones) >= 0.01f && !pitch_held(&pcm, semitones)) {
		fprintf(stderr, "engine: pitch failed\n");
		return false;
	}
	static int serial = 0;
	serial++;
	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/render-%d.wav", kTmp, serial);
	if (!write_held(pcm, path))
		return false;
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	double beat = 0;
	if (map)
		beat = Temporal::DoubleableBeats(map->quarters_at_sample(pcm.position)).to_double();
	std::shared_ptr<ARDOUR::Region> old = pcm.region;
	std::shared_ptr<ARDOUR::Playlist> playlist = old ? old->playlist()
		: std::shared_ptr<ARDOUR::Playlist>();
	if (!engine_import_file(path, pcm.track.c_str(), beat, out))
		return false;
	if (playlist && old)
		playlist->remove_region(old);
	collect_arrangement(session, gRate);
	fprintf(stderr, "engine: render %s %s%s\n", pcm.track.c_str(),
		reverse ? "reverse" : "pitch", reverse ? "" : "");
	if (!reverse)
		fprintf(stderr, "engine: pitch %+.1f\n", semitones);
	return true;
}

bool
engine_strip_silence(const char* id)
{
	if (id == NULL || id[0] == '\0' || !engine_ok())
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	HeldPcm pcm;
	if (!hold_region(id, &pcm, 8000000))
		return false;
	const float gate = 0.001f;
	int first = 0;
	int last = pcm.frames - 1;
	bool heard = false;
	for (int i = 0; i < pcm.frames; i++) {
		float peak = fabsf(pcm.ch[0][(size_t)i]);
		if (pcm.channels > 1 && fabsf(pcm.ch[1][(size_t)i]) > peak)
			peak = fabsf(pcm.ch[1][(size_t)i]);
		if (peak >= gate) {
			if (!heard)
				first = i;
			last = i;
			heard = true;
		}
	}
	if (!heard)
		return false;
	int64_t lead = first;
	int64_t trail = (int64_t)pcm.frames - 1 - last;
	if (lead + trail < 64) {
		fprintf(stderr, "engine: strip %s tight\n", pcm.region->name().c_str());
		return true;
	}
	try {
		Temporal::TempoMap::fetch();
		ARDOUR::samplecnt_t cur = pcm.region->length().samples();
		ARDOUR::samplecnt_t kept = cur - lead - trail;
		if (kept < 1)
			kept = 1;
		if (trail > 0)
			pcm.region->set_length(Temporal::timecnt_t(cur - trail));
		if (lead > 0)
			pcm.region->set_start(Temporal::timepos_t(pcm.offset + lead));
		pcm.region->set_length(Temporal::timecnt_t(kept));
		pcm.region->set_position(Temporal::timepos_t(pcm.position + lead));
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: strip %s %lld\n", pcm.region->name().c_str(),
			(long long)lead);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: strip failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: strip failed\n");
		return false;
	}
}

bool
engine_loudness(const char* id, float* lufs, float* peak_hz)
{
	if (lufs != NULL)
		*lufs = -200.f;
	if (peak_hz != NULL)
		*peak_hz = 0.f;
	if (id == NULL || lufs == NULL || peak_hz == NULL || !engine_ok())
		return false;
	int cap = gRate > 0 ? gRate * 30 : 48000 * 30;
	HeldPcm pcm;
	if (!hold_region(id, &pcm, cap))
		return false;
	int rate = pcm.rate > 0 ? pcm.rate : gRate;
	uint32_t channels = pcm.channels > 1 ? 2 : 1;
	ARDOUR::LUFSMeter meter((double)rate, channels);
	meter.integrate(true);
	const int hop = 4096;
	for (int pos = 0; pos < pcm.frames; pos += hop) {
		int n = hop;
		if (pos + n > pcm.frames)
			n = pcm.frames - pos;
		const float* ptrs[2];
		ptrs[0] = pcm.ch[0].data() + pos;
		ptrs[1] = channels > 1 ? pcm.ch[1].data() + pos : ptrs[0];
		meter.run(ptrs, (uint32_t)n);
	}
	*lufs = meter.integrated_loudness();
	int n = pcm.frames < 1024 ? pcm.frames : 1024;
	double best = 0;
	int bin = 1;
	if (n > 8) {
		for (int k = 1; k < n / 2; k++) {
			double re = 0;
			double im = 0;
			for (int i = 0; i < n; i++) {
				double window = 0.5 - 0.5 * cos((2.0 * kPi * i) / n);
				double sample = pcm.ch[0][(size_t)i] * window;
				double angle = (2.0 * kPi * k * i) / n;
				re += sample * cos(angle);
				im -= sample * sin(angle);
			}
			double mag = re * re + im * im;
			if (mag > best) {
				best = mag;
				bin = k;
			}
		}
	}
	*peak_hz = (float)bin * (float)rate / (float)(n > 0 ? n : 1);
	fprintf(stderr, "engine: loudness %.2f LUFS peak %.1f Hz\n", *lufs, *peak_hz);
	return std::isfinite(*lufs);
}

bool
engine_click_toggle()
{
	if (ARDOUR::Config == NULL)
		return false;
	bool on = !ARDOUR::Config->get_clicking();
	ARDOUR::Config->set_clicking(on);
	fprintf(stderr, "engine: click %d\n", on ? 1 : 0);
	return on;
}

bool
engine_set_punch(double start_beat, double end_beat, int on)
{
	if (!engine_ok())
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		if (!on) {
			session->config.set_punch_in(false);
			session->config.set_punch_out(false);
			if (session->locations() != NULL) {
				ARDOUR::Location* punch
					= session->locations()->auto_punch_location();
				if (punch != NULL)
					session->locations()->remove(punch);
			}
			fprintf(stderr, "engine: punch off\n");
			return true;
		}
		if (end_beat < start_beat) {
			double swap = start_beat;
			start_beat = end_beat;
			end_beat = swap;
		}
		if (end_beat <= start_beat)
			end_beat = start_beat + 1.0;
		Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
		if (!map)
			return false;
		Temporal::timepos_t start(beat_samples(map, start_beat));
		Temporal::timepos_t end(beat_samples(map, end_beat));
		ARDOUR::Location* punch = session->locations()
			? session->locations()->auto_punch_location() : NULL;
		if (punch != NULL)
			punch->set(start, end);
		else if (session->locations() != NULL) {
			punch = new ARDOUR::Location(*session, start, end, "punch",
				ARDOUR::Location::IsAutoPunch);
			session->locations()->add(punch, false);
			session->set_auto_punch_location(punch);
		}
		session->config.set_punch_in(true);
		session->config.set_punch_out(true);
		fprintf(stderr, "engine: punch %.2f %.2f\n", start_beat, end_beat);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: punch failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: punch failed\n");
		return false;
	}
}

// User marks only. The session range, punch, and loop are not marks.
static bool
location_is_user_mark(const ARDOUR::Location* loc)
{
	return loc != NULL && loc->is_mark() && !loc->is_hidden()
		&& !loc->is_session_range();
}

static void
sorted_marks(ARDOUR::Session* session, std::vector<ARDOUR::Location*>* out)
{
	out->clear();
	if (session == NULL || session->locations() == NULL)
		return;
	ARDOUR::Locations::LocationList list = session->locations()->list();
	for (ARDOUR::Locations::LocationList::const_iterator it = list.begin();
		it != list.end(); ++it) {
		if (location_is_user_mark(*it))
			out->push_back(*it);
	}
	std::sort(out->begin(), out->end(),
		[](ARDOUR::Location* a, ARDOUR::Location* b) {
			return a->start() < b->start();
		});
}

static void
fill_mark(const ARDOUR::Location* loc, EngineMark* out)
{
	memset(out, 0, sizeof(*out));
	copy_text(out->name, sizeof(out->name), loc->name());
	out->beat = (float)samples_to_beats((double)loc->start_sample());
}

int
engine_mark_count()
{
	if (!engine_ok())
		return 0;
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return 0;
	std::vector<ARDOUR::Location*> marks;
	sorted_marks(session, &marks);
	return (int)marks.size();
}

bool
engine_mark(int index, EngineMark* out)
{
	if (out != NULL)
		memset(out, 0, sizeof(*out));
	if (out == NULL || index < 0 || !engine_ok())
		return false;
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	std::vector<ARDOUR::Location*> marks;
	sorted_marks(session, &marks);
	if (index >= (int)marks.size())
		return false;
	fill_mark(marks[(size_t)index], out);
	return true;
}

bool
engine_add_mark()
{
	if (!engine_ok())
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL || session->locations() == NULL)
		return false;
	ARDOUR::Location* location = NULL;
	bool owned = false;
	try {
		Temporal::TempoMap::fetch();
		Temporal::timepos_t where(session->audible_sample());
		if (session->locations()->mark_at(where,
			Temporal::timecnt_t((ARDOUR::samplepos_t)1),
			ARDOUR::Location::IsMark) != NULL) {
			fprintf(stderr, "engine: mark exists\n");
			return true;
		}
		std::string name;
		if (session->locations()->next_available_name(name, "mark") == 0
			|| name.empty())
			name = "mark";
		location = new ARDOUR::Location(*session, where, where, name,
			ARDOUR::Location::IsMark);
		session->locations()->add(location, false);
		owned = true;
		float beat = (float)samples_to_beats((double)location->start_sample());
		fprintf(stderr, "engine: mark add %s %.2f\n",
			location->name().c_str(), beat);
		return true;
	} catch (const std::exception& error) {
		if (!owned)
			delete location;
		fprintf(stderr, "engine: mark add failed %s\n", error.what());
		return false;
	} catch (...) {
		if (!owned)
			delete location;
		fprintf(stderr, "engine: mark add failed\n");
		return false;
	}
}

int
engine_remove_mark()
{
	if (!engine_ok())
		return 0;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL || session->locations() == NULL)
		return 0;
	try {
		Temporal::TempoMap::fetch();
		ARDOUR::samplepos_t at = session->audible_sample();
		ARDOUR::Locations::LocationList found;
		session->locations()->find_all_between(Temporal::timepos_t(at),
			Temporal::timepos_t(at + (ARDOUR::samplepos_t)1), found,
			ARDOUR::Location::Flags(0));
		int removed = 0;
		for (ARDOUR::Locations::LocationList::iterator it = found.begin();
			it != found.end(); ++it) {
			ARDOUR::Location* loc = *it;
			if (!location_is_user_mark(loc))
				continue;
			std::string name = loc->name();
			float beat = (float)samples_to_beats((double)loc->start_sample());
			session->locations()->remove(loc);
			fprintf(stderr, "engine: mark remove %s %.2f\n", name.c_str(), beat);
			removed++;
		}
		if (removed == 0)
			fprintf(stderr, "engine: mark none\n");
		return removed;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: mark remove failed %s\n", error.what());
		return 0;
	} catch (...) {
		fprintf(stderr, "engine: mark remove failed\n");
		return 0;
	}
}

bool
engine_goto_mark(int number, float* beat_out)
{
	if (beat_out != NULL)
		*beat_out = 0;
	if (number < 1 || !engine_ok())
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		Temporal::TempoMap::fetch();
		std::vector<ARDOUR::Location*> marks;
		sorted_marks(session, &marks);
		if (number > (int)marks.size()) {
			fprintf(stderr, "engine: mark goto refused\n");
			return false;
		}
		ARDOUR::Location* loc = marks[(size_t)(number - 1)];
		float beat = (float)samples_to_beats((double)loc->start_sample());
		session->request_locate(loc->start_sample());
		if (beat_out != NULL)
			*beat_out = beat;
		fprintf(stderr, "engine: mark goto %d %.2f\n", number, beat);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: mark goto failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: mark goto failed\n");
		return false;
	}
}

bool
engine_jump_mark(int direction, float* beat_out)
{
	if (beat_out != NULL)
		*beat_out = 0;
	if (direction == 0 || !engine_ok())
		return false;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL || session->locations() == NULL)
		return false;
	try {
		Temporal::TempoMap::fetch();
		ARDOUR::samplepos_t here = session->transport_sample();
		ARDOUR::Location::Flags none = ARDOUR::Location::Flags(0);
		Temporal::timepos_t pos = direction > 0
			? session->locations()->first_mark_after_flagged(
				Temporal::timepos_t(here + (ARDOUR::samplepos_t)1),
				true, none, none, none)
			: session->locations()->first_mark_before_flagged(
				Temporal::timepos_t(here), true, none, none, none);
		Temporal::timepos_t limit = Temporal::timepos_t::max(pos.time_domain());
		// While rolling, a mark just behind the playhead is skipped so the
		// jump reaches the one before it.
		if (direction < 0 && pos != limit && session->transport_rolling()) {
			ARDOUR::samplecnt_t rate = session->sample_rate();
			if (rate > 1 && (here - pos.samples()) < rate / 2)
				pos = session->locations()->first_mark_before(pos, true);
		}
		if (pos == Temporal::timepos_t::max(pos.time_domain())) {
			fprintf(stderr, "engine: mark jump none\n");
			return false;
		}
		float beat = (float)samples_to_beats((double)pos.samples());
		session->request_locate(pos.samples());
		if (beat_out != NULL)
			*beat_out = beat;
		fprintf(stderr, "engine: mark jump %s %.2f\n",
			direction > 0 ? "next" : "prev", beat);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: mark jump failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: mark jump failed\n");
		return false;
	}
}

bool
engine_play_range(double start_beat, double end_beat)
{
	if (!engine_ok())
		return false;
	if (end_beat < start_beat) {
		double swap = start_beat;
		start_beat = end_beat;
		end_beat = swap;
	}
	if (end_beat <= start_beat)
		end_beat = start_beat + 1.0;
	ensure_pool();
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (!map)
		return false;
	session->request_bounded_roll(beat_samples(map, start_beat),
		beat_samples(map, end_beat));
	fprintf(stderr, "engine: play range %.2f %.2f\n", start_beat, end_beat);
	return true;
}

static void
lua_print(std::string text)
{
	fprintf(stderr, "engine: lua %s\n", text.c_str());
}

bool
engine_lua_routes()
{
	if (!engine_ok())
		return false;
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	try {
		LuaState state(true, true);
		state.Print.connect(sigc::ptr_fun(lua_print));
		state.do_command("function ardour () end");
		ARDOUR::LuaBindings::stddef(state.getState());
		ARDOUR::LuaBindings::common(state.getState());
		ARDOUR::LuaBindings::set_session(state.getState(), session);
		state.do_command("print(Session:name())");
		state.do_command("print(Session:nominal_sample_rate())");
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: lua failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: lua failed\n");
		return false;
	}
}

bool
engine_paint(const char* track, double beat, double beats, EnginePlacement* out)
{
	if (out != NULL)
		memset(out, 0, sizeof(*out));
	if (track == NULL || track[0] == '\0' || out == NULL || !engine_ok())
		return false;
	ARDOUR::Session* session = ready_session();
	if (session == NULL)
		return false;
	std::shared_ptr<ARDOUR::Route> route = route_named(session, track);
	if (!route || route->data_type() != ARDOUR::DataType::AUDIO) {
		fprintf(stderr, "engine: paint refused %s\n", track);
		return false;
	}
	if (beats < 0.25)
		beats = 0.25;
	if (beats > 16)
		beats = 16;
	if (beat < 0)
		beat = 0;
	int rate = gRate > 0 ? gRate : 48000;
	double bpm = gBpm > 1 ? gBpm : 120;
	int frames = (int)(beats * 60.0 / bpm * (double)rate);
	if (frames < rate / 8)
		frames = rate / 8;
	std::vector<float> samples((size_t)frames);
	for (int i = 0; i < frames; i++) {
		float env = 1.f;
		if (i < 256)
			env = (float)i / 256.f;
		else if (i > frames - 256)
			env = (float)(frames - i) / 256.f;
		samples[(size_t)i] = env * 0.2f * sinf((float)(2.0 * kPi * 440.0 * i / rate));
	}
	static int serial = 0;
	serial++;
	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/paint-%d.wav", kTmp, serial);
	SF_INFO info;
	memset(&info, 0, sizeof(info));
	info.samplerate = rate;
	info.channels = 1;
	info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
	SNDFILE* file = sf_open(path, SFM_WRITE, &info);
	if (file == NULL)
		return false;
	sf_writef_float(file, samples.data(), frames);
	sf_close(file);
	if (!engine_import_file(path, track, beat, out))
		return false;
	fprintf(stderr, "engine: paint %s %.2f\n", track, beat);
	return true;
}

static std::shared_ptr<ARDOUR::Track>
audio_track_named(ARDOUR::Session* session, const std::string& name)
{
	std::shared_ptr<ARDOUR::Route> route = route_named(session, name);
	std::shared_ptr<ARDOUR::Track> track
		= std::dynamic_pointer_cast<ARDOUR::Track>(route);
	if (!track || track->data_type() != ARDOUR::DataType::AUDIO)
		return std::shared_ptr<ARDOUR::Track>();
	return track;
}

static std::shared_ptr<ARDOUR::Track>
track_holding(ARDOUR::Session* session, const std::shared_ptr<ARDOUR::Region>& region)
{
	if (session == NULL || !region)
		return std::shared_ptr<ARDOUR::Track>();
	std::shared_ptr<ARDOUR::Playlist> playlist = region->playlist();
	if (!playlist)
		return std::shared_ptr<ARDOUR::Track>();
	std::shared_ptr<ARDOUR::RouteList const> routes = session->get_routes();
	if (!routes)
		return std::shared_ptr<ARDOUR::Track>();
	for (auto const& route : *routes) {
		std::shared_ptr<ARDOUR::Track> track
			= std::dynamic_pointer_cast<ARDOUR::Track>(route);
		if (track && track->playlist() == playlist)
			return track;
	}
	return std::shared_ptr<ARDOUR::Track>();
}

static std::shared_ptr<ARDOUR::Region>
region_id(const char* id)
{
	if (id == NULL || id[0] == '\0')
		return std::shared_ptr<ARDOUR::Region>();
	try {
		return ARDOUR::RegionFactory::region_by_id(PBD::ID(id));
	} catch (...) {
		return std::shared_ptr<ARDOUR::Region>();
	}
}

static bool
beat_span_samples(double start_beat, double end_beat, ARDOUR::samplepos_t* start,
	ARDOUR::samplepos_t* end)
{
	if (start == NULL || end == NULL)
		return false;
	if (end_beat < start_beat) {
		double swap = start_beat;
		start_beat = end_beat;
		end_beat = swap;
	}
	Temporal::TempoMap::fetch();
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (!map)
		return false;
	*start = beat_samples(map, start_beat);
	*end = beat_samples(map, end_beat);
	return *end > *start + 64;
}

static void
cut_span(const std::shared_ptr<ARDOUR::Playlist>& playlist, Temporal::timepos_t const& at,
	Temporal::timecnt_t const& span)
{
	std::list<ARDOUR::TimelineRange> ranges;
	ranges.push_back(ARDOUR::TimelineRange(at, at + span, 0));
	playlist->cut(ranges);
}

static std::shared_ptr<ARDOUR::Region>
bounce_span(const std::shared_ptr<ARDOUR::Track>& track, ARDOUR::samplepos_t start,
	ARDOUR::samplepos_t end, int processing, int replace, const char* name,
	bool prefix)
{
	if (!track || name == NULL)
		return std::shared_ptr<ARDOUR::Region>();
	std::shared_ptr<ARDOUR::Processor> endpoint;
	if (processing) {
		endpoint = track->main_outs();
		std::shared_ptr<ARDOUR::AudioTrack> audio
			= std::dynamic_pointer_cast<ARDOUR::AudioTrack>(track);
		if (replace && (!audio || !audio->bounceable(endpoint, false))) {
			fprintf(stderr, "engine: bounce refused, channels\n");
			return std::shared_ptr<ARDOUR::Region>();
		}
	}
	Temporal::TempoMap::fetch();
	ARDOUR::InterThreadInfo info;
	return track->bounce_range(start, end, info, endpoint, false, name, prefix);
}

bool
engine_bounce_region(const char* id, int processing, EnginePlacement* out)
{
	if (out != NULL)
		memset(out, 0, sizeof(*out));
	if (!engine_ok() || out == NULL) {
		fprintf(stderr, "engine: bounce refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	std::shared_ptr<ARDOUR::Track> track = track_holding(session, region);
	if (session == NULL || !region || !track
		|| track->data_type() != ARDOUR::DataType::AUDIO) {
		fprintf(stderr, "engine: bounce refused\n");
		return false;
	}
	ensure_pool();
	try {
		ARDOUR::samplepos_t start = region->position_sample();
		ARDOUR::samplepos_t end = start + region->length_samples();
		std::string name = region->name();
		if (name.empty())
			name = "Bounced";
		std::shared_ptr<ARDOUR::Region> born = bounce_span(track, start, end,
			processing, 0, name.c_str(), false);
		if (!born) {
			fprintf(stderr, "engine: bounce failed\n");
			return false;
		}
		fill_placement(born, out);
		fprintf(stderr, "engine: bounce %s %s source %s\n",
			processing ? "processed" : "plain", born->name().c_str(),
			out->path[0][0] != '\0' ? out->path[0] : born->name().c_str());
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: bounce failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: bounce failed\n");
		return false;
	}
}

bool
engine_export_region(const char* id, char* path_out, int path_size)
{
	if (path_out != NULL && path_size > 0)
		path_out[0] = '\0';
	if (!engine_ok()) {
		fprintf(stderr, "engine: export region refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	std::shared_ptr<ARDOUR::AudioRegion> audio
		= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
	if (session == NULL || !audio) {
		fprintf(stderr, "engine: export region refused\n");
		return false;
	}
	bool whole = audio->whole_file()
		|| (audio->start().is_zero()
			&& audio->length() == audio->source_length(0));
	if (whole) {
		std::string have;
		const ARDOUR::SourceList& sources = audio->sources();
		if (!sources.empty()) {
			std::shared_ptr<ARDOUR::FileSource> file
				= std::dynamic_pointer_cast<ARDOUR::FileSource>(sources[0]);
			if (file)
				have = file->path();
		}
		if (path_out != NULL && path_size > 0)
			copy_text(path_out, (size_t)path_size, have);
		fprintf(stderr, "engine: export region whole %s\n",
			have.empty() ? audio->name().c_str() : have.c_str());
		return !have.empty();
	}
	std::string dir = session->session_directory().export_path();
	if (dir.empty() || g_mkdir_with_parents(dir.c_str(), 0755) != 0) {
		fprintf(stderr, "engine: export region failed\n");
		return false;
	}
	std::string leaf = export_leaf(audio->name());
	std::string path = dir + "/" + leaf + ".wav";
	for (int n = 1; n < 1000 && access(path.c_str(), F_OK) == 0; n++) {
		char suffix[32];
		snprintf(suffix, sizeof(suffix), "-%d", n);
		path = dir + "/" + leaf + suffix + ".wav";
	}
	int channels = (int)audio->n_channels();
	if (channels < 1)
		channels = 1;
	if (channels > 2)
		channels = 2;
	SF_INFO info;
	memset(&info, 0, sizeof(info));
	info.samplerate = gRate > 0 ? gRate : 48000;
	info.channels = channels;
	info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
	SNDFILE* out = sf_open(path.c_str(), SFM_WRITE, &info);
	if (out == NULL) {
		fprintf(stderr, "engine: export region failed %s\n", path.c_str());
		return false;
	}
	const ARDOUR::samplecnt_t chunk = 4096;
	std::vector<float> block((size_t)chunk);
	std::vector<float> gain((size_t)chunk, 1.f);
	std::vector<float> interleaved((size_t)chunk * (size_t)channels);
	ARDOUR::samplepos_t pos = audio->position_sample();
	ARDOUR::samplecnt_t left = audio->length_samples();
	bool ok = true;
	while (left > 0) {
		ARDOUR::samplecnt_t n = left > chunk ? chunk : left;
		for (int c = 0; c < channels; c++) {
			std::fill(gain.begin(), gain.begin() + n, 1.f);
			if (audio->read_at(block.data(), block.data(), gain.data(), pos, n,
				(uint32_t)c) != n) {
				ok = false;
				break;
			}
			for (ARDOUR::samplecnt_t i = 0; i < n; i++)
				interleaved[(size_t)i * (size_t)channels + (size_t)c] = block[(size_t)i];
		}
		if (!ok)
			break;
		if (sf_writef_float(out, interleaved.data(), n) != n) {
			ok = false;
			break;
		}
		pos += n;
		left -= n;
	}
	sf_close(out);
	if (!ok) {
		unlink(path.c_str());
		fprintf(stderr, "engine: export region failed %s\n", audio->name().c_str());
		return false;
	}
	if (path_out != NULL && path_size > 0)
		copy_text(path_out, (size_t)path_size, path);
	fprintf(stderr, "engine: export region %s\n", path.c_str());
	return true;
}

bool
engine_bounce_range(const char* track, double start_beat, double end_beat,
	int processing, int replace, EnginePlacement* out)
{
	if (out != NULL)
		memset(out, 0, sizeof(*out));
	if (track == NULL || track[0] == '\0' || out == NULL || !engine_ok()) {
		fprintf(stderr, "engine: consolidate refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Track> held = audio_track_named(session, track);
	ARDOUR::samplepos_t start = 0;
	ARDOUR::samplepos_t end = 0;
	if (session == NULL || !held || !beat_span_samples(start_beat, end_beat, &start, &end)) {
		fprintf(stderr, "engine: consolidate refused\n");
		return false;
	}
	ensure_pool();
	try {
		const char* label = replace ? "Consolidated" : "Bounced";
		std::shared_ptr<ARDOUR::Region> born = bounce_span(held, start, end,
			processing, replace, label, true);
		if (!born) {
			fprintf(stderr, "engine: consolidate failed\n");
			return false;
		}
		std::shared_ptr<ARDOUR::Region> placed = born;
		if (replace) {
			std::shared_ptr<ARDOUR::Playlist> playlist = held->playlist();
			if (!playlist) {
				fprintf(stderr, "engine: consolidate failed\n");
				return false;
			}
			Temporal::timepos_t at(start);
			cut_span(playlist, at, Temporal::timecnt_t(end - start));
			PBD::PropertyList plist;
			plist.add(ARDOUR::Properties::whole_file, false);
			placed = ARDOUR::RegionFactory::create(born, plist);
			if (!placed) {
				fprintf(stderr, "engine: consolidate failed\n");
				return false;
			}
			playlist->add_region(placed, at);
		}
		fill_placement(placed, out);
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: %s %s %.2f %.2f source %s\n",
			replace ? "consolidate" : "bounce-range",
			processing ? "processed" : "plain", start_beat, end_beat,
			out->path[0][0] != '\0' ? out->path[0] : placed->name().c_str());
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: consolidate failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: consolidate failed\n");
		return false;
	}
}

bool
engine_uncombine_region(const char* id)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: uncombine refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	if (session == NULL || !region || !region->playlist()
		|| region->playlist()->data_type() != ARDOUR::DataType::AUDIO) {
		fprintf(stderr, "engine: uncombine refused\n");
		return false;
	}
	const ARDOUR::SourceList& sources = region->sources();
	std::shared_ptr<ARDOUR::PlaylistSource> compound;
	if (!sources.empty())
		compound = std::dynamic_pointer_cast<ARDOUR::PlaylistSource>(sources[0]);
	if (!compound) {
		fprintf(stderr, "engine: uncombine refused\n");
		return false;
	}
	ensure_pool();
	// uncombine records a diff on the restored regions. That asserts
	// unless a reversible command is already open.
	session->begin_reversible_command("uncombine");
	try {
		Temporal::TempoMap::fetch();
		std::string name = region->name();
		region->playlist()->uncombine(region);
		session->commit_reversible_command();
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: uncombine %s\n", name.c_str());
		return true;
	} catch (const std::exception& error) {
		session->abort_reversible_command();
		fprintf(stderr, "engine: uncombine failed %s\n", error.what());
		return false;
	} catch (...) {
		session->abort_reversible_command();
		fprintf(stderr, "engine: uncombine failed\n");
		return false;
	}
}

static bool
shift_track(const char* track, double beat, double length, int remove)
{
	if (track == NULL || track[0] == '\0' || length < 0.05 || !engine_ok()) {
		fprintf(stderr, "engine: %s refused\n", remove ? "remove time" : "insert time");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Track> held = audio_track_named(session, track);
	std::shared_ptr<ARDOUR::Route> route = route_named(session, track);
	ARDOUR::samplepos_t start = 0;
	ARDOUR::samplepos_t end = 0;
	if (session == NULL || !held || !held->playlist() || !route
		|| !beat_span_samples(beat, beat + length, &start, &end)) {
		fprintf(stderr, "engine: %s refused\n", remove ? "remove time" : "insert time");
		return false;
	}
	ensure_pool();
	// Route::shift records an automation memento and asserts without a command.
	session->begin_reversible_command(remove ? "remove time" : "insert time");
	try {
		Temporal::TempoMap::fetch();
		Temporal::timepos_t at(start);
		Temporal::timecnt_t span(end - start);
		std::shared_ptr<ARDOUR::Playlist> playlist = held->playlist();
		if (remove) {
			cut_span(playlist, at, span);
			playlist->shift(at, -span, true);
			route->shift(at, -span);
		} else {
			playlist->shift(at, span, true);
			route->shift(at, span);
		}
		session->commit_reversible_command();
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: %s %s %.2f %.2f\n",
			remove ? "remove time" : "insert time", track, beat, length);
		return true;
	} catch (const std::exception& error) {
		session->abort_reversible_command();
		fprintf(stderr, "engine: %s failed %s\n",
			remove ? "remove time" : "insert time", error.what());
		return false;
	} catch (...) {
		session->abort_reversible_command();
		fprintf(stderr, "engine: %s failed\n", remove ? "remove time" : "insert time");
		return false;
	}
}

bool
engine_insert_time(const char* track, double beat, double length)
{
	return shift_track(track, beat, length, 0);
}

bool
engine_remove_time(const char* track, double beat, double length)
{
	return shift_track(track, beat, length, 1);
}

bool
engine_playlist(const char* track, int copy, int which)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: playlist refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	if (session == NULL) {
		fprintf(stderr, "engine: playlist refused\n");
		return false;
	}
	ensure_pool();
	int changed = 0;
	try {
		std::shared_ptr<ARDOUR::RouteList const> routes = session->get_routes();
		if (!routes) {
			fprintf(stderr, "engine: playlist refused\n");
			return false;
		}
		for (auto const& route : *routes) {
			std::shared_ptr<ARDOUR::Track> held
				= std::dynamic_pointer_cast<ARDOUR::Track>(route);
			if (!held || held->data_type() != ARDOUR::DataType::AUDIO)
				continue;
			if (which == 0) {
				if (track == NULL || route->name() != track)
					continue;
			} else if (which == 2) {
				std::shared_ptr<ARDOUR::AutomationControl> rec
					= held->rec_enable_control();
				if (!rec || rec->get_value() < 0.5)
					continue;
			} else if (which != 1) {
				fprintf(stderr, "engine: playlist refused\n");
				return false;
			}
			int rc = copy ? held->use_copy_playlist() : held->use_new_playlist(ARDOUR::DataType::AUDIO);
			if (rc != 0) {
				fprintf(stderr, "engine: playlist failed %s\n", route->name().c_str());
				continue;
			}
			const char* name = held->playlist() ? held->playlist()->name().c_str() : "";
			fprintf(stderr, "engine: playlist %s %s %s\n",
				copy ? "copy" : "new", route->name().c_str(), name);
			changed++;
		}
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: playlist failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: playlist failed\n");
		return false;
	}
	if (changed < 1) {
		fprintf(stderr, "engine: playlist refused\n");
		return false;
	}
	collect_arrangement(session, gRate);
	return true;
}

bool
engine_tempo_from_bar(double start_beat, double end_beat)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: tempo from refused\n");
		return false;
	}
	ARDOUR::samplepos_t start = 0;
	ARDOUR::samplepos_t end = 0;
	if (!beat_span_samples(start_beat, end_beat, &start, &end)) {
		fprintf(stderr, "engine: tempo from refused\n");
		return false;
	}
	Temporal::TempoMap::SharedPtr current = Temporal::TempoMap::read();
	if (!current) {
		fprintf(stderr, "engine: tempo from refused\n");
		return false;
	}
	double bars = current->meter_at(Temporal::timepos_t(start)).divisions_per_bar();
	if (bars < 1)
		bars = 4;
	int rate = gRate > 0 ? gRate : 48000;
	double bpm = (60.0 * (double)rate * bars) / (double)(end - start);
	if (bpm < 20.0)
		bpm = 20.0;
	if (bpm > 320.0)
		bpm = 320.0;
	ensure_pool();
	try {
		Temporal::TempoMap::WritableSharedPtr map = Temporal::TempoMap::write_copy();
		if (!map) {
			fprintf(stderr, "engine: tempo from failed\n");
			return false;
		}
		Temporal::TempoMap::set(map);
		Temporal::Tempo const& have = map->tempo_at(Temporal::timepos_t());
		map->set_tempo(Temporal::Tempo(bpm, have.end_note_types_per_minute(), have.note_type()),
			Temporal::timepos_t());
		Temporal::TempoMap::update(map);
	} catch (const std::exception& error) {
		Temporal::TempoMap::abort_update();
		fprintf(stderr, "engine: tempo from failed %s\n", error.what());
		return false;
	} catch (...) {
		Temporal::TempoMap::abort_update();
		fprintf(stderr, "engine: tempo from failed\n");
		return false;
	}
	refresh_bpm();
	fprintf(stderr, "engine: tempo from %.2f\n", gBpm);
	return true;
}

bool
engine_region_op(const char* id, int op, double beat)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: region op refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	if (session == NULL || !region || !region->playlist()) {
		fprintf(stderr, "engine: region op refused\n");
		return false;
	}
	ensure_pool();
	try {
		Temporal::TempoMap::fetch();
		std::shared_ptr<ARDOUR::Playlist> playlist = region->playlist();
		const char* what = "op";
		if (op == 0) {
			region->set_locked(!region->locked());
			what = region->locked() ? "lock on" : "lock off";
		} else if (op == 1) {
			region->set_opaque(!region->opaque());
			what = region->opaque() ? "opaque on" : "opaque off";
		} else if (op == 2) {
			Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
			region->set_sync_position(Temporal::timepos_t(beat_samples(map, beat)));
			what = "sync";
		} else if (op == 3) {
			region->clear_sync_position();
			what = "sync clear";
		} else if (op == 4) {
			playlist->raise_region(region);
			what = "raise";
		} else if (op == 5) {
			playlist->lower_region(region);
			what = "lower";
		} else if (op == 6) {
			playlist->raise_region_to_top(region);
			what = "raise top";
		} else if (op == 7) {
			playlist->lower_region_to_bottom(region);
			what = "lower bottom";
		} else if (op == 8) {
			region->move_to_natural_position();
			what = "natural";
		} else if (op == 9) {
			std::shared_ptr<ARDOUR::AudioRegion> audio
				= std::dynamic_pointer_cast<ARDOUR::AudioRegion>(region);
			if (!audio) {
				fprintf(stderr, "engine: region op refused\n");
				return false;
			}
			audio->set_default_envelope();
			what = "envelope";
		} else {
			fprintf(stderr, "engine: region op refused\n");
			return false;
		}
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: region %s %s\n", what, region->name().c_str());
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: region op failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: region op failed\n");
		return false;
	}
}

bool
engine_repeat_region(const char* id, int times, int fill)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: duplicate refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Region> region = region_id(id);
	if (session == NULL || !region || !region->playlist()) {
		fprintf(stderr, "engine: duplicate refused\n");
		return false;
	}
	if (!fill) {
		if (times < 1)
			times = 1;
		if (times > 32)
			times = 32;
	}
	ensure_pool();
	try {
		Temporal::TempoMap::fetch();
		Temporal::timepos_t position = region->position() + region->length();
		if (fill) {
			Temporal::timepos_t end(session->current_end_sample());
			Temporal::timecnt_t cap(region->length().samples() * 31);
			Temporal::timepos_t limit = position + cap;
			if (end > limit)
				end = limit;
			region->playlist()->duplicate_until(region, position, region->length(), end);
			fprintf(stderr, "engine: fill %s\n", region->name().c_str());
		} else {
			region->playlist()->duplicate(region, position, (float)times);
			fprintf(stderr, "engine: duplicate %s %d\n", region->name().c_str(), times);
		}
		collect_arrangement(session, gRate);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: duplicate failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: duplicate failed\n");
		return false;
	}
}

bool
engine_sequence_track(const char* track)
{
	if (track == NULL || track[0] == '\0' || !engine_ok()) {
		fprintf(stderr, "engine: sequence refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Track> held = audio_track_named(session, track);
	if (session == NULL || !held || !held->playlist()) {
		fprintf(stderr, "engine: sequence refused\n");
		return false;
	}
	ensure_pool();
	try {
		Temporal::TempoMap::fetch();
		std::shared_ptr<ARDOUR::RegionList> listed = held->playlist()->region_list();
		std::vector<std::shared_ptr<ARDOUR::Region> > regions;
		if (listed) {
			for (auto const& region : *listed) {
				if (!region || region->whole_file() || region->locked()
					|| region->position_locked())
					continue;
				regions.push_back(region);
			}
		}
		std::sort(regions.begin(), regions.end(),
			[](const std::shared_ptr<ARDOUR::Region>& a,
				const std::shared_ptr<ARDOUR::Region>& b) {
				return a->position() < b->position();
			});
		if (regions.empty()) {
			fprintf(stderr, "engine: sequence refused\n");
			return false;
		}
		Temporal::timepos_t at = regions[0]->position();
		for (size_t i = 0; i < regions.size(); i++) {
			if (i > 0)
				regions[i]->set_position(at);
			at = regions[i]->position() + regions[i]->length();
		}
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: sequence %s %d\n", track, (int)regions.size());
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: sequence failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: sequence failed\n");
		return false;
	}
}

bool
engine_separate_range(const char* track, double start_beat, double end_beat)
{
	if (track == NULL || track[0] == '\0' || !engine_ok()) {
		fprintf(stderr, "engine: separate refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Track> held = audio_track_named(session, track);
	ARDOUR::samplepos_t start = 0;
	ARDOUR::samplepos_t end = 0;
	if (session == NULL || !held || !held->playlist()
		|| !beat_span_samples(start_beat, end_beat, &start, &end)) {
		fprintf(stderr, "engine: separate refused\n");
		return false;
	}
	ensure_pool();
	try {
		Temporal::TempoMap::fetch();
		held->playlist()->partition(Temporal::timepos_t(start), Temporal::timepos_t(end), false);
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: separate %s %.2f %.2f\n", track, start_beat, end_beat);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: separate failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: separate failed\n");
		return false;
	}
}

bool
engine_section(double start_beat, double end_beat, double to_beat, int op)
{
	if (!engine_ok() || op < 0 || op > 2) {
		fprintf(stderr, "engine: section refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	ARDOUR::samplepos_t start = 0;
	ARDOUR::samplepos_t end = 0;
	if (session == NULL || !beat_span_samples(start_beat, end_beat, &start, &end)) {
		fprintf(stderr, "engine: section refused\n");
		return false;
	}
	ensure_pool();
	try {
		Temporal::TempoMap::fetch();
		Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
		ARDOUR::samplepos_t to = beat_samples(map, to_beat);
		ARDOUR::SectionOperation kind = ARDOUR::CopyPasteSection;
		const char* label = "copy";
		if (op == 1) {
			kind = ARDOUR::CutPasteSection;
			label = "move";
		} else if (op == 2) {
			kind = ARDOUR::DeleteSection;
			label = "delete";
		}
		session->cut_copy_section(Temporal::timepos_t(start), Temporal::timepos_t(end),
			Temporal::timepos_t(to), kind);
		collect_arrangement(session, gRate);
		fprintf(stderr, "engine: section %s %.2f %.2f to %.2f\n",
			label, start_beat, end_beat, to_beat);
		return true;
	} catch (const std::exception& error) {
		fprintf(stderr, "engine: section failed %s\n", error.what());
		return false;
	} catch (...) {
		fprintf(stderr, "engine: section failed\n");
		return false;
	}
}

bool
engine_play_preroll(double beat)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: preroll refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	if (session == NULL) {
		fprintf(stderr, "engine: preroll refused\n");
		return false;
	}
	Temporal::TempoMap::fetch();
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (!map) {
		fprintf(stderr, "engine: preroll refused\n");
		return false;
	}
	ensure_pool();
	ARDOUR::samplepos_t at = beat_samples(map, beat);
	ARDOUR::samplecnt_t preroll = session->preroll_samples(at);
	ARDOUR::samplepos_t from = at > preroll ? at - preroll : 0;
	session->request_locate(from, false, ARDOUR::MustRoll);
	session->set_requested_return_sample(at);
	fprintf(stderr, "engine: preroll %.2f from %lld\n", beat, (long long)from);
	return true;
}

bool
engine_roll_return(double start_beat, double return_beat)
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: return refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
	if (session == NULL || !map) {
		fprintf(stderr, "engine: return refused\n");
		return false;
	}
	ensure_pool();
	Temporal::TempoMap::fetch();
	map = Temporal::TempoMap::read();
	ARDOUR::samplepos_t start = beat_samples(map, start_beat);
	ARDOUR::samplepos_t back = beat_samples(map, return_beat);
	session->request_roll_at_and_return(start, back);
	fprintf(stderr, "engine: return %.2f to %.2f\n", start_beat, return_beat);
	return true;
}

bool
engine_solo_selection(const char* track, int roll, double start_beat, double end_beat)
{
	if (track == NULL || track[0] == '\0' || !engine_ok()) {
		fprintf(stderr, "engine: solo refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	std::shared_ptr<ARDOUR::Route> route = route_named(session, track);
	if (session == NULL || !route) {
		fprintf(stderr, "engine: solo refused\n");
		return false;
	}
	ensure_pool();
	ARDOUR::StripableList list;
	list.push_back(route);
	session->solo_selection(list, true);
	if (roll) {
		Temporal::TempoMap::fetch();
		Temporal::TempoMap::SharedPtr map = Temporal::TempoMap::read();
		ARDOUR::samplepos_t start = beat_samples(map, start_beat);
		ARDOUR::samplepos_t end = beat_samples(map, end_beat);
		if (end > start + 64)
			session->request_bounded_roll(start, end);
		else
			session->request_roll(ARDOUR::TRS_UI);
	}
	fprintf(stderr, "engine: solo %s\n", track);
	return true;
}

bool
engine_midi_panic()
{
	if (!engine_ok()) {
		fprintf(stderr, "engine: panic refused\n");
		return false;
	}
	ARDOUR::Session* session = ready_session();
	if (session == NULL) {
		fprintf(stderr, "engine: panic refused\n");
		return false;
	}
	ensure_pool();
	session->midi_panic();
	fprintf(stderr, "engine: panic\n");
	return true;
}
