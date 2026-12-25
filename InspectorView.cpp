#include "InspectorView.h"

#include <Bitmap.h>
#include <Window.h>
#include <cmath>
#include <cstring>
#include <vector>

#include "Dialogs.h"
#include "Ui.h"

// A short label that rides with the cursor until the button comes up.
// The app_server clears it on mouse-up. This is the only drag image the
// server actually draws.
static void
show_drag_label(BView* view, const char* label)
{
	if (label == NULL || label[0] == '\0')
		label = "Item";
	view->SetFontSize(12);
	float width = view->StringWidth(label) + 18.f;
	if (width < 72.f)
		width = 72.f;
	if (width > 190.f)
		width = 190.f;
	BRect frame(0, 0, (int)(width + 0.5f), 22);
	BBitmap* bitmap = new BBitmap(frame, B_RGBA32, true);
	if (bitmap == NULL || bitmap->InitCheck() != B_OK) {
		delete bitmap;
		return;
	}
	BView* off = new BView(frame, "drag", B_FOLLOW_NONE, B_WILL_DRAW);
	bitmap->AddChild(off);
	if (!bitmap->Lock()) {
		delete bitmap;
		return;
	}
	off->SetFontSize(12);
	off->SetHighColor(ui_rgb(32, 36, 44));
	off->FillRect(frame);
	off->SetHighColor(ui_accent());
	off->StrokeRect(frame);
	off->SetHighColor(ui_text());
	off->DrawString(label, BPoint(8, 16));
	off->Sync();
	bitmap->Unlock();

	BMessage message('drag');
	view->DragMessage(&message, bitmap, BPoint(-8, -24));
}

static bool
is_instrument(const Song& song, const char* name)
{
	const Effect* effect = song.FindEffect(name);
	return effect != NULL && effect->instrument;
}
static const char* kLoops[] = { "Drum Loop.wav", "Hat Loop.wav", "Perc Loop.wav" };
static const char* kPoolName[] = {
	"Media", "Samples", "Clips", "VST", "Bounces", "Mixdown"
};

static const char* kFolders[] = { "VST2", "LV2", "LADSPA", "CLAP", "VST3" };
static const int kEffectFolders = 5;
static const float kRowH = 22.f;
static const float kScrollW = 14.f;

InspectorView::InspectorView(Studio* studio)
	:
	BView(BRect(0, 0, 10, 10), "inspector", B_FOLLOW_NONE,
		B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
	fStudio(studio),
	fDraw(this),
	fBuffer(NULL),
	fBufferView(NULL),
	fTab(kTabFiles),
	fRootOpen(true),
	fDragShown(false),
	fScroll(0),
	fScrolling(false),
	fScrollGrab(0),
	fScrollY(0)
{
	// No server erase before Draw. The plugin label crosses this list
	// on the way to a channel, and separate fills flash each row.
	SetViewColor(B_TRANSPARENT_COLOR);
	for (int i = 0; i < 11; i++)
		fFolderOpen[i] = i < kEffectFolders;
	for (int i = 0; i < kFolderCount; i++)
		fPoolOpen[i] = false;
	fPoolOpen[kFolderMedia] = true;
	fPoolOpen[kFolderClips] = true;
	fPoolOpen[kFolderVst] = true;
}

InspectorView::~InspectorView()
{
	delete fBuffer;
	fBuffer = NULL;
	fBufferView = NULL;
}

bool
InspectorView::PrepareBuffer(BRect bounds)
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
	fBufferView = new BView(fBuffer->Bounds(), "inspector-buf", B_FOLLOW_NONE, 0);
	fBuffer->AddChild(fBufferView);
	return true;
}

BRect
InspectorView::TabRect(int tab) const
{
	float width = (Bounds().Width() - 16) / 4.f;
	float x = 8 + tab * width;
	return BRect(x, 32, x + width - 2, 52);
}

float
InspectorView::ListTop() const
{
	return fTab == kTabEffects ? 78 : 60;
}

static void
push_row(std::vector<BrowserRow>& rows, int folder, int effect, bool audio,
	const char* name)
{
	if (name == NULL)
		return;
	BrowserRow row;
	row.folder = folder;
	row.effect = effect;
	row.audio = audio;
	row.name = name;
	rows.push_back(row);
}

void
InspectorView::BuildSessionRows(std::vector<BrowserRow>& rows) const
{
	const Song& song = fStudio->GetSong();
	const char* root = song.sessionName.String();
	if (root[0] == '\0')
		root = "Session";
	push_row(rows, kFolderRoot, -1, false, root);
	if (!fRootOpen)
		return;

	for (int folder = 0; folder < kFolderCount; folder++) {
		push_row(rows, folder, -1, false, kPoolName[folder]);
		if (!fPoolOpen[folder])
			continue;
		if (folder == kFolderClips) {
			for (int i = 0; i < (int)song.clips.size(); i++) {
				push_row(rows, -1, i, song.clips[i].audio,
					song.clips[i].name.String());
			}
			continue;
		}
		if (folder == kFolderVst) {
			for (int i = 0; i < (int)song.effects.size(); i++) {
				push_row(rows, -1, i, false, song.effects[i].name.String());
			}
			continue;
		}
		for (int i = 0; i < (int)song.pool.size(); i++) {
			if (song.pool[i].folder != folder)
				continue;
			push_row(rows, -1, i, song.pool[i].audio,
				song.pool[i].name.String());
		}
	}
}

bool
InspectorView::FolderOpen(int folder) const
{
	if (folder == kFolderRoot)
		return fRootOpen;
	if (fTab == kTabFiles && folder >= 0 && folder < kFolderCount)
		return fPoolOpen[folder];
	if (folder >= 0 && folder < kEffectFolders)
		return fFolderOpen[folder];
	return false;
}

void
InspectorView::ShowFiles()
{
	fTab = kTabFiles;
	fRootOpen = true;
	fPoolOpen[kFolderMedia] = true;
	fScroll = 0;
	Invalidate();
}

void
InspectorView::BuildRows(std::vector<BrowserRow>& rows) const
{
	const Song& song = fStudio->GetSong();
	rows.clear();
	if (fTab == kTabInstruments) {
		for (int i = 0; i < (int)song.effects.size(); i++) {
			if (!song.effects[i].instrument)
				continue;
			push_row(rows, -1, i, false, song.effects[i].name.String());
		}
		return;
	}
	if (fTab == kTabLoops) {
		for (int i = 0; i < 3; i++)
			push_row(rows, -1, i, true, kLoops[i]);
		return;
	}
	if (fTab == kTabFiles) {
		BuildSessionRows(rows);
		return;
	}
	for (int folder = 0; folder < kEffectFolders; folder++) {
		push_row(rows, folder, -1, true, kFolders[folder]);
		if (!fFolderOpen[folder])
			continue;
		for (int effect = 0; effect < (int)song.effects.size(); effect++) {
			if (strcmp(song.effects[effect].category.String(),
					kFolders[folder]) != 0)
				continue;
			push_row(rows, -1, effect, false, song.effects[effect].name.String());
		}
	}
}

float
InspectorView::MaxScroll(int count) const
{
	float extra = count * kRowH - (Bounds().Height() - ListTop());
	return extra > 0.f ? extra : 0.f;
}

float
InspectorView::ListRight(float maxScroll) const
{
	if (maxScroll <= 0.f)
		return Bounds().Width() - 8.f;
	return Bounds().Width() - kScrollW - 6.f;
}

BRect
InspectorView::ScrollbarRect() const
{
	BRect bounds = Bounds();
	return BRect(bounds.right - kScrollW - 2.f, ListTop(), bounds.right - 2.f,
		bounds.bottom - 4.f);
}

BRect
InspectorView::ThumbRect(float maxScroll) const
{
	BRect bar = ScrollbarRect();
	float viewH = Bounds().Height() - ListTop();
	float content = viewH + maxScroll;
	float thumbH = bar.Height() * viewH / content;
	if (thumbH < 24.f)
		thumbH = 24.f;
	if (thumbH > bar.Height())
		thumbH = bar.Height();
	float travel = bar.Height() - thumbH;
	float y = bar.top;
	if (maxScroll > 0.f && travel > 0.f)
		y += (fScroll / maxScroll) * travel;
	return BRect(bar.left, y, bar.right, y + thumbH);
}

void
InspectorView::ClampScroll()
{
	std::vector<BrowserRow> rows;
	BuildRows(rows);
	float maxScroll = MaxScroll((int)rows.size());
	if (fScroll < 0.f)
		fScroll = 0.f;
	if (fScroll > maxScroll)
		fScroll = maxScroll;
}

int
InspectorView::RowAt(BPoint where) const
{
	if (where.y < ListTop())
		return -1;
	std::vector<BrowserRow> rows;
	BuildRows(rows);
	float maxScroll = MaxScroll((int)rows.size());
	if (maxScroll > 0.f && where.x >= ScrollbarRect().left)
		return -1;
	int row = (int)((where.y - ListTop() + fScroll) / kRowH);
	if (row < 0 || row >= (int)rows.size())
		return -1;
	return row;
}

Hit
InspectorView::HitAt(BPoint where) const
{
	(void)where;
	return Hit();
}

void
InspectorView::Draw(BRect updateRect)
{
	BRect bounds = Bounds();
	if (PrepareBuffer(bounds) && fBuffer->Lock()) {
		fDraw = fBufferView;
		BFont font;
		GetFont(&font);
		fDraw->SetFont(&font);
		PaintInspector();
		fBufferView->Sync();
		fBuffer->Unlock();
		fDraw = this;
		if (!updateRect.IsValid())
			updateRect = bounds;
		DrawBitmap(fBuffer, updateRect, updateRect);
		return;
	}
	fDraw = this;
	PaintInspector();
}

void
InspectorView::PaintInspector()
{
	const Song& song = fStudio->GetSong();
	BRect bounds = Bounds();
	ui_fill(fDraw, bounds, ui_panel());
	fDraw->SetHighColor(ui_line());
	fDraw->StrokeLine(BPoint(0, 0), BPoint(0, bounds.Height()));

	if (song.selectedTrack >= 0
		&& song.selectedTrack < (int)song.tracks.size()) {
		const Track& track = song.tracks[song.selectedTrack];
		ui_fill(fDraw, BRect(8, 8, 20, 26), track.color);
		ui_text(fDraw, BPoint(28, 22), track.name.String(), ui_text(), 14);
	}

	const char* tabs[] = { "Instr", "Effects", "Sounds", "Files" };
	for (int tab = 0; tab < 4; tab++) {
		BRect rect = TabRect(tab);
		ui_fill(fDraw, rect, tab == fTab ? ui_rgb(52, 52, 62) : ui_rgb(36, 36, 42));
		if (tab == fTab) {
			fDraw->SetHighColor(ui_accent());
			fDraw->StrokeLine(BPoint(rect.left, rect.bottom),
				BPoint(rect.right, rect.bottom));
		}
		ui_text(fDraw, BPoint(rect.left + 4, rect.top + 14), tabs[tab],
			tab == fTab ? ui_rgb(255, 255, 255) : ui_rgb(186, 190, 200), 11);
	}

	if (fTab == kTabEffects) {
		ui_text(fDraw, BPoint(8, 70), "Sort by", ui_rgb(186, 190, 200), 11);
		ui_text(fDraw, BPoint(bounds.Width() - 70, 70), "Category",
			ui_rgb(255, 255, 255), 11);
	}

	std::vector<BrowserRow> rows;
	BuildRows(rows);
	float maxScroll = MaxScroll((int)rows.size());
	if (fScroll < 0.f)
		fScroll = 0.f;
	if (fScroll > maxScroll)
		fScroll = maxScroll;
	float listRight = ListRight(maxScroll);
	fDraw->PushState();
	fDraw->ClipToRect(BRect(0, ListTop(), bounds.right, bounds.bottom));
	for (int row = 0; row < (int)rows.size(); row++) {
		float y = ListTop() + row * kRowH - fScroll;
		if (y + kRowH < ListTop() || y > bounds.Height())
			continue;
		BRect rect(8, y, listRight, y + 20);
		bool folder = rows[row].folder >= 0;
		rgb_color bg = ui_rgb(22, 24, 30);
		rgb_color fg = ui_rgb(236, 240, 246);
		rgb_color mark = ui_rgb(210, 214, 222);
		if (!folder && rows[row].audio) {
			bg = ui_rgb(28, 62, 78);
			fg = ui_rgb(255, 255, 255);
			mark = ui_rgb(120, 210, 230);
		} else if (!folder) {
			bg = ui_rgb(62, 50, 84);
			fg = ui_rgb(255, 255, 255);
			mark = ui_rgb(206, 160, 240);
		}
		ui_fill(fDraw, rect, bg);
		ui_fill(fDraw, BRect(rect.left, rect.top, rect.left + 3.f, rect.bottom),
			mark);
		float textX = folder ? rect.left + 18 : rect.left + 22;
		float triX = rect.left + 6;
		if (fTab == kTabFiles) {
			if (rows[row].folder == kFolderRoot) {
				textX = rect.left + 18;
				triX = rect.left + 6;
			} else if (folder) {
				textX = rect.left + 34;
				triX = rect.left + 22;
			} else {
				textX = rect.left + 48;
			}
		}
		if (folder) {
			bool opened = FolderOpen(rows[row].folder);
			float mid = (rect.top + rect.bottom) / 2.f;
			fDraw->SetHighColor(ui_rgb(220, 226, 234));
			if (opened) {
				fDraw->FillTriangle(BPoint(triX, mid - 2),
					BPoint(triX + 8, mid - 2),
					BPoint(triX + 4, mid + 3));
			} else {
				fDraw->FillTriangle(BPoint(triX, mid - 4),
					BPoint(triX, mid + 4),
					BPoint(triX + 6, mid));
			}
		}
		fDraw->PushState();
		fDraw->ClipToRect(rect.InsetByCopy(4, 0));
		ui_text(fDraw, BPoint(textX, rect.top + 14), rows[row].name, fg, 12);
		fDraw->PopState();
	}
	fDraw->PopState();
	if (maxScroll > 0.f) {
		BRect bar = ScrollbarRect();
		ui_fill(fDraw, bar, ui_rgb(14, 14, 18));
		BRect thumb = ThumbRect(maxScroll);
		ui_fill(fDraw, BRect(thumb.left + 2.f, thumb.top + 2.f,
			thumb.right - 2.f, thumb.bottom - 2.f), ui_rgb(176, 184, 198));
	}
}

void
InspectorView::MouseDown(BPoint where)
{
	MakeFocus(true);
	for (int tab = 0; tab < 4; tab++) {
		if (!TabRect(tab).Contains(where))
			continue;
		fTab = tab;
		fScroll = 0;
		Invalidate();
		return;
	}

	std::vector<BrowserRow> built;
	BuildRows(built);
	float maxScroll = MaxScroll((int)built.size());
	BRect bar = ScrollbarRect();
	if (maxScroll > 0.f && bar.Contains(where)) {
		BRect thumb = ThumbRect(maxScroll);
		if (thumb.Contains(where)) {
			fScrolling = true;
			fScrollGrab = fScroll;
			fScrollY = where.y;
			SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
		} else {
			float page = Bounds().Height() - ListTop();
			if (page < kRowH)
				page = kRowH;
			fScroll += where.y < thumb.top ? -page : page;
			ClampScroll();
			Invalidate();
		}
		return;
	}

	int index = RowAt(where);
	if (index < 0)
		return;
	std::vector<BrowserRow> rows;
	BuildRows(rows);
	int count = (int)rows.size();
	if (index >= count)
		return;
	if (rows[index].folder >= 0) {
		int folder = rows[index].folder;
		if (folder == kFolderRoot)
			fRootOpen = !fRootOpen;
		else if (fTab == kTabFiles && folder < kFolderCount)
			fPoolOpen[folder] = !fPoolOpen[folder];
		else if (folder < kEffectFolders)
			fFolderOpen[folder] = !fFolderOpen[folder];
		ClampScroll();
		Invalidate();
		return;
	}

	int32 clicks = 1;
	if (Window() != NULL && Window()->CurrentMessage() != NULL)
		Window()->CurrentMessage()->FindInt32("clicks", &clicks);
	if (clicks >= 2 && rows[index].effect >= 0
		&& (fTab == kTabEffects || fTab == kTabInstruments)) {
		const Song& song = fStudio->GetSong();
		int effectIndex = rows[index].effect;
		if (effectIndex >= 0 && effectIndex < (int)song.effects.size()) {
			const char* trackName = "";
			if (song.selectedTrack >= 0
				&& song.selectedTrack < (int)song.tracks.size())
				trackName = song.tracks[song.selectedTrack].name.String();
			show_instrument_window(&song.effects[effectIndex], trackName);
		}
		return;
	}

	SetMouseEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
	fDragShown = false;
	Drag& drag = fStudio->GetDrag();
	const Song& song = fStudio->GetSong();
	if (fTab == kTabInstruments || is_instrument(song, rows[index].name))
		drag.kind = kDragInstrument;
	else if (fTab == kTabEffects || (fTab == kTabFiles && !rows[index].audio))
		drag.kind = kDragEffect;
	else
		drag.kind = kDragFile;
	drag.audio = rows[index].audio;
	drag.name = rows[index].name;
	drag.index = rows[index].effect;
	drag.origin = ConvertToScreen(where);
	drag.moved = false;
	drag.hover = Hit();
}

void
InspectorView::MouseMoved(BPoint where, uint32 transit, const BMessage* message)
{
	(void)transit;
	(void)message;
	if (fScrolling) {
		std::vector<BrowserRow> rows;
		BuildRows(rows);
		float maxScroll = MaxScroll((int)rows.size());
		BRect bar = ScrollbarRect();
		float thumbH = ThumbRect(maxScroll).Height();
		float travel = bar.Height() - thumbH;
		if (travel > 1.f && maxScroll > 0.f)
			fScroll = fScrollGrab + (where.y - fScrollY) / travel * maxScroll;
		else
			fScroll = fScrollGrab;
		ClampScroll();
		Invalidate();
		return;
	}
	Drag& drag = fStudio->GetDrag();
	if (drag.kind != kDragEffect && drag.kind != kDragFile
		&& drag.kind != kDragInstrument)
		return;
	BPoint screen = ConvertToScreen(where);
	if (!drag.moved) {
		if (!ui_past_threshold(screen, drag.origin))
			return;
		drag.moved = true;
		if (!fDragShown) {
			fDragShown = true;
			show_drag_label(this, drag.name.String());
		}
	}
	drag.hover = fStudio->HitTest(screen);
	if (drag.kind == kDragEffect)
		fStudio->InvalidateMixer();
	else
		fStudio->InvalidateSong();
}

void
InspectorView::MouseUp(BPoint where)
{
	if (fScrolling) {
		fScrolling = false;
		return;
	}
	fDragShown = false;
	DragKind kind = fStudio->GetDrag().kind;
	if (kind == kDragEffect || kind == kDragFile || kind == kDragInstrument)
		fStudio->EndDrag(ConvertToScreen(where));
}

void
InspectorView::MessageReceived(BMessage* message)
{
	if (message->what == '_MWC') {
		float dy = 0;
		if (message->FindFloat("be:wheel_delta_y", &dy) == B_OK && dy != 0.f) {
			fScroll += dy > 0.f ? kRowH * 3.f : -kRowH * 3.f;
			ClampScroll();
			Invalidate();
		}
		return;
	}
	BView::MessageReceived(message);
}

void
InspectorView::FrameResized(float width, float height)
{
	(void)width;
	(void)height;
	ClampScroll();
	BView::FrameResized(width, height);
}
