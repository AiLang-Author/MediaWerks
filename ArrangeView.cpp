#include "ArrangeView.h"

#include <Bitmap.h>
#include <InterfaceDefs.h>
#include <MenuItem.h>
#include <Message.h>
#include <PopUpMenu.h>
#include <Window.h>

#include "Commands.h"
#include <cmath>
#include <stdio.h>
#include <vector>

#include "FaderScale.h"
#include "Peaks.h"
#include "Ui.h"
#include "WaveDraw.h"

ArrangeView::ArrangeView(Studio* studio)
	:
	BView(BRect(0, 0, 10, 10), "arrange", B_FOLLOW_NONE,
		B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE | B_NAVIGABLE),
	fStudio(studio),
	fDraw(this),
	fBuffer(NULL),
	fBufferView(NULL),
	fAuto(-1),
	fReadout(false),
	fReadBeat(0),
	fReadValue(0.75f)
{
	// No server erase before Draw. The offscreen blit covers the update.
	SetViewColor(B_TRANSPARENT_COLOR);
}

ArrangeView::~ArrangeView()
{
	delete fBuffer;
	fBuffer = NULL;
	fBufferView = NULL;
}

bool
ArrangeView::PrepareBuffer(BRect bounds)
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
	fBufferView = new BView(fBuffer->Bounds(), "arrange-buf", B_FOLLOW_NONE, 0);
	fBuffer->AddChild(fBufferView);
	return true;
}

float
ArrangeView::ContentWidth() const
{
	const Song& song = fStudio->GetSong();
	return song.SongBeats() * song.beatWidth + 64.f;
}

float
ArrangeView::MaxScroll() const
{
	float extra = ContentWidth() - Bounds().Width();
	return extra > 0 ? extra : 0;
}

BRect
ArrangeView::Scrollbar() const
{
	return BRect(0, Bounds().Height() - 12, Bounds().Width(), Bounds().Height());
}

float
ArrangeView::ThumbWidth() const
{
	float content = ContentWidth();
	float viewW = Bounds().Width();
	if (content < 1)
		return viewW;
	float thumb = viewW * (viewW / content);
	if (thumb < 28)
		thumb = 28;
	if (thumb > viewW)
		thumb = viewW;
	return thumb;
}

float
ArrangeView::BeatToX(float beat) const
{
	const Song& song = fStudio->GetSong();
	return beat * song.beatWidth - fStudio->ScrollX();
}

float
ArrangeView::XToBeat(float x) const
{
	const Song& song = fStudio->GetSong();
	if (song.beatWidth < 1)
		return 0;
	return (x + fStudio->ScrollX()) / song.beatWidth;
}

Hit
ArrangeView::HitAt(BPoint where) const
{
	Hit hit;
	if (!Bounds().Contains(where) || Scrollbar().Contains(where))
		return hit;
	const Song& song = fStudio->GetSong();
	hit.area = kHitArrange;
	hit.track = song.TrackAt(where.y);
	hit.beat = XToBeat(where.x);
	return hit;
}

void
ArrangeView::DrawWave(const Clip& clip, BRect body)
{
	if (fDraw == NULL || !body.IsValid() || clip.peakId < 0)
		return;
	int stored = peaks_channels(clip.peakId);
	const float* mn = peaks_min(clip.peakId);
	const float* mx = peaks_max(clip.peakId);
	int columns = peaks_columns(clip.peakId);
	int spc = peaks_samples_per_column(clip.peakId);
	int rate = peaks_sample_rate(clip.peakId);
	if (mn == NULL || mx == NULL || stored < 1 || columns < 1 || spc < 1
		|| rate < 1)
		return;
	int channels = stored > 1 ? 2 : 1;

	const Song& song = fStudio->GetSong();
	float bpm = song.bpm > 1.f ? song.bpm : 120.f;
	float beatWidth = song.beatWidth > 1.f ? song.beatWidth : 1.f;
	double samplesPerBeat = (double)rate * 60.0 / (double)bpm;
	float waveBeats = clip.waveBeats > 0 ? clip.waveBeats : clip.lengthBeats;

	int x0 = (int)floorf(body.left);
	int x1 = (int)ceilf(body.right);
	if (x0 < 0)
		x0 = 0;
	int viewRight = (int)Bounds().Width();
	if (x1 > viewRight)
		x1 = viewRight;
	int npx = x1 - x0;
	if (npx <= 0)
		return;
	if (npx > 8192)
		npx = 8192;

	std::vector<float> pmin((size_t)npx * (size_t)channels, 1.f);
	std::vector<float> pmax((size_t)npx * (size_t)channels, -1.f);
	for (int i = 0; i < npx; i++) {
		float beat = XToBeat((float)x0 + (float)i + 0.5f);
		float local = beat - clip.startBeat;
		if (local < 0.f || local >= waveBeats)
			continue;
		double source = (double)clip.offsetBeats + (double)local;
		if (clip.sourceBeats > 0
			&& (source < 0 || source >= (double)clip.sourceBeats))
			continue;
		double sample = source * samplesPerBeat;
		double sampleEnd = sample + samplesPerBeat / (double)beatWidth;
		int c0 = (int)(sample / (double)spc);
		int c1 = (int)(sampleEnd / (double)spc);
		if (c0 < 0)
			c0 = 0;
		if (c1 < c0)
			c1 = c0;
		if (c0 >= columns)
			continue;
		if (c1 >= columns)
			c1 = columns - 1;
		for (int c = 0; c < channels; c++) {
			float lo = 1.f;
			float hi = -1.f;
			for (int k = c0; k <= c1; k++) {
				size_t at = (size_t)k * (size_t)stored + (size_t)c;
				float a = mn[at];
				float b = mx[at];
				if (a < lo)
					lo = a;
				if (b > hi)
					hi = b;
			}
			pmin[(size_t)i * (size_t)channels + (size_t)c] = lo;
			pmax[(size_t)i * (size_t)channels + (size_t)c] = hi;
		}
	}

	WavePalette pal;
	pal.body = clip.color;
	pal.border = clip.color;
	pal.wave = ui_mix(clip.color, 255, 0.62f);
	pal.mid = ui_mix(clip.color, 0, 0.55f);
	pal.hot = ui_rgb(245, 205, 90);
	if (clip.muted)
		pal.wave = ui_mix(pal.wave, 40, 0.65f);

	float laneH = body.Height() / (float)channels;
	if (laneH < 2.f)
		laneH = 2.f;
	fDraw->PushState();
	fDraw->ClipToRect(body);
	for (int c = 0; c < channels; c++) {
		WaveLane lane;
		lane.y0 = body.top + (float)c * laneH;
		lane.h = laneH - 1.f;
		if (lane.h < 2.f)
			lane.h = 2.f;
		lane.vzoom = 1.f;
		lane.gain = 0.92f;
		WaveDrawMidLine(fDraw, lane, (float)x0, (float)(x0 + npx), pal);
		WaveDrawPeaks(fDraw, lane, (float)x0, npx, &pmin[(size_t)c],
			&pmax[(size_t)c], channels, pal);
	}
	fDraw->PopState();
}

void
ArrangeView::DrawMidiNotes(const Clip& clip, BRect body)
{
	if (body.Width() < 2.f || body.Height() < 2.f)
		return;
	const Song& song = fStudio->GetSong();
	float clipEnd = clip.startBeat + clip.lengthBeats;
	int low = 127;
	int high = 0;
	int count = 0;
	for (size_t i = 0; i < song.notes.size(); i++) {
		const MidiNote& note = song.notes[i];
		if (note.track != clip.track)
			continue;
		float end = note.startBeat + note.lengthBeats;
		if (end <= clip.startBeat + 0.001f || note.startBeat >= clipEnd - 0.001f)
			continue;
		if (note.pitch < low)
			low = note.pitch;
		if (note.pitch > high)
			high = note.pitch;
		count++;
	}
	if (count == 0)
		return;
	if (low < 0)
		low = 0;
	if (high > 127)
		high = 127;
	// Each note is a bar. A wide pitch range overlaps instead of turning
	// the bars into hairlines. High pitches sit toward the top of the clip.
	float rowH = 9.f;
	if (rowH > body.Height() - 2.f)
		rowH = body.Height() - 2.f;
	if (rowH < 4.f)
		rowH = 4.f;
	float travel = body.Height() - rowH;
	if (travel < 0.f)
		travel = 0.f;
	fDraw->PushState();
	fDraw->ClipToRect(body);
	for (size_t i = 0; i < song.notes.size(); i++) {
		const MidiNote& note = song.notes[i];
		if (note.track != clip.track)
			continue;
		float end = note.startBeat + note.lengthBeats;
		if (end <= clip.startBeat + 0.001f || note.startBeat >= clipEnd - 0.001f)
			continue;
		float left = BeatToX(note.startBeat);
		float right = BeatToX(end);
		if (left < body.left)
			left = body.left;
		if (right > body.right)
			right = body.right;
		if (right < left + 4.f)
			right = left + 4.f;
		float y = body.top + travel * 0.5f;
		if (high > low)
			y = body.top + (high - note.pitch) / (float)(high - low) * travel;
		int velocity = note.velocity;
		if (velocity < 1)
			velocity = 1;
		if (velocity > 127)
			velocity = 127;
		float bright = 0.72f + 0.24f * ((float)velocity / 127.f);
		fDraw->SetHighColor(ui_mix(clip.color, 255, bright));
		fDraw->FillRect(BRect(left + 1.f, y, right - 1.f, y + rowH - 1.f));
	}
	fDraw->PopState();
}

float
ArrangeView::LaneValue(float y, float top, float bottom) const
{
	float span = bottom - top;
	if (span < 1.f)
		span = 1.f;
	return ui_clampf(1.f - (y - top) / span, 0.f, 1.f);
}

static float
lane_y(const AutoLane& spec, float value, float top, float bottom)
{
	float span = bottom - top;
	if (span < 1.f)
		span = 1.f;
	float y = bottom - lane_norm(spec, value) * span;
	if (y < top)
		y = top;
	if (y > bottom)
		y = bottom;
	return y;
}

int
ArrangeView::AutoPointAt(int track, const AutoLane& spec, BPoint where,
	float top, float bottom) const
{
	const Song& song = fStudio->GetSong();
	int found = -1;
	float best = 8.f;
	for (int i = 0; i < (int)song.autos.size(); i++) {
		const AutoPoint& point = song.autos[(size_t)i];
		if (!point.Matches(track, spec))
			continue;
		float x = BeatToX(point.beat);
		float py = lane_y(spec, point.value, top, bottom);
		float dx = where.x - x;
		float dy = where.y - py;
		float distance = sqrtf(dx * dx + dy * dy);
		if (distance < best) {
			best = distance;
			found = i;
		}
	}
	return found;
}

int
ArrangeView::PlaceAutoPoint(Song& song, int track, const AutoLane& spec,
	float beat, float value)
{
	AutoPoint point;
	point.track = track;
	point.kind = spec.kind;
	point.slot = spec.kind == 2 ? spec.slot : 0;
	point.param = spec.kind == 2 ? spec.param : 0;
	point.beat = beat < 0.f ? 0.f : beat;
	point.value = value;
	song.autos.push_back(point);
	return (int)song.autos.size() - 1;
}

int
ArrangeView::TouchAuto(Song& song, int track, const AutoLane& spec,
	float beat, float value)
{
	if (beat < 0.f)
		beat = 0.f;
	int found = -1;
	float best = 0.08f;
	for (int i = 0; i < (int)song.autos.size(); i++) {
		const AutoPoint& point = song.autos[(size_t)i];
		if (!point.Matches(track, spec))
			continue;
		float distance = fabsf(point.beat - beat);
		if (distance < best) {
			best = distance;
			found = i;
		}
	}
	if (found >= 0) {
		song.autos[(size_t)found].value = value;
		return found;
	}
	return PlaceAutoPoint(song, track, spec, beat, value);
}

void
ArrangeView::DeleteAutoPoint(int index)
{
	Song& song = fStudio->GetSong();
	if (index < 0 || index >= (int)song.autos.size())
		return;
	fStudio->PushUndo();
	song.autos.erase(song.autos.begin() + index);
	fAuto = -1;
	fReadout = false;
	fStudio->CommitEdit();
}

void
ArrangeView::DrawLane(int track, int lane, BRect rect)
{
	const Song& song = fStudio->GetSong();
	if (!rect.IsValid() || rect.bottom <= rect.top)
		return;
	AutoLane spec = song.LaneSpec(track, lane);
	ui_fill(fDraw, rect, ui_rgb(14, 20, 28));
	float span = rect.Height();
	if (span < 1.f)
		span = 1.f;
	fDraw->SetHighColor(ui_rgb(32, 48, 64));
	if (spec.kind == 0) {
		const float marks[] = { 0.f, -6.f, -12.f, -24.f };
		for (int i = 0; i < 4; i++) {
			float y = rect.bottom - fader_pos_from_db(marks[i]) * span;
			if (y < rect.top || y > rect.bottom)
				continue;
			fDraw->StrokeLine(BPoint(rect.left, y), BPoint(rect.right, y));
		}
	} else if (spec.kind == 1) {
		float mid = (rect.top + rect.bottom) * 0.5f;
		fDraw->StrokeLine(BPoint(rect.left, mid), BPoint(rect.right, mid));
	} else {
		for (int i = 1; i <= 3; i++) {
			float y = rect.bottom - (0.25f * (float)i) * span;
			fDraw->StrokeLine(BPoint(rect.left, y), BPoint(rect.right, y));
		}
	}

	rgb_color line = ui_rgb(72, 164, 255);
	fDraw->SetHighColor(ui_rgb(22, 42, 62));
	float right = rect.right;
	for (float x = rect.left; x <= right; x += 2.f) {
		float value = song.ValueAt(track, spec, XToBeat(x));
		float y = lane_y(spec, value, rect.top, rect.bottom);
		fDraw->StrokeLine(BPoint(x, y), BPoint(x, rect.bottom));
	}
	fDraw->SetHighColor(line);
	fDraw->SetPenSize(2);
	bool started = false;
	BPoint previous;
	for (float x = rect.left; x <= right; x += 2.f) {
		float value = song.ValueAt(track, spec, XToBeat(x));
		float y = lane_y(spec, value, rect.top, rect.bottom);
		BPoint at(x, y);
		if (started)
			fDraw->StrokeLine(previous, at);
		previous = at;
		started = true;
	}
	fDraw->SetPenSize(1);

	for (int i = 0; i < (int)song.autos.size(); i++) {
		const AutoPoint& point = song.autos[(size_t)i];
		if (!point.Matches(track, spec))
			continue;
		float x = BeatToX(point.beat);
		if (x < rect.left - 8.f || x > rect.right + 8.f)
			continue;
		float y = lane_y(spec, point.value, rect.top, rect.bottom);
		bool on = i == fAuto;
		fDraw->SetHighColor(on ? ui_rgb(255, 255, 255) : line);
		fDraw->FillEllipse(BRect(x - 4.f, y - 4.f, x + 4.f, y + 4.f));
		if (on) {
			fDraw->SetHighColor(line);
			fDraw->StrokeEllipse(BRect(x - 5.f, y - 5.f, x + 5.f, y + 5.f));
		}
	}

	if (fReadout && fAuto >= 0 && fAuto < (int)song.autos.size()
		&& song.autos[(size_t)fAuto].Matches(track, spec)) {
		char label[48];
		lane_format(spec, fReadValue, label, (int)sizeof(label));
		float x = BeatToX(fReadBeat) + 8.f;
		float y = lane_y(spec, fReadValue, rect.top, rect.bottom) - 2.f;
		if (y < rect.top + 12.f)
			y = rect.top + 12.f;
		ui_text(fDraw, BPoint(x, y), label, ui_rgb(220, 236, 255), 11);
	}
	fDraw->SetHighColor(ui_line());
	fDraw->StrokeLine(BPoint(rect.left, rect.bottom),
		BPoint(rect.right, rect.bottom));
}

void
ArrangeView::DrawClip(const Clip& clip, int index)
{
	const Song& song = fStudio->GetSong();
	float x0 = BeatToX(clip.startBeat);
	float x1 = BeatToX(clip.startBeat + clip.lengthBeats);
	float y0 = song.TrackTop(clip.track) + 3;
	float y1 = y0 + song.trackHeight - 10;
	if (x1 < 0 || x0 > Bounds().Width() || y1 < 0)
		return;

	rgb_color color = clip.color;
	if (clip.muted)
		color = ui_mix(clip.color, 20, 0.62f);
	BRect rect(x0, y0, x1, y1);
	BRect title(rect.left, rect.top, rect.right, rect.top + 14);
	ui_fill(fDraw, rect, ui_mix(color, 18, 0.42f));
	ui_fill(fDraw, title, color);

	fDraw->PushState();
	fDraw->ClipToRect(title.InsetByCopy(3, 0));
	ui_text(fDraw, BPoint(title.left + 4, title.top + 11), clip.name.String(),
		ui_rgb(255, 255, 255), 11);
	fDraw->PopState();
	if (clip.muted) {
		fDraw->SetHighColor(ui_rgb(20, 20, 24));
		float midY = title.top + 7;
		fDraw->StrokeLine(BPoint(title.left + 3, midY), BPoint(title.right - 3, midY));
	}

	BRect body(rect.left + 1, title.bottom + 1, rect.right - 1, rect.bottom - 1);
	if (clip.audio && clip.peakId >= 0)
		DrawWave(clip, body);
	else if (!clip.audio)
		DrawMidiNotes(clip, body);
	else {
		fDraw->PushState();
		fDraw->ClipToRect(body);
		fDraw->SetHighColor(ui_mix(color, 245, 0.35f));
		if (clip.sourceBeats > 0) {
			float mid = (body.top + body.bottom) / 2.f;
			fDraw->StrokeLine(BPoint(body.left, mid), BPoint(body.right, mid));
		} else {
			float mid = (body.top + body.bottom) / 2;
			float amp = (body.Height() - 2) / 2;
			for (int x = (int)body.left; x < (int)body.right; x += 2) {
				int n = (index * 1103515245 + x * 12345) & 0x7fffffff;
				float h = (n % 100) / 100.f * amp;
				fDraw->StrokeLine(BPoint(x, mid - h), BPoint(x, mid + h));
			}
		}
		fDraw->PopState();
	}

	if (index == song.selectedClip) {
		fDraw->SetHighColor(ui_rgb(255, 255, 255));
		fDraw->SetPenSize(2);
		fDraw->StrokeRect(rect);
		fDraw->SetPenSize(1);
		fDraw->StrokeLine(BPoint(rect.left + 3, rect.top + 16),
			BPoint(rect.left + 3, rect.bottom - 3));
		fDraw->StrokeLine(BPoint(rect.right - 3, rect.top + 16),
			BPoint(rect.right - 3, rect.bottom - 3));
	}
}

void
ArrangeView::Draw(BRect updateRect)
{
	BRect bounds = Bounds();
	if (PrepareBuffer(bounds) && fBuffer->Lock()) {
		fDraw = fBufferView;
		PaintArrange();
		fBufferView->Sync();
		fBuffer->Unlock();
		fDraw = this;
		if (!updateRect.IsValid())
			updateRect = bounds;
		DrawBitmap(fBuffer, updateRect, updateRect);
		return;
	}
	fDraw = this;
	PaintArrange();
}

void
ArrangeView::PaintArrange()
{
	const Song& song = fStudio->GetSong();
	const Drag& drag = fStudio->GetDrag();
	BRect bounds = Bounds();
	ui_fill(fDraw, bounds, ui_app());

	float laneTop = song.rulerHeight;
	float laneBottom = Scrollbar().top - 1;
	for (int i = 0; i < (int)song.tracks.size(); i++) {
		float y = song.TrackTop(i);
		if (y > laneBottom)
			break;
		float clipBottom = y + song.trackHeight - 1;
		if (clipBottom > laneBottom)
			clipBottom = laneBottom;
		BRect lane(0, y, bounds.Width(), clipBottom);
		rgb_color fill = (i % 2) ? ui_lane_alt() : ui_lane();
		if (i == song.selectedTrack)
			fill = ui_mix(fill, 255, 0.06f);
		ui_fill(fDraw, lane, fill);
		int guides = song.tracks[i].channels;
		if ((guides == 1 || guides == 2) && clipBottom > y + 8) {
			float top = y + 4;
			float bottom = clipBottom - 4;
			float band = (bottom - top) / (float)guides;
			fDraw->SetHighColor(ui_rgb(48, 48, 56));
			for (int g = 0; g < guides; g++) {
				float mid = top + ((float)g + 0.5f) * band;
				fDraw->StrokeLine(BPoint(0, mid), BPoint(bounds.Width(), mid));
			}
		}
		fDraw->SetHighColor(ui_line());
		fDraw->StrokeLine(BPoint(0, clipBottom), BPoint(bounds.Width(), clipBottom));
		int lanes = song.LaneCount(i);
		for (int lane = 0; lane < lanes; lane++) {
			float laneY = 0;
			float laneEnd = 0;
			if (!song.LaneBounds(i, lane, &laneY, &laneEnd))
				continue;
			if (laneY > laneBottom)
				break;
			if (laneEnd > laneBottom)
				laneEnd = laneBottom;
			DrawLane(i, lane, BRect(0, laneY, bounds.Width(), laneEnd));
		}
	}

	ui_fill(fDraw, BRect(0, 0, bounds.Width(), laneTop - 1), ui_chrome());

	float songBeats = song.SongBeats() + song.beatsPerBar;
	fDraw->SetFontSize(10);
	for (float beat = 0; beat <= songBeats; beat += 1) {
		float x = BeatToX(beat);
		if (x < -2 || x > bounds.Width() + 2)
			continue;
		bool bar = ((int)beat % song.beatsPerBar) == 0;
		fDraw->SetHighColor(bar ? ui_rgb(78, 78, 88) : ui_rgb(44, 44, 50));
		fDraw->StrokeLine(BPoint(x, laneTop), BPoint(x, laneBottom));
		if (bar) {
			char label[16];
			snprintf(label, sizeof(label), "%d",
				(int)(beat / song.beatsPerBar) + 1);
			ui_text(fDraw, BPoint(x + 3, 12), label, ui_dim(), 10);
		}
	}

	if (song.loop) {
		float x0 = BeatToX(song.loopStart);
		float x1 = BeatToX(song.loopEnd);
		ui_fill(fDraw, BRect(x0, 0, x1, 3), ui_accent());
	}

	for (size_t i = 0; i < song.sections.size(); i++) {
		const Section& section = song.sections[i];
		float x0 = BeatToX(section.startBeat);
		float x1 = BeatToX(section.startBeat + section.lengthBeats);
		BRect rect(x0 + 1, 16, x1 - 2, laneTop - 3);
		if (rect.right < 0 || rect.left > bounds.Width())
			continue;
		fDraw->SetHighColor(section.color);
		fDraw->FillRoundRect(rect, 3, 3);
		fDraw->PushState();
		fDraw->ClipToRect(rect.InsetByCopy(4, 0));
		ui_text(fDraw, BPoint(rect.left + 5, rect.top + 12), section.name.String(),
			ui_rgb(255, 255, 255), 11);
		fDraw->PopState();
	}

	float rangeX0 = 0;
	float rangeX1 = 0;
	bool showRange = song.rangeOn;
	if (showRange) {
		float a = song.rangeStart;
		float b = song.rangeEnd;
		if (b < a) {
			float swap = a;
			a = b;
			b = swap;
		}
		rangeX0 = BeatToX(a);
		rangeX1 = BeatToX(b);
		if (rangeX1 - rangeX0 < 2) {
			rangeX0 -= 1;
			rangeX1 += 1;
		}
		ui_fill(fDraw, BRect(rangeX0, laneTop, rangeX1, laneBottom),
			ui_rgb(40, 70, 100));
	}

	for (size_t i = 0; i < song.clips.size(); i++)
		DrawClip(song.clips[i], (int)i);

	if (showRange) {
		fDraw->SetHighColor(ui_accent());
		fDraw->StrokeLine(BPoint(rangeX0, laneTop), BPoint(rangeX0, laneBottom));
		fDraw->StrokeLine(BPoint(rangeX1, laneTop), BPoint(rangeX1, laneBottom));
	}

	if (drag.moved && drag.kind == kDragInstrument && drag.hover.track >= 0
		&& (drag.hover.area == kHitArrange || drag.hover.area == kHitTrack)) {
		float y = song.TrackTop(drag.hover.track) + 2;
		fDraw->SetHighColor(ui_accent());
		fDraw->SetPenSize(2);
		fDraw->StrokeRect(BRect(0, y, bounds.Width(), y + song.trackHeight - 6));
		fDraw->SetPenSize(1);
	}

	if (drag.moved && drag.kind == kDragFile && drag.hover.area == kHitArrange
		&& drag.hover.track >= 0) {
		float beat = song.Snap(drag.hover.beat);
		float x = BeatToX(beat);
		float y = song.TrackTop(drag.hover.track) + 3;
		BRect ghost(x, y, x + 8 * song.beatWidth, y + song.trackHeight - 10);
		fDraw->SetHighColor(ui_rgb(210, 210, 220));
		fDraw->SetPenSize(2);
		fDraw->StrokeRect(ghost);
		fDraw->SetPenSize(1);
	}

	if (song.showMarkers) {
		for (size_t i = 0; i < song.marks.size(); i++) {
			float x = BeatToX(song.marks[i].beat);
			if (x < -40 || x > bounds.Width() + 8)
				continue;
			fDraw->SetHighColor(ui_rgb(232, 176, 64));
			fDraw->FillTriangle(BPoint(x - 4, 18), BPoint(x + 4, 18),
				BPoint(x, 26));
			if (song.marks[i].name.Length() > 0) {
				ui_text(fDraw, BPoint(x + 6, 28), song.marks[i].name.String(),
					ui_rgb(236, 196, 72), 10);
			}
		}
	}

	float head = BeatToX(song.playhead);
	if (head >= 0 && head <= bounds.Width()) {
		fDraw->SetHighColor(ui_playhead());
		fDraw->StrokeLine(BPoint(head, 0), BPoint(head, laneBottom));
		fDraw->FillTriangle(BPoint(head - 5, 0), BPoint(head + 5, 0),
			BPoint(head, 8));
	}

	float cut = BeatToX(song.cutBeat);
	if (cut >= -40 && cut <= bounds.Width() + 8) {
		fDraw->SetHighColor(ui_rgb(245, 245, 248));
		fDraw->SetPenSize(2);
		fDraw->StrokeLine(BPoint(cut, 0), BPoint(cut, laneBottom));
		fDraw->SetPenSize(1);
		BRect flag(cut + 2, 1, cut + 30, 13);
		ui_fill(fDraw, flag, ui_rgb(245, 245, 248));
		ui_text(fDraw, BPoint(flag.left + 3, 11), "Cut", ui_rgb(20, 20, 24), 10);
	}

	BRect bar = Scrollbar();
	ui_fill(fDraw, bar, ui_rgb(18, 18, 20));
	float maxScroll = MaxScroll();
	float thumb = ThumbWidth();
	float travel = bounds.Width() - thumb;
	float thumbX = 0;
	if (maxScroll > 0 && travel > 0)
		thumbX = (fStudio->ScrollX() / maxScroll) * travel;
	ui_fill(fDraw, BRect(thumbX, bar.top + 2, thumbX + thumb, bar.bottom - 2),
		ui_rgb(90, 90, 100));
}

static void
show_edit_menu(BView* view, BPoint where, bool hasClip, float beat)
{
	if (view == NULL || view->Window() == NULL)
		return;
	BPopUpMenu menu("edit", false, false);
	BMenuItem* cut = new BMenuItem("Cut", NULL, 'X', B_COMMAND_KEY);
	BMenuItem* copy = new BMenuItem("Copy", NULL, 'C', B_COMMAND_KEY);
	BMenuItem* paste = new BMenuItem("Paste", NULL, 'V', B_COMMAND_KEY);
	cut->SetEnabled(hasClip);
	copy->SetEnabled(hasClip);
	menu.AddItem(cut);
	menu.AddItem(copy);
	menu.AddItem(paste);
	BMenuItem* chosen = menu.Go(view->ConvertToScreen(where));
	if (chosen == NULL)
		return;
	BMessage message(kMsgMenuAction);
	if (chosen == cut)
		message.AddString("action", "editor-cut");
	else if (chosen == copy)
		message.AddString("action", "editor-copy");
	else if (chosen == paste) {
		message.AddString("action", "editor-paste");
		message.AddFloat("beat", beat);
	} else
		return;
	view->Window()->PostMessage(&message);
}

void
ArrangeView::MouseDown(BPoint where)
{
	MakeFocus(true);
	Song& song = fStudio->GetSong();
	Drag& drag = fStudio->GetDrag();

	if (Scrollbar().Contains(where)) {
		SetMouseEventMask(B_POINTER_EVENTS);
		drag.kind = kDragArrangeScroll;
		drag.grab = fStudio->ScrollX();
		drag.origin = ConvertToScreen(where);
		drag.moved = true;
		return;
	}

	// Right-click a node removes it. Everywhere else the click selects
	// the clip under the pointer and offers cut, copy, and paste.
	if (ui_secondary_click(this)) {
		int track = song.TrackAt(where.y);
		float beat = XToBeat(where.x);
		if (beat < 0)
			beat = 0;
		int laneTrack = -1;
		int laneIndex = 0;
		float laneTop = 0;
		float laneBottom = 0;
		if (song.AutoLaneAt(where.y, &laneTrack, &laneIndex, &laneTop, &laneBottom)) {
			AutoLane spec = song.LaneSpec(laneTrack, laneIndex);
			int index = AutoPointAt(laneTrack, spec, where, laneTop, laneBottom);
			song.selectedTrack = laneTrack;
			if (index >= 0)
				DeleteAutoPoint(index);
			return;
		}
		int clip = track >= 0 ? song.ClipAt(track, beat) : -1;
		if (track >= 0)
			song.selectedTrack = track;
		song.selectedClip = clip;
		fStudio->InvalidateArrange();
		show_edit_menu(this, where, clip >= 0, beat);
		return;
	}

	SetMouseEventMask(B_POINTER_EVENTS);

	int track = song.TrackAt(where.y);
	float beat = XToBeat(where.x);
	if (beat < 0)
		beat = 0;
	int clip = track >= 0 ? song.ClipAt(track, beat) : -1;
	int laneTrack = -1;
	int laneIndex = 0;
	float laneTop = 0;
	float laneBottom = 0;
	if (song.AutoLaneAt(where.y, &laneTrack, &laneIndex, &laneTop, &laneBottom)) {
		int tool = song.tool;
		AutoLane spec = song.LaneSpec(laneTrack, laneIndex);
		float value = lane_value(spec, LaneValue(where.y, laneTop, laneBottom));
		song.selectedTrack = laneTrack;
		song.selectedClip = -1;
		if (tool == kToolErase) {
			int index = AutoPointAt(laneTrack, spec, where, laneTop, laneBottom);
			if (index >= 0)
				DeleteAutoPoint(index);
			return;
		}
		if (tool == kToolPaint) {
			if (song.autoShape > 0) {
				fStudio->BakeAutoShape(song.autoShape, beat);
				return;
			}
			fStudio->PushUndo();
			int index = TouchAuto(song, laneTrack, spec, beat, value);
			drag.kind = kDragAutoDraw;
			drag.index = index;
			drag.grab = beat;
			drag.moved = true;
			drag.origin = ConvertToScreen(where);
			fAuto = index;
			fReadout = true;
			fReadBeat = beat;
			fReadValue = value;
			fStudio->InvalidateArrange();
			return;
		}
		int index = AutoPointAt(laneTrack, spec, where, laneTop, laneBottom);
		if (index < 0) {
			beat = song.Snap(beat);
			fStudio->PushUndo();
			index = PlaceAutoPoint(song, laneTrack, spec, beat, value);
			drag.moved = true;
		} else {
			beat = song.autos[(size_t)index].beat;
			value = song.autos[(size_t)index].value;
			drag.moved = false;
		}
		drag.kind = kDragAuto;
		drag.index = index;
		drag.origin = ConvertToScreen(where);
		fAuto = index;
		fReadout = true;
		fReadBeat = beat;
		fReadValue = value;
		fStudio->InvalidateArrange();
		return;
	}
	int32 clicks = 1;
	if (Window() != NULL && Window()->CurrentMessage() != NULL)
		Window()->CurrentMessage()->FindInt32("clicks", &clicks);
	// Double-click a MIDI lane, or a MIDI clip, opens the piano roll.
	// An audio clip stays in the arrange.
	if (clicks >= 2 && track >= 0 && track < (int)song.tracks.size()
		&& where.y >= song.rulerHeight && where.y < Scrollbar().top) {
		bool audioClip = clip >= 0 && song.clips[(size_t)clip].audio;
		bool midiClip = clip >= 0 && !song.clips[(size_t)clip].audio;
		if (!audioClip && (song.tracks[(size_t)track].midi || midiClip)) {
			drag.kind = kDragNone;
			song.selectedTrack = track;
			song.selectedClip = clip;
			BMessage open(kMsgOpenMidi);
			open.AddInt32("track", track);
			Window()->PostMessage(&open);
			fStudio->InvalidateArrange();
			return;
		}
	}
	bool onEdge = false;
	if (clip >= 0) {
		const Clip& picked = song.clips[clip];
		float edgeL = BeatToX(picked.startBeat);
		float edgeR = BeatToX(picked.startBeat + picked.lengthBeats);
		onEdge = fabsf(where.x - edgeL) <= 6.f
			|| fabsf(where.x - edgeR) <= 6.f;
	}

	float cutX = BeatToX(song.cutBeat);
	bool onCut = where.y >= song.rulerHeight && where.y < Scrollbar().top
		&& fabsf(where.x - cutX) <= 5.f;
	// A clip edge wins when it sits on the cut line, so the end can be pulled.
	if (!onEdge && (where.y < song.rulerHeight || onCut)) {
		float at = XToBeat(where.x);
		if (at < 0)
			at = 0;
		song.cutBeat = song.Snap(at);
		drag.kind = kDragCutLine;
		drag.moved = true;
		drag.origin = ConvertToScreen(where);
		fStudio->InvalidateArrange();
		return;
	}

	int tool = song.tool;
	if (tool < kToolPointer || tool > kToolListen)
		tool = kToolPointer;

	if (tool == kToolRange) {
		float at = song.Snap(beat);
		song.rangeOn = true;
		song.rangeStart = at;
		song.rangeEnd = at;
		drag.kind = kDragRange;
		drag.moved = true;
		drag.origin = ConvertToScreen(where);
		fStudio->InvalidateArrange();
		return;
	}

	if (tool == kToolListen) {
		song.playhead = song.Snap(beat);
		if (track >= 0)
			song.selectedTrack = track;
		if (clip >= 0)
			song.selectedClip = clip;
		if (!fStudio->IsPlaying())
			fStudio->TogglePlay();
		fStudio->InvalidateArrange();
		return;
	}

	if (tool == kToolPaint) {
		if (clip >= 0) {
			song.selectedTrack = track;
			song.selectedClip = clip;
			fStudio->InvalidateArrange();
			return;
		}
		if (track >= 0) {
			song.selectedTrack = track;
			fStudio->PaintClip(track, song.Snap(beat));
			return;
		}
		song.playhead = song.Snap(beat);
		fStudio->InvalidateArrange();
		return;
	}

	if (tool != kToolPointer) {
		if (clip < 0) {
			song.playhead = song.Snap(beat);
			if (track >= 0)
				song.selectedTrack = track;
			song.selectedClip = -1;
			fStudio->InvalidateArrange();
			return;
		}
		if (tool == kToolSplice) {
			if (song.NextOnTrack(clip) < 0) {
				song.selectedTrack = track;
				song.selectedClip = clip;
				fStudio->InvalidateArrange();
				return;
			}
			fStudio->CombineClip(clip);
			return;
		}
		if (tool == kToolErase) {
			fStudio->PushUndo();
			song.clips.erase(song.clips.begin() + clip);
			song.selectedTrack = track;
			song.selectedClip = -1;
			fStudio->CommitEdit();
			return;
		}
		if (tool == kToolMute) {
			fStudio->PushUndo();
			song.clips[clip].muted = !song.clips[clip].muted;
			song.selectedTrack = track;
			song.selectedClip = clip;
			fStudio->CommitEdit();
			return;
		}
	}

	if (track >= 0) {
		if (clip >= 0) {
			song.selectedTrack = track;
			song.selectedClip = clip;
			const Clip& picked = song.clips[clip];
			float edgeL = BeatToX(picked.startBeat);
			float edgeR = BeatToX(picked.startBeat + picked.lengthBeats);
			float fromLeft = fabsf(where.x - edgeL);
			float fromRight = fabsf(where.x - edgeR);
			drag.kind = kDragClip;
			if (fromLeft <= 6.f && fromLeft <= fromRight)
				drag.kind = kDragTrimStart;
			else if (fromRight <= 6.f)
				drag.kind = kDragTrimEnd;
			drag.index = clip;
			drag.grab = beat - picked.startBeat;
			drag.origin = ConvertToScreen(where);
			drag.moved = false;
			fStudio->InvalidateArrange();
			return;
		}
		song.selectedTrack = track;
	}
	song.selectedClip = -1;
	song.playhead = song.Snap(beat);
	fStudio->InvalidateArrange();
}

void
ArrangeView::MouseMoved(BPoint where, uint32 transit, const BMessage* message)
{
	(void)transit;
	(void)message;
	Song& song = fStudio->GetSong();
	float beat = XToBeat(where.x);
	if (beat < 0.f)
		beat = 0.f;
	song.pointerBeat = beat;
	Drag& drag = fStudio->GetDrag();
	if (drag.kind == kDragNone)
		return;

	BPoint screen = ConvertToScreen(where);
	if (drag.kind == kDragAuto || drag.kind == kDragAutoDraw) {
		Song& song = fStudio->GetSong();
		if (drag.index < 0 || drag.index >= (int)song.autos.size())
			return;
		if (drag.kind == kDragAuto && !drag.moved) {
			if (!ui_past_threshold(screen, drag.origin))
				return;
			fStudio->PushUndo();
			drag.moved = true;
		}
		AutoPoint held = song.autos[(size_t)drag.index];
		int track = held.track;
		AutoLane spec;
		spec.kind = held.kind;
		spec.slot = held.slot;
		spec.param = held.param;
		int lane = song.LaneIndex(track, spec);
		float top = 0;
		float bottom = 0;
		if (!song.LaneBounds(track, lane, &top, &bottom))
			return;
		float value = lane_value(spec, LaneValue(where.y, top, bottom));
		float beat = XToBeat(where.x);
		if (beat < 0.f)
			beat = 0.f;
		if (drag.kind == kDragAuto) {
			beat = song.Snap(beat);
			AutoPoint& point = song.autos[(size_t)drag.index];
			point.beat = beat;
			point.value = value;
		} else {
			float width = song.beatWidth < 1.f ? 1.f : song.beatWidth;
			float step = 8.f / width;
			if (step < 0.05f)
				step = 0.05f;
			float cursor = drag.grab;
			float dir = beat >= cursor ? 1.f : -1.f;
			int guard = 0;
			while (guard < 40 && fabsf(beat - cursor) >= step) {
				cursor += dir * step;
				drag.index = TouchAuto(song, track, spec, cursor, value);
				guard++;
			}
			drag.index = TouchAuto(song, track, spec, beat, value);
		}
		drag.grab = beat;
		fAuto = drag.index;
		fReadout = true;
		fReadBeat = beat;
		fReadValue = value;
		fStudio->InvalidateArrange();
		return;
	}
	if (drag.kind == kDragCutLine) {
		Song& song = fStudio->GetSong();
		float beat = XToBeat(where.x);
		if (beat < 0)
			beat = 0;
		song.cutBeat = song.Snap(beat);
		fStudio->InvalidateArrange();
		return;
	}

	if (drag.kind == kDragArrangeScroll) {
		float dx = screen.x - drag.origin.x;
		float travel = Bounds().Width() - ThumbWidth();
		float next = drag.grab;
		if (travel > 1)
			next += dx * (MaxScroll() / travel);
		fStudio->SetScrollX(next);
		return;
	}

	if (drag.kind == kDragRange) {
		Song& song = fStudio->GetSong();
		song.rangeEnd = song.Snap(XToBeat(where.x));
		fStudio->InvalidateArrange();
		return;
	}

	if (drag.kind == kDragTrimStart || drag.kind == kDragTrimEnd) {
		if (!drag.moved) {
			if (!ui_past_threshold(screen, drag.origin))
				return;
			fStudio->PushUndo();
			drag.moved = true;
		}
		Song& song = fStudio->GetSong();
		if (drag.index < 0 || drag.index >= (int)song.clips.size())
			return;
		if (drag.kind == kDragTrimStart)
			song.TrimStart(drag.index, XToBeat(where.x));
		else
			song.TrimEnd(drag.index, XToBeat(where.x));
		Clip& clip = song.clips[drag.index];
		song.selectedTrack = clip.track;
		song.selectedClip = drag.index;
		fStudio->InvalidateArrange();
		return;
	}

	if (drag.kind != kDragClip)
		return;
	if (!drag.moved) {
		if (!ui_past_threshold(screen, drag.origin))
			return;
		fStudio->PushUndo();
		drag.moved = true;
	}

	if (drag.index < 0 || drag.index >= (int)song.clips.size())
		return;
	Clip& clip = song.clips[drag.index];
	float start = song.Snap(XToBeat(where.x) - drag.grab);
	if (start < 0)
		start = 0;
	clip.startBeat = start;
	int track = song.TrackAt(where.y);
	if (track >= 0)
		clip.track = track;
	song.selectedTrack = clip.track;
	song.selectedClip = drag.index;
	fStudio->InvalidateArrange();
}

void
ArrangeView::MouseUp(BPoint where)
{
	Drag& drag = fStudio->GetDrag();
	int openTrack = -1;
	BPoint screen = ConvertToScreen(where);
	// A click that does not drag a MIDI clip opens the piano roll.
	if (drag.kind == kDragClip && !drag.moved
		&& !ui_past_threshold(screen, drag.origin)) {
		const Song& song = fStudio->GetSong();
		if (drag.index >= 0 && drag.index < (int)song.clips.size()) {
			const Clip& clip = song.clips[(size_t)drag.index];
			if (!clip.audio && clip.track >= 0)
				openTrack = clip.track;
		}
	}
	if (drag.kind == kDragAuto || drag.kind == kDragAutoDraw)
		fReadout = false;
	fStudio->EndDrag(screen);
	if (openTrack >= 0 && Window() != NULL) {
		BMessage open(kMsgOpenMidi);
		open.AddInt32("track", openTrack);
		Window()->PostMessage(&open);
	}
}

void
ArrangeView::KeyDown(const char* bytes, int32 numBytes)
{
	if (numBytes > 0 && (bytes[0] == B_DELETE || bytes[0] == B_BACKSPACE)
		&& fAuto >= 0) {
		DeleteAutoPoint(fAuto);
		return;
	}
	BView::KeyDown(bytes, numBytes);
}
