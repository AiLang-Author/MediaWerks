#include "TransportView.h"

#include <cmath>
#include <stdio.h>

#include <MessageRunner.h>
#include <ToolTip.h>
#include <ToolTipManager.h>
#include <Window.h>

#include "Commands.h"
#include "Engine.h"
#include "Ui.h"

static const char kFallbackTip[] =
	"Drag a clip to move it, or an edge to trim it."
	" Cut splits clips at the cut line.";

TransportView::TransportView(Studio* studio)
	:
	BView(BRect(0, 0, 10, 10), "transport", B_FOLLOW_NONE,
		B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
	fStudio(studio),
	fTip(NULL),
	fArmedTip(NULL),
	fTips(true),
	fTipShown(false),
	fTipWaiting(false),
	fTipEpoch(0),
	fTipRunner(NULL),
	fCpu(0),
	fLatencyUs(0),
	fXruns(0),
	fHaveLoad(false)
{
	SetViewColor(ui_chrome());
	fTip = kFallbackTip;
	InstallTip(fTip);
}

TransportView::~TransportView()
{
	delete fTipRunner;
}

// MediaPlayer order: skip back, rewind, play, pause, stop, forward,
// skip forward, then record and loop.
enum {
	kToStart = 0,
	kRewind,
	kPlay,
	kPause,
	kStopBtn,
	kForward,
	kToEnd,
	kRecord,
	kLoop,
	kTransportCount
};

BRect
TransportView::ButtonRect(int index) const
{
	float x = 6 + index * 30;
	return BRect(x, 4, x + 26, 30);
}

TransportView::Deck
TransportView::DeckAt() const
{
	Deck deck;
	float x = ButtonRect(kLoop).right + 12.f;
	deck.bars.Set(x, 4, x + 96, 30);
	x = deck.bars.right + 6.f;
	deck.clock.Set(x, 4, x + 108, 30);
	x = deck.clock.right + 12.f;
	deck.key.Set(x, 4, x + 78, 30);
	deck.meter.Set(deck.key.right + 2, 4, deck.key.right + 80, 30);
	deck.tempo.Set(deck.meter.right + 2, 4, deck.meter.right + 80, 30);
	deck.snap.Set(deck.tempo.right + 8, 4, deck.tempo.right + 64, 30);
	float right = Bounds().Width() - 8.f;
	deck.latency.Set(right - 76, 4, right, 30);
	deck.cpu.Set(deck.latency.left - 124, 4, deck.latency.left - 6, 30);
	// A narrow window would leave Bar floating over the corner stats.
	// Park it on the tool row instead.
	if (deck.snap.right + 8.f > deck.cpu.left)
		deck.snap.Set(right - 58, 36, right, 62);
	return deck;
}

BRect
TransportView::SnapRect() const
{
	return DeckAt().snap;
}

BRect
TransportView::ClockRect() const
{
	Deck deck = DeckAt();
	return deck.bars | deck.clock;
}

void
TransportView::InvalidateRoll()
{
	Invalidate(ButtonRect(kPlay));
	Invalidate(ButtonRect(kPause));
	Invalidate(ButtonRect(kStopBtn));
	Invalidate(ClockRect());
}

void
TransportView::InvalidateClock()
{
	Invalidate(ClockRect());
}

void
TransportView::SetPipeline(float cpu, int latencyUs, int xruns)
{
	int shown = (int)(cpu + 0.5f);
	int previous = (int)(fCpu + 0.5f);
	if (fHaveLoad && shown == previous && latencyUs == fLatencyUs
		&& xruns == fXruns)
		return;
	fHaveLoad = true;
	fCpu = cpu;
	fLatencyUs = latencyUs;
	fXruns = xruns;
	Deck deck = DeckAt();
	Invalidate(deck.cpu | deck.latency);
}

static const int kToolCount = 7;
static const float kIcon = 26.f;
static const float kIconTop = 36.f;

static BRect
icon_box(float x)
{
	return BRect(x, kIconTop, x + kIcon, kIconTop + kIcon);
}

static BRect
tool_rect(int index)
{
	return icon_box(8.f + index * 30.f);
}

static BRect
cut_rect()
{
	return icon_box(tool_rect(kToolCount - 1).right + 12.f);
}

static BRect
undo_rect()
{
	return icon_box(cut_rect().right + 12.f);
}

static BRect
redo_rect()
{
	return icon_box(undo_rect().right + 4.f);
}

const char*
TransportView::SnapLabel() const
{
	return fStudio->GetSong().SnapName();
}

// The shapes follow MediaPlayer's TransportControlGroup symbols:
// a bar plus a triangle seeks, two triangles wind, one triangle plays.

static void
draw_face(BView* view, BRect rect, bool on, rgb_color onColor)
{
	view->SetPenSize(1);
	ui_fill(view, rect, on ? onColor : ui_rgb(48, 48, 56));
	view->SetHighColor(on ? ui_rgb(16, 16, 18) : ui_line());
	view->StrokeRect(rect);
}

static void
tri_right(BView* view, float x, float y, float w, float h)
{
	view->FillTriangle(BPoint(x + w, y + h / 2), BPoint(x, y),
		BPoint(x, y + h));
}

static void
tri_left(BView* view, float x, float y, float w, float h)
{
	view->FillTriangle(BPoint(x, y + h / 2), BPoint(x + w, y),
		BPoint(x + w, y + h));
}

static void
icon_skip_back(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	float y = cy - 5.f;
	view->FillRect(BRect(cx - 7.f, y, cx - 5.f, y + 10.f));
	tri_left(view, cx - 3.f, y, 9.f, 10.f);
}

static void
icon_skip_forward(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	float y = cy - 5.f;
	tri_right(view, cx - 6.f, y, 9.f, 10.f);
	view->FillRect(BRect(cx + 5.f, y, cx + 7.f, y + 10.f));
}

static void
icon_rewind(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	float y = cy - 5.f;
	tri_left(view, cx - 8.f, y, 7.f, 10.f);
	tri_left(view, cx, y, 7.f, 10.f);
}

static void
icon_forward(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	float y = cy - 5.f;
	tri_right(view, cx - 7.f, y, 7.f, 10.f);
	tri_right(view, cx + 1.f, y, 7.f, 10.f);
}

static void
icon_play(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f + 1.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	tri_right(view, cx - 5.f, cy - 6.f, 11.f, 12.f);
}

static void
icon_pause(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	float y = cy - 6.f;
	view->FillRect(BRect(cx - 5.f, y, cx - 2.f, y + 12.f));
	view->FillRect(BRect(cx + 2.f, y, cx + 5.f, y + 12.f));
}

static void
icon_stop(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	view->FillRect(BRect(cx - 5.f, cy - 5.f, cx + 5.f, cy + 5.f));
}

static void
icon_record(BView* view, BRect rect, bool armed)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	view->SetHighColor(armed ? ui_rgb(255, 236, 236) : ui_rec());
	view->FillEllipse(BRect(cx - 6.f, cy - 6.f, cx + 6.f, cy + 6.f));
}

static void
icon_loop(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	view->SetPenSize(1.5f);
	view->StrokeArc(BRect(cx - 6.f, cy - 5.f, cx + 5.f, cy + 5.f),
		40.f, 250.f);
	view->SetPenSize(1.f);
	view->FillTriangle(BPoint(cx + 6.f, cy - 1.f),
		BPoint(cx + 1.f, cy - 4.f), BPoint(cx + 2.f, cy + 2.f));
}

static void
icon_pointer(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f + 1.f;
	float cy = (rect.top + rect.bottom) / 2.f + 1.f;
	BPoint pts[] = {
		BPoint(cx - 6.f, cy - 7.f),
		BPoint(cx - 6.f, cy + 4.f),
		BPoint(cx - 2.f, cy + 1.f),
		BPoint(cx + 0.f, cy + 6.f),
		BPoint(cx + 3.f, cy + 4.f),
		BPoint(cx + 1.f, cy + 0.f),
		BPoint(cx + 6.f, cy - 7.f)
	};
	view->FillPolygon(pts, 7);
}

static void
icon_range(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	float x0 = cx - 7.f;
	float x1 = cx + 7.f;
	float y0 = cy - 6.f;
	float y1 = cy + 6.f;
	view->FillRect(BRect(x0, y0, x0 + 2.f, y0 + 5.f));
	view->FillRect(BRect(x0, y0, x0 + 5.f, y0 + 2.f));
	view->FillRect(BRect(x1 - 2.f, y0, x1, y0 + 5.f));
	view->FillRect(BRect(x1 - 5.f, y0, x1, y0 + 2.f));
	view->FillRect(BRect(x0, y1 - 5.f, x0 + 2.f, y1));
	view->FillRect(BRect(x0, y1 - 2.f, x0 + 5.f, y1));
	view->FillRect(BRect(x1 - 2.f, y1 - 5.f, x1, y1));
	view->FillRect(BRect(x1 - 5.f, y1 - 2.f, x1, y1));
}

static void
icon_splice(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	view->FillRect(BRect(cx - 7.f, cy - 4.f, cx - 1.f, cy + 4.f));
	view->FillRect(BRect(cx + 1.f, cy - 4.f, cx + 7.f, cy + 4.f));
}

static void
icon_erase(BView* view, BRect rect, bool on)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	BPoint body[] = {
		BPoint(cx - 1.f, cy - 6.f),
		BPoint(cx + 6.f, cy - 5.f),
		BPoint(cx + 1.f, cy + 6.f),
		BPoint(cx - 6.f, cy + 5.f)
	};
	view->FillPolygon(body, 4);
	view->SetHighColor(on ? ui_accent() : ui_rgb(48, 48, 56));
	view->SetPenSize(2.f);
	view->StrokeLine(BPoint(cx - 4.f, cy + 1.f), BPoint(cx + 4.f, cy - 1.f));
	view->SetPenSize(1.f);
}

static void
icon_paint(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	BPoint handle[] = {
		BPoint(cx - 6.f, cy + 6.f),
		BPoint(cx - 3.f, cy + 7.f),
		BPoint(cx + 4.f, cy - 2.f),
		BPoint(cx + 1.f, cy - 3.f)
	};
	view->FillPolygon(handle, 4);
	view->FillEllipse(BRect(cx + 1.f, cy - 7.f, cx + 8.f, cy - 1.f));
}

static void
icon_mute(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	view->FillRect(BRect(cx - 7.f, cy - 2.f, cx - 5.f, cy + 2.f));
	tri_right(view, cx - 5.f, cy - 5.f, 5.f, 10.f);
	view->SetPenSize(1.5f);
	view->StrokeLine(BPoint(cx + 2.f, cy - 4.f), BPoint(cx + 7.f, cy + 4.f));
	view->StrokeLine(BPoint(cx + 2.f, cy + 4.f), BPoint(cx + 7.f, cy - 4.f));
	view->SetPenSize(1.f);
}

static void
icon_listen(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	view->SetPenSize(1.7f);
	view->StrokeArc(BRect(cx - 5.f, cy - 7.f, cx + 5.f, cy + 3.f),
		10.f, 160.f);
	view->SetPenSize(1.f);
	view->FillRoundRect(BRect(cx - 8.f, cy - 1.f, cx - 4.f, cy + 6.f),
		2.f, 2.f);
	view->FillRoundRect(BRect(cx + 4.f, cy - 1.f, cx + 8.f, cy + 6.f),
		2.f, 2.f);
}

static void
icon_cut(BView* view, BRect rect)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	view->SetPenSize(1.4f);
	view->StrokeEllipse(BRect(cx - 7.f, cy + 1.f, cx - 2.f, cy + 6.f));
	view->StrokeEllipse(BRect(cx + 2.f, cy + 1.f, cx + 7.f, cy + 6.f));
	view->StrokeLine(BPoint(cx - 4.5f, cy + 2.f), BPoint(cx + 3.f, cy - 7.f));
	view->StrokeLine(BPoint(cx + 4.5f, cy + 2.f), BPoint(cx - 3.f, cy - 7.f));
	view->SetPenSize(1.f);
	view->FillEllipse(BRect(cx - 1.4f, cy - 1.f, cx + 1.4f, cy + 1.8f));
}

static void
icon_undo(BView* view, BRect rect, bool redo)
{
	float cx = (rect.left + rect.right) / 2.f;
	float cy = (rect.top + rect.bottom) / 2.f;
	view->SetPenSize(1.6f);
	if (redo) {
		view->StrokeArc(BRect(cx - 6.f, cy - 5.f, cx + 5.f, cy + 5.f),
			40.f, 250.f);
		view->SetPenSize(1.f);
		view->FillTriangle(BPoint(cx + 6.f, cy - 1.f),
			BPoint(cx + 1.f, cy - 4.f), BPoint(cx + 2.f, cy + 2.f));
		return;
	}
	view->StrokeArc(BRect(cx - 5.f, cy - 5.f, cx + 6.f, cy + 5.f),
		250.f, 250.f);
	view->SetPenSize(1.f);
	view->FillTriangle(BPoint(cx - 6.f, cy - 1.f),
		BPoint(cx - 1.f, cy - 4.f), BPoint(cx - 2.f, cy + 2.f));
}

static void
draw_box_text(BView* view, BRect rect, const char* text, rgb_color color,
	float size)
{
	draw_face(view, rect, false, color);
	view->SetFontSize(size);
	float width = view->StringWidth(text);
	float baseline = rect.top + (rect.Height() + size) / 2.f - 1.f;
	ui_text(view, BPoint(rect.left + (rect.Width() - width) / 2.f, baseline),
		text, color, size);
}

static void
draw_pair(BView* view, BRect rect, const char* caption, const char* value)
{
	const float size = 12.f;
	view->SetFontSize(size);
	float captionWidth = view->StringWidth(caption);
	float valueWidth = view->StringWidth(value);
	float gap = 4.f;
	float total = captionWidth + gap + valueWidth;
	float x = rect.left + (rect.Width() - total) / 2.f;
	if (x < rect.left)
		x = rect.left;
	float y = rect.top + (rect.Height() + size) / 2.f - 1.f;
	ui_text(view, BPoint(x, y), caption, ui_dim(), size);
	ui_text(view, BPoint(x + captionWidth + gap, y), value, ui_text(), size);
}

static void
format_latency(char* buf, size_t size, int us)
{
	if (us <= 0) {
		snprintf(buf, size, "--");
		return;
	}
	double ms = us / 1000.0;
	if (ms < 10.0)
		snprintf(buf, size, "%.2f ms", ms);
	else if (ms < 100.0)
		snprintf(buf, size, "%.1f ms", ms);
	else
		snprintf(buf, size, "%.0f ms", ms);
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

	bool playing = fStudio->IsPlaying();
	bool armed = song.selectedTrack >= 0
		&& song.selectedTrack < (int)song.tracks.size()
		&& song.tracks[song.selectedTrack].rec;
	rgb_color ink = ui_text();
	rgb_color light = ui_rgb(250, 250, 252);

	draw_face(this, ButtonRect(kToStart), false, ink);
	SetHighColor(ink);
	icon_skip_back(this, ButtonRect(kToStart));

	draw_face(this, ButtonRect(kRewind), false, ink);
	SetHighColor(ink);
	icon_rewind(this, ButtonRect(kRewind));

	draw_face(this, ButtonRect(kPlay), playing, ui_play());
	SetHighColor(playing ? light : ink);
	icon_play(this, ButtonRect(kPlay));

	draw_face(this, ButtonRect(kPause), false, ink);
	SetHighColor(ink);
	icon_pause(this, ButtonRect(kPause));

	draw_face(this, ButtonRect(kStopBtn), false, ink);
	SetHighColor(ink);
	icon_stop(this, ButtonRect(kStopBtn));

	draw_face(this, ButtonRect(kForward), false, ink);
	SetHighColor(ink);
	icon_forward(this, ButtonRect(kForward));

	draw_face(this, ButtonRect(kToEnd), false, ink);
	SetHighColor(ink);
	icon_skip_forward(this, ButtonRect(kToEnd));

	draw_face(this, ButtonRect(kRecord), armed, ui_rec());
	icon_record(this, ButtonRect(kRecord), armed);

	draw_face(this, ButtonRect(kLoop), song.loop, ui_accent());
	SetHighColor(song.loop ? light : ink);
	icon_loop(this, ButtonRect(kLoop));

	Deck deck = DeckAt();
	draw_box_text(this, deck.bars, song.Bars(), ui_text(), 14);
	draw_box_text(this, deck.clock, song.Clock(), ui_playhead(), 14);

	char tempo[16];
	snprintf(tempo, sizeof(tempo), "%.0f", song.bpm);
	char signature[16];
	snprintf(signature, sizeof(signature), "%d/%d", song.beatsPerBar,
		song.beatUnit > 0 ? song.beatUnit : 4);
	const char* key = song.keySignature.String();
	if (key == NULL || key[0] == '\0')
		key = "--";
	draw_pair(this, deck.key, "Key", key);
	draw_pair(this, deck.meter, "Time", signature);
	draw_pair(this, deck.tempo, "BPM", tempo);
	ui_button(this, deck.snap, SnapLabel(), song.snapBeats > 0, ui_accent());

	char cpuText[32];
	char latencyText[32];
	if (!fHaveLoad) {
		snprintf(cpuText, sizeof(cpuText), "CPU --");
		snprintf(latencyText, sizeof(latencyText), "--");
	} else {
		int shown = (int)(fCpu + 0.5f);
		if (shown < 0)
			shown = 0;
		if (shown > 999)
			shown = 999;
		if (fXruns > 9999)
			snprintf(cpuText, sizeof(cpuText), "CPU %d%% (>10k)", shown);
		else if (fXruns > 0)
			snprintf(cpuText, sizeof(cpuText), "CPU %d%% (%d)", shown, fXruns);
		else
			snprintf(cpuText, sizeof(cpuText), "CPU %d%%", shown);
		format_latency(latencyText, sizeof(latencyText), fLatencyUs);
	}
	rgb_color cpuColor = (fHaveLoad && fCpu >= 90.f) ? ui_rec() : ui_text();
	draw_box_text(this, deck.cpu, cpuText, cpuColor, 11);
	draw_box_text(this, deck.latency, latencyText, ui_text(), 11);

	SetHighColor(ui_line());
	StrokeLine(BPoint(0, 33), BPoint(bounds.Width(), 33));

	for (int i = 0; i < kToolCount; i++) {
		bool on = song.tool == i;
		BRect box = tool_rect(i);
		draw_face(this, box, on, ui_accent());
		SetHighColor(on ? light : ink);
		switch (i) {
			case kToolPointer:
				icon_pointer(this, box);
				break;
			case kToolRange:
				icon_range(this, box);
				break;
			case kToolSplice:
				icon_splice(this, box);
				break;
			case kToolErase:
				icon_erase(this, box, on);
				break;
			case kToolPaint:
				icon_paint(this, box);
				break;
			case kToolMute:
				icon_mute(this, box);
				break;
			case kToolListen:
				icon_listen(this, box);
				break;
		}
	}
	draw_face(this, cut_rect(), false, ink);
	SetHighColor(ink);
	icon_cut(this, cut_rect());
	bool canUndo = fStudio->CanUndo();
	bool canRedo = fStudio->CanRedo();
	draw_face(this, undo_rect(), false, ink);
	SetHighColor(canUndo ? ink : ui_dim());
	icon_undo(this, undo_rect(), false);
	draw_face(this, redo_rect(), false, ink);
	SetHighColor(canRedo ? ink : ui_dim());
	icon_undo(this, redo_rect(), true);
}

void
TransportView::MessageReceived(BMessage* message)
{
	if (message->what == kMsgShowTip) {
		int32 epoch = -1;
		if (message->FindInt32("epoch", &epoch) != B_OK)
			epoch = -1;
		// A stale rest must not delete the runner that replaced it.
		if (epoch != fTipEpoch)
			return;
		// A finished one-shot runner cannot be restarted. Drop it here so
		// the next rest creates a new one.
		delete fTipRunner;
		fTipRunner = NULL;
		fTipWaiting = false;
		if (!fTips || fTip == NULL || ToolTip() == NULL)
			return;
		ShowToolTip(ToolTip());
		fTipShown = true;
		fprintf(stderr, "ui: tip %s\n", fTip);
		return;
	}
	BView::MessageReceived(message);
}

void
TransportView::MouseDown(BPoint where)
{
	MakeFocus(true);
	Song& song = fStudio->GetSong();
	if (ButtonRect(kToStart).Contains(where)) {
		fStudio->Rewind();
		return;
	}
	if (ButtonRect(kRewind).Contains(where)) {
		fStudio->Seek(-1);
		return;
	}
	if (ButtonRect(kPlay).Contains(where)) {
		fStudio->Play();
		return;
	}
	if (ButtonRect(kPause).Contains(where)) {
		fStudio->Pause();
		return;
	}
	if (ButtonRect(kStopBtn).Contains(where)) {
		fStudio->Stop();
		fStudio->Rewind();
		fprintf(stderr, "transport: stop\n");
		return;
	}
	if (ButtonRect(kForward).Contains(where)) {
		fStudio->Seek(1);
		return;
	}
	if (ButtonRect(kToEnd).Contains(where)) {
		fStudio->GoToEnd();
		return;
	}
	if (ButtonRect(kRecord).Contains(where)) {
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
	if (ButtonRect(kLoop).Contains(where)) {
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

const char*
TransportView::TipAt(BPoint where) const
{
	static const char* kTransportTips[] = {
		"Go to the start",
		"Rewind one snap",
		"Play",
		"Pause in place",
		"Stop and return to the start",
		"Forward one snap",
		"Go to the end",
		"Arm the selected track",
		"Loop playback"
	};
	static const char* kToolTips[] = {
		"Pointer. Drag a clip to move it, or an edge to trim it.",
		"Range. Drag a selection on the timeline.",
		"Splice. Join this clip with the next one.",
		"Erase. Remove the clip under the cursor.",
		"Paint. Click empty track to drop a one-bar clip.",
		"Mute. Silence or restore the clip under the cursor.",
		"Listen. Start playback from here."
	};
	for (int i = 0; i < kTransportCount; i++) {
		if (ButtonRect(i).Contains(where))
			return kTransportTips[i];
	}
	Deck deck = DeckAt();
	if (deck.bars.Contains(where))
		return "Timeline position.";
	if (deck.clock.Contains(where))
		return "Playback time.";
	if (deck.key.Contains(where))
		return "Key.";
	if (deck.meter.Contains(where))
		return "Time signature.";
	if (deck.tempo.Contains(where))
		return "Tempo.";
	if (deck.snap.Contains(where))
		return "Snap. Click to change the grid.";
	if (deck.cpu.Contains(where))
		return "CPU. Portion of each audio callback in use.";
	if (deck.latency.Contains(where))
		return "Process latency.";
	for (int i = 0; i < kToolCount; i++) {
		if (tool_rect(i).Contains(where))
			return kToolTips[i];
	}
	if (cut_rect().Contains(where))
		return "Cut. Split clips at the cut line.";
	if (undo_rect().Contains(where))
		return "Undo the last edit.";
	if (redo_rect().Contains(where))
		return "Redo the last edit.";
	return NULL;
}

void
TransportView::InstallTip(const char* tip)
{
	SetToolTip(tip);
	// Sticky keeps the Haiku tip up while the pointer jitters on one control.
	// A normal tip hides on the next mouse move, which is about 50 ms.
	if (BToolTip* installed = ToolTip())
		installed->SetSticky(true);
}

void
TransportView::DisarmTip()
{
	fTipEpoch++;
	fTipWaiting = false;
	delete fTipRunner;
	fTipRunner = NULL;
}

void
TransportView::SetTipsEnabled(bool on)
{
	fTips = on;
	if (!on) {
		fTip = NULL;
		fArmedTip = NULL;
		fTipShown = false;
		DisarmTip();
		SetToolTip((const char*)NULL);
		HideToolTip();
		return;
	}
	BPoint where;
	uint32 buttons = 0;
	GetMouse(&where, &buttons, false);
	if (Bounds().Contains(where))
		UpdateTip(where, B_INSIDE_VIEW);
}

void
TransportView::ArmTip()
{
	if (!fTips || fTip == NULL) {
		DisarmTip();
		return;
	}
	// Same control: leave the running rest alone. A one-pixel twitch used
	// to restart the delay forever, so the tip never appeared.
	if (fTip == fArmedTip && (fTipWaiting || fTipShown))
		return;

	if (fTipShown)
		HideToolTip();
	fTipShown = false;
	DisarmTip();
	fArmedTip = fTip;

	bigtime_t delay = 750000;
	BToolTipManager* manager = BToolTipManager::Manager();
	if (manager != NULL && manager->ShowDelay() > 0)
		delay = manager->ShowDelay();
	// Count is one. After that message the registrar drops the runner, and
	// SetCount() cannot bring it back. The next rest builds a new runner.
	BMessage show(kMsgShowTip);
	show.AddInt32("epoch", fTipEpoch);
	fTipRunner = new BMessageRunner(BMessenger(this), &show, delay, 1);
	if (fTipRunner->InitCheck() != B_OK) {
		delete fTipRunner;
		fTipRunner = NULL;
		fprintf(stderr, "ui: tip runner failed\n");
		return;
	}
	fTipWaiting = true;
}

void
TransportView::UpdateTip(BPoint where, uint32 transit)
{
	if (!fTips) {
		if (fTip != NULL || fTipShown || fTipWaiting) {
			fTip = NULL;
			fArmedTip = NULL;
			fTipShown = false;
			DisarmTip();
			SetToolTip((const char*)NULL);
			HideToolTip();
		}
		return;
	}
	if (transit == B_EXITED_VIEW || transit == B_OUTSIDE_VIEW) {
		// The tip window can sit on the cursor and look like a leave.
		// A real leave is outside this view.
		BPoint cursor;
		uint32 buttons = 0;
		GetMouse(&cursor, &buttons, false);
		if (Bounds().Contains(cursor))
			return;
		fTip = NULL;
		fArmedTip = NULL;
		fTipShown = false;
		DisarmTip();
		SetToolTip((const char*)NULL);
		HideToolTip();
		return;
	}
	const char* tip = TipAt(where);
	if (tip == NULL)
		tip = kFallbackTip;
	if (tip != fTip) {
		fTip = tip;
		InstallTip(tip);
	}
	ArmTip();
}

void
TransportView::MouseMoved(BPoint where, uint32 transit, const BMessage* drag)
{
	(void)drag;
	UpdateTip(where, transit);
}
