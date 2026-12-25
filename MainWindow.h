#ifndef ARDOUR_UI_MAIN_WINDOW_H
#define ARDOUR_UI_MAIN_WINDOW_H

#include <MessageRunner.h>
#include <Window.h>

#include "Song.h"

struct EnginePlacement;

class ArrangeView;
class BFilePanel;
class BMenuBar;
class BMenuItem;
class InspectorView;
class MixerView;
class TrackListView;
class TransportView;

class MainWindow : public BWindow, public Studio {
public:
								MainWindow();
	virtual						~MainWindow();

	virtual	void				Show();
	virtual	void				MessageReceived(BMessage* message);
	virtual	void				DispatchMessage(BMessage* message,
									BHandler* handler);
	virtual	void				FrameResized(float newWidth, float newHeight);
	virtual	bool				QuitRequested();

	virtual	Song&				GetSong();
	virtual	float				ScrollX() const;
	virtual	void				SetScrollX(float x);
	virtual	void				InvalidateSong();
	virtual	void				InvalidateArrange();
	virtual	void				InvalidateMixer();
	virtual	bool				IsPlaying() const;
	virtual	void				TogglePlay();
	virtual	void				Play();
	virtual	void				Pause();
	virtual	void				Stop();
	virtual	void				Rewind();
	virtual	void				Seek(int direction);
	virtual	void				GoToEnd();
	virtual	Drag&				GetDrag();
	virtual	void				EndDrag(BPoint screen);
	virtual	Hit					HitTest(BPoint screen) const;
	virtual	void				SetMixerHeight(float h);
	virtual	float				MixerHeight() const;
	virtual	bool				MixerOpen() const;
	virtual	void				SetMixerOpen(bool open);
	virtual	bool				MixerDetached() const;
	virtual	void				DetachMixer(BPoint origin);
	virtual	void				MoveDetachedMixer(BPoint origin);
	virtual	void				EndConsoleDrag(BPoint screen);
	virtual	void				AddTrack();
	virtual	void				PushUndo();
	virtual	void				Undo();
	virtual	void				Redo();
	virtual	bool				CanUndo() const;
	virtual	bool				CanRedo() const;
	virtual	void				CommitEdit();
	virtual	void				Cut();
	virtual	void				CombineClip(int index);
	virtual	void				AddAutoPoint(int track, float beat, float value,
									int kind = 0);
	virtual	void				BakeAutoShape(int shape, float start);
	virtual	void				PaintClip(int track, float beat);
			void				CopySelection();
			void				CutSelection();
			// beat < 0 pastes at the playhead. A right-click passes the
			// clicked beat so the clip lands there.
			void				PasteClipboard(float beat = -1.f);
			void				AdjustRegionGain(const char* action);

private:
			class				MixerWindow;

			void				BuildMenus();
			void				HandleMenuAction(const char* action,
									BMessage* message = NULL);
			void				ToggleRecordArm();
			void				SetEditRange(float start, float end);
			void				ApplyPunch(double start, double end, int on);
			int					FirstClipBetween(float start, float end,
									bool inside) const;
			void				MoveRangeEdge(bool startEdge, bool forward);
			void				Relayout();
			void				SyncPaint();
			void				AttachMixer();
			bool				DockContains(BPoint screen) const;
			void				Nudge(float direction);
			void				SetPlayhead(float beat, bool locate = true);
			void				ApplyEdit(const Song& before);
			void				MarkClean();
			void				SyncDirty();
			void				DeleteSelectedClip();
			void				ToggleInput();
			float				MenuHeight() const;
			void				UpdateTitle();
			void				NoteDirty();
			void				RemoveInsert(int index, int slot);
			void				ApplyHistory(const Song& state);
			void				ReloadRegionBeats();
			void				ApplyTimeline();
			void				ApplyLoop();
			void				ClearArrangement();
			void				InsertTracks(int position, int count,
									const char* name, int type,
									const char* instrument, int channels);
			void				AddPlacedClip(int track, float beat,
									const EnginePlacement& placed);
			int					SelectedAudioTrack();
			void				LoadArrangement(bool keep = false);
			void				ReloadKept();
			void				InvalidatePlayhead(float fromBeat, float toBeat);
			void				NotifyMidiHead(bool follow);
			void				OpenSession(const char* name, const char* folder);
			void				ShowOpenPanel();
			void				ShowImportPanel();
			bool				ActivateDialog(BWindow* window);

			Song				fSong;
			Drag				fDrag;
			float				fScrollX;
			float				fMixerHeight;
			bool				fMixerOpen;
			bool				fMixerDetached;
			bool				fPlaying;
			bool				fShowTips;
			BMessageRunner*		fRunner;
			BMessageRunner*		fPluginRunner;

			BMenuBar*			fMenu;
			BMenuItem*			fMixerItem;
			BMenuItem*			fTipsItem;
			TransportView*		fTransport;
			TrackListView*		fTracks;
			ArrangeView*		fArrange;
			InspectorView*		fInspector;
			MixerView*			fMixer;
			MixerWindow*		fMixerWindow;
			BView*				fSplit;

			BString				fSessionName;
			BString				fSessionFolder;
			bool				fDirty;
			bool				fSuspendUndo;
			size_t				fCleanUndo;
			bool				fCleanLost;
			std::vector<Song>	fUndo;
			std::vector<Song>	fRedo;
			BFilePanel*			fOpenPanel;
			BFilePanel*			fImportPanel;
			BWindow*			fNewDialog;
			BWindow*			fRecentDialog;
			BWindow*			fSaveAsDialog;
			BWindow*			fPromptDialog;
			BWindow*			fAddDialog;
			BWindow*			fPropertiesDialog;
			BWindow*			fSongDialog;
			BWindow*			fOptionsDialog;
			BWindow*			fMidiDialog;
			int					fMidiTrack;
			BWindow*			fConnectionDialog;
			bool				fHasClipboard;
			Clip				fClipboard;
			bool				fPunchOn;
			float				fPunchStart;
			float				fPunchEnd;
};

#endif
