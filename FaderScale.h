#ifndef MEDIAWERKS_FADER_SCALE_H
#define MEDIAWERKS_FADER_SCALE_H

#include <cmath>
#include <cstdio>

// Studio One channel scale. 0 dB is 0.75. +10 dB is the top of the drawing.
// Ardour's max-gain is +6 dB. A write past that ceiling sticks there.

struct FaderMark {
	float		db;
	float		pos;
	const char*	label;
};

static const FaderMark kFaderScale[] = {
	{ -96.f, 0.00f, 0 },
	{ -48.f, 0.12f, "-48" },
	{ -24.f, 0.30f, "-24" },
	{ -12.f, 0.46f, "-12" },
	{ -6.f, 0.58f, "-6" },
	{ 0.f, 0.75f, "0" },
	{ 5.f, 0.88f, "5" },
	{ 10.f, 1.00f, "10" }
};
static const int kFaderScaleCount = 8;
static const float kFaderUnity = 0.75f;
static const float kFaderHot = 0.88f;

inline float
fader_db(float pos)
{
	if (pos <= kFaderScale[0].pos)
		return kFaderScale[0].db;
	for (int i = 1; i < kFaderScaleCount; i++) {
		if (pos > kFaderScale[i].pos)
			continue;
		float span = kFaderScale[i].pos - kFaderScale[i - 1].pos;
		float t = span <= 0.f ? 0.f : (pos - kFaderScale[i - 1].pos) / span;
		return kFaderScale[i - 1].db + t * (kFaderScale[i].db - kFaderScale[i - 1].db);
	}
	return 10.f;
}

inline float
fader_pos_from_db(float db)
{
	if (!(db > kFaderScale[0].db))
		return 0.f;
	if (db >= kFaderScale[kFaderScaleCount - 1].db)
		return 1.f;
	for (int i = 1; i < kFaderScaleCount; i++) {
		if (db > kFaderScale[i].db)
			continue;
		float span = kFaderScale[i].db - kFaderScale[i - 1].db;
		float t = span == 0.f ? 0.f : (db - kFaderScale[i - 1].db) / span;
		return kFaderScale[i - 1].pos
			+ t * (kFaderScale[i].pos - kFaderScale[i - 1].pos);
	}
	return 1.f;
}

inline float
fader_pos_from_gain(float gain)
{
	if (!(gain > 0.f))
		return 0.f;
	if (gain > 0.999f && gain < 1.001f)
		return kFaderUnity;
	return fader_pos_from_db(20.f * log10f(gain));
}

inline float
gain_from_fader(float pos)
{
	float db = fader_db(pos);
	if (db <= -90.f)
		return 0.f;
	return powf(10.f, db * 0.05f);
}

inline void
fader_format(float pos, char* buf, int size)
{
	if (buf == NULL || size < 2)
		return;
	float db = fader_db(pos);
	if (db <= -90.f)
		snprintf(buf, (size_t)size, "-inf");
	else
		snprintf(buf, (size_t)size, "%+.1f dB", db);
}

#endif
