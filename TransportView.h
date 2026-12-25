#ifndef ARDOUR_UI_TRANSPORT_H
#define ARDOUR_UI_TRANSPORT_H

#include <View.h>

#include "Song.h"

class BMessageRunner;

class TransportView : public BView {
public:
								TransportView(Studio* studio);

								~TransportView();

	virtual	void				Draw(BRect updateRect);
	virtual	void				MessageReceived(BMessage* message);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* drag);

			BRect				ClockRect() const;
			void				InvalidateRoll();
			void				InvalidateClock();
			// cpu is DSP load in percent. latency_us is process or I/O delay.
			void				SetPipeline(float cpu, int latencyUs, int xruns);
			// Off clears the tip. The app server shows the rest on B_MOUSE_IDLE.
			void				SetTipsEnabled(bool on);

private:
			struct Deck {
				BRect			bars;
				BRect			clock;
				BRect			key;
				BRect			meter;
				BRect			tempo;
				BRect			snap;
				BRect			cpu;
				BRect			latency;
			};

			BRect				ButtonRect(int index) const;
			Deck				DeckAt() const;
			BRect				SnapRect() const;
			const char*			SnapLabel() const;

			const char*			TipAt(BPoint where) const;

			void				InstallTip(const char* tip);
			void				UpdateTip(BPoint where, uint32 transit);
			void				ArmTip();
			void				DisarmTip();

			Studio*				fStudio;
			const char*			fTip;
			const char*			fArmedTip;
			bool				fTips;
			bool				fTipShown;
			bool				fTipWaiting;
			int32				fTipEpoch;
			BMessageRunner*		fTipRunner;
			float				fCpu;
			int					fLatencyUs;
			int					fXruns;
			bool				fHaveLoad;
};

#endif
