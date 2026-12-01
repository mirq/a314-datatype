/*
 * a314pic.datatype: a picture.datatype subclass whose pictures are decoded by
 * the Raspberry Pi.
 *
 * The whole load happens inside OM_NEW, in the caller's process; afterwards
 * the object is an ordinary picture with no tie to the Pi.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <graphics/gfx.h>
#include <graphics/modeid.h>
#include <intuition/classusr.h>
#include <datatypes/datatypes.h>
#include <datatypes/datatypesclass.h>
#include <datatypes/pictureclass.h>
#include <utility/tagitem.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/utility.h>
#include <proto/datatypes.h>
#include <clib/alib_protos.h>

#include "classlib.h"
#include "endian.h"
#include "engine.h"

#ifndef PDTA_AlphaChannel
#define PDTA_AlphaChannel (DTA_Dummy + 256)
#endif

const char library_name[] = "a314pic.datatype";
const char id_string[] = "a314pic.datatype 40.1 " CLASS_DATE "\r\n";
const char superclass_library[] = "datatypes/picture.datatype";
const char superclass_name[] = PICTUREDTCLASS;
const ULONG instance_size = 0;

static const char version_tag[] =
	"$VER: a314pic.datatype 40.1 " CLASS_DATE;

struct Loader
{
	Object *object;
	struct PicEngine *engine;
	struct BitMapHeader *header;
	struct PicInfo info;
	struct BitMap *bitmap;		/* planar pictures */
	struct ColorRegister *colors;
	ULONG *cregs;
	UBYTE *rgb;			/* RGB565 expanded */
	LONG failed;
};

static void prepare_colors(struct Loader *l)
{
	SetDTAttrs(l->object, 0, 0, PDTA_NumColors, l->info.ncolors,
		   TAG_DONE);
	GetDTAttrs(l->object, PDTA_ColorRegisters, &l->colors,
		   PDTA_CRegs, &l->cregs, TAG_DONE);
}

static int sink_info(void *ctx, const struct PicInfo *info)
{
	struct Loader *l = ctx;
	struct BitMapHeader *h = l->header;
	int planar = info->path == A314PIC_PATH_PLANAR;

	l->info = *info;

	h->bmh_Width = info->width;
	h->bmh_Height = info->height;
	h->bmh_PageWidth = info->width;
	h->bmh_PageHeight = info->height;
	h->bmh_XAspect = 1;
	h->bmh_YAspect = 1;
	h->bmh_Compression = cmpNone;
	h->bmh_Masking = mskNone;
	if (info->transparent != A314PIC_NO_TRANSPARENT)
	{
		h->bmh_Masking = mskHasTransparentColor;
		h->bmh_Transparent = info->transparent;
	}

	if (planar)
		h->bmh_Depth = info->depth;
	else if (info->path == A314PIC_PATH_CHUNKY)
		h->bmh_Depth = 8;
	else if (info->path == A314PIC_PATH_ARGB)
	{
		h->bmh_Depth = 32;
		h->bmh_Masking = mskHasAlpha;
	}
	else
		h->bmh_Depth = 24;

	if (planar)
	{
		l->bitmap = AllocBitMap(info->width, info->height,
					info->depth, BMF_CLEAR, 0);
		if (!l->bitmap)
			return 1;
	}
	else
	{
		SetDTAttrs(l->object, 0, 0,
			   PDTA_SourceMode, PMODE_V43,
			   DTA_NominalHoriz, info->width,
			   DTA_NominalVert, info->height,
			   TAG_DONE);
		if (info->path == A314PIC_PATH_ARGB)
			SetDTAttrs(l->object, 0, 0, PDTA_AlphaChannel, TRUE,
				   TAG_DONE);
		if (info->path == A314PIC_PATH_RGB565)
		{
			struct PicSession *s = &l->engine->session;
			ULONG largest = s->raw_size > s->half ?
				s->raw_size : s->half;

			/* Three bytes out for two in. */
			l->rgb = AllocVec(largest / 2 * 3, MEMF_ANY);
			if (!l->rgb)
				return 1;
		}
	}

	if (info->ncolors)
	{
		prepare_colors(l);
		if (!l->colors || !l->cregs)
			return 1;
	}
	return 0;
}

static void sink_palette(void *ctx, UWORD first, UWORD count, const UBYTE *rgb)
{
	struct Loader *l = ctx;
	UWORD i;

	if (!l->colors)
		return;
	for (i = first; i < first + count; i++, rgb += 3)
	{
		l->colors[i].red = rgb[0];
		l->colors[i].green = rgb[1];
		l->colors[i].blue = rgb[2];
		l->cregs[i * 3] = rgb[0] * 0x01010101UL;
		l->cregs[i * 3 + 1] = rgb[1] * 0x01010101UL;
		l->cregs[i * 3 + 2] = rgb[2] * 0x01010101UL;
	}
}

static void write_pixels(struct Loader *l, const UBYTE *data, ULONG format,
			 ULONG modulo, UWORD x, UWORD y, UWORD w, UWORD h)
{
	struct pdtBlitPixelArray msg;

	msg.MethodID = PDTM_WRITEPIXELARRAY;
	msg.pbpa_PixelData = (APTR)data;
	msg.pbpa_PixelFormat = format;
	msg.pbpa_PixelArrayMod = modulo;
	msg.pbpa_Left = x;
	msg.pbpa_Top = y;
	msg.pbpa_Width = w;
	msg.pbpa_Height = h;
	if (!DoMethodA(l->object, (Msg)&msg))
		l->failed = 1;
}

static void expand_rgb565(UBYTE *dst, const UBYTE *src, ULONG pixels)
{
	while (pixels--)
	{
		UWORD v = GET_BE16(src);
		UBYTE r = v >> 11;
		UBYTE g = (v >> 5) & 63;
		UBYTE b = v & 31;

		*dst++ = (r << 3) | (r >> 2);
		*dst++ = (g << 2) | (g >> 4);
		*dst++ = (b << 3) | (b >> 2);
		src += 2;
	}
}

static void sink_pixels(void *ctx, UWORD x, UWORD y, UWORD w, UWORD h,
			UBYTE plane, const UBYTE *data)
{
	struct Loader *l = ctx;

	switch (l->info.path)
	{
	case A314PIC_PATH_PLANAR:
		pic_planar_to_bitmap(l->bitmap, x, y, w, h, plane, data);
		break;
	case A314PIC_PATH_CHUNKY:
		write_pixels(l, data, PBPAFMT_LUT8, w, x, y, w, h);
		break;
	case A314PIC_PATH_RGB565:
		expand_rgb565(l->rgb, data, (ULONG)w * h);
		write_pixels(l, l->rgb, PBPAFMT_RGB, (ULONG)w * 3, x, y, w, h);
		break;
	case A314PIC_PATH_RGB24:
		write_pixels(l, data, PBPAFMT_RGB, (ULONG)w * 3, x, y, w, h);
		break;
	default:
		write_pixels(l, data, PBPAFMT_ARGB, (ULONG)w * 4, x, y, w, h);
		break;
	}
}

static ULONG mode_id(const struct PicInfo *info)
{
	ULONG depth = info->path == A314PIC_PATH_PLANAR ? info->depth :
		info->path == A314PIC_PATH_CHUNKY ? 8 : 24;
	int ham = (info->flags & A314PIC_I_HAM) != 0;
	ULONG mode;

	mode = BestModeID(BIDTAG_NominalWidth, info->width,
			  BIDTAG_NominalHeight, info->height,
			  BIDTAG_Depth, depth,
			  ham ? BIDTAG_DIPFMustHave : TAG_IGNORE, DIPF_IS_HAM,
			  TAG_DONE);
	if (ham && mode == INVALID_ID)
	{
		mode = HAM_KEY;
		if (info->width > 400)
			mode |= HIRES_KEY;
		if (info->height > 300)
			mode |= LORESLACE_KEY;
	}
	return mode;
}

/* Fills the new object. Returns 0 or what IoErr() is to say. */
static LONG load(Object *object, struct TagItem *tags)
{
	struct Loader *l;
	struct PicSink sink;
	CONST_STRPTR name;
	BPTR file = 0;
	LONG error = 0;
	ULONG mode;

	if (GetTagData(DTA_SourceType, DTST_FILE, tags) != DTST_FILE)
		return ERROR_OBJECT_WRONG_TYPE;

	l = AllocVec(sizeof(*l), MEMF_ANY | MEMF_CLEAR);
	if (!l)
		return ERROR_NO_FREE_STORE;
	l->object = object;
	name = (CONST_STRPTR)GetTagData(DTA_Name, 0, tags);
	GetDTAttrs(object, DTA_Handle, &file, PDTA_BitMapHeader, &l->header,
		   TAG_DONE);
	l->engine = pic_engine_create();

	if (!file || !l->header)
		error = ERROR_OBJECT_WRONG_TYPE;
	else if (!l->engine)
		error = ERROR_NO_FREE_STORE;

	if (!error)
	{
		LONG result;

		sink.ctx = l;
		sink.info = sink_info;
		sink.palette = sink_palette;
		sink.pixels = sink_pixels;
		sink.durations = 0;

		pic_engine_target(l->engine,
				  (struct Screen *)GetTagData(PDTA_Screen, 0,
							      tags),
				  SuperClassBase->lib_Version, 0);
		result = pic_engine_load(l->engine, file, name, &sink, 0);
		if (!result && l->failed)
			result = PICERR_REJECTED;
		pic_report_error(l->engine, result);
		error = pic_dos_error(result);
	}

	if (!error)
	{
		if (name)
			SetDTAttrs(object, 0, 0,
				   DTA_ObjName, FilePart((STRPTR)name),
				   TAG_DONE);
		SetDTAttrs(object, 0, 0,
			   DTA_NominalHoriz, l->info.width,
			   DTA_NominalVert, l->info.height,
			   TAG_DONE);
		mode = mode_id(&l->info);
		if (mode != INVALID_ID)
			SetDTAttrs(object, 0, 0, PDTA_ModeID, mode, TAG_DONE);
		if (l->bitmap)
		{
			/* picture.datatype frees it from here on. */
			SetDTAttrs(object, 0, 0, PDTA_BitMap, l->bitmap,
				   TAG_DONE);
			l->bitmap = 0;
		}
	}

	pic_engine_delete(l->engine);
	if (l->bitmap)
		FreeBitMap(l->bitmap);
	if (l->rgb)
		FreeVec(l->rgb);
	FreeVec(l);
	return error;
}

ULONG dispatch(__reg("a0") Class *cl, __reg("a2") Object *object,
	       __reg("a1") Msg msg)
{
	Object *new_object;
	LONG error;

	if (msg->MethodID != OM_NEW)
		return DoSuperMethodA(cl, object, msg);

	new_object = (Object *)DoSuperMethodA(cl, object, msg);
	if (!new_object)
		return 0;
	error = load(new_object, ((struct opSet *)msg)->ops_AttrList);
	if (error)
	{
		CoerceMethod(cl, new_object, OM_DISPOSE);
		SetIoErr(error);
		return 0;
	}
	return (ULONG)new_object;
}
