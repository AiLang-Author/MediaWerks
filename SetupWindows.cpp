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
#include <cmath>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Commands.h"
#include "Engine.h"
#include "Song.h"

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
		int beatsPerBar, float beat0, float beat1,
		const std::vector<MidiNote>& notes)
		:
		BView(frame, "roll", B_FOLLOW_NONE, B_WILL_DRAW | B_NAVIGABLE),
		fTarget(target),
		fTrack(track),
		fColor(color),
		fBeatsPerBar(beatsPerBar > 0 ? beatsPerBar : 4),
		fBeat0(beat0),
		fBeat1(beat1 > beat0 ? beat1 : beat0 + 16.f),
		fPitchLo(48),
		fPitchHi(71),
		fNotes(notes),
		fSelected(-1),
		fKeyPitch(-1),
		fHoverPitch(-1),
		fCursorBeat(0),
		fCursorSet(false),
		fHasClipboard(false)
	{
		SetViewColor(ui_rgb(28, 30, 34));
	}

	void AttachedToWindow()
	{
		BView::AttachedToWindow();
		MakeFocus(true);
	}

	void MouseDown(BPoint where)
	{
		if (where.y < kRuler)
			return;
		int pitch = PitchAt(where.y);
		if (pitch < fPitchLo || pitch > fPitchHi)
			return;
		MakeFocus(true);
		bool secondary = SecondaryClick();

		// The keyboard selects a pitch. It does not plant a note.
		if (where.x < kGutter) {
			fKeyPitch = pitch;
			fSelected = -1;
			for (int i = 0; i < (int)fNotes.size(); i++) {
				if (fNotes[i].pitch == pitch) {
					fSelected = i;
					break;
				}
			}
			Invalidate();
			if (secondary)
				ShowNoteMenu(where);
			return;
		}

		float beat = floorf(BeatAt(where.x));
		if (beat < fBeat0 || beat >= fBeat1)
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
			if (hit >= 0) {
				fSelected = hit;
				fKeyPitch = fNotes[hit].pitch;
			}
			Invalidate();
			ShowNoteMenu(where);
			return;
		}
		if (hit >= 0) {
			fSelected = hit;
			fKeyPitch = fNotes[hit].pitch;
			Invalidate();
			return;
		}
		MidiNote note;
		note.track = fTrack;
		note.pitch = pitch;
		note.startBeat = beat;
		note.lengthBeats = 1.f;
		note.velocity = 96;
		SendAdd(note);
		fNotes.push_back(note);
		fSelected = (int)fNotes.size() - 1;
		Invalidate();
	}

	void MouseMoved(BPoint where, uint32 transit, const BMessage* message)
	{
		(void)message;
		int pitch = -1;
		if (transit != B_EXITED_VIEW && where.y >= kRuler)
			pitch = PitchAt(where.y);
		if (pitch < fPitchLo || pitch > fPitchHi)
			pitch = -1;
		if (pitch == fHoverPitch)
			return;
		fHoverPitch = pitch;
		Invalidate();
	}

	void CopySelected()
	{
		if (fSelected < 0 || fSelected >= (int)fNotes.size())
			return;
		fClipboard = fNotes[fSelected];
		fHasClipboard = true;
	}

	void CutSelected()
	{
		if (fSelected < 0 || fSelected >= (int)fNotes.size())
			return;
		fClipboard = fNotes[fSelected];
		fHasClipboard = true;
		DeleteSelected();
	}

	void PasteNotes()
	{
		if (!fHasClipboard)
			return;
		float place = fCursorSet
			? fCursorBeat
			: fClipboard.startBeat + fClipboard.lengthBeats;
		place = floorf(place);
		if (place < fBeat0)
			place = fBeat0;
		float last = floorf(fBeat1 - 0.001f);
		if (place > last)
			place = last;
		MidiNote note = fClipboard;
		note.track = fTrack;
		note.startBeat = place;
		if (note.lengthBeats <= 0.f)
			note.lengthBeats = 1.f;
		if (note.pitch < 0 || note.pitch > 127)
			return;
		SendAdd(note);
		fNotes.push_back(note);
		fSelected = (int)fNotes.size() - 1;
		fKeyPitch = note.pitch;
		fCursorBeat = place + note.lengthBeats;
		fCursorSet = true;
		Invalidate();
	}

	void DeleteSelected()
	{
		if (fSelected < 0 || fSelected >= (int)fNotes.size())
			return;
		const MidiNote& note = fNotes[fSelected];
		BMessage message(kMsgDeleteNote);
		message.AddInt32("track", note.track);
		message.AddInt32("pitch", note.pitch);
		message.AddFloat("start", note.startBeat);
		fTarget.SendMessage(&message);
		fNotes.erase(fNotes.begin() + fSelected);
		fSelected = -1;
		Invalidate();
	}

	void Draw(BRect update)
	{
		(void)update;
		BRect bounds = Bounds();
		int rows = fPitchHi - fPitchLo + 1;
		float rowH = (bounds.Height() - kRuler) / rows;
		if (rowH < 1.f)
			return;
		int highlight = HighlightPitch();
		SetFontSize(11);

		for (int pitch = fPitchHi; pitch >= fPitchLo; pitch--) {
			float top = PitchTop(pitch, rowH);
			bool natural = IsNatural(pitch);
			rgb_color row = natural ? ui_rgb(46, 48, 54) : ui_rgb(30, 32, 36);
			if (pitch == highlight)
				row = Blend(row, fColor, 0.22f);
			else if (pitch == fHoverPitch)
				row = Blend(row, ui_rgb(255, 255, 255), 0.06f);
			SetHighColor(row);
			FillRect(BRect(kGutter, top, bounds.right, top + rowH));
		}

		SetHighColor(ui_rgb(236, 234, 226));
		FillRect(BRect(0, kRuler, kGutter - 1, bounds.bottom));
		for (int pitch = fPitchHi; pitch >= fPitchLo; pitch--) {
			if (!IsNatural(pitch))
				continue;
			float top = PitchTop(pitch, rowH);
			float bottom = top + rowH;
			rgb_color key = ui_rgb(236, 234, 226);
			if (pitch == highlight)
				key = Blend(key, fColor, 0.42f);
			else if (pitch == fHoverPitch)
				key = Blend(key, ui_rgb(255, 255, 255), 0.35f);
			SetHighColor(key);
			FillRect(BRect(0, top, kGutter - 1, bottom));
			SetHighColor(ui_rgb(168, 162, 150));
			StrokeLine(BPoint(0, bottom), BPoint(kGutter - 1, bottom));
		}
		for (int pitch = fPitchHi; pitch >= fPitchLo; pitch--) {
			if (IsNatural(pitch))
				continue;
			float top = PitchTop(pitch, rowH);
			float bottom = top + rowH;
			rgb_color key = ui_rgb(24, 24, 28);
			if (pitch == highlight)
				key = Blend(key, fColor, 0.62f);
			else if (pitch == fHoverPitch)
				key = ui_rgb(58, 58, 66);
			SetHighColor(key);
			FillRect(BRect(0, top + 1.f, kBlack, bottom - 1.f));
			SetHighColor(Blend(key, ui_rgb(255, 255, 255), 0.28f));
			StrokeLine(BPoint(0, top + 1.f), BPoint(kBlack, top + 1.f));
		}
		SetFontSize(10);
		for (int pitch = fPitchHi; pitch >= fPitchLo; pitch--) {
			bool named = (pitch % 12) == 0 || pitch == highlight;
			if (!named && !PitchOccupied(pitch))
				continue;
			float top = PitchTop(pitch, rowH);
			if (PitchOccupied(pitch) && pitch != highlight) {
				float mark = IsNatural(pitch) ? kGutter - 5.f : kBlack - 4.f;
				float right = IsNatural(pitch) ? kGutter - 1.f : kBlack;
				SetHighColor(fColor);
				FillRect(BRect(mark, top + 2.f, right, top + rowH - 2.f));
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
			float x = black && pitch == highlight ? 4.f : kBlack + 4.f;
			DrawString(label, BPoint(x, top + rowH - 4.f));
		}

		SetFontSize(11);
		SetHighColor(ui_rgb(22, 24, 28));
		FillRect(BRect(0, 0, bounds.right, kRuler - 1));
		float span = fBeat1 - fBeat0;
		if (span < 1.f)
			span = 1.f;
		for (float beat = fBeat0; beat <= fBeat1; beat += 1.f) {
			float x = BeatX(beat);
			bool bar = fBeatsPerBar > 0
				&& ((int)beat % fBeatsPerBar) == 0;
			SetHighColor(bar ? ui_rgb(92, 96, 104) : ui_rgb(52, 54, 60));
			StrokeLine(BPoint(x, kRuler), BPoint(x, bounds.bottom));
			if (!bar)
				continue;
			SetHighColor(ui_rgb(210, 212, 216));
			int number = (int)beat / fBeatsPerBar + 1;
			char text[16];
			snprintf(text, sizeof(text), "%d", number);
			DrawString(text, BPoint(x + 3, kRuler - 6));
		}

		for (int i = 0; i < (int)fNotes.size(); i++) {
			if (fNotes[i].pitch < fPitchLo || fNotes[i].pitch > fPitchHi)
				continue;
			BRect note = NoteRect(fNotes[i]);
			if (note.right < kGutter)
				continue;
			SetHighColor(fColor);
			FillRect(note);
			SetHighColor(i == fSelected
				? ui_rgb(255, 255, 255) : ui_rgb(20, 16, 28));
			StrokeRect(note);
		}

		SetHighColor(ui_rgb(70, 74, 82));
		StrokeLine(BPoint(kGutter, 0), BPoint(kGutter, bounds.bottom));
		StrokeLine(BPoint(0, kRuler), BPoint(bounds.right, kRuler));
	}

private:
	static constexpr float kGutter = 78.f;
	static constexpr float kBlack = 46.f;
	static constexpr float kRuler = 22.f;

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

	float PitchTop(int pitch, float rowH) const
	{
		return kRuler + (fPitchHi - pitch) * rowH;
	}

	int PitchAt(float y) const
	{
		int rows = fPitchHi - fPitchLo + 1;
		float rowH = (Bounds().Height() - kRuler) / rows;
		if (rowH < 1.f)
			return -1;
		return fPitchHi - (int)((y - kRuler) / rowH);
	}

	float BeatX(float beat) const
	{
		float span = fBeat1 - fBeat0;
		if (span < 1.f)
			span = 1.f;
		float width = Bounds().Width() - kGutter;
		if (width < 1.f)
			width = 1.f;
		return kGutter + (beat - fBeat0) / span * width;
	}

	float BeatAt(float x) const
	{
		float span = fBeat1 - fBeat0;
		if (span < 1.f)
			span = 1.f;
		float width = Bounds().Width() - kGutter;
		if (width < 1.f)
			return fBeat0;
		return fBeat0 + (x - kGutter) / width * span;
	}

	BRect NoteRect(const MidiNote& note) const
	{
		int rows = fPitchHi - fPitchLo + 1;
		float rowH = (Bounds().Height() - kRuler) / rows;
		float top = PitchTop(note.pitch, rowH);
		float left = BeatX(note.startBeat);
		float right = BeatX(note.startBeat + note.lengthBeats);
		return BRect(left + 1.f, top + 2.f, right - 2.f, top + rowH - 2.f);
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

	void SendAdd(const MidiNote& note)
	{
		BMessage message(kMsgAddNote);
		message.AddInt32("track", note.track);
		message.AddInt32("pitch", note.pitch);
		message.AddFloat("start", note.startBeat);
		message.AddFloat("length", note.lengthBeats);
		message.AddInt32("velocity", note.velocity);
		fTarget.SendMessage(&message);
	}

	void ShowNoteMenu(BPoint where)
	{
		BPopUpMenu menu("notes", false, false);
		BMenuItem* cut = new BMenuItem("Cut", NULL, 'X', B_COMMAND_KEY);
		BMenuItem* copy = new BMenuItem("Copy", NULL, 'C', B_COMMAND_KEY);
		BMenuItem* paste = new BMenuItem("Paste", NULL, 'V', B_COMMAND_KEY);
		BMenuItem* remove = new BMenuItem("Delete", NULL);
		bool selected = fSelected >= 0 && fSelected < (int)fNotes.size();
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
	float					fBeat0;
	float					fBeat1;
	int						fPitchLo;
	int						fPitchHi;
	std::vector<MidiNote>	fNotes;
	int						fSelected;
	int						fKeyPitch;
	int						fHoverPitch;
	float					fCursorBeat;
	bool					fCursorSet;
	MidiNote				fClipboard;
	bool					fHasClipboard;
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
		SetupDialog(center_frame(over, 760, 540), title, target),
		fRoll(roll)
	{
		AddChild(fRoll);
		add_button(this, BRect(640, 496, 744, 524), "Close", B_QUIT_REQUESTED,
			false);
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
			}
			if (bytes != NULL && (modifiers & B_COMMAND_KEY) == 0
				&& (bytes[0] == B_DELETE || bytes[0] == B_BACKSPACE)) {
				fRoll->DeleteSelected();
				return;
			}
		}
		BWindow::DispatchMessage(message, handler);
	}

private:
	RollView*	fRoll;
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
show_midi_editor(BMessenger target, BRect over, const Song& song, int track)
{
	if (track < 0 || track >= (int)song.tracks.size())
		return NULL;
	std::vector<MidiNote> notes;
	float beat0 = 48.f;
	float beat1 = 80.f;
	bool any = false;
	for (size_t i = 0; i < song.notes.size(); i++) {
		if (song.notes[i].track != track)
			continue;
		notes.push_back(song.notes[i]);
		float end = song.notes[i].startBeat + song.notes[i].lengthBeats;
		if (!any || song.notes[i].startBeat < beat0)
			beat0 = song.notes[i].startBeat;
		if (!any || end > beat1)
			beat1 = end;
		any = true;
	}
	if (!any) {
		beat0 = 48.f;
		beat1 = 80.f;
	}
	beat0 = floorf(beat0);
	beat1 = ceilf(beat1) + 1.f;
	if (song.beatsPerBar > 0)
		beat0 = floorf(beat0 / song.beatsPerBar) * song.beatsPerBar;
	if (beat1 < beat0 + 16.f)
		beat1 = beat0 + 16.f;

	BString title(song.tracks[track].name);
	title << " - MIDI";
	RollView* roll = new RollView(BRect(8, 8, 744, 480), target, track,
		song.tracks[track].color, song.beatsPerBar, beat0, beat1, notes);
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
