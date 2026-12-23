#include "Peaks.h"

#include <sndfile.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

struct Peak {
	int					channels;
	int					columns;
	int					spc;
	int					rate;
	std::vector<float>	mn;
	std::vector<float>	mx;
};

std::vector<Peak> gPeaks;

void
consider(Peak& peak, int column, int channel, float sample)
{
	if (channel < 0 || channel >= peak.channels || column < 0)
		return;
	if (column >= peak.columns) {
		int next = column + 1;
		peak.mn.resize((size_t)next * (size_t)peak.channels, 1.f);
		peak.mx.resize((size_t)next * (size_t)peak.channels, -1.f);
		peak.columns = next;
	}
	size_t at = (size_t)column * (size_t)peak.channels + (size_t)channel;
	if (sample < peak.mn[at])
		peak.mn[at] = sample;
	if (sample > peak.mx[at])
		peak.mx[at] = sample;
}

bool
open_file(const char* path, SNDFILE** out, SF_INFO* info)
{
	if (path == NULL || path[0] == '\0' || out == NULL || info == NULL)
		return false;
	info->format = 0;
	*out = sf_open(path, SFM_READ, info);
	if (*out == NULL) {
		fprintf(stderr, "ui: peaks cannot read %s (%s)\n", path,
			sf_strerror(NULL));
		return false;
	}
	if (info->frames <= 0 || info->channels <= 0 || info->samplerate <= 0) {
		fprintf(stderr, "ui: peaks empty %s\n", path);
		sf_close(*out);
		*out = NULL;
		return false;
	}
	return true;
}

} // namespace

int
peaks_load(const char* pathA, const char* pathB)
{
	SF_INFO infoA;
	SF_INFO infoB;
	SNDFILE* fileA = NULL;
	SNDFILE* fileB = NULL;
	if (!open_file(pathA, &fileA, &infoA))
		return -1;
	bool pair = pathB != NULL && pathB[0] != '\0';
	if (pair && !open_file(pathB, &fileB, &infoB)) {
		sf_close(fileA);
		return -1;
	}

	Peak peak;
	peak.rate = infoA.samplerate;
	if (pair) {
		peak.channels = 2;
		if (infoB.samplerate > 0)
			peak.rate = infoA.samplerate;
	} else {
		peak.channels = infoA.channels > 1 ? 2 : 1;
	}
	sf_count_t frames = infoA.frames;
	if (pair && infoB.frames < frames)
		frames = infoB.frames;
	peak.spc = 256;
	while (frames / peak.spc > 200000 && peak.spc < 65536)
		peak.spc *= 2;
	peak.columns = 0;

	const int chunk = 8192;
	std::vector<float> bufA((size_t)chunk * (size_t)infoA.channels);
	std::vector<float> bufB;
	if (pair)
		bufB.resize((size_t)chunk * (size_t)infoB.channels);

	sf_count_t frame = 0;
	while (frame < frames) {
		sf_count_t want = chunk;
		if (frame + want > frames)
			want = frames - frame;
		sf_count_t gotA = sf_readf_float(fileA, &bufA[0], want);
		sf_count_t got = gotA;
		if (pair) {
			sf_count_t gotB = sf_readf_float(fileB, &bufB[0], want);
			if (gotB < got)
				got = gotB;
		}
		if (got <= 0)
			break;
		for (sf_count_t i = 0; i < got; i++) {
			int column = (int)((frame + i) / peak.spc);
			if (pair) {
				consider(peak, column, 0, bufA[(size_t)i * (size_t)infoA.channels]);
				consider(peak, column, 1, bufB[(size_t)i * (size_t)infoB.channels]);
			} else if (peak.channels == 1) {
				consider(peak, column, 0, bufA[(size_t)i * (size_t)infoA.channels]);
			} else {
				consider(peak, column, 0, bufA[(size_t)i * (size_t)infoA.channels]);
				consider(peak, column, 1,
					bufA[(size_t)i * (size_t)infoA.channels + 1]);
			}
		}
		frame += got;
	}
	sf_close(fileA);
	if (fileB != NULL)
		sf_close(fileB);

	float hottest = 0;
	for (size_t i = 0; i < peak.mx.size(); i++) {
		if (peak.mx[i] > hottest)
			hottest = peak.mx[i];
		if (-peak.mn[i] > hottest)
			hottest = -peak.mn[i];
	}
	int id = (int)gPeaks.size();
	fprintf(stderr,
		"ui: peaks id %d ch %d columns %d spc %d rate %d frames %lld hot %.3f %s\n",
		id, peak.channels, peak.columns, peak.spc, peak.rate,
		(long long)frames, hottest, pathA);
	gPeaks.push_back(std::move(peak));
	return id;
}

static const Peak*
peak_at(int id)
{
	if (id < 0 || id >= (int)gPeaks.size())
		return NULL;
	return &gPeaks[(size_t)id];
}

int
peaks_channels(int id)
{
	const Peak* peak = peak_at(id);
	return peak != NULL ? peak->channels : 0;
}

int
peaks_columns(int id)
{
	const Peak* peak = peak_at(id);
	return peak != NULL ? peak->columns : 0;
}

int
peaks_samples_per_column(int id)
{
	const Peak* peak = peak_at(id);
	return peak != NULL ? peak->spc : 256;
}

int
peaks_sample_rate(int id)
{
	const Peak* peak = peak_at(id);
	return peak != NULL ? peak->rate : 0;
}

const float*
peaks_min(int id)
{
	const Peak* peak = peak_at(id);
	if (peak == NULL || peak->mn.empty())
		return NULL;
	return &peak->mn[0];
}

const float*
peaks_max(int id)
{
	const Peak* peak = peak_at(id);
	if (peak == NULL || peak->mx.empty())
		return NULL;
	return &peak->mx[0];
}
