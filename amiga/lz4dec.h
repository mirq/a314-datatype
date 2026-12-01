#ifndef A314PIC_LZ4DEC_H
#define A314PIC_LZ4DEC_H

#include <exec/types.h>

/*
 * Decompresses one LZ4 block. Never reads outside src or writes outside dst.
 * Returns the number of bytes written, or -1 if the block is damaged or does
 * not fit.
 */
LONG lz4_decompress(const UBYTE *src, ULONG src_length,
		    UBYTE *dst, ULONG dst_size);

/*
 * The same for a block that may copy from what came before it: the history
 * bytes in front of dst.
 */
LONG lz4_decompress_linked(const UBYTE *src, ULONG src_length,
			   UBYTE *dst, ULONG dst_size, ULONG history);

#endif /* A314PIC_LZ4DEC_H */
