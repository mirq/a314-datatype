/*
 * Host checks of the small portable modules.
 *   portable detect FILE        prints 1 if animated
 *   portable timing ms...       prints the rate, then the picture of every tick
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "animdetect.h"
#include "timing.h"

static LONG file_read(void *ctx, void *dst, ULONG n)
{
	return fread(dst, 1, n, ctx);
}

int main(int argc, char **argv)
{
	if (argc > 2 && !strcmp(argv[1], "detect"))
	{
		static UBYTE buffer[64];
		struct PicReader r = { 0 };

		r.ctx = fopen(argv[2], "rb");
		if (!r.ctx)
			return 2;
		r.read = file_read;
		r.buffer = buffer;
		r.size = sizeof(buffer);
		printf("%d\n", pic_is_animated(&r));
		fclose(r.ctx);
		return 0;
	}
	if (argc > 2 && !strcmp(argv[1], "timing"))
	{
		static UWORD durations[2000], map[70000];
		ULONG n = argc - 2, ticks, i;
		UWORD fps;

		for (i = 0; i < n; i++)
			durations[i] = atoi(argv[i + 2]);
		fps = pic_timing_rate(durations, n);
		ticks = pic_timing_map(durations, n, fps, 0);
		if (ticks != pic_timing_map(durations, n, fps, map))
			return 3;
		printf("%u\n", fps);
		for (i = 0; i < ticks; i++)
			printf("%u ", map[i]);
		printf("\n");
		return 0;
	}
	return 2;
}
