/* Plays stereo float frames from stdin on ALSA "default".
 * A second snd_pcm_open in the UI process hangs inside the PipeWire
 * plugin, so this stays a separate process. It must not open hw:1,11.
 */
#include <alsa/asoundlib.h>
#include <errno.h>
#include <stdio.h>
#include <unistd.h>

int
main(void)
{
	snd_pcm_t* pcm = NULL;
	int err = snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);
	if (err < 0 || pcm == NULL) {
		fprintf(stderr, "plugin: audio open default failed: %s\n",
			snd_strerror(err));
		return 1;
	}
	err = snd_pcm_set_params(pcm, SND_PCM_FORMAT_FLOAT_LE,
		SND_PCM_ACCESS_RW_INTERLEAVED, 2, 48000, 0, 20000);
	if (err < 0) {
		fprintf(stderr, "plugin: audio format failed: %s\n",
			snd_strerror(err));
		snd_pcm_close(pcm);
		return 1;
	}
	fprintf(stderr, "plugin: audio ALSA default 48000 stereo\n");
	fflush(stderr);
	float buf[512];
	int logged = 0;
	for (;;) {
		unsigned char* dst = (unsigned char*)buf;
		int need = (int)sizeof(buf);
		while (need > 0) {
			ssize_t got = read(0, dst, (size_t)need);
			if (got == 0)
				goto done;
			if (got < 0) {
				if (errno == EINTR)
					continue;
				goto done;
			}
			dst += got;
			need -= (int)got;
		}
		if (!logged) {
			float peak = 0.f;
			for (int i = 0; i < 512; i++) {
				float sample = buf[i] < 0.f ? -buf[i] : buf[i];
				if (sample > peak)
					peak = sample;
			}
			if (peak > 0.001f) {
				fprintf(stderr, "plugin: audio peak %.3f\n", peak);
				fflush(stderr);
				logged = 1;
			}
		}
		int left = 256;
		float* ptr = buf;
		while (left > 0) {
			snd_pcm_sframes_t wrote = snd_pcm_writei(pcm, ptr,
				(snd_pcm_uframes_t)left);
			if (wrote < 0) {
				if (snd_pcm_recover(pcm, (int)wrote, 1) < 0)
					goto done;
				continue;
			}
			left -= (int)wrote;
			ptr += (int)wrote * 2;
		}
	}
done:
	snd_pcm_close(pcm);
	fprintf(stderr, "plugin: audio closed\n");
	return 0;
}
