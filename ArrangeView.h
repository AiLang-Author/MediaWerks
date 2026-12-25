#ifndef ARDOUR_UI_ARRANGE_H
#define ARDOUR_UI_ARRANGE_H

#include <View.h>

#include "Song.h"

class BBitmap;

class ArrangeView : public BView {
public:
								ArrangeView(Studio* studio);
	virtual						~ArrangeView();

	virtual	void				Draw(BRect updateRect);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* message);
	virtual	void				MouseUp(BPoint where);

			Hit					HitAt(BPoint where) const;
			float				MaxScroll() const;

private:
			float				ContentWidth() const;
			BRect				Scrollbar() const;
			float				ThumbWidth() const;
			float				BeatToX(float beat) const;
			float				XToBeat(float x) const;
			void				DrawClip(const Clip& clip, int index);
			void				DrawWave(const Clip& clip, BRect body);
			void				DrawMidiNotes(const Clip& clip, BRect body);
			void				PaintArrange();
			bool				PrepareBuffer(BRect bounds);

			Studio*				fStudio;
			BView*				fDraw;
			BBitmap*			fBuffer;
			BView*				fBufferView;
};

#endif
