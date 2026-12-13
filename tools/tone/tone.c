/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* tone [seconds]: play a 440 Hz tone on the default audio device and report
 * whether the buffer completes (it needs the HDA's DMA and interrupt). */
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
	int secs = argc > 1 ? atoi(argv[1]) : 3, rate = 48000, n = rate * secs;
	short *buf = malloc(n * 4);
	for (int i = 0; i < n; i++)
		buf[2 * i] = buf[2 * i + 1] = (short)(8000 * sin(2 * 3.14159265 * 440 * i / rate));
	printf("devices: %u\n", waveOutGetNumDevs());
	WAVEFORMATEX f = { WAVE_FORMAT_PCM, 2, rate, rate * 4, 4, 16, 0 };
	HWAVEOUT w;
	HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
	MMRESULT r = waveOutOpen(&w, WAVE_MAPPER, &f, (DWORD_PTR)ev, 0, CALLBACK_EVENT);
	printf("open: %u\n", r);
	if (r) return 1;
	WAVEHDR h = { (LPSTR)buf, n * 4 };
	waveOutPrepareHeader(w, &h, sizeof h);
	DWORD t = GetTickCount();
	printf("write: %u\n", waveOutWrite(w, &h, sizeof h));
	while (!(h.dwFlags & WHDR_DONE) && GetTickCount() - t < (DWORD)(secs * 1000 + 5000))
		WaitForSingleObject(ev, 100);
	MMTIME m = { TIME_SAMPLES };
	waveOutGetPosition(w, &m, sizeof m);
	printf("done: %s after %lu ms, position %lu of %d samples\n", h.dwFlags & WHDR_DONE ? "yes" : "NO",
	       GetTickCount() - t, m.u.sample, n);
	waveOutReset(w);
	waveOutUnprepareHeader(w, &h, sizeof h);
	waveOutClose(w);
	return 0;
}
