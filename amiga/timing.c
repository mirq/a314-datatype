#include "timing.h"

static ULONG gcd(ULONG a, ULONG b)
{
	while (b)
	{
		ULONG r = a % b;

		a = b;
		b = r;
	}
	return a;
}

ULONG pic_timing_map(const UWORD *durations, ULONG n, UWORD fps, UWORD *map)
{
	ULONG ticks = 0;
	ULONG seconds = 0;	/* whole seconds of the durations so far */
	ULONG ms = 0;		/* and the rest, below 1000 */
	ULONG i;

	for (i = 0; i < n; i++)
	{
		ULONG end;

		ms += durations[i];
		seconds += ms / 1000;
		ms %= 1000;
		/* Rounded from the start, so that errors do not add up. */
		end = seconds * fps + (ms * fps + 500) / 1000;
		if (end <= ticks)
			end = ticks + 1;
		while (ticks < end)
		{
			if (map)
				map[ticks] = (UWORD)i;
			ticks++;
		}
	}
	return ticks;
}

UWORD pic_timing_rate(const UWORD *durations, ULONG n)
{
	ULONG step = 0;
	ULONG fps;
	ULONG i;

	for (i = 0; i < n; i++)
		step = gcd((durations[i] + 5) / 10 * 10, step);
	if (step < 1000 / PIC_MAX_FPS)
		step = 1000 / PIC_MAX_FPS;
	fps = (1000 + step / 2) / step;
	if (fps < 1)
		fps = 1;
	if (fps > PIC_MAX_FPS)
		fps = PIC_MAX_FPS;
	while (fps > 1 &&
	       pic_timing_map(durations, n, (UWORD)fps, 0) > PIC_MAX_TICKS)
		fps = (fps + 1) / 2;
	return (UWORD)fps;
}
