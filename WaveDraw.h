#ifndef ARDOUR_UI_WAVE_DRAW_H
#define ARDOUR_UI_WAVE_DRAW_H

#include <GraphicsDefs.h>
#include <Rect.h>

class BView;

// Peak drawer adapted from Kasen (src/kanso/apps/kasen/src/ui/WaveDraw).
// Callers supply the pixel columns. Nothing here touches the engine.

struct WavePalette {
	rgb_color	body;
	rgb_color	border;
	rgb_color	wave;
	rgb_color	mid;
	rgb_color	hot;
};

struct WaveLane {
	float		y0;
	float		h;
	float		vzoom;
	float		gain;
};

void	WaveDrawMidLine(BView* view, const WaveLane& lane, float x0, float x1,
	const WavePalette& pal);
void	WaveDrawPeaks(BView* view, const WaveLane& lane, float x0, int npx,
	const float* mn, const float* mx, int stride, const WavePalette& pal);

#endif
