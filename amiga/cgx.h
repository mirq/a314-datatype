/*
 * The two cybergraphics.library calls used here (also provided by Picasso96),
 * so that its SDK is not needed to build.
 */
#ifndef A314PIC_CGX_H
#define A314PIC_CGX_H

#include <exec/types.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>

#define CGX_NAME			"cybergraphics.library"
#define CYBRMATTR_ISCYBERGFX		0x80000008UL
#define RECTFMT_RGB			0
#define RECTFMT_ARGB			2

ULONG __GetCyberMapAttr(__reg("a6") struct Library *,
	__reg("a0") struct BitMap *, __reg("d0") ULONG) = "\tjsr\t-96(a6)";

ULONG __WritePixelArray(__reg("a6") struct Library *,
	__reg("a0") APTR source, __reg("d0") UWORD source_x,
	__reg("d1") UWORD source_y, __reg("d2") UWORD source_mod,
	__reg("a1") struct RastPort *, __reg("d3") UWORD x,
	__reg("d4") UWORD y, __reg("d5") UWORD width,
	__reg("d6") UWORD height,
	__reg("d7") UBYTE format) = "\tjsr\t-126(a6)";

/* Whether a screen bitmap lives on a graphics card. */
int pic_bitmap_is_rtg(struct BitMap *bitmap);

#endif /* A314PIC_CGX_H */
