/* Feeds the LZ4 decoder random and damaged blocks, under the sanitizers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lz4dec.h"

int main(void)
{
	unsigned long round;

	srand(314);
	for (round = 0; round < 300000; round++)
	{
		ULONG n = rand() % 80, size = rand() % 120, i;
		/* Exactly sized, so that any overrun is caught. */
		UBYTE *src = malloc(n ? n : 1), *dst = malloc(size ? size : 1);
		LONG result;

		for (i = 0; i < n; i++)
			src[i] = rand() % (round & 1 ? 256 : 32);
		result = lz4_decompress(src, n, dst, size);
		if (result > (LONG)size)
			return 1;
		free(dst);

		/* With history: matches may reach back to the allocation's
		 * start and no further. */
		{
			ULONG history = rand() % 40;

			dst = malloc(history + size ? history + size : 1);
			memset(dst, 0, history);
			result = lz4_decompress_linked(src, n, dst + history,
						       size, history);
			if (result > (LONG)size)
				return 1;
		}
		free(src);
		free(dst);
	}
	puts("ok");
	return 0;
}
