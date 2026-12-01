/*
 * Whether a GIF or WebP file is animated, as far as its beginning tells. Used
 * by the comparison code of the animation descriptors. No OS calls.
 */
#ifndef A314PIC_ANIMDETECT_H
#define A314PIC_ANIMDETECT_H

#include <exec/types.h>

/* A GIF without a loop extension is only searched this far. */
#define PIC_DETECT_LIMIT (256UL * 1024)

struct PicReader
{
	void *ctx;
	/* Returns bytes read, 0 at the end, negative on failure. */
	LONG (*read)(void *ctx, void *dst, ULONG length);
	UBYTE *buffer;
	ULONG size;		/* of buffer, at least 32 */
	ULONG have, used, total;
};

/* The reader must be at the start of the file; have, used, total zero. */
int pic_is_animated(struct PicReader *reader);

#endif /* A314PIC_ANIMDETECT_H */
