#include "TrackListView.h"

#include <Bitmap.h>
#include <Menu.h>
#include <MenuItem.h>
#include <Message.h>
#include <PopUpMenu.h>
#include <Window.h>
#include <cstdio>
#include <cmath>
#include <string.h>

#include "Engine.h"
#include "FaderScale.h"
#include "Ui.h"

static BRect
auto_toggle(BRect bounds)
{
	return BRect(bounds.Width() - 36, 14, bounds.Width() - 10, 34);
}

static BRect
lane_plus(BRect lane)
{
	return BRect(lane.right - 22, lane.top + 4, lane.right - 4, lane.top + 20);
}

static BRect
lane_pick(BRect lane)
{
	return BRect(8, lane.top + 2, lane.right - 26, lane.top + 20);
}

static bool
choose_lane(BView* view, BPoint where, const Song& song, int track, int lane,
	AutoLane* out)
{
	if (view == NULL || out == NULL)
		return false;
	AutoLane current = song.LaneSpec(track, lane);
	BPopUpMenu menu("lane", false, false);
	AutoLane volume;
	AutoLane pan;
	pan.kind = 1;
	const AutoLane basics[2] = { volume, pan };
	const char* basicName[2] = { "Volume", "Pan" };
	for (int i = 0; i < 2; i++) {
		BMessage* message = new BMessage('lane');
		message->AddInt32("kind", basics[i].kind);
		message->AddInt32("slot", 0);
		message->AddInt32("param", 0);
		BMenuItem* item = new BMenuItem(basicName[i], message);
		bool mine = current.Same(basics[i]);
		bool taken = false;
		int count = song.LaneCount(track);
		for (int other = 0; other < count; other++) {
			if (other != lane && song.LaneSpec(track, other).Same(basics[i]))
				taken = true;
		}
		item->SetMarked(mine);
		item->SetEnabled(mine || !taken);
		menu.AddItem(item);
	}
	if (track >= 0 && track < (int)song.tracks.size()) {
		const Track& row = song.tracks[(size_t)track];
		bool any = false;
		for (int slot = 0; slot < 4; slot++) {
			if (row.insert[slot].Length() == 0)
				continue;
			any = true;
			break;
		}
		if (any)
			menu.AddSeparatorItem();
		for (int slot = 0; slot < 4; slot++) {
			if (row.insert[slot].Length() == 0)
				continue;
			BMenu* sub = new BMenu(row.insert[slot].String());
			int params = 3;
			const Effect* effect = song.FindEffect(row.insert[slot].String());
			if (effect != NULL && effect->paramCount > 0 && effect->paramCount < 3)
				params = effect->paramCount;
			for (int param = 0; param < params; param++) {
				AutoLane spec;
				spec.kind = 2;
				spec.slot = slot;
				spec.param = param;
				char label[64];
				if (effect != NULL && param < 8
					&& effect->paramName[param].Length() > 0) {
					snprintf(label, sizeof(label), "%s",
						effect->paramName[param].String());
				} else
					snprintf(label, sizeof(label), "Knob %d", param + 1);
				BMessage* message = new BMessage('lane');
				message->AddInt32("kind", 2);
				message->AddInt32("slot", slot);
				message->AddInt32("param", param);
				BMenuItem* item = new BMenuItem(label, message);
				bool mine = current.Same(spec);
				bool taken = false;
				int count = song.LaneCount(track);
				for (int other = 0; other < count; other++) {
					if (other != lane && song.LaneSpec(track, other).Same(spec))
						taken = true;
				}
				item->SetMarked(mine);
				item->SetEnabled(mine || !taken);
				sub->AddItem(item);
			}
			menu.AddItem(sub);
		}
	}
	BMenuItem* chosen = menu.Go(view->ConvertToScreen(where));
	if (chosen == NULL || chosen->Message() == NULL)
		return false;
	int32 kind = 0;
	int32 slot = 0;
	int32 param = 0;
	chosen->Message()->FindInt32("kind", &kind);
	chosen->Message()->FindInt32("slot", &slot);
	chosen->Message()->FindInt32("param", &param);
	out->kind = (int)kind;
	out->slot = (int)slot;
	out->param = (int)param;
	return true;
}

TrackListView::TrackListView(Studio* studio)
	:
	BView(BRect(0, 0, 10, 10), "tracks", B_FOLLOW_NONE,
		B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
	fStudio(studio),
	fDraw(this),
	fBuffer(NULL),
	fBufferView(NULL)
{
	// No server erase before Draw. A plugin drag damages this list on
	// every move, and a stack of fills flashes each row.
	SetViewColor(B_TRANSPARENT_COLOR);
}

TrackListView::~TrackListView()
{
	delete fBuffer;
	fBuffer = NULL;
	fBufferView = NULL;
}

bool
TrackListView::PrepareBuffer(BRect bounds)
{
	float width = bounds.Width();
	float height = bounds.Height();
	if (width < 2 || height < 2)
		return false;
	if (fBuffer != NULL && fBufferView != NULL && fBuffer->IsValid()
		&& fabsf(fBuffer->Bounds().Width() - width) < 1.f
		&& fabsf(fBuffer->Bounds().Height() - height) < 1.f)
		return true;
	delete fBuffer;
	fBuffer = NULL;
	fBufferView = NULL;
	fBuffer = new BBitmap(BRect(0, 0, width, height), B_RGB32, true);
	if (fBuffer == NULL || fBuffer->InitCheck() != B_OK || !fBuffer->IsValid()) {
		delete fBuffer;
		fBuffer = NULL;
		return false;
	}
	fBufferView = new BView(fBuffer->Bounds(), "tracks-buf", B_FOLLOW_NONE, 0);
	fBuffer->AddChild(fBufferView);
	return true;
}

BRect
TrackListView::ButtonRect(int track, int which) const
{
	const Song& song = fStudio->GetSong();
	float row = song.TrackTop(track);
	float widths[4] = { 18, 18, 18, 24 };
	float gap = 3;
	float total = 18 + 18 + 18 + 24 + gap * 3;
	float x = Bounds().Width() - 6 - total;
	for (int i = 0; i < which; i++)
		x += widths[i] + gap;
	float mid = row + song.trackHeight / 2.f;
	return BRect(x, mid - 8, x + widths[which], mid + 8);
}

bool
TrackListView::HasInstrument(const Track& track) const
{
	const Effect* effect = fStudio->GetSong().FindEffect(
		track.insert[0].String());
	return effect != NULL && effect->instrument;
}

BRect
TrackListView::MidiRect(int track) const
{
	const Song& song = fStudio->GetSong();
	float y = song.TrackTop(track);
	float right = ButtonRect(track, kBtnMute).left - 4;
	return BRect(right - 40, y + song.trackHeight - 18, right,
		y + song.trackHeight - 4);
}

BRect
TrackListView::InstrumentRect(int track) const
{
	const Song& song = fStudio->GetSong();
	float y = song.TrackTop(track);
	return BRect(10, y + song.trackHeight - 18, MidiRect(track).left - 3,
		y + song.trackHeight - 4);
}

int
TrackListView::IndexAt(BPoint where) const
{
	const Song& song = fStudio->GetSong();
	return song.TrackAt(where.y);
}

void
TrackListView::Draw(BRect updateRect)
{
	BRect bounds = Bounds();
	if (PrepareBuffer(bounds) && fBuffer->Lock()) {
		fDraw = fBufferView;
		BFont font;
		GetFont(&font);
		fDraw->SetFont(&font);
		PaintTracks();
		fBufferView->Sync();
		fBuffer->Unlock();
		fDraw = this;
		if (!updateRect.IsValid())
			updateRect = bounds;
		DrawBitmap(fBuffer, updateRect, updateRect);
		return;
	}
	fDraw = this;
	PaintTracks();
}

void
TrackListView::PaintTracks()
{
	const Song& song = fStudio->GetSong();
	BRect bounds = Bounds();
	ui_fill(fDraw, bounds, ui_panel());
	ui_fill(fDraw, BRect(0, 0, bounds.Width(), song.rulerHeight - 1), ui_chrome());
	ui_text(fDraw, BPoint(8, 18), "Tracks", ui_dim(), 11);
	ui_button(fDraw, auto_toggle(bounds), "A", song.showAuto,
		ui_rgb(72, 164, 255));
	fDraw->SetHighColor(ui_line());
	fDraw->StrokeLine(BPoint(bounds.Width(), 0), BPoint(bounds.Width(), bounds.Height()));

	const char* labels[4] = { "M", "S", "R", "In" };
	for (int i = 0; i < (int)song.tracks.size(); i++) {
		const Track& track = song.tracks[i];
		float y = song.TrackTop(i);
		BRect row(0, y, bounds.Width() - 1, y + song.trackHeight - 1);
		if (i == song.selectedTrack)
			ui_fill(fDraw, row, ui_mix(ui_panel(), 255, 0.08f));
		const Drag& drag = fStudio->GetDrag();
		bool hot = drag.moved && drag.kind == kDragInstrument
			&& drag.hover.track == i
			&& (drag.hover.area == kHitTrack || drag.hover.area == kHitArrange);
		if (hot) {
			fDraw->SetHighColor(ui_accent());
			fDraw->StrokeRect(row.InsetByCopy(1, 1));
		}
		ui_fill(fDraw, BRect(0, y, 5, row.bottom), track.color);
		fDraw->SetHighColor(ui_line());
		fDraw->StrokeLine(BPoint(0, row.bottom), BPoint(bounds.Width(), row.bottom));

		bool instrument = HasInstrument(track);
		bool midi = instrument || track.midi;
		fDraw->PushState();
		BRect nameClip(10, y, ButtonRect(i, kBtnMute).left - 4,
			midi ? y + 28 : row.bottom);
		fDraw->ClipToRect(nameClip);
		ui_text(fDraw, BPoint(12, midi ? y + 16 : y + 18),
			track.name.String(),
			i == song.selectedTrack ? ui_text() : ui_dim(), 13);
		if (!midi && (track.channels == 1 || track.channels == 2)) {
			ui_text(fDraw, BPoint(12, y + 32),
				track.channels == 1 ? "Mono" : "Stereo", ui_dim(), 10);
		}
		fDraw->PopState();
		if (instrument) {
			BRect slot = InstrumentRect(i);
			fDraw->PushState();
			fDraw->ClipToRect(slot);
			ui_text(fDraw, BPoint(slot.left + 2, slot.bottom - 3),
				track.insert[0].String(), ui_accent(), 11);
			fDraw->PopState();
		}
		if (midi)
			ui_button(fDraw, MidiRect(i), "MIDI", false, ui_accent());

		bool on[4] = { track.mute, track.solo, track.rec, track.input };
		rgb_color colors[4] = { ui_rgb(180, 150, 40), ui_rgb(196, 164, 48),
			ui_rec(), ui_accent() };
		for (int b = 0; b < 4; b++)
			ui_button(fDraw, ButtonRect(i, b), labels[b], on[b], colors[b]);
		int lanes = song.LaneCount(i);
		for (int lane = 0; lane < lanes; lane++) {
			float top = 0;
			float bottom = 0;
			if (!song.LaneBounds(i, lane, &top, &bottom))
				continue;
			AutoLane spec = song.LaneSpec(i, lane);
			BRect header(0, top, bounds.Width() - 1, bottom);
			ui_fill(fDraw, header, ui_rgb(14, 20, 28));
			ui_fill(fDraw, BRect(0, header.top, 5, header.bottom),
				ui_rgb(72, 164, 255));
			BRect pick = lane_pick(header);
			ui_fill(fDraw, pick, ui_rgb(24, 36, 52));
			fDraw->SetHighColor(ui_rgb(48, 90, 130));
			fDraw->StrokeRect(pick);
			char name[64];
			song.LaneLabel(i, spec, name, (int)sizeof(name));
			fDraw->PushState();
			fDraw->ClipToRect(BRect(pick.left + 2, pick.top, pick.right - 14,
				pick.bottom));
			ui_text(fDraw, BPoint(pick.left + 4, pick.bottom - 4), name,
				ui_rgb(186, 214, 240), 12);
			fDraw->PopState();
			ui_text(fDraw, BPoint(pick.right - 12, pick.bottom - 4), "v",
				ui_rgb(140, 170, 200), 11);
			char level[32];
			lane_format(spec, song.ValueAt(i, spec, song.playhead), level,
				(int)sizeof(level));
			ui_text(fDraw, BPoint(12, header.top + 36), level,
				ui_rgb(220, 236, 255), 11);
			bool extra = lanes > 1 && lane == lanes - 1;
			bool room = lanes < 2;
			if (extra)
				ui_button(fDraw, lane_plus(header), "-", false, ui_accent());
			else if (room)
				ui_button(fDraw, lane_plus(header), "+", false, ui_accent());
			fDraw->SetHighColor(ui_line());
			fDraw->StrokeLine(BPoint(0, header.bottom),
				BPoint(bounds.Width(), header.bottom));
		}
	}
}

void
TrackListView::MouseDown(BPoint where)
{
	MakeFocus(true);
	Song& song = fStudio->GetSong();
	if (auto_toggle(Bounds()).Contains(where)) {
		song.showAuto = !song.showAuto;
		fStudio->InvalidateSong();
		return;
	}
	for (int i = 0; i < (int)song.tracks.size(); i++) {
		bool instrument = HasInstrument(song.tracks[i]);
		if (!instrument && !song.tracks[i].midi)
			continue;
		BMessage open(MidiRect(i).Contains(where)
			? kMsgOpenMidi : 0);
		if (open.what == 0 && instrument && InstrumentRect(i).Contains(where)) {
			if (ui_secondary_click(this)) {
				song.selectedTrack = i;
				ui_popup_remove(this, where, i, 0);
				fStudio->InvalidateSong();
				return;
			}
			open.what = kMsgOpenInstrument;
		}
		if (open.what == 0)
			continue;
		open.AddInt32("track", i);
		song.selectedTrack = i;
		if (Window() != NULL)
			Window()->PostMessage(&open);
		fStudio->InvalidateSong();
		return;
	}
	for (int i = 0; i < (int)song.tracks.size(); i++) {
		for (int b = 0; b < 4; b++) {
			if (!ButtonRect(i, b).Contains(where))
				continue;
			Track& track = song.tracks[i];
			if (b == kBtnMute) {
				track.mute = !track.mute;
				if (!engine_set_mute(track.name.String(), track.mute ? 1 : 0))
					track.mute = !track.mute;
			} else if (b == kBtnSolo) {
				track.solo = !track.solo;
				if (!engine_set_solo(track.name.String(), track.solo ? 1 : 0))
					track.solo = !track.solo;
			} else if (b == kBtnRec) {
				track.rec = !track.rec;
				if (!engine_set_rec(track.name.String(), track.rec ? 1 : 0))
					track.rec = !track.rec;
			}
			else {
				track.input = !track.input;
				if (!engine_set_monitor(track.name.String(), track.input ? 1 : 0))
					track.input = !track.input;
			}
			song.selectedTrack = i;
			fStudio->InvalidateSong();
			return;
		}
		int lanes = song.LaneCount(i);
		for (int lane = 0; lane < lanes; lane++) {
			float top = 0;
			float bottom = 0;
			if (!song.LaneBounds(i, lane, &top, &bottom))
				continue;
			BRect header(0, top, Bounds().Width() - 1, bottom);
			BRect plus = lane_plus(header);
			if (plus.Contains(where) && lanes < 2) {
				song.selectedTrack = i;
				song.AddLane(i);
				fStudio->InvalidateSong();
				return;
			}
			if (plus.Contains(where) && lanes > 1 && lane == lanes - 1) {
				song.selectedTrack = i;
				song.RemoveLane(i, lane);
				fStudio->InvalidateSong();
				return;
			}
			if (lane_pick(header).Contains(where)) {
				song.selectedTrack = i;
				AutoLane spec;
				if (choose_lane(this, where, song, i, lane, &spec))
					song.SetLane(i, lane, spec);
				fStudio->InvalidateSong();
				return;
			}
		}
		float y = song.TrackTop(i);
		if (where.y >= y && where.y < y + song.TrackExtent(i)) {
			song.selectedTrack = i;
			fStudio->InvalidateSong();
			return;
		}
	}
}
