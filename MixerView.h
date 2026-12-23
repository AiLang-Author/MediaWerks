#ifndef ARDOUR_UI_MIXER_H
#define ARDOUR_UI_MIXER_H

#include <Point.h>
#include <View.h>

#include "Song.h"

class BBitmap;

class MixerView : public BView {
public:
								MixerView(Studio* studio);
	virtual						~MixerView();

	virtual	void				Draw(BRect updateRect);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* message);
	virtual	void				MouseUp(BPoint where);

			Hit					HitAt(BPoint where) const;
			void				NoteInsertRemoved(int track, int slot);
			void				PumpMeters();

private:
			int					OpenIndex() const;
			float				Pitch(int index) const;
			BRect				ChannelRect(int index) const;
			BRect				NarrowRect(int index) const;
			BRect				EditorRect(int index) const;
			BRect				PanRect(int index) const;
			BRect				FaderRect(int index) const;
			BRect				MeterRect(int index) const;
			BRect				FxRect(int index) const;
			BRect				SendRect(int index) const;
			float				InputBlock(int index) const;
			BRect				InputRect(int index) const;
			BRect				RouteRow(int index, int slot) const;
			BRect				ChainRow(int index, int visual) const;
			BRect				CloseRect(int index) const;
			BRect				KnobRow(int index, int knob) const;
			int					ChainSlotAt(int index, float y) const;
			int					Filled(const Track& track, int* slots) const;
			float				MeterLevel(int index) const;
			void				DrawMeter(int index);
			void				PaintMixer();
			bool				PrepareBuffer(BRect bounds);
			BRect				BarRect() const;
			void				ReorderChain(int track, int fromSlot, int toSlot);
			void				ResetKnobs(Track& track, int slot);

			Studio*				fStudio;
			BView*				fDraw;
			BBitmap*			fBuffer;
			BView*				fBufferView;
			BPoint				fPull;
			int					fOpen;
			int					fPage;
			int					fEdit;
			int					fKnob;
};

#endif
