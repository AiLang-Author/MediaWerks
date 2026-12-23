#ifndef ARDOUR_UI_TRANSPORT_H
#define ARDOUR_UI_TRANSPORT_H

#include <View.h>

#include "Song.h"

class TransportView : public BView {
public:
								TransportView(Studio* studio);

	virtual	void				Draw(BRect updateRect);
	virtual	void				MouseDown(BPoint where);

			BRect				ClockRect() const;
			void				InvalidateRoll();
			void				InvalidateClock();

private:
			BRect				ButtonRect(int index) const;
			BRect				SnapRect() const;
			const char*			SnapLabel() const;

			Studio*				fStudio;
};

#endif
