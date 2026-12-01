/*
 * Big-endian access to bytes. The wire is big-endian like the 68k; going
 * through these also lets the portable code run on a little-endian host for
 * testing, and never reads a word at an odd address.
 */
#ifndef A314PIC_ENDIAN_H
#define A314PIC_ENDIAN_H

#include <exec/types.h>

#define GET_BE16(p) \
	((UWORD)(((UWORD)((const UBYTE *)(p))[0] << 8) | \
		 ((const UBYTE *)(p))[1]))

#define GET_BE32(p) \
	(((ULONG)GET_BE16(p) << 16) | GET_BE16((const UBYTE *)(p) + 2))

#define PUT_BE16(p, v) \
	do { \
		((UBYTE *)(p))[0] = (UBYTE)((v) >> 8); \
		((UBYTE *)(p))[1] = (UBYTE)(v); \
	} while (0)

#define PUT_BE32(p, v) \
	do { \
		PUT_BE16((p), (ULONG)(v) >> 16); \
		PUT_BE16((UBYTE *)(p) + 2, (ULONG)(v)); \
	} while (0)

#endif /* A314PIC_ENDIAN_H */
