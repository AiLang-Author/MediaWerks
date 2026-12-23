#ifndef ARDOUR_UI_INSPECTOR_H
#define ARDOUR_UI_INSPECTOR_H

#include <View.h>

#include "Song.h"

class BBitmap;

enum {
	kTabInstruments = 0,
	kTabEffects,
	kTabLoops,
	kTabFiles
};

struct BrowserRow {
	int			folder;
	int			effect;
	bool		audio;
	const char*	name;
};

class InspectorView : public BView {
public:
								InspectorView(Studio* studio);
	virtual						~InspectorView();

	virtual	void				Draw(BRect updateRect);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* message);
	virtual	void				MouseUp(BPoint where);

			Hit					HitAt(BPoint where) const;
			void				ShowFiles();

private:
			BRect				TabRect(int tab) const;
			float				ListTop() const;
			int					BuildRows(BrowserRow* rows, int max) const;
			int					BuildSessionRows(BrowserRow* rows, int max) const;
			int					RowAt(BPoint where) const;
			bool				FolderOpen(int folder) const;
			void				PaintInspector();
			bool				PrepareBuffer(BRect bounds);

			Studio*				fStudio;
			BView*				fDraw;
			BBitmap*			fBuffer;
			BView*				fBufferView;
			int					fTab;
			bool				fFolderOpen[11];
			bool				fPoolOpen[kFolderCount];
			bool				fRootOpen;
			bool				fDragShown;
};

#endif
