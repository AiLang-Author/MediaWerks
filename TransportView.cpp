#include "TransportView.h"

#include <stdio.h>

#include <Window.h>

#include "Commands.h"
#include "Engine.h"
#include "Ui.h"

TransportView::TransportView(Studio* studio)
	:
	BView(BRect(0, 0, 10, 10), "transport", B_FOLLOW_NONE,
		B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
	fStudio(studio)
{
	SetViewColor(ui_chrome());
	SetToolTip("Place the Cut line, then Cut. Drag a clip to move it. Drag either edge to trim. Splice joins the next clip.");
}

BRect
TransportView::ButtonRect(int index) const
{
	float x = 8 + index * 34;
	return BRect(x, 4, x + 28, 30);
}

BRect
TransportView::SnapRect() const
{
	return BRect(Bounds().Width() - 72, 4, Bounds().Width() - 8, 30);
}

BRect
TransportView::ClockRect() const
{
	float mid = Bounds().Width() / 2.f;
	return BRect(mid - 160, 2, mid + 90, 32);
}

void
TransportView::InvalidateRoll()
{
	Invalidate(ButtonRect(1));
	Invalidate(ButtonRect(2));
	Invalidate(ClockRect());
}

void
TransportView::InvalidateClock()
{
	Invalidate(ClockRect());
}

static const int kToolCount = 7;

static const char* kToolLabels[] = {
	"Pointer", "Range", "Splice", "Erase", "Paint", "Mute", "Listen"
};

static const float kToolWidths[] = {
	68, 54, 56, 50, 50, 48, 54
};

static BRect
tool_rect(int index)
{
	float x = 8;
	for (int i = 0; i < index && i < kToolCount; i++)
		x += kToolWidths[i] + 4;
	float width = index < kToolCount ? kToolWidths[index] : 52;
	return BRect(x, 36, x + width, 58);
}

static BRect
cut_rect()
{
	BRect last = tool_rect(kToolCount - 1);
	return BRect(last.right + 16, 36, last.right + 60, 58);
}

static BRect
undo_rect()
{
	BRect cut = cut_rect();
	return BRect(cut.right + 16, 36, cut.right + 68, 58);
}

static BRect
redo_rect()
{
	BRect undo = undo_rect();
	return BRect(undo.right + 4, 36, undo.right + 56, 58);
}

// ui_button paints off labels in ui_text and ignores the color argument.
static void
off_label(BView* view, BRect rect, const char* label, rgb_color color)
{
	float size = 11;
	view->SetFontSize(size);
	float width = view->StringWidth(label);
	ui_text(view,
		BPoint(rect.left + (rect.Width() - width) / 2,
			rect.top + (rect.Height() + size) / 2 - 1),
		label, color, size);
}

const char*
TransportView::SnapLabel() const
{
	return fStudio->GetSong().SnapName();
}

void
TransportView::Draw(BRect updateRect)
{
	(void)updateRect;
	const Song& song = fStudio->GetSong();
	BRect bounds = Bounds();
	ui_fill(this, bounds, ui_chrome());
	SetHighColor(ui_line());
	StrokeLine(BPoint(0, bounds.bottom), BPoint(bounds.Width(), bounds.bottom));

	bool armed = song.selectedTrack >= 0
		&& song.selectedTrack < (int)song.tracks.size()
		&& song.tracks[song.selectedTrack].rec;

	ui_button(this, ButtonRect(0), "|<", false, ui_text());
	ui_button(this, ButtonRect(1), fStudio->IsPlaying() ? ">" : ">",
		fStudio->IsPlaying(), ui_play());
	ui_button(this, ButtonRect(2), "[]", false, ui_text());
	ui_button(this, ButtonRect(3), "O", armed, ui_rec());
	ui_button(this, ButtonRect(4), "Loop", song.loop, ui_accent());

	float mid = bounds.Width() / 2;
	ui_text(this, BPoint(mid - 150, 23), song.Bars(), ui_text(), 16);
	ui_text(this, BPoint(mid - 40, 23), song.Clock(), ui_playhead(), 16);

	char tempo[16];
	snprintf(tempo, sizeof(tempo), "%.0f", song.bpm);
	char signature[16];
	snprintf(signature, sizeof(signature), "%d/%d", song.beatsPerBar,
		song.beatUnit > 0 ? song.beatUnit : 4);
	ui_text(this, BPoint(SnapRect().left - 210, 16), "Key", ui_dim(), 10);
	ui_text(this, BPoint(SnapRect().left - 210, 30),
		song.keySignature.String(), ui_text(), 13);
	ui_text(this, BPoint(SnapRect().left - 150, 16), "Time", ui_dim(), 10);
	ui_text(this, BPoint(SnapRect().left - 150, 30), signature, ui_text(), 13);
	ui_text(this, BPoint(SnapRect().left - 78, 16), "BPM", ui_dim(), 10);
	ui_text(this, BPoint(SnapRect().left - 78, 30), tempo, ui_text(), 13);
	ui_button(this, SnapRect(), SnapLabel(), song.snapBeats > 0, ui_accent());

	SetHighColor(ui_line());
	StrokeLine(BPoint(0, 33), BPoint(bounds.Width(), 33));

	for (int i = 0; i < kToolCount; i++) {
		bool on = song.tool == i;
		ui_button(this, tool_rect(i), kToolLabels[i], on,
			on ? ui_accent() : ui_text());
	}
	ui_button(this, cut_rect(), "Cut", false, ui_text());
	bool canUndo = fStudio->CanUndo();
	bool canRedo = fStudio->CanRedo();
	ui_button(this, undo_rect(), "Undo", false, ui_text());
	ui_button(this, redo_rect(), "Redo", false, ui_text());
	if (!canUndo)
		off_label(this, undo_rect(), "Undo", ui_dim());
	if (!canRedo)
		off_label(this, redo_rect(), "Redo", ui_dim());
}

void
TransportView::MouseDown(BPoint where)
{
	MakeFocus(true);
	Song& song = fStudio->GetSong();
	if (ButtonRect(0).Contains(where)) {
		fStudio->Rewind();
		return;
	}
	if (ButtonRect(1).Contains(where)) {
		fStudio->TogglePlay();
		return;
	}
	if (ButtonRect(2).Contains(where)) {
		fStudio->Stop();
		return;
	}
	if (ButtonRect(3).Contains(where)) {
		if (song.selectedTrack >= 0
			&& song.selectedTrack < (int)song.tracks.size()) {
			Track& track = song.tracks[song.selectedTrack];
			track.rec = !track.rec;
			if (!engine_set_rec(track.name.String(), track.rec ? 1 : 0))
				track.rec = !track.rec;
			fStudio->InvalidateSong();
		}
		return;
	}
	if (ButtonRect(4).Contains(where)) {
		Window()->PostMessage(kMsgToggleLoop);
		return;
	}
	if (SnapRect().Contains(where)) {
		song.CycleSnap();
		fprintf(stderr, "arrange: snap %.2f\n", song.snapBeats);
		fStudio->InvalidateSong();
		return;
	}
	for (int i = 0; i < kToolCount; i++) {
		if (tool_rect(i).Contains(where)) {
			song.tool = i;
			fStudio->InvalidateSong();
			return;
		}
	}
	if (cut_rect().Contains(where)) {
		fStudio->Cut();
		return;
	}
	if (undo_rect().Contains(where)) {
		fStudio->Undo();
		return;
	}
	if (redo_rect().Contains(where))
		fStudio->Redo();
}
