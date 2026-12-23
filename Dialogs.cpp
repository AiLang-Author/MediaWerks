#include "Dialogs.h"

#include <Alert.h>
#include <Button.h>
#include <CheckBox.h>
#include <Directory.h>
#include <Entry.h>
#include <FilePanel.h>
#include <ListView.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <ScrollView.h>
#include <String.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Commands.h"
#include "PluginHost.h"
#include "Song.h"

enum {
	kBrowse			= 'brws',
	kConfirm		= 'okgo',
	kAddMore		= 'addm',
	kNameChanged	= 'nmch',
	kTypeChanged	= 'tych',
	kEmptyToggled	= 'empt',
	kFolderPicked	= 'fldp',
	kApplyProps		= 'aply'
};

static const uint32 kDialogFlags = B_NOT_RESIZABLE | B_NOT_ZOOMABLE
	| B_ASYNCHRONOUS_CONTROLS | B_CLOSE_ON_ESCAPE;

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

static bool
legal_session_name(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return false;
	if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
		return false;
	for (const char* p = name; *p != '\0'; p++) {
		if (*p == '/' || *p == ':')
			return false;
	}
	return true;
}

static void
reject_name(const char* name)
{
	const char* bad = NULL;
	if (name != NULL) {
		for (const char* p = name; *p != '\0'; p++) {
			if (*p == '/' || *p == ':') {
				bad = *p == '/' ? "/" : ":";
				break;
			}
		}
	}
	BString text;
	if (bad != NULL) {
		text << "To ensure compatibility with various systems\n"
			"session names may not contain a '" << bad << "' character.";
	} else {
		text = "Session name is empty.";
	}
	(new BAlert("Session", text.String(), "OK", NULL, NULL,
		B_WIDTH_AS_USUAL, B_WARNING_ALERT))->Go();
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


class NameDialog : public BWindow {
public:
	NameDialog(BRect frame, const char* title, BMessenger target)
		:
		BWindow(frame, title, B_TITLED_WINDOW, kDialogFlags),
		fTarget(target),
		fFolderPanel(NULL)
	{
	}

	~NameDialog()
	{
		delete fFolderPanel;
	}

	bool QuitRequested()
	{
		BMessage gone(kMsgDialogClosed);
		gone.AddPointer("window", this);
		fTarget.SendMessage(&gone);
		return true;
	}

protected:
	void BrowseFolder(const char* current, const char* title)
	{
		if (fFolderPanel == NULL) {
			entry_ref start;
			BEntry entry(current);
			BMessenger self(this);
			BMessage* message = new BMessage(kFolderPicked);
			if (entry.GetRef(&start) == B_OK) {
				fFolderPanel = new BFilePanel(B_OPEN_PANEL, &self, &start,
					B_DIRECTORY_NODE, false, message);
			} else {
				fFolderPanel = new BFilePanel(B_OPEN_PANEL, &self, NULL,
					B_DIRECTORY_NODE, false, message);
			}
			fFolderPanel->Window()->SetTitle(title);
		} else if (current != NULL && current[0] != '\0') {
			fFolderPanel->SetPanelDirectory(current);
		}
		fFolderPanel->Show();
	}

	bool FolderFromMessage(BMessage* message, BString* path)
	{
		entry_ref ref;
		if (message->FindRef("refs", &ref) != B_OK)
			return false;
		BEntry entry(&ref, true);
		BPath full;
		if (entry.GetPath(&full) != B_OK)
			return false;
		*path = full.Path();
		return true;
	}

	BMessenger	fTarget;
	BFilePanel*	fFolderPanel;
};


class NewSessionWindow : public NameDialog {
public:
	NewSessionWindow(BRect over, BMessenger target, const char* folder)
		:
		NameDialog(center_frame(over, 520, 360), "New Session", target)
	{
		BRect listFrame(12, 28, 500, 120);
		fTemplates = new BListView(listFrame, "templates");
		fTemplates->AddItem(new BStringItem("Empty Template"));
		AddChild(new BScrollView("template_scroll", fTemplates, B_FOLLOW_NONE,
			0, false, true));
		fTemplates->Select(0);

		BRect descFrame(12, 132, 500, 196);
		BRect textRect(4, 4, descFrame.Width() - 8, descFrame.Height() - 8);
		fDesc = new BTextView(descFrame, "desc", textRect, B_FOLLOW_NONE,
			B_WILL_DRAW);
		fDesc->SetText("An empty session with factory default settings.\n\n"
			"Select this option if you are importing files to mix.");
		fDesc->MakeEditable(false);
		AddChild(fDesc);

		const char* domains[] = { "Audio Time", "Beat Time" };
		fDomain = new BMenuField(BRect(12, 208, 500, 230), "domain",
			"Default Time Domain:", make_menu(domains, 2, 0));
		fDomain->SetDivider(140);
		fDomain->SetToolTip("Beat Time moves tempo-locked items when the tempo "
			"changes. Audio Time leaves them in place.");
		AddChild(fDomain);

		fFolder = new BTextControl(BRect(12, 240, 400, 262), "folder",
			"Create session folder in:",
			folder != NULL ? folder : "/data/sandboxes/ardour/home", NULL);
		fFolder->SetDivider(150);
		AddChild(fFolder);
		add_button(this, BRect(408, 238, 500, 262), "Browse", kBrowse, false);

		fName = new BTextControl(BRect(12, 274, 500, 296), "name",
			"Session name:", "untitled", new BMessage(kNameChanged));
		fName->SetDivider(150);
		fName->SetModificationMessage(new BMessage(kNameChanged));
		AddChild(fName);

		add_button(this, BRect(320, 318, 400, 344), "Cancel", B_QUIT_REQUESTED,
			false);
		fOpen = add_button(this, BRect(412, 318, 500, 344), "Open", kConfirm,
			true);
		fName->MakeFocus(true);
	}

	void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kBrowse:
				BrowseFolder(fFolder->Text(), "Select folder for session");
				break;
			case kFolderPicked:
			{
				BString path;
				if (FolderFromMessage(message, &path))
					fFolder->SetText(path.String());
				break;
			}
			case kNameChanged:
				fOpen->SetEnabled(fName->Text()[0] != '\0');
				break;
			case kConfirm:
				if (!legal_session_name(fName->Text())) {
					reject_name(fName->Text());
					break;
				}
				{
					BMessage result(kMsgSessionResult);
					result.AddString("name", fName->Text());
					result.AddString("folder", fFolder->Text());
					result.AddBool("beat", marked_index(fDomain) == 1);
					fTarget.SendMessage(&result);
				}
				PostMessage(B_QUIT_REQUESTED);
				break;
			default:
				BWindow::MessageReceived(message);
				break;
		}
	}

private:
	BListView*		fTemplates;
	BTextView*		fDesc;
	BMenuField*		fDomain;
	BTextControl*	fFolder;
	BTextControl*	fName;
	BButton*		fOpen;
};


class RecentItem : public BStringItem {
public:
	RecentItem(const char* label, const char* name, const char* folder)
		:
		BStringItem(label),
		name(name),
		folder(folder)
	{
	}

	BString	name;
	BString	folder;
};


class RecentWindow : public NameDialog {
public:
	RecentWindow(BRect over, BMessenger target)
		:
		NameDialog(center_frame(over, 520, 320), "Recent Sessions", target)
	{
		BRect listFrame(12, 12, 490, 240);
		fList = new BListView(listFrame, "recent");
		fList->SetInvocationMessage(new BMessage(kConfirm));
		AddChild(new BScrollView("recent_scroll", fList, B_FOLLOW_NONE, 0,
			false, true));
		Fill();
		add_button(this, BRect(320, 270, 400, 296), "Cancel", B_QUIT_REQUESTED,
			false);
		add_button(this, BRect(412, 270, 500, 296), "Open", kConfirm, true);
	}

	void MessageReceived(BMessage* message)
	{
		if (message->what != kConfirm) {
			BWindow::MessageReceived(message);
			return;
		}
		int32 index = fList->CurrentSelection();
		RecentItem* item = dynamic_cast<RecentItem*>(fList->ItemAt(index));
		if (item == NULL)
			return;
		BMessage result(kMsgOpenResult);
		result.AddString("name", item->name);
		result.AddString("folder", item->folder);
		fTarget.SendMessage(&result);
		PostMessage(B_QUIT_REQUESTED);
	}

private:
	void Fill()
	{
		BDirectory root("/data/sandboxes/ardour/home");
		BEntry entry;
		while (root.GetNextEntry(&entry) == B_OK) {
			if (!entry.IsDirectory())
				continue;
			BPath path;
			if (entry.GetPath(&path) != B_OK)
				continue;
			BDirectory dir(path.Path());
			BEntry child;
			while (dir.GetNextEntry(&child) == B_OK) {
				char leaf[B_FILE_NAME_LENGTH];
				if (child.GetName(leaf) != B_OK)
					continue;
				size_t n = strlen(leaf);
				if (n <= 7 || strcmp(leaf + n - 7, ".ardour") != 0)
					continue;
				BString name(leaf);
				name.Truncate(name.Length() - 7);
				BString label;
				label << name << "  -  " << path.Path();
				fList->AddItem(new RecentItem(label.String(), name.String(),
					path.Path()));
			}
		}
		if (fList->CountItems() == 0) {
			fList->AddItem(new BStringItem("(no sessions found)"));
		} else {
			fList->Select(0);
		}
	}

	BListView*	fList;
};


class SaveAsWindow : public NameDialog {
public:
	SaveAsWindow(BRect over, BMessenger target, const char* name,
		const char* folder)
		:
		NameDialog(center_frame(over, 520, 280), "Save As", target)
	{
		fName = new BTextControl(BRect(12, 16, 500, 38), "name",
			"Save as session name", name != NULL ? name : "",
			new BMessage(kNameChanged));
		fName->SetDivider(160);
		fName->SetModificationMessage(new BMessage(kNameChanged));
		AddChild(fName);

		fFolder = new BTextControl(BRect(12, 48, 400, 70), "folder",
			"Parent directory/folder",
			folder != NULL ? folder : "/data/sandboxes/ardour/home", NULL);
		fFolder->SetDivider(160);
		AddChild(fFolder);
		add_button(this, BRect(408, 46, 500, 70), "Browse", kBrowse, false);

		fSwitch = new BCheckBox(BRect(12, 86, 500, 106), "switch",
			"Switch to newly-saved version", NULL);
		fSwitch->SetValue(B_CONTROL_ON);
		AddChild(fSwitch);

		fEmpty = new BCheckBox(BRect(12, 112, 500, 132), "empty",
			"Newly-saved session should be empty", new BMessage(kEmptyToggled));
		AddChild(fEmpty);

		fCopyMedia = new BCheckBox(BRect(36, 140, 500, 160), "media",
			"Copy media to new session", NULL);
		fCopyMedia->SetValue(B_CONTROL_ON);
		AddChild(fCopyMedia);

		fCopyExternal = new BCheckBox(BRect(36, 166, 500, 186), "external",
			"Copy external media into new session", NULL);
		AddChild(fCopyExternal);

		add_button(this, BRect(320, 230, 400, 256), "Cancel", B_QUIT_REQUESTED,
			false);
		fOK = add_button(this, BRect(412, 230, 500, 256), "OK", kConfirm, true);
		fOK->SetEnabled(fName->Text()[0] != '\0');
		fName->MakeFocus(true);
	}

	void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kBrowse:
				BrowseFolder(fFolder->Text(), "Parent directory/folder");
				break;
			case kFolderPicked:
			{
				BString path;
				if (FolderFromMessage(message, &path))
					fFolder->SetText(path.String());
				break;
			}
			case kNameChanged:
				fOK->SetEnabled(fName->Text()[0] != '\0');
				break;
			case kEmptyToggled:
			{
				bool on = fEmpty->Value() == B_CONTROL_ON;
				fCopyMedia->SetEnabled(!on);
				fCopyExternal->SetEnabled(!on);
				break;
			}
			case kConfirm:
				if (!legal_session_name(fName->Text())) {
					reject_name(fName->Text());
					break;
				}
				{
					BMessage result(kMsgSaveAsResult);
					result.AddString("name", fName->Text());
					result.AddString("folder", fFolder->Text());
					result.AddBool("switch", fSwitch->Value() == B_CONTROL_ON);
					result.AddBool("empty", fEmpty->Value() == B_CONTROL_ON);
					result.AddBool("copyMedia",
						fCopyMedia->Value() == B_CONTROL_ON);
					result.AddBool("copyExternal",
						fCopyExternal->Value() == B_CONTROL_ON);
					fTarget.SendMessage(&result);
				}
				PostMessage(B_QUIT_REQUESTED);
				break;
			default:
				BWindow::MessageReceived(message);
				break;
		}
	}

private:
	BTextControl*	fName;
	BTextControl*	fFolder;
	BCheckBox*		fSwitch;
	BCheckBox*		fEmpty;
	BCheckBox*		fCopyMedia;
	BCheckBox*		fCopyExternal;
	BButton*		fOK;
};


class PromptWindow : public NameDialog {
public:
	PromptWindow(BRect over, BMessenger target, const char* title,
		const char* prompt, const char* initial, int32 kind)
		:
		NameDialog(center_frame(over, 420, 140), title, target),
		fKind(kind)
	{
		AddChild(new BStringView(BRect(12, 12, 400, 30), "prompt", prompt));
		fName = new BTextControl(BRect(12, 40, 400, 62), "name", "",
			initial != NULL ? initial : "", new BMessage(kNameChanged));
		fName->SetDivider(0);
		fName->SetModificationMessage(new BMessage(kNameChanged));
		AddChild(fName);
		add_button(this, BRect(220, 90, 300, 116), "Cancel", B_QUIT_REQUESTED,
			false);
		fSave = add_button(this, BRect(312, 90, 400, 116), "Save", kConfirm,
			true);
		fSave->SetEnabled(fName->Text()[0] != '\0');
		fName->MakeFocus(true);
	}

	void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kNameChanged:
				fSave->SetEnabled(fName->Text()[0] != '\0');
				break;
			case kConfirm:
				if (!legal_session_name(fName->Text())) {
					reject_name(fName->Text());
					break;
				}
				{
					BMessage result(kMsgPromptResult);
					result.AddString("name", fName->Text());
					result.AddInt32("kind", fKind);
					fTarget.SendMessage(&result);
				}
				PostMessage(B_QUIT_REQUESTED);
				break;
			default:
				BWindow::MessageReceived(message);
				break;
		}
	}

private:
	BTextControl*	fName;
	BButton*		fSave;
	int32			fKind;
};


class AddRouteWindow : public NameDialog {
public:
	AddRouteWindow(BRect over, BMessenger target, const Song& song)
		:
		NameDialog(center_frame(over, 560, 360), "Add Track/Bus/VCA", target),
		fNameEdited(false),
		fSettingName(false)
	{
		const char* types[] = {
			"Audio Tracks", "MIDI Tracks", "Audio Busses", "MIDI Busses",
			"VCA Masters", "Foldback Busses"
		};
		BRect listFrame(12, 12, 180, 300);
		fTypes = new BListView(listFrame, "types");
		fTypes->SetSelectionMessage(new BMessage(kTypeChanged));
		for (int i = 0; i < 6; i++)
			fTypes->AddItem(new BStringItem(types[i]));
		AddChild(new BScrollView("type_scroll", fTypes, B_FOLLOW_NONE, 0,
			false, true));

		BRect descFrame(196, 12, 540, 88);
		BRect textRect(4, 4, descFrame.Width() - 8, descFrame.Height() - 8);
		fDesc = new BTextView(descFrame, "desc", textRect, B_FOLLOW_NONE,
			B_WILL_DRAW);
		fDesc->MakeEditable(false);
		AddChild(fDesc);

		fCount = new BTextControl(BRect(196, 100, 540, 122), "count", "Add:",
			"1", NULL);
		fCount->SetDivider(90);
		AddChild(fCount);

		fName = new BTextControl(BRect(196, 132, 540, 154), "name", "Name:",
			"Audio", new BMessage(kNameChanged));
		fName->SetDivider(90);
		fName->SetModificationMessage(new BMessage(kNameChanged));
		AddChild(fName);

		const char* configs[] = { "Mono", "Stereo" };
		fConfig = new BMenuField(BRect(196, 164, 540, 186), "config",
			"Configuration:", make_menu(configs, 2, 1));
		fConfig->SetDivider(90);
		AddChild(fConfig);

		BPopUpMenu* instruments = new BPopUpMenu("instrument");
		BMenuItem* none = new BMenuItem("None", NULL);
		none->SetMarked(true);
		instruments->AddItem(none);
		for (size_t i = 0; i < song.effects.size(); i++) {
			if (!song.effects[i].instrument)
				continue;
			instruments->AddItem(new BMenuItem(
				song.effects[i].name.String(), NULL));
		}
		fInstrument = new BMenuField(BRect(196, 196, 540, 218), "instrument",
			"Instrument:", instruments);
		fInstrument->SetDivider(90);
		AddChild(fInstrument);

		const char* positions[] = {
			"First", "Before Selection", "After Selection", "Last"
		};
		fPosition = new BMenuField(BRect(196, 228, 540, 250), "position",
			"Position:", make_menu(positions, 4, 3));
		fPosition->SetDivider(90);
		AddChild(fPosition);

		add_button(this, BRect(196, 300, 276, 326), "Add", kAddMore, false);
		add_button(this, BRect(284, 300, 420, 326), "Add and Close", kConfirm,
			true);
		add_button(this, BRect(428, 300, 540, 326), "Cancel", B_QUIT_REQUESTED,
			false);

		fTypes->Select(0);
		ApplyType(0);
	}

	void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kTypeChanged:
				ApplyType(fTypes->CurrentSelection());
				break;
			case kNameChanged:
				if (!fSettingName)
					fNameEdited = true;
				break;
			case kAddMore:
				Send(false);
				break;
			case kConfirm:
				Send(true);
				break;
			default:
				BWindow::MessageReceived(message);
				break;
		}
	}

private:
	void ApplyType(int32 type)
	{
		if (type < 0)
			type = 0;
		static const char* text[] = {
			"Use these settings to create one or more audio tracks.",
			"Use these settings to create one or more MIDI tracks.",
			"Use these settings to create one or more audio busses.",
			"Use these settings to create one or more MIDI busses.",
			"Use these settings to create one or more VCA masters.",
			"Use these settings to create one or more foldback busses."
		};
		static const char* names[] = {
			"Audio", "MIDI", "Bus", "MIDI Bus", "VCA %n", "Foldback"
		};
		if (type > 5)
			type = 0;
		fDesc->SetText(text[type]);
		bool midi = type == 1 || type == 3;
		fInstrument->SetEnabled(midi);
		fConfig->SetEnabled(type == 0);
		if (!fNameEdited) {
			fSettingName = true;
			fName->SetText(names[type]);
			fSettingName = false;
		}
	}

	void Send(bool close)
	{
		const char* name = fName->Text();
		if (name == NULL || name[0] == '\0') {
			reject_name(name);
			return;
		}
		int count = atoi(fCount->Text());
		if (count < 1)
			count = 1;
		if (count > 32)
			count = 32;
		int32 type = fTypes->CurrentSelection();
		if (type < 0)
			type = 0;
		BMessage result(kMsgAddRouteResult);
		result.AddInt32("type", type);
		result.AddInt32("count", count);
		result.AddString("name", name);
		result.AddInt32("position", marked_index(fPosition));
		const char* instrument = "None";
		BMenuItem* item = fInstrument->Menu()->FindMarked();
		if (item != NULL && item->Label() != NULL)
			instrument = item->Label();
		result.AddString("instrument", instrument);
		int32 channels = 2;
		BMenuItem* config = fConfig->Menu()->FindMarked();
		if (config != NULL && config->Label() != NULL
			&& strcmp(config->Label(), "Mono") == 0)
			channels = 1;
		result.AddInt32("channels", channels);
		fTarget.SendMessage(&result);
		if (close)
			PostMessage(B_QUIT_REQUESTED);
	}

	BListView*		fTypes;
	BTextView*		fDesc;
	BTextControl*	fCount;
	BTextControl*	fName;
	BMenuField*		fConfig;
	BMenuField*		fInstrument;
	BMenuField*		fPosition;
	bool			fNameEdited;
	bool			fSettingName;
};


class PropertiesWindow : public NameDialog {
public:
	PropertiesWindow(BRect over, BMessenger target, const char* name,
		float bpm, bool beatTime)
		:
		NameDialog(center_frame(over, 420, 180), "Session Properties", target)
	{
		BString title("Session: ");
		title << (name != NULL ? name : "");
		AddChild(new BStringView(BRect(12, 16, 400, 34), "session",
			title.String()));

		const char* domains[] = { "Audio Time", "Beat Time" };
		fDomain = new BMenuField(BRect(12, 48, 400, 70), "domain",
			"Default Time Domain:", make_menu(domains, 2, beatTime ? 1 : 0));
		fDomain->SetDivider(140);
		AddChild(fDomain);

		char bpmText[16];
		snprintf(bpmText, sizeof(bpmText), "%.1f", bpm);
		fTempo = new BTextControl(BRect(12, 84, 400, 106), "tempo", "Tempo:",
			bpmText, NULL);
		fTempo->SetDivider(140);
		AddChild(fTempo);

		add_button(this, BRect(220, 132, 300, 158), "Close", B_QUIT_REQUESTED,
			false);
		add_button(this, BRect(312, 132, 400, 158), "Apply", kApplyProps, true);
	}

	void MessageReceived(BMessage* message)
	{
		if (message->what != kApplyProps) {
			BWindow::MessageReceived(message);
			return;
		}
		float bpm = (float)atof(fTempo->Text());
		if (bpm < 20.f || bpm > 320.f) {
			(new BAlert("Session", "Tempo must be between 20 and 320.", "OK",
				NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT))->Go();
			return;
		}
		BMessage result(kMsgPropertiesResult);
		result.AddFloat("bpm", bpm);
		result.AddBool("beat", marked_index(fDomain) == 1);
		fTarget.SendMessage(&result);
	}

private:
	BMenuField*		fDomain;
	BTextControl*	fTempo;
};


BWindow*
show_new_session(BMessenger target, BRect over, const char* folder)
{
	BWindow* window = new NewSessionWindow(over, target, folder);
	window->Show();
	return window;
}

BWindow*
show_recent_sessions(BMessenger target, BRect over)
{
	BWindow* window = new RecentWindow(over, target);
	window->Show();
	return window;
}

BWindow*
show_save_as(BMessenger target, BRect over, const char* name, const char* folder)
{
	BWindow* window = new SaveAsWindow(over, target, name, folder);
	window->Show();
	return window;
}

BWindow*
show_prompt(BMessenger target, BRect over, const char* title, const char* prompt,
	const char* initial, int32 kind)
{
	BWindow* window = new PromptWindow(over, target, title, prompt, initial,
		kind);
	window->Show();
	return window;
}

BWindow*
show_add_route(BMessenger target, BRect over, const Song& song)
{
	BWindow* window = new AddRouteWindow(over, target, song);
	window->Show();
	return window;
}

BWindow*
show_properties(BMessenger target, BRect over, const char* name, float bpm,
	bool beatTime)
{
	BWindow* window = new PropertiesWindow(over, target, name, bpm, beatTime);
	window->Show();
	return window;
}


BWindow*
show_instrument_window(const Effect* effect, const char* track)
{
	plugin_editor_open(effect, track);
	return NULL;
}
