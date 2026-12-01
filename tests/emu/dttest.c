/*
 * Opens files through datatypes.library, the way applications do, and dumps
 * what the objects hold for the host to compare.
 *
 *   dttest outdir file...
 *
 * Dumps are "<outdir>/<n>[.<tick>].raw": width, height, depth, bytes per row
 * and colours as longwords, the colours as R, G, B, then the planes.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/var.h>
#include <graphics/gfx.h>
#include <intuition/screens.h>
#include <intuition/gadgetclass.h>
#include <datatypes/datatypes.h>
#include <datatypes/datatypesclass.h>
#include <datatypes/pictureclass.h>
#include <datatypes/animationclass.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/datatypes.h>
#include <clib/alib_protos.h>

#include <stdio.h>
#include <string.h>

struct Library *DataTypesBase;
struct GfxBase *GfxBase;
struct IntuitionBase *IntuitionBase;

static void dump(const char *name, struct BitMap *bm, ULONG width,
		 ULONG height, ULONG depth, const ULONG *cregs, ULONG ncolors)
{
	BPTR f = Open((STRPTR)name, MODE_NEWFILE);
	ULONG head[5];
	ULONG row = ((width + 15) >> 4) << 1;
	ULONG i, y, plane;

	if (!f)
	{
		printf("  cannot write %s\n", name);
		return;
	}
	head[0] = width;
	head[1] = height;
	head[2] = depth;
	head[3] = row;
	head[4] = ncolors;
	Write(f, head, sizeof(head));
	for (i = 0; i < ncolors * 3; i++)
	{
		UBYTE c = cregs[i] >> 24;

		Write(f, &c, 1);
	}
	WaitBlit();
	for (plane = 0; plane < depth; plane++)
		for (y = 0; y < height; y++)
			Write(f, bm->Planes[plane] + y * bm->BytesPerRow, row);
	Close(f);
}

static void picture(Object *o, const char *outdir, int n)
{
	struct BitMapHeader *h = 0;
	struct BitMap *bm = 0;
	ULONG *cregs = 0;
	ULONG ncolors = 0, mode = 0;
	struct Screen *screen;
	struct gpLayout layout;
	char name[128];

	/* picture.datatype 40 hands out the bitmap only after a layout. */
	screen = LockPubScreen(0);
	if (!screen)
		return;
	SetDTAttrs(o, 0, 0, PDTA_Screen, screen, TAG_DONE);
	layout.MethodID = DTM_PROCLAYOUT;
	layout.gpl_GInfo = 0;
	layout.gpl_Initial = 1;
	DoMethodA(o, (Msg)&layout);
	UnlockPubScreen(0, screen);

	GetDTAttrs(o, PDTA_BitMapHeader, &h, PDTA_BitMap, &bm,
		   PDTA_CRegs, &cregs, PDTA_NumColors, &ncolors,
		   PDTA_ModeID, &mode, TAG_DONE);
	if (!h || !bm)
	{
		printf("  no header or bitmap\n");
		return;
	}
	printf("  picture %d x %d x %d, %lu colours, mode %08lx, masking %d\n",
	       h->bmh_Width, h->bmh_Height, h->bmh_Depth, ncolors, mode,
	       h->bmh_Masking);
	sprintf(name, "%s/%d.raw", outdir, n);
	dump(name, bm, h->bmh_Width, h->bmh_Height, h->bmh_Depth, cregs,
	     ncolors);
}

static void animation(Object *o, const char *outdir, int n)
{
	ULONG width = 0, height = 0, depth = 0, frames = 0, fps = 0;
	ULONG ncolors = 0, tick;
	ULONG *cregs = 0;
	struct BitMap *key = 0;
	char name[128];

	GetDTAttrs(o, ADTA_Width, &width, ADTA_Height, &height,
		   ADTA_Depth, &depth, ADTA_Frames, &frames,
		   ADTA_FramesPerSecond, &fps, ADTA_KeyFrame, &key,
		   ADTA_CRegs, &cregs, ADTA_NumColors, &ncolors, TAG_DONE);
	printf("  animation %lu x %lu x %lu, %lu ticks at %lu fps, "
	       "%lu colours, key %s\n", width, height, depth, frames, fps,
	       ncolors, key ? "yes" : "no");
	if (!key || !cregs)
		return;
	for (tick = 0; tick < frames; tick++)
	{
		struct adtFrame a, b;

		memset(&a, 0, sizeof(a));
		a.MethodID = ADTM_LOADFRAME;
		a.alf_TimeStamp = tick;
		if (!DoMethodA(o, (Msg)&a) || !a.alf_BitMap)
		{
			printf("  tick %lu failed\n", tick);
			return;
		}
		/* Held twice, as the superclass may hold neighbouring ticks. */
		b = a;
		b.MethodID = ADTM_LOADFRAME;
		DoMethodA(o, (Msg)&b);
		sprintf(name, "%s/%d.%lu.raw", outdir, n, tick);
		dump(name, a.alf_BitMap, width, height, depth, cregs, ncolors);
		a.MethodID = ADTM_UNLOADFRAME;
		DoMethodA(o, (Msg)&a);
		b.MethodID = ADTM_UNLOADFRAME;
		DoMethodA(o, (Msg)&b);
	}
	printf("  dumped %lu ticks\n", frames);
}

int main(int argc, char **argv)
{
	int i;

	DataTypesBase = OpenLibrary("datatypes.library", 39);
	GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
	IntuitionBase = (struct IntuitionBase *)
		OpenLibrary("intuition.library", 39);
	if (argc < 3 || !DataTypesBase || !GfxBase || !IntuitionBase)
		return 20;

	for (i = 2; i < argc; i++)
	{
		/* Unmapped, so that the pixels can be compared. */
		Object *o = NewDTObject((APTR)argv[i],
					DTA_SourceType, DTST_FILE,
					PDTA_Remap, FALSE, TAG_DONE);

		printf("%d %s\n", i - 2, argv[i]);
		if (!o)
		{
			LONG error = IoErr();
			char text[160] = "";

			GetVar("A314Pic.error", text, sizeof(text),
			       GVF_GLOBAL_ONLY);
			printf("  failed, IoErr %ld, \"%s\"\n", error, text);
		}
		else
		{
			struct DataType *type = 0;

			GetDTAttrs(o, DTA_DataType, &type, TAG_DONE);
			if (type)
			{
				printf("  datatype %s\n",
				       type->dtn_Header->dth_Name);
				if (type->dtn_Header->dth_GroupID ==
				    GID_ANIMATION)
					animation(o, argv[1], i - 2);
				else
					picture(o, argv[1], i - 2);
			}
			DisposeDTObject(o);
		}
		fflush(stdout);
	}
	CloseLibrary((struct Library *)IntuitionBase);
	CloseLibrary((struct Library *)GfxBase);
	CloseLibrary(DataTypesBase);
	return 0;
}
