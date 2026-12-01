#include <exec/types.h>
#include <exec/libraries.h>
#include <graphics/gfx.h>

#include <proto/exec.h>
#include <proto/graphics.h>

#include "cgx.h"

int pic_bitmap_is_rtg(struct BitMap *bitmap)
{
	struct Library *cgx = OpenLibrary(CGX_NAME, 40);
	int rtg;

	if (cgx)
	{
		rtg = __GetCyberMapAttr(cgx, bitmap, CYBRMATTR_ISCYBERGFX) != 0;
		CloseLibrary(cgx);
	}
	else
	{
		/* Without such a library only the chip set remains. */
		rtg = !(GetBitMapAttr(bitmap, BMA_FLAGS) & BMF_STANDARD);
	}
	return rtg;
}
