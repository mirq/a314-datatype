#include "animdetect.h"

/* The next byte, or -1 at the end. */
static int next(struct PicReader *r)
{
	if (r->used == r->have)
	{
		LONG got;

		if (r->total >= PIC_DETECT_LIMIT)
			return -1;
		got = r->read(r->ctx, r->buffer, r->size);
		if (got <= 0)
			return -1;
		r->have = got;
		r->used = 0;
		r->total += got;
	}
	return r->buffer[r->used++];
}

static int skip(struct PicReader *r, ULONG n)
{
	while (n--)
		if (next(r) < 0)
			return 0;
	return 1;
}

/* Data sub-blocks up to the empty one. */
static int skip_blocks(struct PicReader *r)
{
	int length;

	while ((length = next(r)) > 0)
		if (!skip(r, length))
			return 0;
	return length == 0;
}

static int gif_animated(struct PicReader *r)
{
	static const char netscape[] = "NETSCAPE2.0";
	int images = 0;
	int packed;
	int i;

	/* The signature has been read; logical screen descriptor next. */
	if (!skip(r, 4) || (packed = next(r)) < 0 || !skip(r, 2))
		return 0;
	if ((packed & 0x80) && !skip(r, 3UL << ((packed & 7) + 1)))
		return 0;

	for (;;)
	{
		int block = next(r);

		if (block == 0x21)		/* extension */
		{
			int label = next(r);

			if (label == 0xff)	/* application */
			{
				int length = next(r);
				int same = length == 11;

				if (length < 0)
					return 0;
				for (i = 0; i < length; i++)
				{
					int c = next(r);

					if (c < 0)
						return 0;
					if (same && c != netscape[i])
						same = 0;
				}
				/* Only animations ask to be looped. */
				if (same)
					return 1;
			}
			else if (label < 0)
				return 0;
			if (!skip_blocks(r))
				return 0;
		}
		else if (block == 0x2c)		/* image */
		{
			if (++images > 1)
				return 1;
			if (!skip(r, 8) || (packed = next(r)) < 0)
				return 0;
			if ((packed & 0x80) &&
			    !skip(r, 3UL << ((packed & 7) + 1)))
				return 0;
			/* LZW code size, then the data. */
			if (!skip(r, 1) || !skip_blocks(r))
				return 0;
		}
		else
			return 0;		/* trailer, or damage */
	}
}

static int matches(const UBYTE *p, const char *text)
{
	while (*text)
		if (*p++ != (UBYTE)*text++)
			return 0;
	return 1;
}

int pic_is_animated(struct PicReader *r)
{
	UBYTE head[21];
	int i;
	int c;

	for (i = 0; i < 6; i++)
	{
		if ((c = next(r)) < 0)
			return 0;
		head[i] = (UBYTE)c;
	}
	if (matches(head, "GIF8"))
		return gif_animated(r);

	for (; i < 21; i++)
	{
		if ((c = next(r)) < 0)
			return 0;
		head[i] = (UBYTE)c;
	}
	/* An extended WebP header with the animation bit. */
	return matches(head, "RIFF") && matches(head + 8, "WEBPVP8X") &&
	       (head[20] & 0x02) != 0;
}
