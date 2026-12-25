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

#include "Peaks.h"
#include "Ui.h"
#include "WaveDraw.h"

ArrangeView::ArrangeView(Studio* studio)
	:
	BView(BRect(0, 0, 10, 10), "arrange", B_FOLLOW_NONE,
		B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
	fStudio(studio),
	fDraw(this),
	fBuffer(NULL),
	fBufferView(NULL)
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

void
ArrangeView::DrawClip(const Clip& clip, int index)
{
	const Song& song = fStudio->GetSong();
	float x0 = BeatToX(clip.startBeat);
	float x1 = BeatToX(clip.startBeat + clip.lengthBeats);
	float y0 = song.rulerHeight + clip.track * song.trackHeight + 3;
	float bottomPad = song.showAuto ? 18.f : 7.f;
	float y1 = y0 + song.trackHeight - bottomPad;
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
		float y = laneTop + i * song.trackHeight;
		if (y > laneBottom)
			break;
		BRect lane(0, y, bounds.Width(), y + song.trackHeight - 1);
		if (lane.bottom > laneBottom)
			lane.bottom = laneBottom;
		rgb_color fill = (i % 2) ? ui_lane_alt() : ui_lane();
		if (i == song.selectedTrack)
			fill = ui_mix(fill, 255, 0.06f);
		ui_fill(fDraw, lane, fill);
		int guides = song.tracks[i].channels;
		if (guides == 1 || guides == 2) {
			float top = y + 4;
			float bottom = lane.bottom - 4;
			float band = (bottom - top) / (float)guides;
			fDraw->SetHighColor(ui_rgb(48, 48, 56));
			for (int g = 0; g < guides; g++) {
				float mid = top + ((float)g + 0.5f) * band;
				fDraw->StrokeLine(BPoint(0, mid), BPoint(bounds.Width(), mid));
			}
		}
		fDraw->SetHighColor(ui_line());
		fDraw->StrokeLine(BPoint(0, lane.bottom), BPoint(bounds.Width(), lane.bottom));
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

	if (song.showAuto) {
		for (int t = 0; t < (int)song.tracks.size(); t++) {
			float top = laneTop + (float)(t + 1) * song.trackHeight - 16.f;
			float bottom = top + 14.f;
			if (top > laneBottom)
				break;
			if (bottom > laneBottom)
				bottom = laneBottom;
			fDraw->SetHighColor(ui_rgb(70, 70, 78));
			fDraw->StrokeLine(BPoint(0, top), BPoint(bounds.Width(), top));
			float span = bottom - top;
			if (span < 1.f)
				span = 1.f;
			for (int kind = 0; kind < 3; kind++) {
				std::vector<const AutoPoint*> points;
				for (size_t i = 0; i < song.autos.size(); i++) {
					const AutoPoint& point = song.autos[i];
					if (point.track == t && point.kind == kind)
						points.push_back(&point);
				}
				for (size_t i = 1; i < points.size(); i++) {
					const AutoPoint* held = points[i];
					size_t j = i;
					while (j > 0 && points[j - 1]->beat > held->beat) {
						points[j] = points[j - 1];
						j--;
					}
					points[j] = held;
				}
				if (kind == 1)
					fDraw->SetHighColor(ui_rgb(120, 180, 255));
				else if (kind == 2)
					fDraw->SetHighColor(ui_rgb(110, 210, 140));
				else
					fDraw->SetHighColor(ui_rgb(245, 205, 90));
				for (size_t i = 0; i < points.size(); i++) {
					float x = BeatToX(points[i]->beat);
					float value = points[i]->value;
					if (kind == 1)
						value = (value + 1.f) * 0.5f;
					if (value < 0.f)
						value = 0.f;
					if (value > 1.f)
						value = 1.f;
					float y = bottom - value * span;
					fDraw->FillEllipse(BRect(x - 2.f, y - 2.f, x + 2.f, y + 2.f));
					if (i > 0) {
						float x0 = BeatToX(points[i - 1]->beat);
						float v0 = points[i - 1]->value;
						if (kind == 1)
							v0 = (v0 + 1.f) * 0.5f;
						if (v0 < 0.f)
							v0 = 0.f;
						if (v0 > 1.f)
							v0 = 1.f;
						float y0 = bottom - v0 * span;
						fDraw->StrokeLine(BPoint(x0, y0), BPoint(x, y));
					}
				}
			}
		}
	}

	if (showRange) {
		fDraw->SetHighColor(ui_accent());
		fDraw->StrokeLine(BPoint(rangeX0, laneTop), BPoint(rangeX0, laneBottom));
		fDraw->StrokeLine(BPoint(rangeX1, laneTop), BPoint(rangeX1, laneBottom));
	}

	if (drag.moved && drag.kind == kDragInstrument && drag.hover.track >= 0
		&& (drag.hover.area == kHitArrange || drag.hover.area == kHitTrack)) {
		float y = laneTop + drag.hover.track * song.trackHeight + 2;
		fDraw->SetHighColor(ui_accent());
		fDraw->SetPenSize(2);
		fDraw->StrokeRect(BRect(0, y, bounds.Width(), y + song.trackHeight - 6));
		fDraw->SetPenSize(1);
	}

	if (drag.moved && drag.kind == kDragFile && drag.hover.area == kHitArrange
		&& drag.hover.track >= 0) {
		float beat = song.Snap(drag.hover.beat);
		float x = BeatToX(beat);
		float y = laneTop + drag.hover.track * song.trackHeight + 3;
		BRect ghost(x, y, x + 8 * song.beatWidth, y + song.trackHeight - 7);
		fDraw->SetHighColor(ui_rgb(210, 210, 220));
		fDraw->SetPenSize(2);
		fDraw->StrokeRect(ghost);
		fDraw->SetPenSize(1);
	}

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

	// Right-click on an automation lane still writes pan (shift: plugin).
	// Everywhere else it selects the clip under the pointer and offers
	// cut, copy, and paste. Paste keeps the playhead where it is.
	if (ui_secondary_click(this)) {
		int track = song.TrackAt(where.y);
		float beat = XToBeat(where.x);
		if (beat < 0)
			beat = 0;
		if (song.showAuto && track >= 0 && where.y >= song.rulerHeight
			&& where.y < Scrollbar().top) {
			float row = song.rulerHeight + (float)track * song.trackHeight;
			float lane = row + song.trackHeight - 16.f;
			if (where.y >= lane && where.y < row + song.trackHeight) {
				float span = 14.f;
				float value = 1.f - (where.y - lane) / span;
				if (value < 0.f)
					value = 0.f;
				if (value > 1.f)
					value = 1.f;
				int kind = 1;
				BMessage* current = Window() != NULL
					? Window()->CurrentMessage() : NULL;
				int32 modifiers = 0;
				if (current != NULL)
					current->FindInt32("modifiers", &modifiers);
				if ((modifiers & B_SHIFT_KEY) != 0)
					kind = 2;
				if (kind == 1)
					value = value * 2.f - 1.f;
				song.selectedTrack = track;
				fStudio->AddAutoPoint(track, song.Snap(beat), value, kind);
				return;
			}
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

	if (song.showAuto && track >= 0 && where.y >= song.rulerHeight
		&& where.y < Scrollbar().top) {
		float row = song.rulerHeight + (float)track * song.trackHeight;
		float lane = row + song.trackHeight - 16.f;
		if (where.y >= lane && where.y < row + song.trackHeight) {
			float span = 14.f;
			float value = 1.f - (where.y - lane) / span;
			if (value < 0.f)
				value = 0.f;
			if (value > 1.f)
				value = 1.f;
			int kind = 0;
			BMessage* current = Window() != NULL ? Window()->CurrentMessage() : NULL;
			int32 buttons = 0;
			int32 modifiers = 0;
			if (current != NULL) {
				current->FindInt32("buttons", &buttons);
				current->FindInt32("modifiers", &modifiers);
			}
			// Right-click writes pan. Shift-click writes the first plugin knob.
			if ((modifiers & B_SHIFT_KEY) != 0)
				kind = 2;
			else if ((buttons & B_SECONDARY_MOUSE_BUTTON) != 0)
				kind = 1;
			if (kind == 1)
				value = value * 2.f - 1.f;
			song.selectedTrack = track;
			fStudio->AddAutoPoint(track, song.Snap(beat), value, kind);
			return;
		}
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
	Drag& drag = fStudio->GetDrag();
	if (drag.kind == kDragNone)
		return;

	BPoint screen = ConvertToScreen(where);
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

	Song& song = fStudio->GetSong();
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
	fStudio->EndDrag(screen);
	if (openTrack >= 0 && Window() != NULL) {
		BMessage open(kMsgOpenMidi);
		open.AddInt32("track", openTrack);
		Window()->PostMessage(&open);
	}
}
