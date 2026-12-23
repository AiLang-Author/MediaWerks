#include "InspectorView.h"

#include <Bitmap.h>
#include <Window.h>
#include <cmath>
#include <cstring>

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
	fDragShown(false)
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
push_row(BrowserRow* rows, int& count, int max, int folder, int effect,
	bool audio, const char* name)
{
	if (count >= max || name == NULL)
		return;
	rows[count].folder = folder;
	rows[count].effect = effect;
	rows[count].audio = audio;
	rows[count].name = name;
	count++;
}

int
InspectorView::BuildSessionRows(BrowserRow* rows, int max) const
{
	const Song& song = fStudio->GetSong();
	int count = 0;
	const char* root = song.sessionName.String();
	if (root[0] == '\0')
		root = "Session";
	push_row(rows, count, max, kFolderRoot, -1, false, root);
	if (!fRootOpen)
		return count;

	for (int folder = 0; folder < kFolderCount; folder++) {
		push_row(rows, count, max, folder, -1, false, kPoolName[folder]);
		if (!fPoolOpen[folder])
			continue;
		if (folder == kFolderClips) {
			for (int i = 0; i < (int)song.clips.size(); i++) {
				push_row(rows, count, max, -1, i, song.clips[i].audio,
					song.clips[i].name.String());
			}
			continue;
		}
		if (folder == kFolderVst) {
			for (int i = 0; i < (int)song.effects.size(); i++) {
				push_row(rows, count, max, -1, i, false,
					song.effects[i].name.String());
			}
			continue;
		}
		for (int i = 0; i < (int)song.pool.size(); i++) {
			if (song.pool[i].folder != folder)
				continue;
			push_row(rows, count, max, -1, i, song.pool[i].audio,
				song.pool[i].name.String());
		}
	}
	return count;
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
	Invalidate();
}

int
InspectorView::BuildRows(BrowserRow* rows, int max) const
{
	const Song& song = fStudio->GetSong();
	int count = 0;
	if (fTab == kTabInstruments) {
		for (int i = 0; i < (int)song.effects.size() && count < max; i++) {
			if (!song.effects[i].instrument)
				continue;
			rows[count].folder = -1;
			rows[count].effect = i;
			rows[count].audio = false;
			rows[count].name = song.effects[i].name.String();
			count++;
		}
		return count;
	}
	if (fTab == kTabLoops) {
		for (int i = 0; i < 3 && count < max; i++) {
			rows[count].folder = -1;
			rows[count].effect = i;
			rows[count].audio = true;
			rows[count].name = kLoops[i];
			count++;
		}
		return count;
	}
	if (fTab == kTabFiles)
		return BuildSessionRows(rows, max);
	for (int folder = 0; folder < kEffectFolders && count < max; folder++) {
		rows[count].folder = folder;
		rows[count].effect = -1;
		rows[count].audio = true;
		rows[count].name = kFolders[folder];
		count++;
		if (!fFolderOpen[folder])
			continue;
		for (int effect = 0; effect < (int)song.effects.size() && count < max;
			effect++) {
			if (strcmp(song.effects[effect].category.String(),
					kFolders[folder]) != 0)
				continue;
			rows[count].folder = -1;
			rows[count].effect = effect;
			rows[count].audio = true;
			rows[count].name = song.effects[effect].name.String();
			count++;
		}
	}
	return count;
}

int
InspectorView::RowAt(BPoint where) const
{
	if (where.y < ListTop())
		return -1;
	BrowserRow rows[64];
	int count = BuildRows(rows, 64);
	int row = (int)((where.y - ListTop()) / 22.f);
	if (row < 0 || row >= count)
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
			tab == fTab ? ui_text() : ui_dim(), 11);
	}

	if (fTab == kTabEffects) {
		ui_text(fDraw, BPoint(8, 70), "Sort by", ui_dim(), 11);
		ui_text(fDraw, BPoint(bounds.Width() - 70, 70), "Category", ui_text(), 11);
	}

	BrowserRow rows[64];
	int count = BuildRows(rows, 64);
	for (int row = 0; row < count; row++) {
		float y = ListTop() + row * 22;
		if (y > bounds.Height())
			break;
		BRect rect(8, y, bounds.Width() - 8, y + 20);
		bool folder = rows[row].folder >= 0;
		ui_fill(fDraw, rect, folder ? ui_rgb(32, 32, 38) : ui_rgb(38, 38, 46));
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
			fDraw->SetHighColor(ui_dim());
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
		ui_text(fDraw, BPoint(textX, rect.top + 14), rows[row].name, ui_text(), 12);
		fDraw->PopState();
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
		Invalidate();
		return;
	}

	int index = RowAt(where);
	if (index < 0)
		return;
	BrowserRow rows[64];
	int count = BuildRows(rows, 64);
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
	(void)where;
	(void)transit;
	(void)message;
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
	fDragShown = false;
	DragKind kind = fStudio->GetDrag().kind;
	if (kind == kDragEffect || kind == kDragFile || kind == kDragInstrument)
		fStudio->EndDrag(ConvertToScreen(where));
}
