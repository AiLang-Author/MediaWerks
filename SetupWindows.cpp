#include "SetupWindows.h"

#include <Alert.h>
#include <Button.h>
#include <CheckBox.h>
#include <InterfaceDefs.h>
#include <ListView.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <ScrollView.h>
#include <StringItem.h>
#include <StringView.h>
#include <TabView.h>
#include <TextControl.h>
#include <algorithm>
#include <cmath>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Commands.h"
#include "Engine.h"
#include "Song.h"
#include "Ui.h"

enum {
	kApplyOptions	= 'apop',
	kApplySong		= 'apsg',
	kPickDevice		= 'dpck',
	kAddDevice		= 'addv',
	kRemoveDevice	= 'rmdv',
	kShowInputs		= 'shin',
	kShowOutputs	= 'shou',
	kAddMono		= 'admo',
	kAddStereo		= 'adst',
	kRemoveRow		= 'rmio',
	kMakeDefault	= 'mkdf',
	kPage0			= 'pg00',
	kPage1			= 'pg01',
	kPage2			= 'pg02',
	kPage3			= 'pg03',
	kPage4			= 'pg04'
};

static const uint32 kDialogFlags = B_NOT_RESIZABLE | B_NOT_ZOOMABLE
	| B_ASYNCHRONOUS_CONTROLS | B_CLOSE_ON_ESCAPE;

static const char* kInputColumns[] = { "ALC889 In L", "ALC889 In R" };
static const int kInputColumnCount = 2;
static const char* kOutputColumns[] = {
	"HDMI L", "HDMI R", "ALC889 L", "ALC889 R"
};
static const int kOutputColumnCount = 4;

static const int kRates[] = { 44100, 48000, 88200, 96000 };
static const char* kRateLabels[] = { "44100", "48000", "88200", "96000" };
static const int kBlocks[] = { 64, 128, 256, 512, 1024 };
static const char* kBlockLabels[] = { "64", "128", "256", "512", "1024" };
static const int kScales[] = { 100, 125, 150, 200 };
static const char* kScaleLabels[] = { "100%", "125%", "150%", "200%" };
static const char* kDevices[] = {
	"HDMI hw:1,11",
	"ALC889/HDA ATI SB hw:0,0",
	"PipeWire default"
};
static const char* kMonitors[] = {
	"Ardour", "Audio hardware", "Audio driver"
};
static const char* kKinds[] = { "Keyboard", "Instrument", "Control Surface" };


static BRect
center_frame(BRect over, float width, float height)
{
	float x = over.left + (over.Width() - width) / 2.f;
	float y = over.top + 36.f;
	if (x < 8)
		x = 8;
	if (y < 24)
		y = 24;
	return BRect(x, y, x + width, y + height);
}


static BButton*
add_button(BView* parent, BRect frame, const char* label, uint32 command,
	bool isDefault)
{
	BButton* button = new BButton(frame, label, label, new BMessage(command));
	parent->AddChild(button);
	if (isDefault)
		button->MakeDefault(true);
	return button;
}


static BButton*
add_button(BWindow* window, BRect frame, const char* label, uint32 command,
	bool isDefault)
{
	BButton* button = new BButton(frame, label, label, new BMessage(command));
	window->AddChild(button);
	if (isDefault)
		button->MakeDefault(true);
	return button;
}


static BPopUpMenu*
make_menu(const char** labels, int count, int marked)
{
	BPopUpMenu* menu = new BPopUpMenu("menu");
	for (int i = 0; i < count; i++) {
		BMenuItem* item = new BMenuItem(labels[i], NULL);
		menu->AddItem(item);
		if (i == marked)
			item->SetMarked(true);
	}
	return menu;
}


static BMenuField*
add_menu(BView* parent, BRect frame, const char* name, const char* label,
	const char** labels, int count, int marked, float divider)
{
	BMenuField* field = new BMenuField(frame, name, label,
		make_menu(labels, count, marked));
	field->SetDivider(divider);
	parent->AddChild(field);
	return field;
}


static BTextControl*
add_text(BView* parent, BRect frame, const char* name, const char* label,
	const char* text, float divider)
{
	BTextControl* control = new BTextControl(frame, name, label,
		text != NULL ? text : "", NULL);
	control->SetDivider(divider);
	parent->AddChild(control);
	return control;
}


static BCheckBox*
add_check(BView* parent, BRect frame, const char* name, const char* label,
	bool on)
{
	BCheckBox* box = new BCheckBox(frame, name, label, NULL);
	box->SetValue(on ? B_CONTROL_ON : B_CONTROL_OFF);
	parent->AddChild(box);
	return box;
}


static BView*
make_page(const char* name)
{
	BView* page = new BView(BRect(0, 0, 820, 460), name, B_FOLLOW_NONE,
		B_WILL_DRAW);
	page->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	page->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
	return page;
}


static void
add_page(BTabView* tabs, BView* page)
{
	BView* container = tabs->ContainerView();
	if (container != NULL) {
		BRect inner = container->Bounds();
		page->MoveTo(0, 0);
		page->ResizeTo(inner.Width(), inner.Height());
	}
	tabs->AddTab(page);
}


static int
index_of(const int* values, int count, int value)
{
	for (int i = 0; i < count; i++) {
		if (values[i] == value)
			return i;
	}
	return 0;
}


static int
label_index(const char** labels, int count, const char* value)
{
	if (value == NULL)
		return 0;
	for (int i = 0; i < count; i++) {
		if (strcmp(labels[i], value) == 0)
			return i;
	}
	return 0;
}


static int
number_index(const char** labels, int count, int value)
{
	char text[16];
	snprintf(text, sizeof(text), "%d", value);
	return label_index(labels, count, text);
}


static const char*
marked_label(BMenuField* field, const char* fallback)
{
	if (field == NULL || field->Menu() == NULL)
		return fallback;
	BMenuItem* item = field->Menu()->FindMarked();
	if (item == NULL || item->Label() == NULL)
		return fallback;
	return item->Label();
}


static int
marked_index(BMenuField* field)
{
	if (field == NULL || field->Menu() == NULL)
		return 0;
	BMenuItem* item = field->Menu()->FindMarked();
	if (item == NULL)
		return 0;
	return field->Menu()->IndexOf(item);
}


static bool
checked(BCheckBox* box)
{
	return box != NULL && box->Value() == B_CONTROL_ON;
}


static const char*
field_text(BTextControl* control)
{
	if (control == NULL || control->Text() == NULL)
		return "";
	return control->Text();
}


static void
add_routes(BMessage* message, const char* nameKey, const char* stereoKey,
	const char* leftKey, const char* rightKey, const std::vector<IoRow>& rows)
{
	for (size_t i = 0; i < rows.size(); i++) {
		message->AddString(nameKey, rows[i].name.String());
		message->AddBool(stereoKey, rows[i].stereo);
		message->AddInt32(leftKey, rows[i].left);
		message->AddInt32(rightKey, rows[i].right);
	}
}


static bool
title_rejected(const char* title)
{
	if (title == NULL || title[0] == '\0')
		return false;
	if (strcmp(title, ".") == 0 || strcmp(title, "..") == 0)
		return true;
	return strchr(title, '/') != NULL || strchr(title, ':') != NULL;
}


class SetupDialog : public BWindow {
public:
	SetupDialog(BRect frame, const char* title, BMessenger target)
		:
		BWindow(frame, title, B_TITLED_WINDOW, kDialogFlags),
		fTarget(target),
		fTabs(NULL)
	{
	}

	bool QuitRequested()
	{
		BMessage gone(kMsgDialogClosed);
		gone.AddPointer("window", this);
		fTarget.SendMessage(&gone);
		return true;
	}

	void SelectPage(int index)
	{
		if (fTabs != NULL && index >= 0 && index < fTabs->CountTabs())
			fTabs->Select(index);
	}

protected:
	int PageFromMessage(uint32 what) const
	{
		switch (what) {
			case kPage0: return 0;
			case kPage1: return 1;
			case kPage2: return 2;
			case kPage3: return 3;
			case kPage4: return 4;
			default: return -1;
		}
	}

	BMessenger	fTarget;
	BTabView*	fTabs;
};


class DeviceList : public BListView {
public:
	DeviceList(BRect frame)
		:
		BListView(frame, "devices", B_SINGLE_SELECTION_LIST, B_FOLLOW_NONE),
		fMute(false)
	{
	}

	~DeviceList()
	{
		fMute = true;
		for (int32 i = CountItems() - 1; i >= 0; i--)
			delete RemoveItem(i);
	}

	void SetMute(bool mute)
	{
		fMute = mute;
	}

	void SelectionChanged()
	{
		if (fMute || Window() == NULL)
			return;
		BMessage message(kPickDevice);
		message.AddInt32("index", CurrentSelection());
		Window()->PostMessage(&message);
	}

private:
	bool	fMute;
};


class IoMatrixView : public BView {
public:
	IoMatrixView(BRect frame, const std::vector<IoRow>& inputs,
		const std::vector<IoRow>& outputs)
		:
		BView(frame, "io", B_FOLLOW_NONE, B_WILL_DRAW),
		fInputs(inputs),
		fOutputs(outputs),
		fShowingOutputs(false),
		fSelected(0)
	{
		SetViewColor(ui_rgb(248, 248, 250));
		if (fInputs.empty())
			fSelected = -1;
	}

	bool ShowingOutputs() const
	{
		return fShowingOutputs;
	}

	const std::vector<IoRow>& Inputs() const
	{
		return fInputs;
	}

	const std::vector<IoRow>& Outputs() const
	{
		return fOutputs;
	}

	void ShowOutputs(bool outputs)
	{
		fShowingOutputs = outputs;
		int count = (int)Rows().size();
		if (fSelected >= count)
			fSelected = count - 1;
		Invalidate();
	}

	void AddRow(bool stereo)
	{
		IoRow row;
		row.stereo = stereo;
		int count = (int)Rows().size() + 1;
		if (fShowingOutputs)
			row.name.SetToFormat("Output %d", count);
		else
			row.name.SetToFormat("Input %d", count);
		Rows().push_back(row);
		fSelected = (int)Rows().size() - 1;
		Invalidate();
	}

	void RemoveSelected()
	{
		std::vector<IoRow>& rows = Rows();
		if (fSelected < 0 || fSelected >= (int)rows.size())
			return;
		rows.erase(rows.begin() + fSelected);
		if (fSelected >= (int)rows.size())
			fSelected = (int)rows.size() - 1;
		Invalidate();
	}

	void MouseDown(BPoint where)
	{
		Grid grid = Layout();
		if (where.y < grid.header || where.x < 0)
			return;
		int row = (int)((where.y - grid.header) / grid.rowH);
		if (row < 0 || row >= (int)Rows().size())
			return;
		fSelected = row;
		int column = -1;
		if (where.x >= grid.nameW)
			column = (int)((where.x - grid.nameW) / grid.cellW);
		if (column >= 0 && column < grid.columns)
			Assign(row, column);
		Invalidate();
	}

	void Draw(BRect update)
	{
		(void)update;
		Grid grid = Layout();
		BRect bounds = Bounds();
		SetLowColor(ViewColor());
		FillRect(bounds, B_SOLID_LOW);
		const char** titles = fShowingOutputs ? kOutputColumns : kInputColumns;

		SetHighColor(ui_rgb(226, 228, 232));
		FillRect(BRect(0, 0, bounds.right, grid.header - 1));
		SetHighColor(ui_rgb(40, 44, 52));
		const char* heading = fShowingOutputs ? "Song outputs" : "Song inputs";
		DrawString(heading, BPoint(8, grid.header - 10));
		for (int column = 0; column < grid.columns; column++) {
			float x = grid.nameW + column * grid.cellW;
			DrawString(titles[column], BPoint(x + 8, grid.header - 10));
		}

		std::vector<IoRow>& rows = Rows();
		for (int i = 0; i < (int)rows.size(); i++) {
			float top = grid.header + i * grid.rowH;
			BRect rowRect(0, top, bounds.right, top + grid.rowH - 1);
			if (i == fSelected) {
				SetHighColor(ui_rgb(214, 228, 246));
				FillRect(rowRect);
			}
			SetHighColor(ui_rgb(32, 36, 42));
			font_height font;
			GetFontHeight(&font);
			float textY = top + (grid.rowH + font.ascent - font.descent) / 2.f;
			DrawString(rows[i].name.String(), BPoint(8, textY));
			for (int column = 0; column < grid.columns; column++) {
				float x = grid.nameW + column * grid.cellW;
				BRect cell(x + 1, top + 1, x + grid.cellW - 2,
					top + grid.rowH - 2);
				SetHighColor(ui_rgb(190, 194, 200));
				StrokeRect(cell);
				const char* mark = Mark(rows[i], column);
				if (mark[0] == '\0')
					continue;
				BRect badge = cell;
				badge.InsetBy(10, 4);
				SetHighColor(ui_rgb(36, 110, 176));
				FillRect(badge);
				SetHighColor(ui_rgb(255, 255, 255));
				float width = StringWidth(mark);
				DrawString(mark, BPoint(
					badge.left + (badge.Width() - width) / 2.f,
					textY));
			}
		}

		SetHighColor(ui_rgb(160, 164, 170));
		StrokeRect(bounds);
		StrokeLine(BPoint(grid.nameW, 0), BPoint(grid.nameW, bounds.bottom));
	}

private:
	struct Grid {
		float	nameW;
		float	cellW;
		float	header;
		float	rowH;
		int		columns;
	};

	Grid Layout() const
	{
		Grid grid;
		grid.nameW = 156;
		grid.header = 32;
		grid.rowH = 30;
		grid.columns = fShowingOutputs ? kOutputColumnCount : kInputColumnCount;
		float rest = Bounds().Width() - grid.nameW;
		if (rest < grid.columns * 40)
			rest = grid.columns * 40;
		grid.cellW = rest / grid.columns;
		return grid;
	}

	std::vector<IoRow>& Rows()
	{
		return fShowingOutputs ? fOutputs : fInputs;
	}

	const char* Mark(const IoRow& row, int column) const
	{
		if (!row.stereo && row.left == column)
			return "M";
		if (row.left == column)
			return "L";
		if (row.stereo && row.right == column)
			return "R";
		return "";
	}

	void Assign(int row, int column)
	{
		std::vector<IoRow>& rows = Rows();
		IoRow& item = rows[row];
		if (!item.stereo) {
			if (item.left == column)
				item.left = -1;
			else {
				ClearColumn(column, row);
				item.left = column;
			}
			item.right = -1;
			return;
		}
		if (item.left == column)
			item.left = -1;
		else if (item.right == column)
			item.right = -1;
		else if (item.left < 0) {
			ClearColumn(column, row);
			item.left = column;
		} else if (item.right < 0) {
			ClearColumn(column, row);
			item.right = column;
		}
	}

	void ClearColumn(int column, int keep)
	{
		std::vector<IoRow>& rows = Rows();
		for (int i = 0; i < (int)rows.size(); i++) {
			if (i == keep)
				continue;
			if (rows[i].left == column)
				rows[i].left = -1;
			if (rows[i].right == column)
				rows[i].right = -1;
		}
	}

	std::vector<IoRow>	fInputs;
	std::vector<IoRow>	fOutputs;
	bool				fShowingOutputs;
	int					fSelected;
};


class RollView : public BView {
public:
	RollView(BRect frame, BMessenger target, int track, rgb_color color,
		int beatsPerBar, float songBeats, float bpm, float beatWidth,
		float viewBeat, float playhead, const std::vector<MidiNote>& notes)
		:
		BView(frame, "roll", B_FOLLOW_NONE, B_WILL_DRAW | B_NAVIGABLE),
		fTarget(target),
		fTrack(track),
		fColor(color),
		fBeatsPerBar(beatsPerBar > 0 ? beatsPerBar : 4),
		fSongEnd(songBeats > 1.f ? songBeats : 4.f),
		fViewBeat(viewBeat > 0.f ? viewBeat : 0.f),
		fBpm(bpm >= 1.f ? bpm : 120.f),
		fBeatWidth(beatWidth >= 4.f ? beatWidth : 16.f),
		fPlayhead(playhead > 0.f ? playhead : 0.f),
		fPitchLo(21),
		fPitchHi(108),
		fNotes(notes),
		fSelected(-1),
		fKeyPitch(-1),
		fHoverPitch(-1),
		fCursorBeat(0),
		fCursorSet(false),
		fHasClipboard(false),
		fTopPitch(60),
		fScrollDrag(0),
		fScrollGrab(60),
		fScrollGrabBeat(0.f),
		fScrollY(0),
		fScrollX(0),
		fDragNote(0),
		fDragPitch(60),
		fDragBeat(0.f),
		fDragLength(1.f),
		fGrabBeat(0.f),
		fDragMoved(false),
		fGrabIndex(-1),
		fGrabY(0.f),
		fMarqueeAdd(false),
		fShowVel(false),
		fVelOctave(-1),
		fPendingPitch(60),
		fPendingBeat(0.f)
	{
		// A0 through C8. C3 sits on the bottom of the first view.
		// Beat 0 is bar 1, same as the arrange. Zoom changes pixels per beat.
		SetViewColor(ui_rgb(28, 30, 34));
		fTopPitch = 48 + VisibleRows() - 1;
		ClampTop();
		ClampView();
	}

	void AttachedToWindow()
	{
		BView::AttachedToWindow();
		MakeFocus(true);
		ClampTop();
		ClampView();
	}

	void FrameResized(float width, float height)
	{
		(void)width;
		(void)height;
		ClampTop();
		ClampView();
		Invalidate();
	}

	void MouseDown(BPoint where)
	{
		BRect across = HScrollbarRect();
		if (across.Contains(where)) {
			MakeFocus(true);
			BRect thumb = HThumbRect();
			if (thumb.Contains(where)) {
				fScrollDrag = 2;
				fScrollGrabBeat = fViewBeat;
				fScrollX = where.x;
				SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
			} else if (where.x < thumb.left)
				ScrollBeats(-ViewSpan());
			else
				ScrollBeats(ViewSpan());
			return;
		}
		BRect bar = ScrollbarRect();
		if (bar.Contains(where)) {
			MakeFocus(true);
			BRect thumb = ThumbRect();
			if (thumb.Contains(where)) {
				fScrollDrag = 1;
				fScrollGrab = fTopPitch;
				fScrollY = where.y;
				SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
			} else if (where.y < thumb.top)
				ScrollByRows(VisibleRows() - 1);
			else
				ScrollByRows(1 - VisibleRows());
			return;
		}
		if (where.y < kRuler)
			return;
		MakeFocus(true);
		bool secondary = SecondaryClick();
		bool shift = ShiftDown();

		// The velocity lane is pinned under the keys. A click there never plants.
		// The gutter steps to the next octave that has notes.
		if (InLane(where.y)) {
			if (where.x < kGutter) {
				StepVelocityOctave();
				Invalidate();
				return;
			}
			int hit = VelocityHit(where);
			if (secondary) {
				if (hit >= 0) {
					int bar = BarOf(fNotes[hit].startBeat);
					int pitch = fNotes[hit].pitch;
					if (!IsSelected(hit))
						SelectColumn(bar, pitch);
					else
						KeepGroup(hit);
				}
				Invalidate();
				if (hit >= 0 || !fSelection.empty())
					ShowNoteMenu(where);
				return;
			}
			if (hit < 0)
				return;
			int bar = BarOf(fNotes[hit].startBeat);
			int pitch = fNotes[hit].pitch;
			if (shift) {
				ToggleColumn(bar, pitch);
				Invalidate();
				return;
			}
			int columnCount = 0;
			int selectedIn = 0;
			for (int i = 0; i < (int)fNotes.size(); i++) {
				if (fNotes[i].pitch != pitch || BarOf(fNotes[i].startBeat) != bar)
					continue;
				columnCount++;
				if (IsSelected(i))
					selectedIn++;
			}
			// A stem that is already part of a larger selection drags that
			// selection. Any other click takes the whole pitch in this bar.
			if (columnCount > 0 && selectedIn == columnCount
				&& (int)fSelection.size() > selectedIn)
				KeepGroup(hit);
			else
				SelectColumn(bar, pitch);
			fDragNote = 5;
			fDragMoved = false;
			fShowVel = true;
			fGrabIndex = hit;
			fGrabY = where.y;
			TakeSnap();
			SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
			Invalidate();
			return;
		}

		int pitch = PitchAt(where.y);
		if (pitch < fPitchLo || pitch > fPitchHi)
			return;

		// The keyboard selects every note of that pitch. It does not plant one.
		if (where.x < kGutter) {
			SelectPitch(pitch);
			Invalidate();
			if (secondary)
				ShowNoteMenu(where);
			return;
		}

		float beat = SnapBeat(BeatAt(where.x));
		if (beat < fViewBeat - 0.001f || beat >= fViewBeat + ViewSpan() + 0.001f)
			return;
		if (beat < 0.f)
			beat = 0.f;
		if (beat >= fSongEnd)
			return;
		fKeyPitch = pitch;
		fCursorBeat = beat;
		fCursorSet = true;

		int hit = -1;
		for (int i = (int)fNotes.size() - 1; i >= 0; i--) {
			if (NoteRect(fNotes[i]).Contains(where)) {
				hit = i;
				break;
			}
		}
		if (hit < 0) {
			for (size_t i = 0; i < fNotes.size(); i++) {
				if (fNotes[i].pitch == pitch
					&& fabsf(fNotes[i].startBeat - beat) < 0.01f) {
					hit = (int)i;
					break;
				}
			}
		}
		if (secondary) {
			if (hit >= 0)
				KeepGroup(hit);
			Invalidate();
			ShowNoteMenu(where);
			return;
		}
		if (hit >= 0) {
			// Shift toggles. It does not start a drag.
			if (shift) {
				ToggleSelect(hit);
				Invalidate();
				return;
			}
			KeepGroup(hit);
			fDragNote = 1;
			BRect note = NoteRect(fNotes[hit]);
			if (note.Width() > 14.f && where.x >= note.right - 6.f)
				fDragNote = 2;
			fDragOrigin = where;
			fDragMoved = false;
			fDragPitch = fNotes[hit].pitch;
			fDragBeat = fNotes[hit].startBeat;
			fDragLength = fNotes[hit].lengthBeats;
			fGrabBeat = BeatAt(where.x) - fNotes[hit].startBeat;
			fGrabIndex = hit;
			TakeSnap();
			SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
			Invalidate();
			return;
		}
		// A still click plants a note. A drag past the threshold is the marquee.
		fDragNote = 3;
		fDragMoved = false;
		fDragOrigin = where;
		fMarqueeNow = where;
		fMarqueeAdd = shift;
		fPendingPitch = pitch;
		fPendingBeat = beat;
		if (shift)
			fMarqueeBase = fSelection;
		else
			fMarqueeBase.clear();
		SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
	}

	void MouseUp(BPoint where)
	{
		(void)where;
		if (fDragNote == 3 && !fDragMoved)
			PlantNote(fPendingPitch, fPendingBeat);
		else if ((fDragNote == 1 || fDragNote == 2) && fDragMoved)
			CommitMoves();
		else if (fDragNote == 5)
			CommitVelocity();
		fDragNote = 0;
		fScrollDrag = 0;
		fShowVel = false;
		Invalidate();
	}

	void MouseMoved(BPoint where, uint32 transit, const BMessage* message)
	{
		(void)message;
		fPointer = where;
		if (fDragNote == 3 || fDragNote == 4) {
			if (fDragNote == 3) {
				if (fabsf(where.x - fDragOrigin.x) < 3.f
					&& fabsf(where.y - fDragOrigin.y) < 3.f)
					return;
				fDragNote = 4;
				fDragMoved = true;
			}
			fMarqueeNow = where;
			ApplyMarquee();
			Invalidate();
			return;
		}
		if (fDragNote == 5) {
			ApplyVelocity(where.y);
			Invalidate();
			return;
		}
		if ((fDragNote == 1 || fDragNote == 2) && !fDragSnap.empty()) {
			if (!fDragMoved) {
				if (fabsf(where.x - fDragOrigin.x) < 3.f
					&& fabsf(where.y - fDragOrigin.y) < 3.f)
					return;
				fDragMoved = true;
			}
			if (fDragNote == 2) {
				float end = SnapCeil(BeatAt(where.x));
				ApplyLength(end - fDragBeat - fDragLength);
			} else {
				int nextPitch = PitchAt(where.y);
				if (nextPitch < fPitchLo || nextPitch > fPitchHi) {
					if (fGrabIndex >= 0 && fGrabIndex < (int)fNotes.size())
						nextPitch = fNotes[fGrabIndex].pitch;
					else
						nextPitch = fDragPitch;
				}
				int dPitch = nextPitch - fDragPitch;
				float nextBeat = SnapBeat(BeatAt(where.x) - fGrabBeat);
				if (nextBeat < 0.f)
					nextBeat = 0.f;
				float dBeat = nextBeat - fDragBeat;
				ClampMove(&dPitch, &dBeat);
				ApplyMove(dPitch, dBeat);
			}
			Invalidate();
			return;
		}
		if (fScrollDrag == 1) {
			int all = fPitchHi - fPitchLo + 1;
			int vis = VisibleRows();
			int maxOffset = all - vis;
			BRect bar = ScrollbarRect();
			float thumbH = ThumbRect().Height();
			float travel = bar.Height() - thumbH;
			int delta = 0;
			if (travel > 1.f && maxOffset > 0)
				delta = (int)roundf((where.y - fScrollY) / travel * maxOffset);
			fTopPitch = fScrollGrab - delta;
			ClampTop();
			Invalidate();
			return;
		}
		if (fScrollDrag == 2) {
			float maxBeat = fSongEnd - ViewSpan();
			if (maxBeat < 0.f)
				maxBeat = 0.f;
			BRect across = HScrollbarRect();
			float thumbW = HThumbRect().Width();
			float travel = across.Width() - thumbW;
			float delta = 0.f;
			if (travel > 1.f && maxBeat > 0.f)
				delta = (where.x - fScrollX) / travel * maxBeat;
			fViewBeat = fScrollGrabBeat + delta;
			ClampView();
			Invalidate();
			return;
		}
		int pitch = -1;
		if (transit != B_EXITED_VIEW && where.y >= kRuler
			&& !ScrollbarRect().Contains(where)
			&& !HScrollbarRect().Contains(where))
			pitch = PitchAt(where.y);
		if (pitch < fPitchLo || pitch > fPitchHi)
			pitch = -1;
		if (pitch == fHoverPitch)
			return;
		fHoverPitch = pitch;
		Invalidate();
	}

	void MessageReceived(BMessage* message)
	{
		if (message->what == '_MWC') {
			float dx = 0.f;
			float dy = 0.f;
			message->FindFloat("be:wheel_delta_x", &dx);
			message->FindFloat("be:wheel_delta_y", &dy);
			int32 modifiers = 0;
			message->FindInt32("modifiers", &modifiers);
			bool shift = (modifiers & B_SHIFT_KEY) != 0;
			bool command = (modifiers & (B_COMMAND_KEY | B_CONTROL_KEY)) != 0;
			if (command && dy != 0.f) {
				ZoomAt(dy > 0.f ? -1 : 1, BeatAt(fPointer.x));
				return;
			}
			if (dx != 0.f || (shift && dy != 0.f)) {
				float step = dx != 0.f ? dx : dy;
				float page = (float)fBeatsPerBar;
				if (page < 1.f)
					page = 1.f;
				ScrollBeats(step > 0.f ? -page : page);
				return;
			}
			if (dy != 0.f)
				ScrollByRows(dy > 0.f ? -3 : 3);
			return;
		}
		BView::MessageReceived(message);
	}

	void ZoomBy(int direction)
	{
		ZoomAt(direction, fViewBeat + ViewSpan() * 0.5f);
	}

	float SnapStep() const
	{
		return GridSnap();
	}

	void ZoomText(char* out, size_t size) const
	{
		if (out == NULL || size == 0)
			return;
		float bars = ViewSpan() / (float)fBeatsPerBar;
		if (bars < 0.1f)
			bars = 0.1f;
		if (bars >= 10.f)
			snprintf(out, size, "%.0f bars", bars);
		else
			snprintf(out, size, "%.1f bars", bars);
	}

	void SetPlayhead(float beat, bool follow)
	{
		if (fDragNote != 0)
			follow = false;
		if (beat < 0.f)
			beat = 0.f;
		float oldBeat = fPlayhead;
		float oldView = fViewBeat;
		fPlayhead = beat;
		if (follow) {
			float span = ViewSpan();
			float right = fViewBeat + span;
			if (beat < fViewBeat + span * 0.02f || beat > right - span * 0.08f) {
				fViewBeat = beat - span * 0.3f;
				ClampView();
			}
		}
		if (fabsf(fPlayhead - oldBeat) < 0.0001f
			&& fabsf(fViewBeat - oldView) < 0.0001f)
			return;
		if (fabsf(fViewBeat - oldView) > 0.0001f) {
			Invalidate();
			return;
		}
		InvalidateColumn(oldBeat);
		InvalidateColumn(fPlayhead);
	}

	void NudgeSelected(float dBeat, int dPitch)
	{
		if (fSelection.empty())
			return;
		TakeSnap();
		ClampMove(&dPitch, &dBeat);
		if (dPitch == 0 && fabsf(dBeat) < 0.0001f)
			return;
		ApplyMove(dPitch, dBeat);
		if (!CommitMoves())
			return;
		if (fSelected >= 0 && fSelected < (int)fNotes.size()) {
			const MidiNote& note = fNotes[fSelected];
			if (note.pitch > fTopPitch)
				fTopPitch = note.pitch;
			if (note.pitch < BottomPitch())
				fTopPitch = note.pitch + VisibleRows() - 1;
			ClampTop();
			if (note.startBeat < fViewBeat
				|| note.startBeat > fViewBeat + ViewSpan())
				fViewBeat = note.startBeat - ViewSpan() * 0.25f;
			ClampView();
		}
		Invalidate();
		if (Window() != NULL)
			Window()->PostMessage(kMsgMidiBars);
	}

	void CopySelected()
	{
		fClipboard.clear();
		std::vector<int> order = fSelection;
		std::sort(order.begin(), order.end(), [this](int a, int b) {
			if (a < 0 || b < 0 || a >= (int)fNotes.size() || b >= (int)fNotes.size())
				return a < b;
			if (fNotes[a].startBeat != fNotes[b].startBeat)
				return fNotes[a].startBeat < fNotes[b].startBeat;
			return fNotes[a].pitch < fNotes[b].pitch;
		});
		for (size_t i = 0; i < order.size(); i++) {
			int index = order[i];
			if (index < 0 || index >= (int)fNotes.size())
				continue;
			fClipboard.push_back(fNotes[index]);
		}
		fHasClipboard = !fClipboard.empty();
	}

	void CutSelected()
	{
		if (fSelection.empty())
			return;
		CopySelected();
		DeleteSelected();
	}

	void PasteNotes()
	{
		if (!fHasClipboard || fClipboard.empty())
			return;
		float origin = fClipboard[0].startBeat;
		for (size_t i = 1; i < fClipboard.size(); i++) {
			if (fClipboard[i].startBeat < origin)
				origin = fClipboard[i].startBeat;
		}
		float place = fCursorSet ? fCursorBeat : origin + fClipboard[0].lengthBeats;
		place = floorf(place);
		if (place < 0.f)
			place = 0.f;
		float last = floorf(fSongEnd - 1.f);
		if (last < 0.f)
			last = 0.f;
		if (place > last)
			place = last;
		float shift = place - origin;
		fVelOctave = -1;
		fSelection.clear();
		fSelected = -1;
		for (size_t i = 0; i < fClipboard.size(); i++) {
			MidiNote note = fClipboard[i];
			note.track = fTrack;
			note.startBeat = fClipboard[i].startBeat + shift;
			if (note.startBeat < 0.f)
				note.startBeat = 0.f;
			if (note.lengthBeats <= 0.f)
				note.lengthBeats = 1.f;
			if (note.pitch < fPitchLo)
				note.pitch = fPitchLo;
			if (note.pitch > fPitchHi)
				note.pitch = fPitchHi;
			if (!SendAdd(note))
				continue;
			fNotes.push_back(note);
			int index = (int)fNotes.size() - 1;
			if (fSelected < 0)
				fSelected = index;
			fSelection.push_back(index);
		}
		if (fSelected >= 0)
			fKeyPitch = fNotes[fSelected].pitch;
		fCursorBeat = place;
		fCursorSet = true;
		GrowSong();
		Invalidate();
	}

	void DeleteSelected()
	{
		if (fSelection.empty())
			return;
		fVelOctave = -1;
		std::vector<char> drop(fNotes.size(), 0);
		for (size_t i = 0; i < fSelection.size(); i++) {
			int index = fSelection[i];
			if (index >= 0 && index < (int)fNotes.size())
				drop[(size_t)index] = 1;
		}
		for (int i = (int)fNotes.size() - 1; i >= 0; i--) {
			if (drop[(size_t)i] != 1)
				continue;
			if (SendDelete(fNotes[(size_t)i]))
				drop[(size_t)i] = 2;
		}
		std::vector<MidiNote> kept;
		std::vector<int> still;
		for (int i = 0; i < (int)fNotes.size(); i++) {
			if (drop[(size_t)i] == 2)
				continue;
			if (drop[(size_t)i] == 1)
				still.push_back((int)kept.size());
			kept.push_back(fNotes[(size_t)i]);
		}
		fNotes.swap(kept);
		fSelection.swap(still);
		fSelected = fSelection.empty() ? -1 : fSelection[0];
		if (fSelected >= 0)
			fKeyPitch = fNotes[fSelected].pitch;
		Invalidate();
	}

	void Draw(BRect update)
	{
		(void)update;
		BRect bounds = Bounds();
		int topPitch = fTopPitch;
		int bottomPitch = BottomPitch();
		float keysBottom = KeysBottom();
		float gridRight = GridRight();
		int highlight = HighlightPitch();
		SetHighColor(ui_rgb(28, 30, 34));
		FillRect(bounds);

		for (int pitch = topPitch; pitch >= bottomPitch; pitch--) {
			float top = PitchTop(pitch);
			bool natural = IsNatural(pitch);
			rgb_color row = natural ? ui_rgb(46, 48, 54) : ui_rgb(30, 32, 36);
			if (KeyHot(pitch))
				row = Blend(row, fColor, 0.22f);
			else if (pitch == fHoverPitch)
				row = Blend(row, ui_rgb(255, 255, 255), 0.06f);
			SetHighColor(row);
			FillRect(BRect(kGutter, top, gridRight, top + kKeyH));
		}

		for (int pitch = topPitch; pitch >= bottomPitch; pitch--) {
			if (!IsNatural(pitch))
				continue;
			float top = PitchTop(pitch);
			float bottom = top + kKeyH;
			rgb_color key = ui_rgb(236, 234, 226);
			if (KeyHot(pitch))
				key = Blend(key, fColor, 0.42f);
			else if (pitch == fHoverPitch)
				key = Blend(key, ui_rgb(255, 255, 255), 0.35f);
			SetHighColor(key);
			FillRect(BRect(0, top, kGutter - 1, bottom));
			SetHighColor(ui_rgb(168, 162, 150));
			StrokeLine(BPoint(0, bottom), BPoint(kGutter - 1, bottom));
		}
		for (int pitch = topPitch; pitch >= bottomPitch; pitch--) {
			if (IsNatural(pitch))
				continue;
			float top = PitchTop(pitch);
			float bottom = top + kKeyH;
			rgb_color key = ui_rgb(24, 24, 28);
			if (KeyHot(pitch))
				key = Blend(key, fColor, 0.62f);
			else if (pitch == fHoverPitch)
				key = ui_rgb(58, 58, 66);
			SetHighColor(key);
			FillRect(BRect(0, top, kBlack, bottom - 1.f));
			SetHighColor(Blend(key, ui_rgb(255, 255, 255), 0.28f));
			StrokeLine(BPoint(0, top), BPoint(kBlack, top));
		}
		SetFontSize(8);
		for (int pitch = topPitch; pitch >= bottomPitch; pitch--) {
			bool named = (pitch % 12) == 0 || pitch == highlight;
			if (!named && !PitchOccupied(pitch))
				continue;
			float top = PitchTop(pitch);
			if (PitchOccupied(pitch) && pitch != highlight) {
				float mark = IsNatural(pitch) ? kGutter - 4.f : kBlack - 3.f;
				float right = IsNatural(pitch) ? kGutter - 1.f : kBlack;
				SetHighColor(fColor);
				FillRect(BRect(mark, top + 1.f, right, top + kKeyH - 2.f));
			}
			if (!named)
				continue;
			char label[16];
			snprintf(label, sizeof(label), "%s%d", NoteName(pitch),
				pitch / 12 - 1);
			bool black = !IsNatural(pitch);
			SetHighColor(black && pitch == highlight
				? ui_rgb(255, 255, 255)
				: ui_rgb(32, 30, 28));
			float x = black && pitch == highlight ? 3.f : kBlack + 3.f;
			DrawString(label, BPoint(x, top + kKeyH - 1.f));
		}

		SetFontSize(11);
		SetHighColor(ui_rgb(22, 24, 28));
		FillRect(BRect(0, 0, bounds.right, kRuler - 1));
		SetFontSize(9);
		SetHighColor(ui_rgb(236, 240, 246));
		char tempo[24];
		snprintf(tempo, sizeof(tempo), "%.0f BPM", fBpm);
		DrawString(tempo, BPoint(4.f, 14.f));
		SetFontSize(11);
		float span = ViewSpan();
		float snap = GridSnap();
		if (snap < 0.05f)
			snap = 0.05f;
		float first = floorf(fViewBeat / snap) * snap;
		float last = fViewBeat + span;
		int steps = (int)ceilf((last - first) / snap) + 1;
		if (steps > 4000)
			steps = 4000;
		for (int step = 0; step <= steps; step++) {
			float beat = first + (float)step * snap;
			if (beat + 0.001f < fViewBeat)
				continue;
			float x = BeatX(beat);
			if (x < kGutter - 0.5f || x > gridRight + 0.5f)
				continue;
			int whole = (int)floorf(beat + 0.001f);
			bool onBeat = fabsf(beat - (float)whole) < snap * 0.2f;
			bool bar = onBeat && fBeatsPerBar > 0
				&& (whole % fBeatsPerBar) == 0 && beat <= fSongEnd + 0.001f;
			bool past = beat > fSongEnd + 0.001f;
			if (past)
				continue;
			if (bar)
				SetHighColor(ui_rgb(92, 96, 104));
			else if (onBeat)
				SetHighColor(ui_rgb(52, 54, 60));
			else
				SetHighColor(ui_rgb(40, 42, 48));
			StrokeLine(BPoint(x, kRuler), BPoint(x, keysBottom));
			if (!bar)
				continue;
			SetHighColor(ui_rgb(210, 212, 216));
			int number = whole / fBeatsPerBar + 1;
			char text[16];
			snprintf(text, sizeof(text), "%d", number);
			DrawString(text, BPoint(x + 3, kRuler - 6));
		}

		for (int i = 0; i < (int)fNotes.size(); i++) {
			if (fNotes[i].pitch < bottomPitch || fNotes[i].pitch > topPitch)
				continue;
			BRect note = NoteRect(fNotes[i]);
			if (note.right < kGutter || note.left > gridRight)
				continue;
			SetHighColor(fColor);
			FillRect(note);
			SetHighColor(IsSelected(i)
				? ui_rgb(255, 255, 255) : ui_rgb(20, 16, 28));
			StrokeRect(note);
			if (i == fSelected && note.Width() > 10.f) {
				SetHighColor(ui_rgb(255, 255, 255));
				StrokeLine(BPoint(note.right - 2.f, note.top + 1.f),
					BPoint(note.right - 2.f, note.bottom - 1.f));
			}
		}

		if (fDragNote == 4) {
			BRect box = MarqueeRect();
			if (box.top < kRuler)
				box.top = kRuler;
			if (box.bottom > keysBottom)
				box.bottom = keysBottom;
			if (box.left < kGutter)
				box.left = kGutter;
			if (box.right > gridRight)
				box.right = gridRight;
			if (box.left <= box.right && box.top <= box.bottom) {
				SetHighColor(ui_rgb(40, 70, 100));
				FillRect(box);
				SetHighColor(ui_accent());
				StrokeRect(box);
			}
		}

		DrawVelocity(gridRight, keysBottom);

		float head = BeatX(fPlayhead);
		if (head >= kGutter && head <= gridRight) {
			SetHighColor(ui_playhead());
			SetPenSize(2);
			StrokeLine(BPoint(head, 0), BPoint(head, LaneBottom()));
			SetPenSize(1);
			FillTriangle(BPoint(head - 5, 0), BPoint(head + 5, 0),
				BPoint(head, 8));
		}

		if (NeedsScroll()) {
			BRect bar = ScrollbarRect();
			SetHighColor(ui_rgb(18, 18, 20));
			FillRect(bar);
			BRect thumb = ThumbRect();
			SetHighColor(ui_rgb(90, 90, 100));
			FillRect(BRect(thumb.left + 2.f, thumb.top + 2.f,
				thumb.right - 2.f, thumb.bottom - 2.f));
		}
		if (NeedsHScroll()) {
			BRect across = HScrollbarRect();
			SetHighColor(ui_rgb(52, 56, 66));
			FillRect(across);
			BRect thumb = HThumbRect();
			SetHighColor(ui_rgb(226, 230, 236));
			FillRect(BRect(thumb.left + 2.f, thumb.top + 2.f,
				thumb.right - 2.f, thumb.bottom - 2.f));
		}
		if (NeedsScroll() && NeedsHScroll()) {
			SetHighColor(ui_rgb(18, 18, 20));
			FillRect(BRect(bounds.right - kScrollW, bounds.bottom - kHScroll + 1.f,
				bounds.right, bounds.bottom));
		}

		SetHighColor(ui_rgb(70, 74, 82));
		StrokeLine(BPoint(kGutter, 0), BPoint(kGutter, keysBottom));
		StrokeLine(BPoint(0, kRuler), BPoint(bounds.right, kRuler));
	}

private:
	// 88 * 9px is 792, so a keyboard about 800px tall shows A0 through C8.
	static constexpr float kGutter = 78.f;
	static constexpr float kBlack = 46.f;
	static constexpr float kRuler = 22.f;
	static constexpr float kKeyH = 9.f;
	static constexpr float kScrollW = 14.f;
	static constexpr float kHScroll = 14.f;

	struct DragSnap {
		int		index;
		int		pitch;
		float	start;
		float	length;
		int		velocity;
	};

	static rgb_color Blend(rgb_color a, rgb_color b, float t)
	{
		if (t < 0.f)
			t = 0.f;
		if (t > 1.f)
			t = 1.f;
		a.red = (uint8)(a.red + (b.red - a.red) * t);
		a.green = (uint8)(a.green + (b.green - a.green) * t);
		a.blue = (uint8)(a.blue + (b.blue - a.blue) * t);
		return a;
	}

	static bool IsNatural(int pitch)
	{
		int step = pitch % 12;
		return step == 0 || step == 2 || step == 4 || step == 5
			|| step == 7 || step == 9 || step == 11;
	}

	static const char* NoteName(int pitch)
	{
		static const char* names[] = {
			"C", "C#", "D", "D#", "E", "F",
			"F#", "G", "G#", "A", "A#", "B"
		};
		return names[pitch % 12];
	}

	int VisibleRows() const
	{
		float body = KeysBottom() - kRuler;
		int rows = (int)(body / kKeyH);
		if (rows < 1)
			rows = 1;
		int all = fPitchHi - fPitchLo + 1;
		if (rows > all)
			rows = all;
		return rows;
	}

	int BottomPitch() const
	{
		return fTopPitch - VisibleRows() + 1;
	}

	void ClampTop()
	{
		int minTop = fPitchLo + VisibleRows() - 1;
		if (minTop > fPitchHi)
			minTop = fPitchHi;
		if (fTopPitch > fPitchHi)
			fTopPitch = fPitchHi;
		if (fTopPitch < minTop)
			fTopPitch = minTop;
	}

	void ScrollByRows(int rows)
	{
		fTopPitch += rows;
		ClampTop();
		Invalidate();
	}

	// Width of the time grid. Kept off GridRight() so the scrollbar test
	// cannot recurse through the visible page.
	float TimeWidth() const
	{
		float width = Bounds().Width() - kGutter - kScrollW;
		if (width < 1.f)
			width = 1.f;
		return width;
	}

	float ViewSpan() const
	{
		float page = TimeWidth() / fBeatWidth;
		if (page < 0.25f)
			page = 0.25f;
		return page;
	}

	float GridSnap() const
	{
		if (fBeatWidth >= 64.f)
			return 0.125f;
		if (fBeatWidth >= 32.f)
			return 0.25f;
		if (fBeatWidth >= 16.f)
			return 0.5f;
		return 1.f;
	}

	float SnapBeat(float beat) const
	{
		float grid = GridSnap();
		if (grid < 0.05f)
			grid = 0.05f;
		float snapped = floorf(beat / grid + 0.0001f) * grid;
		if (snapped < 0.f)
			snapped = 0.f;
		return snapped;
	}

	float SnapCeil(float beat) const
	{
		float grid = GridSnap();
		if (grid < 0.05f)
			grid = 0.05f;
		float snapped = ceilf((beat - 0.001f) / grid) * grid;
		if (snapped < grid)
			snapped = grid;
		return snapped;
	}

	void ZoomAt(int direction, float anchor)
	{
		float x = BeatX(anchor);
		float factor = direction > 0 ? 1.25f : 0.8f;
		float next = fBeatWidth * factor;
		if (next < 4.f)
			next = 4.f;
		if (next > 128.f)
			next = 128.f;
		if (fabsf(next - fBeatWidth) < 0.05f)
			return;
		fBeatWidth = next;
		fViewBeat = anchor - (x - kGutter) / fBeatWidth;
		ClampView();
		Invalidate();
		if (Window() != NULL)
			Window()->PostMessage(kMsgMidiBars);
	}

	void InvalidateColumn(float beat)
	{
		float x = BeatX(beat);
		if (x < kGutter - 8.f || x > GridRight() + 8.f)
			return;
		Invalidate(BRect(x - 8.f, 0, x + 8.f, Bounds().bottom));
	}

	void ClampView()
	{
		float maxBeat = fSongEnd - ViewSpan();
		if (maxBeat < 0.f)
			maxBeat = 0.f;
		if (fViewBeat < 0.f)
			fViewBeat = 0.f;
		if (fViewBeat > maxBeat)
			fViewBeat = maxBeat;
	}

	void ScrollBeats(float delta)
	{
		fViewBeat += delta;
		ClampView();
		Invalidate();
	}

	bool NeedsScroll() const
	{
		return VisibleRows() < (fPitchHi - fPitchLo + 1);
	}

	bool NeedsHScroll() const
	{
		return fSongEnd > ViewSpan() + 0.05f;
	}

	float GridBottom() const
	{
		if (!NeedsHScroll())
			return Bounds().bottom;
		return Bounds().bottom - kHScroll;
	}

	float GridRight() const
	{
		if (!NeedsScroll())
			return Bounds().right;
		return Bounds().right - kScrollW;
	}

	BRect ScrollbarRect() const
	{
		if (!NeedsScroll())
			return BRect(-1, -1, -1, -1);
		BRect bounds = Bounds();
		float bottom = KeysBottom();
		if (bottom < kRuler)
			bottom = kRuler;
		return BRect(bounds.right - kScrollW, kRuler, bounds.right, bottom);
	}

	BRect HScrollbarRect() const
	{
		if (!NeedsHScroll())
			return BRect(-1, -1, -1, -1);
		BRect bounds = Bounds();
		return BRect(kGutter, bounds.bottom - kHScroll + 1.f, GridRight(),
			bounds.bottom);
	}

	BRect HThumbRect() const
	{
		BRect bar = HScrollbarRect();
		float span = ViewSpan();
		float song = fSongEnd;
		if (song < span)
			song = span;
		float thumbW = bar.Width() * span / song;
		if (thumbW < 18.f)
			thumbW = 18.f;
		if (thumbW > bar.Width())
			thumbW = bar.Width();
		float maxBeat = song - span;
		if (maxBeat < 0.f)
			maxBeat = 0.f;
		float travel = bar.Width() - thumbW;
		float x = bar.left;
		if (maxBeat > 0.f)
			x += (fViewBeat / maxBeat) * travel;
		return BRect(x, bar.top, x + thumbW, bar.bottom);
	}

	BRect ThumbRect() const
	{
		BRect bar = ScrollbarRect();
		int all = fPitchHi - fPitchLo + 1;
		int vis = VisibleRows();
		if (vis >= all)
			return bar;
		float thumbH = bar.Height() * (float)vis / (float)all;
		if (thumbH < 18.f)
			thumbH = 18.f;
		if (thumbH > bar.Height())
			thumbH = bar.Height();
		int maxOffset = all - vis;
		int offset = fPitchHi - fTopPitch;
		if (offset < 0)
			offset = 0;
		if (offset > maxOffset)
			offset = maxOffset;
		float travel = bar.Height() - thumbH;
		float y = bar.top;
		if (maxOffset > 0)
			y += (offset / (float)maxOffset) * travel;
		return BRect(bar.left, y, bar.right, y + thumbH);
	}

	float PitchTop(int pitch) const
	{
		return kRuler + (fTopPitch - pitch) * kKeyH;
	}

	int PitchAt(float y) const
	{
		if (y < kRuler || y >= KeysBottom())
			return -1;
		int pitch = fTopPitch - (int)((y - kRuler) / kKeyH);
		if (pitch > fTopPitch || pitch < BottomPitch())
			return -1;
		return pitch;
	}

	float BeatX(float beat) const
	{
		float span = ViewSpan();
		float width = TimeWidth();
		return kGutter + (beat - fViewBeat) / span * width;
	}

	float BeatAt(float x) const
	{
		float span = ViewSpan();
		float width = TimeWidth();
		return fViewBeat + (x - kGutter) / width * span;
	}

	BRect NoteRect(const MidiNote& note) const
	{
		float top = PitchTop(note.pitch);
		float left = BeatX(note.startBeat);
		float right = BeatX(note.startBeat + note.lengthBeats);
		return BRect(left + 1.f, top + 1.f, right - 2.f, top + kKeyH - 1.f);
	}

	int HighlightPitch() const
	{
		if (fSelected >= 0 && fSelected < (int)fNotes.size())
			return fNotes[fSelected].pitch;
		return fKeyPitch;
	}

	bool PitchOccupied(int pitch) const
	{
		for (size_t i = 0; i < fNotes.size(); i++) {
			if (fNotes[i].pitch == pitch)
				return true;
		}
		return false;
	}

	bool SecondaryClick() const
	{
		if (Window() == NULL)
			return false;
		BMessage* message = Window()->CurrentMessage();
		if (message == NULL)
			return false;
		int32 buttons = 0;
		if (message->FindInt32("buttons", &buttons) != B_OK)
			return false;
		return (buttons & B_SECONDARY_MOUSE_BUTTON) != 0;
	}

	bool SendNote(uint32 what, const MidiNote& note, bool withLength)
	{
		BMessage message(what);
		message.AddInt32("track", note.track);
		message.AddInt32("pitch", note.pitch);
		message.AddFloat("start", note.startBeat);
		if (withLength) {
			message.AddFloat("length", note.lengthBeats);
			message.AddInt32("velocity", note.velocity);
		}
		BMessage reply;
		if (fTarget.SendMessage(&message, &reply, 30000000, 30000000) != B_OK)
			return false;
		bool ok = false;
		reply.FindBool("ok", &ok);
		return ok;
	}

	bool SendAdd(const MidiNote& note)
	{
		return SendNote(kMsgAddNote, note, true);
	}

	bool SendDelete(const MidiNote& note)
	{
		return SendNote(kMsgDeleteNote, note, false);
	}

	bool SendMove(int oldPitch, float oldStart, const MidiNote& note)
	{
		BMessage message(kMsgMoveNote);
		message.AddInt32("track", note.track);
		message.AddInt32("pitch", oldPitch);
		message.AddFloat("start", oldStart);
		message.AddInt32("newPitch", note.pitch);
		message.AddFloat("newStart", note.startBeat);
		message.AddFloat("newLength", note.lengthBeats);
		BMessage reply;
		if (fTarget.SendMessage(&message, &reply, 30000000, 30000000) != B_OK)
			return false;
		bool ok = false;
		reply.FindBool("ok", &ok);
		return ok;
	}

	bool SendVelocity(const MidiNote& note)
	{
		BMessage message(kMsgMidiVelocity);
		message.AddInt32("track", note.track);
		message.AddInt32("pitch", note.pitch);
		message.AddFloat("start", note.startBeat);
		message.AddInt32("velocity", note.velocity);
		BMessage reply;
		if (fTarget.SendMessage(&message, &reply, 30000000, 30000000) != B_OK)
			return false;
		bool ok = false;
		reply.FindBool("ok", &ok);
		return ok;
	}

	bool ShiftDown() const
	{
		if (Window() == NULL)
			return false;
		BMessage* message = Window()->CurrentMessage();
		if (message == NULL)
			return false;
		int32 modifiers = 0;
		if (message->FindInt32("modifiers", &modifiers) != B_OK)
			return false;
		return (modifiers & B_SHIFT_KEY) != 0;
	}

	bool IsSelected(int index) const
	{
		for (size_t i = 0; i < fSelection.size(); i++) {
			if (fSelection[i] == index)
				return true;
		}
		return false;
	}

	void SelectOnly(int index)
	{
		fVelOctave = -1;
		fSelection.clear();
		if (index < 0 || index >= (int)fNotes.size()) {
			fSelected = -1;
			return;
		}
		fSelection.push_back(index);
		fSelected = index;
		fKeyPitch = fNotes[index].pitch;
	}

	void ToggleSelect(int index)
	{
		fVelOctave = -1;
		if (index < 0 || index >= (int)fNotes.size())
			return;
		for (size_t i = 0; i < fSelection.size(); i++) {
			if (fSelection[i] != index)
				continue;
			fSelection.erase(fSelection.begin() + (int)i);
			if (fSelected == index)
				fSelected = fSelection.empty() ? -1 : fSelection.back();
			if (fSelected >= 0)
				fKeyPitch = fNotes[fSelected].pitch;
			return;
		}
		fSelection.push_back(index);
		fSelected = index;
		fKeyPitch = fNotes[index].pitch;
	}

	// A note already in the group stays with it and becomes the primary.
	void KeepGroup(int index)
	{
		fVelOctave = -1;
		if (!IsSelected(index))
			SelectOnly(index);
		else if (index >= 0 && index < (int)fNotes.size()) {
			fSelected = index;
			fKeyPitch = fNotes[index].pitch;
		}
	}

	void SelectPitch(int pitch)
	{
		fVelOctave = -1;
		fKeyPitch = pitch;
		fSelection.clear();
		fSelected = -1;
		for (int i = 0; i < (int)fNotes.size(); i++) {
			if (fNotes[i].pitch != pitch)
				continue;
			if (fSelected < 0)
				fSelected = i;
			fSelection.push_back(i);
		}
	}

	bool PitchSelected(int pitch) const
	{
		for (size_t i = 0; i < fSelection.size(); i++) {
			int index = fSelection[i];
			if (index < 0 || index >= (int)fNotes.size())
				continue;
			if (fNotes[index].pitch == pitch)
				return true;
		}
		return false;
	}

	bool KeyHot(int pitch) const
	{
		if (pitch == fKeyPitch)
			return true;
		return PitchSelected(pitch);
	}

	float LaneHeight() const
	{
		// 72px under the keys. A short window shrinks it, and it stays usable.
		float room = Bounds().Height() - kRuler - kHScroll - 8.f * kKeyH;
		float height = 72.f;
		if (height > room)
			height = room;
		float limit = Bounds().Height() - kRuler - kKeyH - kHScroll;
		if (height > limit)
			height = limit;
		if (height < 36.f)
			height = 36.f;
		return height;
	}

	float KeysBottom() const
	{
		float top = GridBottom() - LaneHeight();
		if (top < kRuler + kKeyH)
			top = kRuler + kKeyH;
		return top;
	}

	float LaneTop() const
	{
		return KeysBottom();
	}

	float LaneBottom() const
	{
		return GridBottom();
	}

	bool InLane(float y) const
	{
		return y >= LaneTop() && y <= LaneBottom();
	}

	float VelY(int velocity) const
	{
		int v = velocity;
		if (v < 1)
			v = 1;
		if (v > 127)
			v = 127;
		float span = LaneBottom() - LaneTop();
		if (span < 1.f)
			span = 1.f;
		float t = (float)(v - 1) / 126.f;
		return LaneBottom() - t * span;
	}

	// One octave inside one bar is one velocity group. The bar is split into
	// twelve columns, one per pitch, so a full chord cannot stack on one x.
	int BarOf(float beat) const
	{
		int per = fBeatsPerBar > 0 ? fBeatsPerBar : 4;
		if (beat < 0.f)
			beat = 0.f;
		return (int)floorf(beat / (float)per + 0.0001f);
	}

	int SlotOf(float beat) const
	{
		int per = fBeatsPerBar > 0 ? fBeatsPerBar : 4;
		int bar = BarOf(beat);
		float into = beat - (float)(bar * per);
		if (into < 0.f)
			into = 0.f;
		int slot = (int)floorf(into / (float)per * 12.f);
		if (slot < 0)
			slot = 0;
		if (slot > 11)
			slot = 11;
		return slot;
	}

	void ColumnX(int bar, int slot, float* left, float* right) const
	{
		int per = fBeatsPerBar > 0 ? fBeatsPerBar : 4;
		float start = (float)(bar * per);
		float x0 = BeatX(start);
		float x1 = BeatX(start + (float)per);
		float col = (x1 - x0) / 12.f;
		if (col < 1.f)
			col = 1.f;
		if (left != NULL)
			*left = x0 + (float)slot * col;
		if (right != NULL)
			*right = x0 + (float)(slot + 1) * col;
	}

	int ActiveOctave() const
	{
		if (fVelOctave >= 0)
			return fVelOctave;
		if (fSelected >= 0 && fSelected < (int)fNotes.size())
			return fNotes[fSelected].pitch / 12;
		int count[12];
		for (int i = 0; i < 12; i++)
			count[i] = 0;
		for (size_t i = 0; i < fNotes.size(); i++) {
			int octave = fNotes[i].pitch / 12;
			if (octave >= 0 && octave < 12)
				count[octave]++;
		}
		int mid = fTopPitch - VisibleRows() / 2;
		if (mid < fPitchLo)
			mid = fPitchLo;
		if (mid > fPitchHi)
			mid = fPitchHi;
		int best = mid / 12;
		int bestCount = 0;
		int lo = fPitchLo / 12;
		int hi = fPitchHi / 12;
		for (int octave = lo; octave <= hi && octave < 12; octave++) {
			if (count[octave] > bestCount) {
				best = octave;
				bestCount = count[octave];
			}
		}
		return best;
	}

	void StepVelocityOctave()
	{
		int lo = fPitchLo / 12;
		int hi = fPitchHi / 12;
		if (hi < lo)
			return;
		bool used[12];
		for (int i = 0; i < 12; i++)
			used[i] = false;
		int count = 0;
		for (size_t i = 0; i < fNotes.size(); i++) {
			int octave = fNotes[i].pitch / 12;
			if (octave < 0 || octave >= 12 || used[octave])
				continue;
			used[octave] = true;
			count++;
		}
		int current = ActiveOctave();
		if (current < lo)
			current = lo;
		if (current > hi)
			current = hi;
		int span = hi - lo + 1;
		for (int step = 1; step <= span; step++) {
			int octave = lo + (current - lo + step) % span;
			if (count == 0 || (octave >= 0 && octave < 12 && used[octave])) {
				fVelOctave = octave;
				return;
			}
		}
	}

	int ColumnRep(int bar, int pitch) const
	{
		int first = -1;
		int selected = -1;
		for (int i = 0; i < (int)fNotes.size(); i++) {
			if (fNotes[i].pitch != pitch || BarOf(fNotes[i].startBeat) != bar)
				continue;
			if (first < 0)
				first = i;
			if (i == fSelected)
				return i;
			if (selected < 0 && IsSelected(i))
				selected = i;
		}
		if (selected >= 0)
			return selected;
		return first;
	}

	void SelectColumn(int bar, int pitch)
	{
		fVelOctave = -1;
		fSelection.clear();
		fSelected = -1;
		for (int i = 0; i < (int)fNotes.size(); i++) {
			if (fNotes[i].pitch != pitch || BarOf(fNotes[i].startBeat) != bar)
				continue;
			if (fSelected < 0)
				fSelected = i;
			fSelection.push_back(i);
		}
		if (fSelected >= 0)
			fKeyPitch = pitch;
	}

	void ToggleColumn(int bar, int pitch)
	{
		fVelOctave = -1;
		int count = 0;
		int selected = 0;
		for (int i = 0; i < (int)fNotes.size(); i++) {
			if (fNotes[i].pitch != pitch || BarOf(fNotes[i].startBeat) != bar)
				continue;
			count++;
			if (IsSelected(i))
				selected++;
		}
		if (count == 0)
			return;
		if (selected == count) {
			std::vector<int> kept;
			for (size_t i = 0; i < fSelection.size(); i++) {
				int index = fSelection[i];
				if (index < 0 || index >= (int)fNotes.size())
					continue;
				if (fNotes[index].pitch == pitch
					&& BarOf(fNotes[index].startBeat) == bar)
					continue;
				kept.push_back(index);
			}
			fSelection.swap(kept);
			fSelected = fSelection.empty() ? -1 : fSelection.back();
			if (fSelected >= 0)
				fKeyPitch = fNotes[fSelected].pitch;
			return;
		}
		for (int i = 0; i < (int)fNotes.size(); i++) {
			if (fNotes[i].pitch != pitch || BarOf(fNotes[i].startBeat) != bar)
				continue;
			if (IsSelected(i))
				continue;
			fSelection.push_back(i);
			fSelected = i;
			fKeyPitch = pitch;
		}
	}

	BRect VelRect(const MidiNote& note) const
	{
		if (note.pitch / 12 != ActiveOctave())
			return BRect(0, 0, -1, -1);
		int slot = note.pitch % 12;
		if (slot < 0)
			slot += 12;
		float left = 0.f;
		float right = 0.f;
		ColumnX(BarOf(note.startBeat), slot, &left, &right);
		float inset = (right - left) > 3.f ? 1.f : 0.f;
		left += inset;
		right -= inset;
		if (left < kGutter)
			left = kGutter;
		float gridRight = GridRight();
		if (right > gridRight)
			right = gridRight;
		if (right <= left + 0.5f)
			return BRect(0, 0, -1, -1);
		float top = VelY(note.velocity);
		float bottom = LaneBottom() - 1.f;
		if (top > bottom - 2.f)
			top = bottom - 2.f;
		return BRect(left, top, right, bottom);
	}

	int VelocityHit(BPoint where) const
	{
		if (where.x < kGutter || !InLane(where.y))
			return -1;
		float beat = BeatAt(where.x);
		if (beat < -0.001f)
			return -1;
		int bar = BarOf(beat);
		int slot = SlotOf(beat);
		int pitch = ActiveOctave() * 12 + slot;
		if (pitch < fPitchLo || pitch > fPitchHi)
			return -1;
		return ColumnRep(bar, pitch);
	}

	static bool RectsHit(BRect a, BRect b)
	{
		if (a.left > a.right || a.top > a.bottom)
			return false;
		if (b.left > b.right || b.top > b.bottom)
			return false;
		if (a.right < b.left || b.right < a.left)
			return false;
		if (a.bottom < b.top || b.bottom < a.top)
			return false;
		return true;
	}

	BRect MarqueeRect() const
	{
		float left = fDragOrigin.x;
		float top = fDragOrigin.y;
		float right = fMarqueeNow.x;
		float bottom = fMarqueeNow.y;
		if (right < left) {
			float swap = left;
			left = right;
			right = swap;
		}
		if (bottom < top) {
			float swap = top;
			top = bottom;
			bottom = swap;
		}
		return BRect(left, top, right, bottom);
	}

	void ApplyMarquee()
	{
		fVelOctave = -1;
		BRect box = MarqueeRect();
		if (box.top < kRuler)
			box.top = kRuler;
		if (box.bottom > KeysBottom())
			box.bottom = KeysBottom();
		if (box.left < kGutter)
			box.left = kGutter;
		fSelection = fMarqueeBase;
		if (box.left <= box.right && box.top <= box.bottom) {
			for (int i = 0; i < (int)fNotes.size(); i++) {
				if (!RectsHit(NoteRect(fNotes[i]), box))
					continue;
				if (!IsSelected(i))
					fSelection.push_back(i);
			}
		}
		if (!IsSelected(fSelected))
			fSelected = fSelection.empty() ? -1 : fSelection[0];
		if (fSelected >= 0 && fSelected < (int)fNotes.size())
			fKeyPitch = fNotes[fSelected].pitch;
	}

	void TakeSnap()
	{
		fDragSnap.clear();
		for (size_t i = 0; i < fSelection.size(); i++) {
			int index = fSelection[i];
			if (index < 0 || index >= (int)fNotes.size())
				continue;
			const MidiNote& note = fNotes[index];
			DragSnap snap;
			snap.index = index;
			snap.pitch = note.pitch;
			snap.start = note.startBeat;
			snap.length = note.lengthBeats;
			snap.velocity = note.velocity;
			fDragSnap.push_back(snap);
		}
	}

	void RestoreSnap()
	{
		for (size_t i = 0; i < fDragSnap.size(); i++) {
			const DragSnap& snap = fDragSnap[i];
			if (snap.index < 0 || snap.index >= (int)fNotes.size())
				continue;
			MidiNote& note = fNotes[snap.index];
			note.pitch = snap.pitch;
			note.startBeat = snap.start;
			note.lengthBeats = snap.length;
			note.velocity = snap.velocity;
		}
	}

	void ClampMove(int* dPitch, float* dBeat) const
	{
		if (dPitch == NULL || dBeat == NULL || fDragSnap.empty())
			return;
		int minPitch = 127;
		int maxPitch = 0;
		float minStart = 1.0e9f;
		for (size_t i = 0; i < fDragSnap.size(); i++) {
			if (fDragSnap[i].pitch < minPitch)
				minPitch = fDragSnap[i].pitch;
			if (fDragSnap[i].pitch > maxPitch)
				maxPitch = fDragSnap[i].pitch;
			if (fDragSnap[i].start < minStart)
				minStart = fDragSnap[i].start;
		}
		if (minPitch + *dPitch < fPitchLo)
			*dPitch = fPitchLo - minPitch;
		if (maxPitch + *dPitch > fPitchHi)
			*dPitch = fPitchHi - maxPitch;
		if (minStart + *dBeat < 0.f)
			*dBeat = -minStart;
	}

	void ApplyMove(int dPitch, float dBeat)
	{
		fVelOctave = -1;
		for (size_t i = 0; i < fDragSnap.size(); i++) {
			const DragSnap& snap = fDragSnap[i];
			if (snap.index < 0 || snap.index >= (int)fNotes.size())
				continue;
			MidiNote& note = fNotes[snap.index];
			note.pitch = snap.pitch + dPitch;
			note.startBeat = snap.start + dBeat;
			note.lengthBeats = snap.length;
			note.velocity = snap.velocity;
		}
		if (fSelected >= 0 && fSelected < (int)fNotes.size())
			fKeyPitch = fNotes[fSelected].pitch;
	}

	void ApplyLength(float dLen)
	{
		float minLength = GridSnap();
		if (minLength < 0.125f)
			minLength = 0.125f;
		float shortest = 1.0e9f;
		for (size_t i = 0; i < fDragSnap.size(); i++) {
			if (fDragSnap[i].length < shortest)
				shortest = fDragSnap[i].length;
		}
		if (shortest + dLen < minLength)
			dLen = minLength - shortest;
		for (size_t i = 0; i < fDragSnap.size(); i++) {
			const DragSnap& snap = fDragSnap[i];
			if (snap.index < 0 || snap.index >= (int)fNotes.size())
				continue;
			MidiNote& note = fNotes[snap.index];
			note.pitch = snap.pitch;
			note.startBeat = snap.start;
			note.lengthBeats = snap.length + dLen;
			note.velocity = snap.velocity;
		}
	}

	void ApplyVelocity(float y)
	{
		float span = LaneBottom() - LaneTop();
		if (span < 1.f)
			span = 1.f;
		int delta = (int)lroundf((fGrabY - y) / span * 126.f);
		for (size_t i = 0; i < fDragSnap.size(); i++) {
			const DragSnap& snap = fDragSnap[i];
			if (snap.index < 0 || snap.index >= (int)fNotes.size())
				continue;
			int velocity = snap.velocity + delta;
			if (velocity < 1)
				velocity = 1;
			if (velocity > 127)
				velocity = 127;
			fNotes[snap.index].velocity = velocity;
		}
		fShowVel = true;
	}

	void GrowSong()
	{
		float per = (float)fBeatsPerBar;
		if (per < 1.f)
			per = 1.f;
		for (size_t i = 0; i < fNotes.size(); i++) {
			float end = fNotes[i].startBeat + fNotes[i].lengthBeats;
			if (end > fSongEnd)
				fSongEnd = ceilf(end / per) * per;
		}
	}

	void PlantNote(int pitch, float beat)
	{
		if (pitch < fPitchLo || pitch > fPitchHi)
			return;
		MidiNote note;
		note.track = fTrack;
		note.pitch = pitch;
		note.startBeat = beat;
		note.lengthBeats = GridSnap();
		if (note.lengthBeats < 0.25f)
			note.lengthBeats = 0.25f;
		note.velocity = 96;
		if (!SendAdd(note))
			return;
		fNotes.push_back(note);
		SelectOnly((int)fNotes.size() - 1);
		GrowSong();
	}

	// Later notes move first when time moves forward, so two notes cannot
	// land on the identity the next one still occupies. Pitch uses the same
	// rule only when time stays put.
	bool CommitMoves()
	{
		struct Change {
			int index;
			int oldPitch;
			float oldStart;
			float oldLength;
			int newPitch;
			float newStart;
			float newLength;
		};
		std::vector<Change> changes;
		int dPitch = 0;
		float dBeat = 0.f;
		for (size_t i = 0; i < fDragSnap.size(); i++) {
			const DragSnap& snap = fDragSnap[i];
			if (snap.index < 0 || snap.index >= (int)fNotes.size())
				continue;
			const MidiNote& note = fNotes[snap.index];
			bool same = note.pitch == snap.pitch
				&& fabsf(note.startBeat - snap.start) < 0.001f
				&& fabsf(note.lengthBeats - snap.length) < 0.001f;
			if (same)
				continue;
			Change change;
			change.index = snap.index;
			change.oldPitch = snap.pitch;
			change.oldStart = snap.start;
			change.oldLength = snap.length;
			change.newPitch = note.pitch;
			change.newStart = note.startBeat;
			change.newLength = note.lengthBeats;
			if (changes.empty() || snap.index == fSelected) {
				dPitch = note.pitch - snap.pitch;
				dBeat = note.startBeat - snap.start;
			}
			changes.push_back(change);
		}
		if (changes.empty())
			return true;
		if (dBeat > 0.001f) {
			std::sort(changes.begin(), changes.end(),
				[](const Change& a, const Change& b) {
					if (a.oldStart != b.oldStart)
						return a.oldStart > b.oldStart;
					return a.oldPitch > b.oldPitch;
				});
		} else if (dBeat < -0.001f) {
			std::sort(changes.begin(), changes.end(),
				[](const Change& a, const Change& b) {
					if (a.oldStart != b.oldStart)
						return a.oldStart < b.oldStart;
					return a.oldPitch < b.oldPitch;
				});
		} else if (dPitch > 0) {
			std::sort(changes.begin(), changes.end(),
				[](const Change& a, const Change& b) {
					return a.oldPitch > b.oldPitch;
				});
		} else if (dPitch < 0) {
			std::sort(changes.begin(), changes.end(),
				[](const Change& a, const Change& b) {
					return a.oldPitch < b.oldPitch;
				});
		}
		std::vector<Change> sent;
		for (size_t i = 0; i < changes.size(); i++) {
			const Change& change = changes[i];
			MidiNote next = fNotes[change.index];
			if (SendMove(change.oldPitch, change.oldStart, next)) {
				sent.push_back(change);
				continue;
			}
			for (int s = (int)sent.size() - 1; s >= 0; s--) {
				MidiNote back;
				back.track = fTrack;
				back.pitch = sent[(size_t)s].oldPitch;
				back.startBeat = sent[(size_t)s].oldStart;
				back.lengthBeats = sent[(size_t)s].oldLength;
				SendMove(sent[(size_t)s].newPitch, sent[(size_t)s].newStart, back);
			}
			RestoreSnap();
			return false;
		}
		GrowSong();
		return true;
	}

	void CommitVelocity()
	{
		for (size_t i = 0; i < fDragSnap.size(); i++) {
			const DragSnap& snap = fDragSnap[i];
			if (snap.index < 0 || snap.index >= (int)fNotes.size())
				continue;
			MidiNote& note = fNotes[snap.index];
			if (note.velocity == snap.velocity)
				continue;
			if (!SendVelocity(note))
				note.velocity = snap.velocity;
		}
	}

	void DrawVelocity(float gridRight, float keysBottom)
	{
		float top = keysBottom;
		float bottom = LaneBottom();
		if (bottom <= top + 1.f)
			return;
		SetHighColor(ui_rgb(14, 20, 28));
		FillRect(BRect(0, top, gridRight, bottom));
		if (NeedsScroll()) {
			SetHighColor(ui_rgb(18, 18, 20));
			FillRect(BRect(gridRight + 1.f, top, Bounds().right, bottom));
		}
		int per = fBeatsPerBar > 0 ? fBeatsPerBar : 4;
		int firstBar = (int)floorf(fViewBeat / (float)per);
		int lastBar = (int)ceilf((fViewBeat + ViewSpan()) / (float)per) + 1;
		SetHighColor(ui_rgb(40, 48, 60));
		for (int bar = firstBar; bar <= lastBar; bar++) {
			float beat = (float)(bar * per);
			if (beat < 0.f || beat > fSongEnd + 0.001f)
				continue;
			float x = BeatX(beat);
			if (x < kGutter || x > gridRight)
				continue;
			StrokeLine(BPoint(x, top), BPoint(x, bottom));
		}
		SetHighColor(ui_rgb(36, 44, 56));
		float guide = VelY(64);
		StrokeLine(BPoint(kGutter, guide), BPoint(gridRight, guide));
		guide = VelY(96);
		StrokeLine(BPoint(kGutter, guide), BPoint(gridRight, guide));
		int octave = ActiveOctave();
		for (int pass = 0; pass < 2; pass++) {
			for (int i = 0; i < (int)fNotes.size(); i++) {
				if (fNotes[i].pitch / 12 != octave)
					continue;
				int barIndex = BarOf(fNotes[i].startBeat);
				if (ColumnRep(barIndex, fNotes[i].pitch) != i)
					continue;
				bool hot = IsSelected(i);
				if (pass == 0 && hot)
					continue;
				if (pass == 1 && !hot)
					continue;
				BRect bar = VelRect(fNotes[i]);
				if (bar.left > bar.right)
					continue;
				rgb_color color = fColor;
				if (!IsNatural(fNotes[i].pitch))
					color = Blend(color, ui_rgb(14, 20, 28), 0.45f);
				if (!hot)
					color = Blend(color, ui_rgb(14, 20, 28), 0.35f);
				SetHighColor(color);
				FillRect(bar);
				if (hot) {
					SetHighColor(ui_rgb(255, 255, 255));
					StrokeLine(BPoint(bar.left, bar.top), BPoint(bar.right, bar.top));
				}
			}
		}
		SetHighColor(ui_rgb(70, 74, 82));
		StrokeLine(BPoint(0, top), BPoint(gridRight, top));
		SetFontSize(11);
		SetHighColor(ui_rgb(180, 188, 198));
		DrawString("Vel", BPoint(6.f, top + 14.f));
		char oct[16];
		snprintf(oct, sizeof(oct), "%s%d", NoteName(octave * 12), octave - 1);
		SetHighColor(ui_rgb(236, 240, 246));
		DrawString(oct, BPoint(6.f, top + 28.f));
		if (fShowVel && fSelected >= 0 && fSelected < (int)fNotes.size()) {
			char text[8];
			snprintf(text, sizeof(text), "%d", fNotes[fSelected].velocity);
			SetHighColor(ui_rgb(255, 255, 255));
			DrawString(text, BPoint(36.f, top + 14.f));
		}
	}

	void ShowNoteMenu(BPoint where)
	{
		BPopUpMenu menu("notes", false, false);
		BMenuItem* cut = new BMenuItem("Cut", NULL, 'X', B_COMMAND_KEY);
		BMenuItem* copy = new BMenuItem("Copy", NULL, 'C', B_COMMAND_KEY);
		BMenuItem* paste = new BMenuItem("Paste", NULL, 'V', B_COMMAND_KEY);
		BMenuItem* remove = new BMenuItem("Delete", NULL);
		bool selected = !fSelection.empty();
		cut->SetEnabled(selected);
		copy->SetEnabled(selected);
		paste->SetEnabled(fHasClipboard);
		remove->SetEnabled(selected);
		menu.AddItem(cut);
		menu.AddItem(copy);
		menu.AddItem(paste);
		menu.AddSeparatorItem();
		menu.AddItem(remove);
		BMenuItem* chosen = menu.Go(ConvertToScreen(where));
		if (chosen == cut)
			CutSelected();
		else if (chosen == copy)
			CopySelected();
		else if (chosen == paste)
			PasteNotes();
		else if (chosen == remove)
			DeleteSelected();
	}

	BMessenger				fTarget;
	int						fTrack;
	rgb_color				fColor;
	int						fBeatsPerBar;
	float					fSongEnd;
	float					fViewBeat;
	float					fBpm;
	float					fBeatWidth;
	float					fPlayhead;
	int						fPitchLo;
	int						fPitchHi;
	std::vector<MidiNote>	fNotes;
	int						fSelected;
	int						fKeyPitch;
	int						fHoverPitch;
	float					fCursorBeat;
	bool					fCursorSet;
	std::vector<MidiNote>	fClipboard;
	bool					fHasClipboard;
	int						fTopPitch;
	int						fScrollDrag;
	int						fScrollGrab;
	float					fScrollGrabBeat;
	float					fScrollY;
	float					fScrollX;
	BPoint					fPointer;
	int						fDragNote;
	BPoint					fDragOrigin;
	int						fDragPitch;
	float					fDragBeat;
	float					fDragLength;
	float					fGrabBeat;
	bool					fDragMoved;
	int						fGrabIndex;
	float					fGrabY;
	bool					fMarqueeAdd;
	bool					fShowVel;
	int						fVelOctave;
	int						fPendingPitch;
	float					fPendingBeat;
	BPoint					fMarqueeNow;
	std::vector<int>		fSelection;
	std::vector<int>		fMarqueeBase;
	std::vector<DragSnap>	fDragSnap;
};


class OptionsWindow : public SetupDialog {
public:
	OptionsWindow(BRect over, BMessenger target, const Song& song)
		:
		SetupDialog(center_frame(over, 860, 600), "Options", target),
		fDevices(song.devices),
		fSelected(-1)
	{
		fTabs = new BTabView(BRect(8, 8, 852, 540), "tabs", B_WIDTH_FROM_LABEL,
			B_FOLLOW_NONE);
		AddChild(fTabs);

		BView* general = make_page("General");
		fAutostart = add_check(general, BRect(16, 16, 520, 38), "auto",
			"Autostart the audio engine", song.autostartEngine);
		static const char* recentLabels[] = { "5", "10", "20", "50" };
		fRecent = add_menu(general, BRect(16, 52, 460, 74), "recent",
			"Recent sessions:", recentLabels, 4,
			number_index(recentLabels, 4, song.recentCount), 160);
		fCopy = add_check(general, BRect(16, 92, 560, 114), "copy",
			"Copy imported audio into the session", song.copyImports);
		char undoText[16];
		snprintf(undoText, sizeof(undoText), "%d", song.undoDepth);
		fUndo = add_text(general, BRect(16, 128, 460, 150), "undo",
			"Undo history:", undoText, 160);
		fBackup = add_check(general, BRect(16, 168, 560, 190), "backup",
			"Periodic session backup", song.periodicBackup);
		add_page(fTabs, general);

		BView* locations = make_page("Locations");
		fParent = add_text(locations, BRect(16, 16, 800, 38), "parent",
			"New session folder:", song.sessionParent.String(), 160);
		fAudioSearch = add_text(locations, BRect(16, 56, 800, 78), "audio",
			"Audio search path:", song.audioSearch.String(), 160);
		fMidiSearch = add_text(locations, BRect(16, 96, 800, 118), "midi",
			"MIDI search path:", song.midiSearch.String(), 160);
		fVst = add_text(locations, BRect(16, 136, 800, 158), "vst",
			"VST path:", song.vstPath.String(), 160);
		locations->AddChild(new BStringView(BRect(16, 180, 800, 200), "note",
			"VST2, LV2, and LADSPA are scanned at startup and when Options are applied."));
		add_page(fTabs, locations);

		BView* audio = make_page("Audio Setup");
		fDevice = add_menu(audio, BRect(16, 16, 800, 38), "device",
			"Audio device:", kDevices, 3,
			label_index(kDevices, 3, song.audioDevice.String()), 170);
		fBlock = add_menu(audio, BRect(16, 56, 520, 78), "block",
			"Device block size:", kBlockLabels, 5,
			index_of(kBlocks, 5, song.blockSize), 170);
		fRate = add_menu(audio, BRect(16, 96, 520, 118), "rate",
			"Sample rate:", kRateLabels, 4,
			index_of(kRates, 4, song.sampleRate), 170);
		char inText[16];
		char outText[16];
		snprintf(inText, sizeof(inText), "%d", song.inputLatency);
		snprintf(outText, sizeof(outText), "%d", song.outputLatency);
		fInLatency = add_text(audio, BRect(16, 136, 520, 158), "inlat",
			"Input latency:", inText, 170);
		fOutLatency = add_text(audio, BRect(16, 176, 520, 198), "outlat",
			"Output latency:", outText, 170);
		fRelease = add_check(audio, BRect(16, 214, 520, 236), "release",
			"Release audio device", song.deviceReleased);
		fPanel = add_button(audio, BRect(16, 258, 160, 286), "Control Panel",
			0, false);
		fPanel->SetEnabled(false);
		add_page(fTabs, audio);

		BuildDevicesPage();
		BuildAdvancedPage(song);

		add_button(this, BRect(652, 552, 740, 580), "Close", B_QUIT_REQUESTED,
			false);
		add_button(this, BRect(752, 552, 848, 580), "Apply", kApplyOptions,
			true);
	}

	void MessageReceived(BMessage* message)
	{
		int page = PageFromMessage(message->what);
		if (page >= 0) {
			SelectPage(page);
			return;
		}
		switch (message->what) {
			case kApplyOptions:
				Apply();
				return;
			case kPickDevice:
			{
				int32 index = -1;
				message->FindInt32("index", &index);
				if (index == fSelected)
					return;
				FlushDetail();
				LoadDetail((int)index);
				return;
			}
			case kAddDevice:
				AddDevice();
				return;
			case kRemoveDevice:
				RemoveDevice();
				return;
			default:
				break;
		}
		BWindow::MessageReceived(message);
	}

private:
	void BuildDevicesPage()
	{
		BView* page = make_page("External Devices");
		fList = new DeviceList(BRect(8, 8, 230, 360));
		page->AddChild(new BScrollView("device_scroll", fList, B_FOLLOW_NONE,
			0, false, true));
		fList->SetMute(true);
		for (size_t i = 0; i < fDevices.size(); i++)
			fList->AddItem(new BStringItem(fDevices[i].name.String()));
		fList->SetMute(false);
		add_button(page, BRect(8, 376, 108, 404), "Add", kAddDevice, false);
		add_button(page, BRect(116, 376, 230, 404), "Remove", kRemoveDevice,
			false);

		fKind = add_menu(page, BRect(260, 8, 800, 30), "kind", "Kind:",
			kKinds, 3, 0, 110);
		fName = add_text(page, BRect(260, 40, 800, 62), "name", "Name:",
			"", 110);
		fMaker = add_text(page, BRect(260, 72, 800, 94), "maker",
			"Manufacturer:", "", 110);
		fReceive = add_check(page, BRect(260, 108, 460, 128), "recv",
			"Receive from", true);
		fSend = add_check(page, BRect(470, 108, 680, 128), "send",
			"Send to", true);
		page->AddChild(new BStringView(BRect(260, 140, 420, 158), "channels",
			"Channels"));
		for (int channel = 0; channel < 16; channel++) {
			int column = channel % 8;
			int row = channel / 8;
			char label[4];
			snprintf(label, sizeof(label), "%d", channel + 1);
			fChannel[channel] = add_check(page, BRect(
				260 + column * 58, 164 + row * 24,
				312 + column * 58, 184 + row * 24),
				label, label, true);
		}
		page->AddChild(new BStringView(BRect(260, 220, 420, 238), "filters",
			"Filter out"));
		fAfter = add_check(page, BRect(260, 244, 460, 264), "after",
			"Aftertouch", false);
		fProgram = add_check(page, BRect(470, 244, 700, 264), "program",
			"Program change", false);
		fPitchBend = add_check(page, BRect(260, 272, 460, 292), "bend",
			"Pitch bend", false);
		fControl = add_check(page, BRect(470, 272, 700, 292), "control",
			"Controllers", false);
		fDefaultIn = add_check(page, BRect(260, 308, 560, 328), "defin",
			"Default instrument input", false);
		add_page(fTabs, page);
		if (!fDevices.empty()) {
			LoadDetail(0);
			fList->SetMute(true);
			fList->Select(0);
			fList->SetMute(false);
		} else {
			LoadDetail(-1);
		}
	}

	void BuildAdvancedPage(const Song& song)
	{
		BView* page = make_page("Advanced");
		static const char* periods[] = { "2", "3" };
		fPeriods = add_menu(page, BRect(16, 16, 520, 38), "periods",
			"Periods:", periods, 2, song.periods == 3 ? 1 : 0, 220);
		fBuffered = add_check(page, BRect(16, 56, 520, 78), "buffer",
			"Use buffered I/O", song.bufferedIo);
		int monitor = song.monitorModel;
		if (monitor < 0 || monitor > 2)
			monitor = 0;
		fMonitor = add_menu(page, BRect(16, 96, 700, 118), "monitor",
			"Record monitoring handled by:", kMonitors, 3, monitor, 220);
		fEmphasis = add_check(page, BRect(16, 140, 560, 162), "emph",
			"Metronome emphasizes the downbeat", song.metroEmphasis);
		fRecordOnly = add_check(page, BRect(16, 172, 560, 194), "reconly",
			"Metronome only while recording", song.metroRecordOnly);
		fScan = add_check(page, BRect(16, 204, 560, 226), "scan",
			"Scan plugins when the engine starts", song.scanPlugins);
		fScale = add_menu(page, BRect(16, 244, 520, 266), "scale",
			"Window scale:", kScaleLabels, 4,
			index_of(kScales, 4, song.guiScale), 220);
		page->AddChild(new BStringView(BRect(16, 284, 700, 304), "scale_note",
			"The scale is stored. This window does not resize."));
		add_page(fTabs, page);
	}

	void LoadDetail(int index)
	{
		fSelected = index;
		bool live = index >= 0 && index < (int)fDevices.size();
		fKind->SetEnabled(live);
		fName->SetEnabled(live);
		fMaker->SetEnabled(live);
		fReceive->SetEnabled(live);
		fSend->SetEnabled(live);
		fAfter->SetEnabled(live);
		fProgram->SetEnabled(live);
		fPitchBend->SetEnabled(live);
		fControl->SetEnabled(live);
		fDefaultIn->SetEnabled(live);
		for (int channel = 0; channel < 16; channel++)
			fChannel[channel]->SetEnabled(live);
		if (!live) {
			fName->SetText("");
			fMaker->SetText("");
			return;
		}
		const MidiDevice& device = fDevices[index];
		fName->SetText(device.name.String());
		fMaker->SetText(device.manufacturer.String());
		BMenu* kinds = fKind->Menu();
		for (int i = 0; i < kinds->CountItems(); i++) {
			bool match = device.kind == kinds->ItemAt(i)->Label();
			kinds->ItemAt(i)->SetMarked(match);
		}
		if (kinds->FindMarked() == NULL && kinds->ItemAt(0) != NULL)
			kinds->ItemAt(0)->SetMarked(true);
		fReceive->SetValue(device.receive ? B_CONTROL_ON : B_CONTROL_OFF);
		fSend->SetValue(device.send ? B_CONTROL_ON : B_CONTROL_OFF);
		for (int channel = 0; channel < 16; channel++) {
			bool on = (device.channels & (1 << channel)) != 0;
			fChannel[channel]->SetValue(on ? B_CONTROL_ON : B_CONTROL_OFF);
		}
		fAfter->SetValue(device.filterAftertouch
			? B_CONTROL_ON : B_CONTROL_OFF);
		fProgram->SetValue(device.filterProgram
			? B_CONTROL_ON : B_CONTROL_OFF);
		fPitchBend->SetValue(device.filterPitch
			? B_CONTROL_ON : B_CONTROL_OFF);
		fControl->SetValue(device.filterControl
			? B_CONTROL_ON : B_CONTROL_OFF);
		fDefaultIn->SetValue(device.defaultInput
			? B_CONTROL_ON : B_CONTROL_OFF);
	}

	void FlushDetail()
	{
		if (fSelected < 0 || fSelected >= (int)fDevices.size())
			return;
		MidiDevice& device = fDevices[fSelected];
		device.name = field_text(fName);
		if (device.name.Length() == 0)
			device.name = "Device";
		device.kind = marked_label(fKind, "Keyboard");
		device.manufacturer = field_text(fMaker);
		device.receive = checked(fReceive);
		device.send = checked(fSend);
		uint16 mask = 0;
		for (int channel = 0; channel < 16; channel++) {
			if (checked(fChannel[channel]))
				mask = (uint16)(mask | (1 << channel));
		}
		device.channels = mask;
		device.filterAftertouch = checked(fAfter);
		device.filterProgram = checked(fProgram);
		device.filterPitch = checked(fPitchBend);
		device.filterControl = checked(fControl);
		device.defaultInput = checked(fDefaultIn);
		BStringItem* item = static_cast<BStringItem*>(
			fList->ItemAt(fSelected));
		if (item != NULL) {
			item->SetText(device.name.String());
			fList->InvalidateItem(fSelected);
		}
	}

	void AddDevice()
	{
		FlushDetail();
		MidiDevice device;
		device.name = "New Keyboard";
		device.kind = "Keyboard";
		fDevices.push_back(device);
		int index = (int)fDevices.size() - 1;
		fList->SetMute(true);
		fList->AddItem(new BStringItem(device.name.String()));
		fList->Select(index);
		fList->SetMute(false);
		LoadDetail(index);
	}

	void RemoveDevice()
	{
		if (fSelected < 0 || fSelected >= (int)fDevices.size())
			return;
		int index = fSelected;
		fSelected = -1;
		fList->SetMute(true);
		delete fList->RemoveItem(index);
		fList->SetMute(false);
		fDevices.erase(fDevices.begin() + index);
		int next = index;
		if (next >= (int)fDevices.size())
			next = (int)fDevices.size() - 1;
		LoadDetail(next);
		if (next >= 0) {
			fList->SetMute(true);
			fList->Select(next);
			fList->SetMute(false);
		}
	}

	void Apply()
	{
		FlushDetail();
		bool seenDefault = false;
		for (size_t i = 0; i < fDevices.size(); i++) {
			if (!fDevices[i].defaultInput)
				continue;
			if (seenDefault)
				fDevices[i].defaultInput = false;
			seenDefault = true;
		}
		BMessage result(kMsgOptionsResult);
		result.AddBool("autostart", checked(fAutostart));
		result.AddInt32("recent", atoi(marked_label(fRecent, "10")));
		result.AddBool("copyImports", checked(fCopy));
		result.AddInt32("undo", atoi(field_text(fUndo)));
		result.AddBool("backup", checked(fBackup));
		result.AddString("parent", field_text(fParent));
		result.AddString("asearch", field_text(fAudioSearch));
		result.AddString("msearch", field_text(fMidiSearch));
		result.AddString("vst", field_text(fVst));
		result.AddString("device", marked_label(fDevice, kDevices[0]));
		int block = marked_index(fBlock);
		int rate = marked_index(fRate);
		if (block < 0 || block >= 5)
			block = 2;
		if (rate < 0 || rate >= 4)
			rate = 1;
		result.AddInt32("block", kBlocks[block]);
		result.AddInt32("rate", kRates[rate]);
		result.AddInt32("inlat", atoi(field_text(fInLatency)));
		result.AddInt32("outlat", atoi(field_text(fOutLatency)));
		result.AddBool("release", checked(fRelease));
		result.AddInt32("periods", atoi(marked_label(fPeriods, "2")));
		result.AddBool("buffered", checked(fBuffered));
		result.AddInt32("monitor", marked_index(fMonitor));
		result.AddBool("emphasis", checked(fEmphasis));
		result.AddBool("recordonly", checked(fRecordOnly));
		result.AddBool("scan", checked(fScan));
		int scale = marked_index(fScale);
		if (scale < 0 || scale >= 4)
			scale = 0;
		result.AddInt32("scale", kScales[scale]);
		result.AddBool("replaceDevices", true);
		for (size_t i = 0; i < fDevices.size(); i++) {
			const MidiDevice& device = fDevices[i];
			result.AddString("d_name", device.name.String());
			result.AddString("d_kind", device.kind.String());
			result.AddString("d_maker", device.manufacturer.String());
			result.AddBool("d_recv", device.receive);
			result.AddBool("d_send", device.send);
			result.AddInt32("d_chan", device.channels);
			result.AddBool("d_fa", device.filterAftertouch);
			result.AddBool("d_fp", device.filterProgram);
			result.AddBool("d_fb", device.filterPitch);
			result.AddBool("d_fc", device.filterControl);
			result.AddBool("d_def", device.defaultInput);
		}
		fTarget.SendMessage(&result);
	}

	std::vector<MidiDevice>	fDevices;
	int						fSelected;
	DeviceList*				fList;
	BCheckBox*				fAutostart;
	BMenuField*				fRecent;
	BCheckBox*				fCopy;
	BTextControl*			fUndo;
	BCheckBox*				fBackup;
	BTextControl*			fParent;
	BTextControl*			fAudioSearch;
	BTextControl*			fMidiSearch;
	BTextControl*			fVst;
	BMenuField*				fDevice;
	BMenuField*				fBlock;
	BMenuField*				fRate;
	BTextControl*			fInLatency;
	BTextControl*			fOutLatency;
	BCheckBox*				fRelease;
	BButton*				fPanel;
	BMenuField*				fKind;
	BTextControl*			fName;
	BTextControl*			fMaker;
	BCheckBox*				fReceive;
	BCheckBox*				fSend;
	BCheckBox*				fChannel[16];
	BCheckBox*				fAfter;
	BCheckBox*				fProgram;
	BCheckBox*				fPitchBend;
	BCheckBox*				fControl;
	BCheckBox*				fDefaultIn;
	BMenuField*				fPeriods;
	BCheckBox*				fBuffered;
	BMenuField*				fMonitor;
	BCheckBox*				fEmphasis;
	BCheckBox*				fRecordOnly;
	BCheckBox*				fScan;
	BMenuField*				fScale;
};


class SongSetupWindow : public SetupDialog {
public:
	SongSetupWindow(BRect over, BMessenger target, const Song& song)
		:
		SetupDialog(center_frame(over, 860, 600), "Song Setup", target),
		fOriginalTitle(song.sessionName)
	{
		fTabs = new BTabView(BRect(8, 8, 852, 540), "tabs", B_WIDTH_FROM_LABEL,
			B_FOLLOW_NONE);
		AddChild(fTabs);

		BView* general = make_page("General");
		char bpmText[16];
		snprintf(bpmText, sizeof(bpmText), "%.1f", song.bpm);
		fTempo = add_text(general, BRect(16, 16, 520, 38), "tempo", "Tempo:",
			bpmText, 140);
		static const char* numerators[] = {
			"2", "3", "4", "5", "6", "7", "8", "9", "12"
		};
		fBeats = add_menu(general, BRect(16, 56, 520, 78), "beats",
			"Beats per bar:", numerators, 9,
			number_index(numerators, 9, song.beatsPerBar), 140);
		static const char* units[] = { "2", "4", "8", "16" };
		fUnit = add_menu(general, BRect(16, 96, 520, 118), "unit",
			"Beat value:", units, 4,
			number_index(units, 4, song.beatUnit), 140);
		static const char* keys[] = {
			"C", "G", "D", "A", "E", "B", "F#", "F", "Bb", "Eb", "Ab", "Db",
			"Am", "Em", "Bm", "Dm", "Gm", "Cm"
		};
		fKey = add_menu(general, BRect(16, 136, 520, 158), "key", "Key:",
			keys, 18, label_index(keys, 18, song.keySignature.String()), 140);
		char barText[16];
		snprintf(barText, sizeof(barText), "%d",
			song.lengthBars > 0 ? song.lengthBars : 32);
		fBars = add_text(general, BRect(16, 176, 520, 198), "bars",
			"Length (bars):", barText, 140);
		const char* domains[] = { "Audio Time", "Beat Time" };
		fDomain = add_menu(general, BRect(16, 216, 520, 238), "domain",
			"Time base:", domains, 2, song.beatTime ? 1 : 0, 140);
		add_page(fTabs, general);

		BView* meta = make_page("Meta Information");
		fTitle = add_text(meta, BRect(16, 16, 800, 38), "title", "Title:",
			song.sessionName.String(), 120);
		fArtist = add_text(meta, BRect(16, 56, 800, 78), "artist", "Artist:",
			song.artist.String(), 120);
		fAlbum = add_text(meta, BRect(16, 96, 800, 118), "album", "Album:",
			song.album.String(), 120);
		fGenre = add_text(meta, BRect(16, 136, 800, 158), "genre", "Genre:",
			song.genre.String(), 120);
		fYear = add_text(meta, BRect(16, 176, 420, 198), "year", "Year:",
			song.year.String(), 120);
		fCopyright = add_text(meta, BRect(16, 216, 800, 238), "copy",
			"Copyright:", song.copyright.String(), 120);
		add_page(fTabs, meta);

		BView* io = make_page("Audio I/O Setup");
		fInputsButton = add_button(io, BRect(8, 8, 110, 34), "Inputs",
			kShowInputs, false);
		fOutputsButton = add_button(io, BRect(118, 8, 230, 34), "Outputs",
			kShowOutputs, false);
		fInputsButton->SetEnabled(false);
		fIo = new IoMatrixView(BRect(8, 44, 800, 392), song.inputs,
			song.outputs);
		io->AddChild(fIo);
		add_button(io, BRect(8, 404, 130, 432), "Add (Mono)", kAddMono, false);
		add_button(io, BRect(138, 404, 270, 432), "Add (Stereo)", kAddStereo,
			false);
		add_button(io, BRect(278, 404, 380, 432), "Remove", kRemoveRow, false);
		add_button(io, BRect(388, 404, 530, 432), "Make Default", kMakeDefault,
			false);
		add_page(fTabs, io);

		add_button(this, BRect(652, 552, 740, 580), "Close", B_QUIT_REQUESTED,
			false);
		add_button(this, BRect(752, 552, 848, 580), "Apply", kApplySong, true);
	}

	void MessageReceived(BMessage* message)
	{
		int page = PageFromMessage(message->what);
		if (page >= 0) {
			SelectPage(page);
			return;
		}
		switch (message->what) {
			case kApplySong:
				Apply(false);
				return;
			case kShowInputs:
				ShowOutputs(false);
				return;
			case kShowOutputs:
				ShowOutputs(true);
				return;
			case kAddMono:
				if (fIo != NULL)
					fIo->AddRow(false);
				return;
			case kAddStereo:
				if (fIo != NULL)
					fIo->AddRow(true);
				return;
			case kRemoveRow:
				if (fIo != NULL)
					fIo->RemoveSelected();
				return;
			case kMakeDefault:
				Apply(true);
				return;
			default:
				break;
		}
		BWindow::MessageReceived(message);
	}

private:
	void ShowOutputs(bool outputs)
	{
		if (fIo == NULL)
			return;
		fIo->ShowOutputs(outputs);
		fInputsButton->SetEnabled(outputs);
		fOutputsButton->SetEnabled(!outputs);
	}

	void Apply(bool makeDefault)
	{
		float bpm = (float)atof(field_text(fTempo));
		int bars = atoi(field_text(fBars));
		if (bpm < 20.f || bpm > 320.f || bars < 1 || bars > 1024) {
			(new BAlert("Song Setup",
				"Tempo must be between 20 and 320.\n"
				"Length must be between 1 and 1024 bars.",
				"OK", NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT))->Go();
			return;
		}
		const char* title = field_text(fTitle);
		if (title[0] == '\0')
			title = fOriginalTitle.String();
		if (title_rejected(title)) {
			(new BAlert("Song Setup",
				"The title may not contain '/' or ':'.",
				"OK", NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT))->Go();
			return;
		}
		BMessage result(makeDefault ? kMsgIoDefault : kMsgSongSetupResult);
		if (!makeDefault) {
			result.AddFloat("bpm", bpm);
			result.AddInt32("beats", atoi(marked_label(fBeats, "4")));
			result.AddInt32("unit", atoi(marked_label(fUnit, "4")));
			result.AddString("key", marked_label(fKey, "C"));
			result.AddInt32("bars", bars);
			result.AddBool("beat", marked_index(fDomain) == 1);
			result.AddString("title", title);
			result.AddString("artist", field_text(fArtist));
			result.AddString("album", field_text(fAlbum));
			result.AddString("genre", field_text(fGenre));
			result.AddString("year", field_text(fYear));
			result.AddString("copy", field_text(fCopyright));
		}
		if (fIo != NULL) {
			add_routes(&result, "i_name", "i_st", "i_l", "i_r", fIo->Inputs());
			add_routes(&result, "o_name", "o_st", "o_l", "o_r", fIo->Outputs());
		}
		fTarget.SendMessage(&result);
	}

	BString			fOriginalTitle;
	BTextControl*	fTempo;
	BMenuField*	fBeats;
	BMenuField*	fUnit;
	BMenuField*	fKey;
	BTextControl*	fBars;
	BMenuField*	fDomain;
	BTextControl*	fTitle;
	BTextControl*	fArtist;
	BTextControl*	fAlbum;
	BTextControl*	fGenre;
	BTextControl*	fYear;
	BTextControl*	fCopyright;
	BButton*		fInputsButton;
	BButton*		fOutputsButton;
	IoMatrixView*	fIo;
};


class MidiWindow : public SetupDialog {
public:
	MidiWindow(BRect over, BMessenger target, const char* title,
		RollView* roll)
		:
		SetupDialog(editor_frame(over), title, target),
		fRoll(roll),
		fZoomOut(NULL),
		fZoomIn(NULL),
		fZoomLabel(NULL),
		fClose(NULL)
	{
		// Floats over the arrange so playback does not bury the roll.
		// Escape must not dismiss it while the song is rolling.
		SetType(B_FLOATING_WINDOW);
		SetFlags((Flags() & ~(B_NOT_RESIZABLE | B_NOT_ZOOMABLE
			| B_CLOSE_ON_ESCAPE)) | B_WILL_ACCEPT_FIRST_CLICK);
		SetSizeLimits(520, 2000, 280, 1400);
		AddChild(fRoll);
		BMessage* out = new BMessage(kMsgMidiZoom);
		out->AddInt32("dir", -1);
		BMessage* in = new BMessage(kMsgMidiZoom);
		in->AddInt32("dir", 1);
		fZoomOut = new BButton(BRect(0, 0, 36, 28), "zoom-out", "-", out);
		fZoomIn = new BButton(BRect(0, 0, 36, 28), "zoom-in", "+", in);
		fZoomLabel = new BStringView(BRect(0, 0, 88, 28), "bars", "bars");
		AddChild(fZoomOut);
		AddChild(fZoomIn);
		AddChild(fZoomLabel);
		fZoomLabel->SetFontSize(12);
		fClose = add_button(this, BRect(0, 0, 104, 28), "Close",
			B_QUIT_REQUESTED, false);
		Layout(Bounds().Width(), Bounds().Height());
		UpdateZoomLabel();
	}

	void FrameResized(float width, float height)
	{
		Layout(width, height);
		UpdateZoomLabel();
	}

	void MessageReceived(BMessage* message)
	{
		if (message->what == kMsgMidiHead && fRoll != NULL) {
			float beat = 0.f;
			bool follow = false;
			message->FindFloat("beat", &beat);
			message->FindBool("follow", &follow);
			fRoll->SetPlayhead(beat, follow);
			return;
		}
		if (message->what == kMsgMidiZoom && fRoll != NULL) {
			int32 dir = 1;
			message->FindInt32("dir", &dir);
			fRoll->ZoomBy(dir > 0 ? 1 : -1);
			UpdateZoomLabel();
			return;
		}
		if (message->what == kMsgMidiBars) {
			UpdateZoomLabel();
			return;
		}
		BWindow::MessageReceived(message);
	}

	void DispatchMessage(BMessage* message, BHandler* handler)
	{
		if (message->what == B_KEY_DOWN && fRoll != NULL) {
			int32 modifiers = 0;
			message->FindInt32("modifiers", &modifiers);
			const char* bytes = message->FindString("bytes");
			if (bytes != NULL && (modifiers & B_COMMAND_KEY) != 0) {
				char key = bytes[0];
				if (key == 'x' || key == 'X') {
					fRoll->CutSelected();
					return;
				}
				if (key == 'c' || key == 'C') {
					fRoll->CopySelected();
					return;
				}
				if (key == 'v' || key == 'V') {
					fRoll->PasteNotes();
					return;
				}
				if (key == '+' || key == '=') {
					fRoll->ZoomBy(1);
					UpdateZoomLabel();
					return;
				}
				if (key == '-' || key == '_') {
					fRoll->ZoomBy(-1);
					UpdateZoomLabel();
					return;
				}
			}
			if (bytes != NULL && (modifiers & B_COMMAND_KEY) == 0) {
				unsigned char key = (unsigned char)bytes[0];
				if (key == B_SPACE) {
					BMessage play(kMsgPlay);
					fTarget.SendMessage(&play);
					return;
				}
				if (key == '+' || key == '=') {
					fRoll->ZoomBy(1);
					UpdateZoomLabel();
					return;
				}
				if (key == '-' || key == '_') {
					fRoll->ZoomBy(-1);
					UpdateZoomLabel();
					return;
				}
				if (key == B_LEFT_ARROW) {
					fRoll->NudgeSelected(-fRoll->SnapStep(), 0);
					return;
				}
				if (key == B_RIGHT_ARROW) {
					fRoll->NudgeSelected(fRoll->SnapStep(), 0);
					return;
				}
				if (key == B_UP_ARROW) {
					fRoll->NudgeSelected(0, 1);
					return;
				}
				if (key == B_DOWN_ARROW) {
					fRoll->NudgeSelected(0, -1);
					return;
				}
				if (key == B_DELETE || key == B_BACKSPACE) {
					fRoll->DeleteSelected();
					return;
				}
			}
		}
		BWindow::DispatchMessage(message, handler);
	}

private:
	static BRect editor_frame(BRect over)
	{
		// Sit below the transport so play stays visible while the roll is up.
		BRect frame = center_frame(over, 760, 520);
		frame.OffsetBy(0, 48.f);
		if (frame.bottom > 748.f)
			frame.OffsetBy(0, 748.f - frame.bottom);
		if (frame.top < 24.f)
			frame.OffsetBy(0, 24.f - frame.top);
		return frame;
	}

	void UpdateZoomLabel()
	{
		if (fZoomLabel == NULL || fRoll == NULL)
			return;
		char text[32];
		fRoll->ZoomText(text, sizeof(text));
		fZoomLabel->SetText(text);
	}

	void Layout(float width, float height)
	{
		const float buttonH = 28.f;
		if (fZoomOut != NULL)
			fZoomOut->MoveTo(8.f, height - 8.f - buttonH);
		if (fZoomIn != NULL)
			fZoomIn->MoveTo(48.f, height - 8.f - buttonH);
		if (fZoomLabel != NULL) {
			fZoomLabel->MoveTo(92.f, height - 8.f - buttonH + 4.f);
			fZoomLabel->ResizeTo(96.f, 20.f);
		}
		if (fClose != NULL) {
			fClose->MoveTo(width - 8.f - 104.f, height - 8.f - buttonH);
			fClose->ResizeTo(104.f, buttonH);
		}
		if (fRoll != NULL) {
			float rollW = width - 16.f;
			float rollH = height - buttonH - 24.f;
			if (rollW < 80.f)
				rollW = 80.f;
			if (rollH < 40.f)
				rollH = 40.f;
			fRoll->MoveTo(8, 8);
			fRoll->ResizeTo(rollW, rollH);
		}
	}

	RollView*		fRoll;
	BButton*		fZoomOut;
	BButton*		fZoomIn;
	BStringView*	fZoomLabel;
	BButton*		fClose;
};


BWindow*
show_options(BMessenger target, BRect over, const Song& song)
{
	BWindow* window = new OptionsWindow(over, target, song);
	window->Show();
	return window;
}


BWindow*
show_song_setup(BMessenger target, BRect over, const Song& song)
{
	BWindow* window = new SongSetupWindow(over, target, song);
	window->Show();
	return window;
}


BWindow*
show_midi_editor(BMessenger target, BRect over, const Song& song, int track,
	float beatWidth, float viewBeat, float playhead)
{
	if (track < 0 || track >= (int)song.tracks.size())
		return NULL;
	std::vector<MidiNote> notes;
	int per = song.beatsPerBar > 0 ? song.beatsPerBar : 4;
	float field = song.SongBeats();
	for (size_t i = 0; i < song.notes.size(); i++) {
		if (song.notes[i].track != track)
			continue;
		notes.push_back(song.notes[i]);
		float end = song.notes[i].startBeat + song.notes[i].lengthBeats;
		if (end > field)
			field = end;
	}
	float bars = ceilf(field / (float)per);
	if (bars < 1.f)
		bars = 1.f;
	field = bars * (float)per;
	if (beatWidth < 4.f)
		beatWidth = 16.f;
	if (viewBeat < 0.f)
		viewBeat = 0.f;
	fprintf(stderr,
		"ui: midi field %.0f beats %.0f bpm %d/%d view %.1f width %.1f\n",
		field, song.bpm, per, song.beatUnit > 0 ? song.beatUnit : 4,
		viewBeat, beatWidth);

	BString title(song.tracks[track].name);
	title << " - MIDI";
	RollView* roll = new RollView(BRect(8, 8, 744, 460), target, track,
		song.tracks[track].color, per, field, song.bpm, beatWidth, viewBeat,
		playhead, notes);
	BWindow* window = new MidiWindow(over, target, title.String(), roll);
	window->Show();
	return window;
}


enum {
	kMatrixPick = 'mxpk'
};


class ConnectionWindow : public BWindow {
public:
	ConnectionWindow(BRect frame, BMessenger target)
		:
		BWindow(frame, "Audio Connections", B_TITLED_WINDOW, kDialogFlags),
		fTarget(target)
	{
		int tracks = engine_track_count();
		float y = 8;
		int rows = 0;
		for (int i = 0; i < tracks && rows < 16; i++) {
			EngineTrack info;
			if (!engine_track(i, &info) || info.midi || info.channels < 1)
				continue;
			int channels = info.channels > 2 ? 2 : info.channels;
			for (int ch = 0; ch < channels && rows < 16; ch++) {
				EngineEnd ends[32];
				int count = engine_input_choices(info.name, ch, ends, 32);
				BMenu* menu = new BMenu("Input");
				menu->SetRadioMode(true);
				menu->SetLabelFromMarked(true);
				const char* shown = "Off";
				for (int end = 0; end < count; end++) {
					BMessage* message = new BMessage(kMatrixPick);
					message->AddString("name", info.name);
					message->AddInt32("channel", ch);
					message->AddString("port", ends[end].id);
					BMenuItem* item = new BMenuItem(ends[end].label[0] != '\0'
						? ends[end].label : "Off", message);
					item->SetTarget(this);
					if (ends[end].current) {
						item->SetMarked(true);
						shown = item->Label();
					}
					menu->AddItem(item);
				}
				char label[128];
				snprintf(label, sizeof(label), "%.96s %d", info.name, ch + 1);
				AddChild(new BMenuField(BRect(8, y, frame.Width() - 8, y + 22),
					NULL, label, menu));
				fprintf(stderr, "engine: matrix %s %d %s\n", info.name, ch + 1,
					shown);
				y += 28;
				rows++;
			}
		}
		if (rows == 0)
			AddChild(new BStringView(BRect(8, 8, 320, 28), NULL, "No audio inputs"));
		if (y < 36)
			y = 36;
		ResizeTo(frame.Width(), y + 12);
		fprintf(stderr, "engine: matrix open\n");
	}

	bool QuitRequested()
	{
		fprintf(stderr, "engine: matrix close\n");
		BMessage gone(kMsgDialogClosed);
		gone.AddPointer("window", this);
		fTarget.SendMessage(&gone);
		return true;
	}

	void MessageReceived(BMessage* message)
	{
		if (message->what != kMatrixPick) {
			BWindow::MessageReceived(message);
			return;
		}
		const char* name = message->FindString("name");
		const char* port = message->FindString("port");
		int32 channel = 0;
		message->FindInt32("channel", &channel);
		if (port == NULL || port[0] == '\0')
			port = "Off";
		engine_set_input(name, (int)channel, port);
		fprintf(stderr, "engine: matrix set %s %d %s\n",
			name != NULL ? name : "", (int)channel + 1, port);
	}

private:
	BMessenger	fTarget;
};


BWindow*
show_connection_matrix(BMessenger target, BRect over)
{
	BWindow* window = new ConnectionWindow(center_frame(over, 460, 280), target);
	window->Show();
	return window;
}
