#ifndef ARDOUR_UI_PEAKS_H
#define ARDOUR_UI_PEAKS_H

// In-memory min/max columns for one source. The id stays valid across undo.
// pathB is a second mono file for a stereo pair. Empty means one file.

int		peaks_load(const char* pathA, const char* pathB);
int		peaks_channels(int id);
int		peaks_columns(int id);
int		peaks_samples_per_column(int id);
int		peaks_sample_rate(int id);
const float* peaks_min(int id);
const float* peaks_max(int id);

#endif
