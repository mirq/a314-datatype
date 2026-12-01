/*
 * User preferences (ENV:A314Pic.prefs) and how they turn into the decode
 * parameters for a given target. No OS calls.
 */
#ifndef A314PIC_PREFS_H
#define A314PIC_PREFS_H

#include <exec/types.h>

#include "protocol.h"

#define PIC_AUTO 255

struct PicPrefs
{
	UBYTE path;		/* A314PIC_PATH_* */
	UBYTE depth;		/* 1-8 or PIC_AUTO */
	UBYTE dither;		/* A314PIC_DITHER_* */
	UBYTE full_quality;
	UBYTE ham;		/* 0, 6 or 8 */
	UBYTE lz4;
	UBYTE pi_path;		/* let the Pi read files on PI0: itself */
	UBYTE polled;		/* take bands without a message each */
	UBYTE linked;		/* LZ4 blocks that reach back, in parts */
	UBYTE lock_screen;	/* 0, 1 or PIC_AUTO */
	UWORD max_width;
	UWORD max_height;
	UWORD mem_share;	/* percent of the largest free block */
	UWORD staging_kb;
	UWORD hello_timeout;	/* seconds */
	UWORD timeout;		/* seconds */
	ULONG background;	/* 0x00RRGGBB */
};

/* What the picture is going to be shown on. */
struct PicTarget
{
	UWORD picture_version;	/* of picture.datatype */
	UBYTE rtg;		/* the screen is on a graphics card */
	UBYTE screen_depth;
	UBYTE aga;
	UBYTE animation;
	ULONG chip_free;	/* largest free blocks */
	ULONG fast_free;
	const UBYTE *palette;	/* the screen's colours, R, G, B; or NULL */
	UWORD ncolors;
};

void pic_default_prefs(struct PicPrefs *prefs);

/*
 * Applies "key = value" lines. ';' and '#' start comments. Unknown keys and
 * bad values are ignored; returns how many lines were.
 */
int pic_parse_prefs(struct PicPrefs *prefs, const char *text, ULONG length);

/* Applies one setting. Returns 0 if the key or value is not understood. */
int pic_set_pref(struct PicPrefs *prefs, const char *key, const char *value);

/*
 * Fills params. Returns the locked colours to send along, or NULL if the
 * palette is free.
 */
const UBYTE *pic_make_params(struct A314PicParams *params,
			     const struct PicPrefs *prefs,
			     const struct PicTarget *target);

#endif /* A314PIC_PREFS_H */
