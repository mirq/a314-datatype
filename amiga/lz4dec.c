#include "lz4dec.h"

#define MIN_MATCH 4

/* Adds the extension bytes of a length that did not fit its nibble. */
static int extend(const UBYTE **src, const UBYTE *end, ULONG *length)
{
	UBYTE b;

	if (*length != 15)
		return 1;
	do
	{
		if (*src >= end || *length > 0x1000000UL)
			return 0;
		b = *(*src)++;
		*length += b;
	} while (b == 255);
	return 1;
}

LONG lz4_decompress(const UBYTE *src, ULONG src_length,
		    UBYTE *dst, ULONG dst_size)
{
	return lz4_decompress_linked(src, src_length, dst, dst_size, 0);
}

LONG lz4_decompress_linked(const UBYTE *src, ULONG src_length,
			   UBYTE *dst, ULONG dst_size, ULONG history)
{
	const UBYTE *end = src + src_length;
	UBYTE *out = dst;
	UBYTE *out_end = dst + dst_size;

	while (src < end)
	{
		UBYTE token = *src++;
		ULONG length = token >> 4;
		ULONG offset;
		const UBYTE *match;

		if (!extend(&src, end, &length))
			return -1;
		if (length > (ULONG)(end - src) ||
		    length > (ULONG)(out_end - out))
			return -1;
		while (length--)
			*out++ = *src++;

		if (src == end)		/* the last sequence is literals only */
			return out - dst;

		if (end - src < 2)
			return -1;
		offset = src[0] | ((ULONG)src[1] << 8);	/* little-endian */
		src += 2;
		if (offset == 0 || offset > (ULONG)(out - dst) + history)
			return -1;

		length = token & 15;
		if (!extend(&src, end, &length))
			return -1;
		length += MIN_MATCH;
		if (length > (ULONG)(out_end - out))
			return -1;

		/* Byte by byte: the match may overlap what it produces. */
		match = out - offset;
		while (length--)
			*out++ = *match++;
	}
	return -1;	/* empty, or ended after a match */
}
