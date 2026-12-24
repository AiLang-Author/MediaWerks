#include "TrackListView.h"

#include <Bitmap.h>
#include <Window.h>
#include <cmath>
#include <string.h>

#include "Engine.h"
#include "Ui.h"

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
	float row = song.rulerHeight + track * song.trackHeight;
	float widths[4] = { 18, 18, 18, 24 };
	float gap = 3;
	float total = 18 + 18 + 18 + 24 + gap * 3;
	float x = Bounds().Width() - 6 - total;
	for (int i = 0; i < which; i++)
		x += widths[i] + gap;
	float mid = row + song.trackHeight / 2;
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
	float y = song.rulerHeight + track * song.trackHeight;
	float right = ButtonRect(track, kBtnMute).left - 4;
	return BRect(right - 40, y + song.trackHeight - 18, right,
		y + song.trackHeight - 4);
}

BRect
TrackListView::InstrumentRect(int track) const
{
	const Song& song = fStudio->GetSong();
	float y = song.rulerHeight + track * song.trackHeight;
	return BRect(10, y + song.trackHeight - 18, MidiRect(track).left - 3,
		y + song.trackHeight - 4);
}

int
TrackListView::IndexAt(BPoint where) const
{
	const Song& song = fStudio->GetSong();
	if (where.y < song.rulerHeight)
		return -1;
	int index = (int)((where.y - song.rulerHeight) / song.trackHeight);
	if (index < 0 || index >= (int)song.tracks.size())
		return -1;
	return index;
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
	fDraw->SetHighColor(ui_line());
	fDraw->StrokeLine(BPoint(bounds.Width(), 0), BPoint(bounds.Width(), bounds.Height()));

	const char* labels[4] = { "M", "S", "R", "In" };
	for (int i = 0; i < (int)song.tracks.size(); i++) {
		const Track& track = song.tracks[i];
		float y = song.rulerHeight + i * song.trackHeight;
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
	}
}

void
TrackListView::MouseDown(BPoint where)
{
	MakeFocus(true);
	Song& song = fStudio->GetSong();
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
		float y = song.rulerHeight + i * song.trackHeight;
		if (where.y >= y && where.y < y + song.trackHeight) {
			song.selectedTrack = i;
			fStudio->InvalidateSong();
			return;
		}
	}
}
