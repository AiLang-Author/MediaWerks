#include "MixerView.h"

#include <Bitmap.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <Region.h>
#include <Window.h>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "Commands.h"
#include "Dialogs.h"
#include "Engine.h"
#include "FaderScale.h"
#include "PluginHost.h"
#include "Ui.h"

static const float kBar = 22.f;
static const float kStrip = 108.f;
static const float kSide = 200.f;
static const float kChainPitch = 22.f;
static const int kPageFx = 1;
static const int kPageRoute = 2;

static int
channel_count(const Song& song)
{
	return (int)song.tracks.size() + (song.hasMaster ? 1 : 0);
}

static const Track*
channel_at(const Song& song, int index)
{
	if (index >= 0 && index < (int)song.tracks.size())
		return &song.tracks[index];
	if (song.hasMaster && index == (int)song.tracks.size())
		return &song.master;
	return NULL;
}

static Track*
channel_at(Song& song, int index)
{
	if (index >= 0 && index < (int)song.tracks.size())
		return &song.tracks[index];
	if (song.hasMaster && index == (int)song.tracks.size())
		return &song.master;
	return NULL;
}

static void
format_db(float db, char* out, size_t n)
{
	if (db <= -90.f)
		snprintf(out, n, "-inf");
	else
		snprintf(out, n, "%+.1f", db);
}

static BRect
cap_rect(BRect fader, float value)
{
	float travel = fader.Height() - 12.f;
	if (travel < 1.f)
		travel = 1.f;
	float y = fader.bottom - 12.f - value * travel;
	return BRect(fader.left, y, fader.right, y + 12.f);
}

static BRect
db_rect(BRect narrow)
{
	return BRect(narrow.left + 2, narrow.top + 34, narrow.right - 2,
		narrow.top + 52);
}

// Outward chevrons stay on the detent. The thumb is a solid narrow
// plate, taller than the groove. At center the C is drawn on that plate.
static void
draw_chevron(BView* view, float tipX, float y, bool pointLeft)
{
	// pointLeft draws a "<" mark. The arms open toward the plate.
	float arm = pointLeft ? 5.f : -5.f;
	view->StrokeLine(BPoint(tipX + arm, y - 4.f), BPoint(tipX, y));
	view->StrokeLine(BPoint(tipX, y), BPoint(tipX + arm, y + 4.f));
}

static void
draw_pan(BView* view, BRect pan, float value, rgb_color color)
{
	ui_fill(view, pan, ui_rgb(16, 16, 18));
	view->SetHighColor(ui_rgb(58, 58, 66));
	view->StrokeRect(pan);

	float mid = (pan.left + pan.right) / 2.f;
	float y = (pan.top + pan.bottom) / 2.f;

	view->SetFontSize(9);
	float cw = view->StringWidth("C");
	// Plate is wider than the glyph so the C sits on it, not beside the arrows.
	float half = cw / 2.f + 3.f;
	if (half < 5.5f)
		half = 5.5f;

	float x = pan.left + (value + 1.f) * 0.5f * pan.Width();
	if (x < pan.left + half + 1.f)
		x = pan.left + half + 1.f;
	if (x > pan.right - half - 1.f)
		x = pan.right - half - 1.f;

	bool centered = fabsf(value) < 0.03f;
	if (!centered) {
		BRect wedge(x < mid ? x : mid, pan.top + 2, x > mid ? x : mid,
			pan.bottom - 2);
		ui_fill(view, wedge, color);
	}

	view->SetHighColor(ui_rgb(214, 214, 220));
	view->SetPenSize(1.6f);
	view->SetLineMode(B_ROUND_CAP, B_ROUND_JOIN);
	draw_chevron(view, mid - half - 7.f, y, true);
	draw_chevron(view, mid + half + 7.f, y, false);
	view->SetPenSize(1.f);
	view->SetLineMode(B_BUTT_CAP, B_MITER_JOIN);

	BRect bar(x - half, pan.top - 2.f, x + half, pan.bottom + 3.f);
	ui_fill(view, bar, ui_rgb(236, 236, 240));
	view->SetHighColor(ui_rgb(22, 22, 26));
	view->StrokeRect(bar);
	if (centered) {
		font_height fh;
		view->GetFontHeight(&fh);
		float baseline = (bar.top + bar.bottom + fh.ascent - fh.descent) / 2.f;
		ui_text(view, BPoint(x - cw / 2.f, baseline), "C",
			ui_rgb(22, 22, 26), 9);
	}
}

static int
param_slots(const Song& song, const char* name)
{
	const Effect* effect = song.FindEffect(name);
	if (effect == NULL)
		return 0;
	int count = effect->paramCount;
	if (count > 3)
		count = 3;
	if (count < 0)
		count = 0;
	return count;
}

MixerView::MixerView(Studio* studio)
	:
	BView(BRect(0, 0, 10, 10), "mixer", B_FOLLOW_NONE,
		B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
	fStudio(studio),
	fDraw(this),
	fBuffer(NULL),
	fBufferView(NULL),
	fPull(0, 0),
	fOpen(-1),
	fPage(kPageFx),
	fEdit(0),
	fKnob(0)
{
	// No server erase before Draw. A fader move used to flash the strip.
	SetViewColor(B_TRANSPARENT_COLOR);
}

MixerView::~MixerView()
{
	delete fBuffer;
	fBuffer = NULL;
	fBufferView = NULL;
}

bool
MixerView::PrepareBuffer(BRect bounds)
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
	fBufferView = new BView(fBuffer->Bounds(), "mixer-buf", B_FOLLOW_NONE, 0);
	fBuffer->AddChild(fBufferView);
	return true;
}

int
MixerView::OpenIndex() const
{
	const Song& song = fStudio->GetSong();
	if (fOpen < 0 || fOpen >= channel_count(song))
		return -1;
	return fOpen;
}

float
MixerView::Pitch(int index) const
{
	return index == OpenIndex() ? kStrip + kSide : kStrip;
}

BRect
MixerView::ChannelRect(int index) const
{
	float x = 4;
	for (int i = 0; i < index; i++)
		x += Pitch(i);
	float right = x + Pitch(index) - 4;
	return BRect(x, kBar + 2, right, Bounds().Height() - 4);
}

BRect
MixerView::NarrowRect(int index) const
{
	BRect channel = ChannelRect(index);
	if (index == OpenIndex())
		channel.right = channel.left + kStrip - 8;
	return channel;
}

BRect
MixerView::EditorRect(int index) const
{
	BRect channel = ChannelRect(index);
	return BRect(channel.left + kStrip - 4, channel.top, channel.right,
		channel.bottom);
}

BRect
MixerView::BarRect() const
{
	return BRect(0, 0, Bounds().Width(), kBar - 1);
}

BRect
MixerView::PanRect(int index) const
{
	BRect narrow = NarrowRect(index);
	float y = narrow.top + 19;
	return BRect(narrow.left + 16, y, narrow.right - 16, y + 14);
}

BRect
MixerView::FaderRect(int index) const
{
	BRect narrow = NarrowRect(index);
	float bottom = narrow.bottom - 46;
	float top = narrow.top + 54;
	if (bottom < top + 48)
		bottom = top + 48;
	return BRect(narrow.left + 30, top, narrow.left + 46, bottom);
}

BRect
MixerView::MeterRect(int index) const
{
	BRect fader = FaderRect(index);
	return BRect(fader.right + 8, fader.top, fader.right + 16, fader.bottom);
}

BRect
MixerView::FxRect(int index) const
{
	BRect narrow = NarrowRect(index);
	float y = narrow.bottom - 38;
	float mid = (narrow.left + narrow.right) / 2.f;
	return BRect(narrow.left + 4, y, mid - 2, y + 16);
}

BRect
MixerView::SendRect(int index) const
{
	BRect narrow = NarrowRect(index);
	float y = narrow.bottom - 38;
	float mid = (narrow.left + narrow.right) / 2.f;
	return BRect(mid + 2, y, narrow.right - 4, y + 16);
}

float
MixerView::InputBlock(int index) const
{
	int count = 1;
	if (engine_ok()) {
		const Song& song = fStudio->GetSong();
		const Track* track = channel_at(song, index);
		if (track != NULL) {
			EngineInput rows[8];
			int got = engine_inputs(track->name.String(), rows, 8);
			if (got > 0)
				count = got;
		}
	}
	return 16.f + count * 14.f;
}

BRect
MixerView::InputRect(int index) const
{
	BRect editor = EditorRect(index);
	float height = InputBlock(index);
	return BRect(editor.left + 8, editor.top + 28, editor.right - 8,
		editor.top + 28 + height - 4);
}

BRect
MixerView::RouteRow(int index, int slot) const
{
	BRect editor = EditorRect(index);
	float y = editor.top + 28 + InputBlock(index) + slot * 32;
	return BRect(editor.left + 8, y, editor.right - 8, y + 28);
}

BRect
MixerView::ChainRow(int index, int visual) const
{
	BRect editor = EditorRect(index);
	float y = editor.top + 40 + visual * kChainPitch;
	return BRect(editor.left + 4, y, editor.right - 4, y + kChainPitch - 1);
}

BRect
MixerView::CloseRect(int index) const
{
	BRect editor = EditorRect(index);
	return BRect(editor.right - 62, editor.top + 4, editor.right - 6,
		editor.top + 22);
}

int
MixerView::ChainSlotAt(int index, float y) const
{
	const Song& song = fStudio->GetSong();
	const Track* track = channel_at(song, index);
	if (track == NULL)
		return -1;
	int slots[4];
	int count = Filled(*track, slots);
	if (count <= 0)
		return -1;
	BRect first = ChainRow(index, 0);
	int visual = (int)floorf((y - first.top) / kChainPitch);
	if (visual < 0)
		visual = 0;
	if (visual >= count)
		visual = count - 1;
	return slots[visual];
}

BRect
MixerView::KnobRow(int index, int knob) const
{
	const Song& song = fStudio->GetSong();
	const Track* track = channel_at(song, index);
	if (track == NULL)
		return BRect();
	int slots[4];
	int count = Filled(*track, slots);
	BRect add = ChainRow(index, count);
	float y = add.bottom + 28 + knob * 22;
	BRect editor = EditorRect(index);
	return BRect(editor.left + 8, y, editor.right - 8, y + 18);
}

int
MixerView::Filled(const Track& track, int* slots) const
{
	int count = 0;
	for (int slot = 0; slot < 4; slot++) {
		if (track.insert[slot].Length() > 0)
			slots[count++] = slot;
	}
	return count;
}

float
MixerView::MeterLevel(int index) const
{
	const Song& song = fStudio->GetSong();
	const Track* held = channel_at(song, index);
	if (held == NULL || !engine_ok())
		return 0;
	return engine_meter(held->name.String());
}

// Each FillRect is presented on its own. Invalidating the meter repaints that
// column through the strip background first, so the bar blinks. Paint the
// finished column offscreen and put it up in one blit.
static BBitmap* gMeterBits = NULL;
static BView* gMeterView = NULL;
static float gMeterW = -1.f;
static float gMeterH = -1.f;
static int gMeterPx[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };

static float
snap_y(float y)
{
	return (float)(int)(y + 0.5f);
}

static void
paint_meter(BView* view, BRect meter, float level)
{
	float meterH = meter.Height();
	if (meterH < 1.f)
		meterH = 1.f;
	float yZero = snap_y(meter.bottom - kFaderUnity * meterH);
	float yHot = snap_y(meter.bottom - kFaderHot * meterH);
	rgb_color dimGreen = ui_rgb(22, 58, 34);
	rgb_color dimYellow = ui_rgb(72, 62, 20);
	rgb_color dimRed = ui_rgb(72, 24, 24);
	rgb_color litGreen = ui_rgb(72, 210, 96);
	rgb_color litYellow = ui_rgb(232, 198, 48);
	rgb_color litRed = ui_rgb(220, 56, 52);
	ui_fill(view, meter, ui_rgb(10, 10, 12));
	ui_fill(view, BRect(meter.left + 1, yZero, meter.right - 1, meter.bottom - 1),
		dimGreen);
	ui_fill(view, BRect(meter.left + 1, yHot, meter.right - 1, yZero), dimYellow);
	ui_fill(view, BRect(meter.left + 1, meter.top, meter.right - 1, yHot), dimRed);
	if (level <= 0.01f)
		return;
	float yLevel = snap_y(meter.bottom - level * meterH);
	if (yLevel < yZero) {
		ui_fill(view, BRect(meter.left + 1, yZero, meter.right - 1,
			meter.bottom - 1), litGreen);
	} else {
		ui_fill(view, BRect(meter.left + 1, yLevel, meter.right - 1,
			meter.bottom - 1), litGreen);
	}
	if (level > kFaderUnity) {
		float top = yLevel > yHot ? yLevel : yHot;
		ui_fill(view, BRect(meter.left + 1, top, meter.right - 1, yZero),
			litYellow);
	}
	if (level > kFaderHot) {
		ui_fill(view, BRect(meter.left + 1, yLevel, meter.right - 1, yHot),
			litRed);
	}
}

static int
meter_pixels(BRect meter, float level)
{
	if (level <= 0.01f)
		return 0;
	float meterH = meter.Height();
	if (meterH < 1.f)
		meterH = 1.f;
	float yLevel = snap_y(meter.bottom - level * meterH);
	int px = (int)(meter.bottom - yLevel);
	if (px < 0)
		return 0;
	return px;
}

static bool
meter_buffer(float width, float height)
{
	if (gMeterBits != NULL && gMeterView != NULL
		&& width - gMeterW < 0.5f && gMeterW - width < 0.5f
		&& height - gMeterH < 0.5f && gMeterH - height < 0.5f)
		return true;
	delete gMeterBits;
	gMeterBits = NULL;
	gMeterView = NULL;
	BRect frame(0, 0, width, height);
	gMeterBits = new BBitmap(frame, B_RGB32, true);
	if (gMeterBits == NULL || gMeterBits->InitCheck() != B_OK
		|| !gMeterBits->IsValid()) {
		delete gMeterBits;
		gMeterBits = NULL;
		return false;
	}
	gMeterView = new BView(frame, "meter", B_FOLLOW_NONE, 0);
	gMeterBits->AddChild(gMeterView);
	gMeterW = width;
	gMeterH = height;
	return true;
}

void
MixerView::DrawMeter(int index)
{
	BRect meter = MeterRect(index);
	if (meter.Width() < 1.f || meter.Height() < 1.f)
		return;
	float level = MeterLevel(index);
	if (index >= 0 && index < 8)
		gMeterPx[index] = meter_pixels(meter, level);
	BRect local(0, 0, meter.Width(), meter.Height());
	if (!meter_buffer(local.Width(), local.Height()) || !gMeterBits->Lock()) {
		paint_meter(fDraw, meter, level);
		return;
	}
	paint_meter(gMeterView, local, level);
	gMeterView->Sync();
	gMeterBits->Unlock();
	fDraw->DrawBitmap(gMeterBits, local, meter);
}

void
MixerView::PumpMeters()
{
	if (IsHidden() || !engine_ok() || Window() == NULL)
		return;
	const Song& song = fStudio->GetSong();
	int count = channel_count(song);
	if (count > 8)
		count = 8;
	for (int i = 0; i < count; i++) {
		BRect meter = MeterRect(i);
		int px = meter_pixels(meter, MeterLevel(i));
		if (gMeterPx[i] == px)
			continue;
		DrawMeter(i);
	}
}

void
MixerView::ResetKnobs(Track& track, int slot)
{
	track.insertOn[slot] = true;
	for (int knob = 0; knob < 3; knob++)
		track.knob[slot][knob] = 0.5f;
}

void
MixerView::NoteInsertRemoved(int track, int slot)
{
	if (fOpen != track)
		return;
	if (fEdit > slot)
		fEdit--;
}

void
MixerView::ReorderChain(int trackIndex, int fromSlot, int toSlot)
{
	Song& song = fStudio->GetSong();
	Track* held = channel_at(song, trackIndex);
	if (held == NULL)
		return;
	Track& track = *held;
	if (fromSlot < 0 || fromSlot >= 4 || track.insert[fromSlot].Length() == 0)
		return;
	if (fromSlot == toSlot)
		return;

	int order[4];
	int count = 0;
	int fromVis = -1;
	int toVis = -1;
	for (int slot = 0; slot < 4; slot++) {
		if (track.insert[slot].Length() == 0)
			continue;
		if (slot == fromSlot)
			fromVis = count;
		if (slot == toSlot)
			toVis = count;
		order[count++] = slot;
	}
	if (fromVis < 0 || count == 0)
		return;
	if (toSlot < 0 || toSlot >= 4 || track.insert[toSlot].Length() == 0)
		toVis = count;
	if (toVis == fromVis)
		return;

	// The dropped row takes that position. Top of the list stays first.
	int rest[4];
	int nrest = 0;
	for (int i = 0; i < count; i++) {
		if (i == fromVis)
			continue;
		rest[nrest++] = order[i];
	}
	int dest = toVis;
	if (dest > nrest)
		dest = nrest;
	if (dest < 0)
		dest = 0;
	int next[4];
	int written = 0;
	for (int i = 0; i < dest; i++)
		next[written++] = rest[i];
	next[written++] = order[fromVis];
	for (int i = dest; i < nrest; i++)
		next[written++] = rest[i];

	Track old = track;
	for (int i = 0; i < written; i++) {
		int src = next[i];
		track.insert[i] = old.insert[src];
		track.insertOn[i] = old.insertOn[src];
		for (int knob = 0; knob < 3; knob++)
			track.knob[i][knob] = old.knob[src][knob];
		if (src == fromSlot)
			fEdit = i;
	}
	for (int i = written; i < 4; i++) {
		track.insert[i].SetTo("");
		ResetKnobs(track, i);
	}
	plugin_apply_chain(trackIndex, song);
}

Hit
MixerView::HitAt(BPoint where) const
{
	Hit hit;
	if (IsHidden() || !Bounds().Contains(where))
		return hit;
	const Song& song = fStudio->GetSong();
	int open = OpenIndex();
	for (int i = 0; i < channel_count(song); i++) {
		if (!ChannelRect(i).Contains(where))
			continue;
		const Track* held = channel_at(song, i);
		if (held == NULL)
			continue;
		hit.track = i;
		const Track& track = *held;
		int slots[4];
		int count = Filled(track, slots);
		if (i == open && fPage == kPageFx) {
			for (int visual = 0; visual < count; visual++) {
				if (!ChainRow(i, visual).Contains(where))
					continue;
				hit.area = kHitMixerInsert;
				hit.slot = slots[visual];
				return hit;
			}
			if (ChainRow(i, count).Contains(where)) {
				hit.area = kHitMixerInsert;
				hit.slot = count < 4 ? count : 4;
				for (int slot = 0; slot < 4; slot++) {
					if (track.insert[slot].Length() == 0) {
						hit.slot = slot;
						break;
					}
				}
				return hit;
			}
		}
		for (int slot = 0; slot < 4; slot++) {
			if (track.insert[slot].Length() > 0)
				continue;
			hit.area = kHitMixerInsert;
			hit.slot = slot;
			return hit;
		}
		return hit;
	}
	return hit;
}

void
MixerView::Draw(BRect updateRect)
{
	const Song& song = fStudio->GetSong();
	int count = channel_count(song);
	for (int i = 0; i < count; i++) {
		BRect meter = MeterRect(i);
		meter.InsetBy(-1, -1);
		if (meter.Contains(updateRect)) {
			DrawMeter(i);
			return;
		}
	}

	// A plugin drag invalidates the strips under the label on every move.
	// Painting them as separate fills presents each fill, so the channels
	// flash. One blit of the finished mixer does not.
	BRect bounds = Bounds();
	if (PrepareBuffer(bounds) && fBuffer->Lock()) {
		fDraw = fBufferView;
		BFont font;
		GetFont(&font);
		fDraw->SetFont(&font);
		PaintMixer();
		fBufferView->Sync();
		fBuffer->Unlock();
		fDraw = this;
		if (!updateRect.IsValid())
			updateRect = bounds;
		DrawBitmap(fBuffer, updateRect, updateRect);
		return;
	}
	fDraw = this;
	PaintMixer();
}

// IEC 60417-5009. The gap sits at 12 o'clock. Bright means the plug is heard.
static BRect
header_power(BRect editor)
{
	return BRect(editor.left + 6, editor.top + 4, editor.left + 22,
		editor.top + 20);
}

static BRect
row_power(BRect row)
{
	return BRect(row.left + 14, row.top + 2, row.left + 30, row.bottom - 2);
}

static void
draw_power(BView* view, BRect box, bool on)
{
	view->SetHighColor(on ? ui_rgb(240, 240, 244) : ui_rgb(96, 96, 104));
	view->SetPenSize(1.5f);
	float cx = floorf((box.left + box.right) * 0.5f) + 0.5f;
	float cy = floorf((box.top + box.bottom) * 0.5f) + 1.5f;
	float radius = 4.5f;
	BRect circle(cx - radius, cy - radius, cx + radius, cy + radius);
	view->StrokeArc(circle, 125.f, 290.f);
	view->StrokeLine(BPoint(cx, cy - 0.5f), BPoint(cx, circle.top - 2.f));
	view->SetPenSize(1.f);
}

void
MixerView::PaintMixer()
{
	const Song& song = fStudio->GetSong();
	const Drag& drag = fStudio->GetDrag();
	int open = OpenIndex();
	ui_fill(fDraw, Bounds(), ui_rgb(20, 20, 24));

	BRect bar = BarRect();
	ui_fill(fDraw, bar, ui_rgb(48, 48, 56));
	fDraw->SetHighColor(ui_line());
	fDraw->StrokeLine(BPoint(bar.left, bar.bottom), BPoint(bar.right, bar.bottom));
	for (int dot = 0; dot < 3; dot++) {
		float y = 6 + dot * 4;
		ui_fill(fDraw, BRect(8, y, 18, y + 2), ui_dim());
	}
	ui_text(fDraw, BPoint(26, 15), "Console", ui_text(), 12);
	if (song.hasMaster) {
		char path[96];
		const char* out = song.master.output.Length() > 0
			? song.master.output.String() : "HDMI";
		snprintf(path, sizeof(path), "Tracks sum to Master | %s", out);
		ui_text(fDraw, BPoint(92, 15), path, ui_dim(), 11);
	}
	const char* hint = fStudio->MixerDetached() ? "drop on the bottom to dock"
		: "drag out";
	fDraw->SetFontSize(10);
	float hintW = fDraw->StringWidth(hint);
	if (bar.Width() > hintW + 120)
		ui_text(fDraw, BPoint(bar.right - hintW - 8, 15), hint, ui_dim(), 10);

	for (int i = 0; i < channel_count(song); i++) {
		const Track* held = channel_at(song, i);
		if (held == NULL)
			continue;
		const Track& track = *held;
		BRect channel = ChannelRect(i);
		BRect narrow = NarrowRect(i);
		bool expanded = i == open;
		rgb_color body = track.bus ? ui_rgb(42, 36, 24)
			: (i == song.selectedTrack ? ui_rgb(36, 36, 42) : ui_rgb(28, 28, 32));
		ui_fill(fDraw, channel, body);
		ui_fill(fDraw, BRect(channel.left, channel.top, channel.right,
			channel.top + 3), track.color);
		fDraw->SetHighColor(ui_line());
		fDraw->StrokeLine(BPoint(channel.right, channel.top),
			BPoint(channel.right, channel.bottom));

		fDraw->PushState();
		fDraw->ClipToRect(narrow);
		fDraw->PushState();
		fDraw->ClipToRect(BRect(narrow.left + 4, narrow.top + 4, narrow.right - 4,
			narrow.top + 18));
		ui_text(fDraw, BPoint(narrow.left + 4, narrow.top + 16),
			track.name.String(), ui_text(), 11);
		fDraw->PopState();

		BRect pan = PanRect(i);
		float labelY = pan.top + 11;
		ui_text(fDraw, BPoint(narrow.left + 2, labelY), "L", ui_dim(), 10);
		ui_text(fDraw, BPoint(narrow.right - 10, labelY), "R", ui_dim(), 10);
		draw_pan(fDraw, pan, track.pan, track.color);

		char dbText[16];
		format_db(fader_db(track.fader), dbText, sizeof(dbText));
		fDraw->SetFontSize(12);
		float dbW = fDraw->StringWidth(dbText);
		float dbX = (narrow.left + narrow.right - dbW) / 2.f - 6.f;
		ui_text(fDraw, BPoint(dbX, narrow.top + 48), dbText, ui_text(), 12);
		ui_text(fDraw, BPoint(dbX + dbW + 3, narrow.top + 48), "dB", ui_dim(), 9);

		BRect fader = FaderRect(i);
		ui_fill(fDraw, BRect(fader.left + 5, fader.top, fader.right - 5,
			fader.bottom), ui_rgb(12, 12, 14));
		for (int mark = 0; mark < kFaderScaleCount; mark++) {
			if (kFaderScale[mark].label == NULL)
				continue;
			float y = fader.bottom - kFaderScale[mark].pos * fader.Height();
			fDraw->SetHighColor(ui_rgb(72, 72, 80));
			fDraw->StrokeLine(BPoint(fader.left - 3, y), BPoint(fader.left, y));
			fDraw->SetFontSize(9);
			float labelW = fDraw->StringWidth(kFaderScale[mark].label);
			ui_text(fDraw, BPoint(fader.left - 5 - labelW, y + 3),
				kFaderScale[mark].label, ui_dim(), 9);
		}
		BRect cap = cap_rect(fader, track.fader);
		ui_fill(fDraw, cap, ui_rgb(214, 214, 220));
		fDraw->SetHighColor(ui_rgb(40, 40, 46));
		fDraw->StrokeLine(BPoint(cap.left + 2, cap.top + 6),
			BPoint(cap.right - 2, cap.top + 6));

		DrawMeter(i);

		float by = narrow.bottom - 18;
		ui_button(fDraw, BRect(narrow.left + 4, by, narrow.left + 22,
			narrow.bottom - 2), "M", track.mute, ui_rgb(180, 150, 40));
		ui_button(fDraw, BRect(narrow.left + 26, by, narrow.left + 44,
			narrow.bottom - 2), "S", track.solo, ui_rgb(196, 164, 48));
		bool fxOn = expanded && fPage == kPageFx;
		bool sendOn = expanded && fPage == kPageRoute;
		int used = 0;
		for (int slot = 0; slot < 4; slot++) {
			if (track.insert[slot].Length() > 0)
				used++;
		}
		char fxLabel[16];
		if (used > 0)
			snprintf(fxLabel, sizeof(fxLabel), "FX%d", used);
		else
			snprintf(fxLabel, sizeof(fxLabel), "FX");
		ui_button(fDraw, FxRect(i), fxLabel, fxOn, ui_accent());
		ui_button(fDraw, SendRect(i), "Send", sendOn, ui_accent());
		fDraw->PopState();
		bool drop = drag.moved && drag.kind == kDragEffect
			&& drag.hover.track == i && drag.hover.area == kHitMixerInsert;
		if (drop) {
			fDraw->SetHighColor(ui_accent());
			fDraw->StrokeRect(channel);
		}

		if (!expanded)
			continue;

		BRect editor = EditorRect(i);
		ui_fill(fDraw, editor, ui_rgb(34, 34, 40));
		fDraw->SetHighColor(ui_line());
		fDraw->StrokeLine(BPoint(editor.left, editor.top),
			BPoint(editor.left, editor.bottom));
		if (fPage == kPageRoute) {
			ui_text(fDraw, BPoint(editor.left + 8, editor.top + 18), "Routing",
				ui_text(), 12);
			ui_button(fDraw, CloseRect(i), "Close", false, ui_accent());
			BRect input = InputRect(i);
			ui_fill(fDraw, input, ui_rgb(26, 26, 30));
			fDraw->PushState();
			fDraw->ClipToRect(input);
			ui_text(fDraw, BPoint(input.left + 8, input.top + 12), "Input",
				ui_dim(), 10);
			EngineInput rows[8];
			int nIn = 0;
			if (engine_ok())
				nIn = engine_inputs(track.name.String(), rows, 8);
			if (nIn < 1) {
				ui_text(fDraw, BPoint(input.left + 8, input.top + 26),
					"not connected", ui_text(), 11);
			}
			for (int row = 0; row < nIn; row++) {
				char line[220];
				snprintf(line, sizeof(line), "%s   %s", rows[row].port,
					rows[row].other);
				ui_text(fDraw, BPoint(input.left + 8, input.top + 26 + row * 14),
					line, ui_text(), 11);
			}
			fDraw->PopState();
			BRect output = RouteRow(i, 0);
			ui_fill(fDraw, output, ui_rgb(26, 26, 30));
			ui_text(fDraw, BPoint(output.left + 8, output.top + 12), "Output",
				ui_dim(), 10);
			const char* mainOut = track.output.Length() > 0
				? track.output.String() : "Master";
			ui_text(fDraw, BPoint(output.left + 8, output.top + 24), mainOut,
				ui_text(), 12);
			for (int slot = 0; slot < 2; slot++) {
				BRect row = RouteRow(i, slot + 1);
				ui_fill(fDraw, row, ui_rgb(26, 26, 30));
				char title[16];
				snprintf(title, sizeof(title), "Send %d", slot + 1);
				ui_text(fDraw, BPoint(row.left + 8, row.top + 12), title,
					ui_dim(), 10);
				const char* dest = track.send[slot].Length() > 0
					? track.send[slot].String() : "Off";
				ui_text(fDraw, BPoint(row.left + 8, row.top + 24), dest,
					ui_text(), 12);
			}
			continue;
		}
		draw_power(fDraw, header_power(editor), track.chainOn);
		ui_text(fDraw, BPoint(editor.left + 26, editor.top + 18), "Inserts",
			track.chainOn ? ui_text() : ui_dim(), 12);
		ui_button(fDraw, CloseRect(i), "Close", false, ui_accent());
		ui_text(fDraw, BPoint(editor.left + 8, editor.top + 36), "top first",
			ui_dim(), 10);

		int slots[4];
		int count = Filled(track, slots);
		for (int visual = 0; visual < count; visual++) {
			int slot = slots[visual];
			BRect row = ChainRow(i, visual);
			bool selected = slot == fEdit;
			bool hot = drag.moved
				&& (drag.kind == kDragEffect || drag.kind == kDragChain)
				&& drag.hover.area == kHitMixerInsert
				&& drag.hover.track == i && drag.hover.slot == slot;
			ui_fill(fDraw, row, hot ? ui_mix(ui_accent(), 24, 0.5f)
				: (selected ? ui_rgb(48, 56, 68) : ui_rgb(26, 26, 30)));
			if (selected) {
				fDraw->SetHighColor(ui_accent());
				fDraw->StrokeLine(BPoint(row.left, row.top),
					BPoint(row.left, row.bottom));
			}
			for (int grip = 0; grip < 3; grip++) {
				float gy = row.top + 4 + grip * 3;
				ui_fill(fDraw, BRect(row.left + 4, gy, row.left + 12, gy + 1),
					ui_dim());
			}
			bool heard = track.chainOn && track.insertOn[slot];
			draw_power(fDraw, row_power(row), heard);
			char label[64];
			snprintf(label, sizeof(label), "%d  %s", visual + 1,
				track.insert[slot].String());
			fDraw->PushState();
			BRect clip = row;
			clip.left += 32;
			clip.right -= 4;
			fDraw->ClipToRect(clip);
			ui_text(fDraw, BPoint(row.left + 34, row.top + 15), label,
				heard ? ui_text() : ui_dim(), 11);
			fDraw->PopState();
		}

		BRect add = ChainRow(i, count);
		bool addHot = drag.moved
			&& (drag.kind == kDragEffect || drag.kind == kDragChain)
			&& drag.hover.area == kHitMixerInsert && drag.hover.track == i
			&& drag.hover.slot >= count;
		ui_fill(fDraw, add, addHot ? ui_mix(ui_accent(), 24, 0.4f)
			: ui_rgb(26, 26, 30));
		ui_text(fDraw, BPoint(add.left + 8, add.top + 12),
			count < 4 ? "+  Add" : "Inserts full", ui_dim(), 11);

		if (fEdit < 0 || fEdit >= 4 || track.insert[fEdit].Length() == 0)
			continue;
		ui_text(fDraw, BPoint(editor.left + 8, add.bottom + 22),
			track.insert[fEdit].String(), ui_text(), 12);
		const Effect* effect = song.FindEffect(track.insert[fEdit].String());
		int knobs = param_slots(song, track.insert[fEdit].String());
		for (int knob = 0; knob < knobs; knob++) {
			BRect row = KnobRow(i, knob);
			if (row.bottom > editor.bottom)
				break;
			const char* label = "";
			if (effect != NULL && knob < effect->paramCount)
				label = effect->paramName[knob].String();
			ui_text(fDraw, BPoint(row.left, row.top + 13), label,
				ui_dim(), 11);
			BRect trackRect(row.left + 58, row.top + 6, row.right, row.top + 10);
			ui_fill(fDraw, trackRect, ui_rgb(16, 16, 18));
			float x = trackRect.left
				+ track.knob[fEdit][knob] * trackRect.Width();
			ui_fill(fDraw, BRect(x - 4, row.top + 2, x + 4, row.top + 14),
				ui_text());
		}
	}
}

static int
first_empty_insert(const Track& track)
{
	for (int slot = 0; slot < 4; slot++) {
		if (track.insert[slot].Length() == 0)
			return slot;
	}
	return -1;
}

// A track's main out is Master or Off. The master bus is HDMI or Off.
// HDMI means the system:playback ports already held by ALSA default.
static bool
choose_output(BView* view, BPoint where, Track& track, bool master)
{
	const char* options[2];
	int count = 0;
	if (master) {
		options[count++] = "HDMI";
		options[count++] = "Off";
	} else {
		options[count++] = "Master";
		options[count++] = "Off";
	}
	char current[32];
	current[0] = '\0';
	if (engine_ok())
		engine_output_label(track.name.String(), current, (int)sizeof(current));
	if (current[0] == '\0') {
		const char* shown = track.output.String();
		snprintf(current, sizeof(current), "%s",
			shown[0] != '\0' ? shown : (master ? "HDMI" : "Master"));
	}
	BPopUpMenu menu("output", false, false);
	for (int i = 0; i < count; i++) {
		BMenuItem* item = new BMenuItem(options[i], NULL);
		if (strcmp(current, options[i]) == 0)
			item->SetMarked(true);
		menu.AddItem(item);
	}
	BMenuItem* chosen = menu.Go(view->ConvertToScreen(where));
	if (chosen == NULL)
		return false;
	if (!engine_set_output(track.name.String(), chosen->Label()))
		return false;
	engine_output_label(track.name.String(), current, (int)sizeof(current));
	if (current[0] != '\0')
		track.output = current;
	return true;
}

static bool
choose_input(BView* view, BPoint where, const char* route, int channel)
{
	EngineEnd choices[16];
	int count = engine_input_choices(route, channel, choices, 16);
	if (count < 1)
		return false;
	BPopUpMenu menu("input", false, false);
	for (int i = 0; i < count; i++) {
		BMenuItem* item = new BMenuItem(choices[i].label, NULL);
		if (choices[i].current)
			item->SetMarked(true);
		menu.AddItem(item);
	}
	BMenuItem* chosen = menu.Go(view->ConvertToScreen(where));
	if (chosen == NULL)
		return false;
	const char* id = "";
	for (int i = 0; i < count; i++) {
		if (strcmp(choices[i].label, chosen->Label()) == 0) {
			id = choices[i].id;
			break;
		}
	}
	return engine_set_input(route, channel, id);
}

void
MixerView::MouseDown(BPoint where)
{
	MakeFocus(true);
	if (BarRect().Contains(where)) {
		int32 clicks = 1;
		if (Window() != NULL && Window()->CurrentMessage() != NULL)
			Window()->CurrentMessage()->FindInt32("clicks", &clicks);
		if (clicks >= 2) {
			if (fStudio->MixerDetached())
				Window()->PostMessage(kMsgAttachMixer);
			else {
				BPoint origin = ConvertToScreen(BPoint(0, 0));
				origin.x += 28;
				origin.y -= 36;
				fStudio->DetachMixer(origin);
			}
			return;
		}
		SetMouseEventMask(B_POINTER_EVENTS);
		fPull = where;
		Drag& drag = fStudio->GetDrag();
		drag.kind = kDragConsole;
		drag.origin = ConvertToScreen(where);
		drag.moved = false;
		drag.index = -1;
		return;
	}

	Song& song = fStudio->GetSong();
	int open = OpenIndex();
	for (int i = 0; i < channel_count(song); i++) {
		if (!ChannelRect(i).Contains(where))
			continue;
		Track* held = channel_at(song, i);
		if (held == NULL)
			return;
		if (!held->bus)
			song.selectedTrack = i;
		Track& track = *held;
		BRect narrow = NarrowRect(i);

		if (BRect(narrow.left + 4, narrow.bottom - 18, narrow.left + 22,
				narrow.bottom - 2).Contains(where)) {
			track.mute = !track.mute;
			if (!engine_set_mute(track.name.String(), track.mute ? 1 : 0))
				track.mute = !track.mute;
			fStudio->InvalidateSong();
			return;
		}
		if (BRect(narrow.left + 26, narrow.bottom - 18, narrow.left + 44,
				narrow.bottom - 2).Contains(where)) {
			track.solo = !track.solo;
			if (!engine_set_solo(track.name.String(), track.solo ? 1 : 0))
				track.solo = !track.solo;
			fStudio->InvalidateSong();
			return;
		}
		if (FxRect(i).Contains(where)) {
			if (open == i && fPage == kPageFx)
				fOpen = -1;
			else {
				fOpen = i;
				fPage = kPageFx;
				int slots[4];
				int count = Filled(track, slots);
				fEdit = count > 0 ? slots[0] : 0;
			}
			fStudio->InvalidateSong();
			return;
		}
		if (SendRect(i).Contains(where)) {
			if (open == i && fPage == kPageRoute)
				fOpen = -1;
			else {
				fOpen = i;
				fPage = kPageRoute;
			}
			fStudio->InvalidateSong();
			return;
		}
		if (i == open && CloseRect(i).Contains(where)) {
			fOpen = -1;
			fStudio->InvalidateSong();
			return;
		}

		if (i == open && fPage == kPageRoute) {
			if (InputRect(i).Contains(where)) {
				EngineInput rows[8];
				int nIn = engine_inputs(track.name.String(), rows, 8);
				int channel = 0;
				float line = InputRect(i).top + 18.f;
				if (where.y >= line)
					channel = (int)((where.y - line) / 14.f);
				if (channel < 0)
					channel = 0;
				if (nIn > 0 && channel >= nIn)
					channel = nIn - 1;
				if (choose_input(this, where, track.name.String(), channel))
					fStudio->InvalidateSong();
				return;
			}
			if (RouteRow(i, 0).Contains(where)) {
				if (choose_output(this, where, track, track.bus))
					fStudio->InvalidateSong();
				return;
			}
			for (int slot = 0; slot < 2; slot++) {
				if (!RouteRow(i, slot + 1).Contains(where))
					continue;
				BPopUpMenu menu("send", false, false);
				BMenuItem* off = new BMenuItem("Off", NULL);
				off->SetMarked(track.send[slot].Length() == 0);
				menu.AddItem(off);
				for (int other = 0; other < (int)song.tracks.size(); other++) {
					if (other == i)
						continue;
					BMenuItem* item = new BMenuItem(
						song.tracks[other].name.String(), NULL);
					item->SetMarked(track.send[slot]
						== song.tracks[other].name);
					menu.AddItem(item);
				}
				if (song.hasMaster && track.name != song.master.name) {
					BMenuItem* item = new BMenuItem(
						song.master.name.String(), NULL);
					item->SetMarked(track.send[slot] == song.master.name);
					menu.AddItem(item);
				}
				BMenuItem* chosen = menu.Go(ConvertToScreen(where));
				if (chosen == NULL)
					return;
				BString was = track.send[slot];
				if (strcmp(chosen->Label(), "Off") == 0)
					track.send[slot].SetTo("");
				else
					track.send[slot] = chosen->Label();
				if (!engine_set_send(track.name.String(), slot,
					track.send[slot].String()))
					track.send[slot] = was;
				fStudio->InvalidateSong();
				return;
			}
		}

		if (i == open && fPage == kPageFx) {
			if (header_power(EditorRect(i)).Contains(where)) {
				track.chainOn = !track.chainOn;
				plugin_apply_bypass(i, song);
				fStudio->InvalidateSong();
				return;
			}
			int slots[4];
			int count = Filled(track, slots);
			for (int visual = 0; visual < count; visual++) {
				if (!ChainRow(i, visual).Contains(where))
					continue;
				if (row_power(ChainRow(i, visual)).Contains(where)) {
					int slot = slots[visual];
					track.insertOn[slot] = !track.insertOn[slot];
					plugin_apply_bypass(i, song);
					fStudio->InvalidateSong();
					return;
				}
				fEdit = slots[visual];
				if (ui_secondary_click(this)) {
					ui_popup_remove(this, where, i, slots[visual]);
					fStudio->InvalidateSong();
					return;
				}
				int32 clicks = 1;
				if (Window() != NULL && Window()->CurrentMessage() != NULL)
					Window()->CurrentMessage()->FindInt32("clicks", &clicks);
				if (clicks >= 2) {
					const Effect* effect = song.FindEffect(
						track.insert[fEdit].String());
					if (effect != NULL)
						show_instrument_window(effect, track.name.String());
					fStudio->InvalidateSong();
					return;
				}
				SetMouseEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
				Drag& drag = fStudio->GetDrag();
				drag.kind = kDragChain;
				drag.index = i;
				drag.grab = (float)slots[visual];
				drag.origin = ConvertToScreen(where);
				drag.moved = false;
				drag.name = track.insert[slots[visual]];
				drag.hover = Hit();
				drag.hover.track = i;
				drag.hover.slot = slots[visual];
				drag.hover.area = kHitMixerInsert;
				Invalidate();
				return;
			}
			if (ChainRow(i, count).Contains(where) && count < 4) {
				int slot = first_empty_insert(track);
				BString before = track.insert[slot];
				if (ui_choose_effect(this, where, song, &track.insert[slot])
					&& track.insert[slot] != before) {
					ResetKnobs(track, slot);
					fEdit = slot;
					plugin_apply_chain(i, song);
				}
				fStudio->InvalidateSong();
				return;
			}
			BRect title = KnobRow(i, 0);
			title.top -= 22;
			title.bottom = title.top + 16;
			if (fEdit >= 0 && fEdit < 4 && track.insert[fEdit].Length() > 0
				&& title.Contains(where)) {
				if (ui_secondary_click(this)) {
					ui_popup_remove(this, where, i, fEdit);
					fStudio->InvalidateSong();
					return;
				}
				BString before = track.insert[fEdit];
				if (ui_choose_effect(this, where, song, &track.insert[fEdit])
					&& track.insert[fEdit] != before) {
					ResetKnobs(track, fEdit);
					plugin_apply_chain(i, song);
				}
				fStudio->InvalidateSong();
				return;
			}
			if (fEdit >= 0 && fEdit < 4 && track.insert[fEdit].Length() > 0) {
				int knobs = param_slots(song, track.insert[fEdit].String());
				for (int knob = 0; knob < knobs; knob++) {
					if (!KnobRow(i, knob).Contains(where))
						continue;
					SetMouseEventMask(B_POINTER_EVENTS);
					fKnob = knob;
					float live[3];
					int got = plugin_insert_params(track.name.String(),
						track.insert[fEdit].String(), live, 3);
					if (knob < got)
						track.knob[fEdit][knob] = live[knob];
					Drag& drag = fStudio->GetDrag();
					drag.kind = kDragKnob;
					drag.index = i;
					drag.grab = track.knob[fEdit][knob];
					drag.origin = ConvertToScreen(where);
					drag.moved = true;
					Invalidate();
					return;
				}
			}
		}

		SetMouseEventMask(B_POINTER_EVENTS);
		Drag& drag = fStudio->GetDrag();
		drag.origin = ConvertToScreen(where);
		drag.index = i;
		drag.moved = true;
		if (PanRect(i).Contains(where)) {
			drag.kind = kDragPan;
			drag.grab = track.pan;
		} else if (FaderRect(i).Contains(where) || MeterRect(i).Contains(where)) {
			drag.kind = kDragFader;
			drag.grab = track.fader;
		} else {
			drag.kind = kDragNone;
		}
		return;
	}
}

void
MixerView::MouseMoved(BPoint where, uint32 transit, const BMessage* message)
{
	(void)transit;
	(void)message;
	Drag& drag = fStudio->GetDrag();
	if (drag.kind == kDragConsole) {
		BPoint screen = ConvertToScreen(where);
		if (!fStudio->MixerDetached()) {
			if (!ui_past_threshold(screen, drag.origin))
				return;
			fStudio->DetachMixer(BPoint(screen.x - fPull.x, screen.y - fPull.y));
			return;
		}
		drag.moved = true;
		fStudio->MoveDetachedMixer(BPoint(screen.x - fPull.x, screen.y - fPull.y));
		return;
	}
	if (drag.kind == kDragChain) {
		BPoint screen = ConvertToScreen(where);
		if (!drag.moved) {
			if (!ui_past_threshold(screen, drag.origin))
				return;
			drag.moved = true;
		}
		int track = drag.index;
		int from = (int)drag.grab;
		int dest = ChainSlotAt(track, where.y);
		if (dest >= 0 && dest != from)
			ReorderChain(track, from, dest);
		drag.grab = (float)fEdit;
		drag.hover.track = track;
		drag.hover.area = kHitMixerInsert;
		drag.hover.slot = fEdit;
		Invalidate();
		return;
	}
	if (drag.kind == kDragKnob) {
		Song& song = fStudio->GetSong();
		Track* track = channel_at(song, drag.index);
		if (track == NULL)
			return;
		if (fEdit < 0 || fEdit >= 4 || fKnob < 0 || fKnob > 2)
			return;
		float dx = ConvertToScreen(where).x - drag.origin.x;
		float next = ui_clampf(drag.grab + dx / 90.f, 0, 1);
		track->knob[fEdit][fKnob] = next;
		plugin_set_insert_param(track->name.String(),
			track->insert[fEdit].String(), fKnob, next);
		Invalidate();
		return;
	}
	if (drag.index < 0)
		return;
	Song& song = fStudio->GetSong();
	Track* track = channel_at(song, drag.index);
	if (track == NULL)
		return;
	BPoint screen = ConvertToScreen(where);
	if (drag.kind == kDragFader) {
		float dy = screen.y - drag.origin.y;
		float next = engine_set_gain(track->name.String(),
			ui_clampf(drag.grab - dy / 110.f, 0, 1));
		BRect fader = FaderRect(drag.index);
		// Separate rects. A bounding union would cover the meter and flash it.
		BRect oldCap = cap_rect(fader, track->fader);
		BRect newCap = cap_rect(fader, next);
		oldCap.InsetBy(-1, -1);
		newCap.InsetBy(-1, -1);
		BRegion dirty;
		dirty.Include(oldCap);
		dirty.Include(newCap);
		dirty.Include(db_rect(NarrowRect(drag.index)));
		track->fader = next;
		Invalidate(&dirty);
	} else if (drag.kind == kDragPan) {
		float dx = screen.x - drag.origin.x;
		track->pan = engine_set_pan(track->name.String(),
			ui_clampf(drag.grab + dx / 50.f, -1, 1));
		BRect pan = PanRect(drag.index);
		// The thumb stands proud of the groove.
		pan.InsetBy(-2, -5);
		Invalidate(pan);
	}
}

void
MixerView::MouseUp(BPoint where)
{
	Drag& drag = fStudio->GetDrag();
	if (drag.kind == kDragConsole) {
		fStudio->EndConsoleDrag(ConvertToScreen(where));
		drag = Drag();
		return;
	}
	if (drag.kind == kDragChain) {
		int track = drag.index;
		int from = (int)drag.grab;
		BPoint screen = ConvertToScreen(where);
		bool moved = drag.moved || ui_past_threshold(screen, drag.origin);
		drag = Drag();
		if (moved) {
			int dest = ChainSlotAt(track, where.y);
			if (dest >= 0)
				ReorderChain(track, from, dest);
		}
		fStudio->InvalidateSong();
		return;
	}
	if (drag.kind == kDragKnob) {
		Song& song = fStudio->GetSong();
		Track* track = channel_at(song, drag.index);
		if (track != NULL && fEdit >= 0 && fEdit < 4 && fKnob >= 0 && fKnob < 3
			&& track->insert[fEdit].Length() > 0) {
			float value = track->knob[fEdit][fKnob];
			if (fabsf(value - drag.grab) >= 0.005f) {
				const Effect* effect = song.FindEffect(track->insert[fEdit].String());
				const char* label = "param";
				if (effect != NULL && fKnob < effect->paramCount
					&& effect->paramName[fKnob].Length() > 0)
					label = effect->paramName[fKnob].String();
				bool heard = plugin_set_insert_param(track->name.String(),
					track->insert[fEdit].String(), fKnob, value);
				if (heard) {
					fprintf(stderr, "plugin: param %s on %s %s %.2f\n",
						label, track->name.String(),
						track->insert[fEdit].String(), value);
				}
			}
		}
		drag = Drag();
		return;
	}
	if (drag.kind == kDragFader || drag.kind == kDragPan
		|| drag.kind == kDragEffect || drag.kind == kDragFile)
		fStudio->EndDrag(ConvertToScreen(where));
}
