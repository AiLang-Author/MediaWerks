#include "WaveDraw.h"

#include <View.h>

#include <math.h>

// BView::BeginLineArray drops lines past the count, and the whole array
// goes to the app server in one message. Draw in bounded batches.
static const int kLineBatch = 1024;
static const float kClipLevel = 0.999f;

void
WaveDrawMidLine(BView* view, const WaveLane& lane, float x0, float x1,
	const WavePalette& pal)
{
	if (view == NULL || x1 < x0)
		return;
	float mid = floorf(lane.y0 + lane.h / 2.0f);
	view->SetHighColor(pal.mid);
	view->StrokeLine(BPoint(x0, mid), BPoint(x1, mid));
}

static float
LaneY(const WaveLane& lane, float v)
{
	float half = lane.h / 2.0f;
	float y = lane.y0 + half - v * lane.gain * lane.vzoom * half;
	if (y < lane.y0)
		y = lane.y0;
	if (y > lane.y0 + lane.h)
		y = lane.y0 + lane.h;
	return y;
}

void
WaveDrawPeaks(BView* view, const WaveLane& lane, float x0, int npx,
	const float* mn, const float* mx, int stride, const WavePalette& pal)
{
	if (view == NULL || mn == NULL || mx == NULL || npx <= 0 || stride < 1)
		return;
	bool havePrev = false;
	float prevLo = 0.0f;
	float prevHi = 0.0f;
	int i = 0;
	while (i < npx) {
		int batch = npx - i < kLineBatch ? npx - i : kLineBatch;
		view->BeginLineArray(batch * 3);
		for (int end = i + batch; i < end; i++) {
			float lo = mn[i * stride];
			float hi = mx[i * stride];
			if (lo > hi) {
				havePrev = false;
				continue;
			}
			float ownLo = lo;
			float ownHi = hi;
			if (havePrev) {
				if (lo > prevHi)
					lo = prevHi;
				if (hi < prevLo)
					hi = prevLo;
			}
			prevLo = ownLo;
			prevHi = ownHi;
			havePrev = true;

			float sx = x0 + (float)i + 0.5f;
			float yTop = LaneY(lane, hi);
			float yBot = LaneY(lane, lo);
			view->AddLine(BPoint(sx, yTop), BPoint(sx, yBot), pal.wave);
			if (ownHi * lane.gain >= kClipLevel)
				view->AddLine(BPoint(sx, yTop), BPoint(sx, yTop + 2.0f), pal.hot);
			if (ownLo * lane.gain <= -kClipLevel)
				view->AddLine(BPoint(sx, yBot - 2.0f), BPoint(sx, yBot), pal.hot);
		}
		view->EndLineArray();
	}
}
