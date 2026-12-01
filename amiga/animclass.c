/*
 * a314anim.datatype: animated GIF and WebP as an animation.datatype subclass.
 *
 * OM_NEW fetches every frame from the Pi into ordinary memory and closes the
 * connection, so playing needs neither the Pi nor A314 memory, and frames can
 * be loaded from whichever process animation.datatype likes. A bitmap exists
 * only while the superclass holds the frame.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <dos/dos.h>
#include <graphics/gfx.h>
#include <graphics/modeid.h>
#include <intuition/classusr.h>
#include <datatypes/datatypes.h>
#include <datatypes/datatypesclass.h>
#include <datatypes/pictureclass.h>
#include <datatypes/animationclass.h>
#include <utility/tagitem.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/utility.h>
#include <proto/datatypes.h>
#include <clib/alib_protos.h>

#include <string.h>

#include "classlib.h"
#include "endian.h"
#include "engine.h"
#include "timing.h"

#ifndef DTA_Repeat
#define DTA_Repeat (DTA_Dummy + 203)
#endif

struct AnimData
{
	struct SignalSemaphore lock;
	ULONG nframes;
	ULONG ticks;
	ULONG width, height, depth;
	ULONG row_bytes;
	ULONG frame_size;	/* all planes of one frame */
	UBYTE **frames;		/* planar, one allocation each */
	struct BitMap **bitmaps;	/* of the frames being held */
	UWORD *refs;
	UWORD *map;		/* frame shown at each tick */
	struct BitMap *key;
};

const char library_name[] = "a314anim.datatype";
const char id_string[] = "a314anim.datatype 40.1 " CLASS_DATE "\r\n";
const char superclass_library[] = "datatypes/animation.datatype";
const char superclass_name[] = ANIMATIONDTCLASS;
const ULONG instance_size = sizeof(struct AnimData);

static const char version_tag[] =
	"$VER: a314anim.datatype 40.1 " CLASS_DATE;

struct Loader
{
	Object *object;
	struct AnimData *data;
	struct PicInfo info;
	UBYTE *canvas;		/* the frame being received */
	UWORD *durations;
	struct ColorRegister *colors;
	ULONG *cregs;
};

static int sink_info(void *ctx, const struct PicInfo *info)
{
	struct Loader *l = ctx;
	struct AnimData *d = l->data;

	l->info = *info;
	d->nframes = info->nframes;
	d->width = info->width;
	d->height = info->height;
	d->depth = info->depth;
	d->row_bytes = info->row_bytes;
	d->frame_size = info->row_bytes * info->height * info->depth;

	l->canvas = AllocVec(d->frame_size, MEMF_ANY | MEMF_CLEAR);
	l->durations = AllocVec(d->nframes * sizeof(UWORD),
				MEMF_ANY | MEMF_CLEAR);
	d->frames = AllocVec(d->nframes * sizeof(UBYTE *),
			     MEMF_ANY | MEMF_CLEAR);
	d->bitmaps = AllocVec(d->nframes * sizeof(struct BitMap *),
			      MEMF_ANY | MEMF_CLEAR);
	d->refs = AllocVec(d->nframes * sizeof(UWORD), MEMF_ANY | MEMF_CLEAR);
	if (!l->canvas || !l->durations || !d->frames || !d->bitmaps ||
	    !d->refs)
		return 1;

	SetDTAttrs(l->object, 0, 0, ADTA_NumColors, info->ncolors, TAG_DONE);
	GetDTAttrs(l->object, ADTA_ColorRegisters, &l->colors,
		   ADTA_CRegs, &l->cregs, TAG_DONE);
	return !l->colors || !l->cregs;
}

static void sink_palette(void *ctx, UWORD first, UWORD count, const UBYTE *rgb)
{
	struct Loader *l = ctx;
	UWORD i;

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

static void sink_pixels(void *ctx, UWORD x, UWORD y, UWORD w, UWORD h,
			UBYTE plane, const UBYTE *data)
{
	struct Loader *l = ctx;
	struct AnimData *d = l->data;
	ULONG n = w >> 3;
	UBYTE *dst = l->canvas +
		(plane * d->height + y) * d->row_bytes + (x >> 3);

	while (h--)
	{
		CopyMem((APTR)data, dst, n);
		data += n;
		dst += d->row_bytes;
	}
}

static void sink_durations(void *ctx, UWORD first, UWORD count,
			   const UBYTE *ms)
{
	struct Loader *l = ctx;
	UWORD i;

	for (i = 0; i < count; i++)
		l->durations[first + i] = GET_BE16(ms + 2 * i);
}

static struct BitMap *make_bitmap(const struct AnimData *d, ULONG frame)
{
	struct BitMap *bm = AllocBitMap(d->width, d->height, d->depth,
					BMF_CLEAR, 0);
	UBYTE plane;

	if (bm)
	{
		const UBYTE *data = d->frames[frame];

		for (plane = 0; plane < d->depth; plane++)
		{
			pic_planar_to_bitmap(bm, 0, 0, d->row_bytes * 8,
					     d->height, plane, data);
			data += d->row_bytes * d->height;
		}
	}
	return bm;
}

/* Fetches all frames over the open session. */
static LONG fetch_frames(struct Loader *l, struct PicEngine *engine,
			 struct PicSink *sink)
{
	struct AnimData *d = l->data;
	ULONG frame;

	for (frame = 0; frame < d->nframes; frame++)
	{
		LONG error = pic_get_frame(&engine->session, frame,
					   frame ? frame - 1 :
						   A314PIC_NO_FRAME,
					   sink, 0);

		if (error)
			return error;
		d->frames[frame] = AllocVec(d->frame_size, MEMF_ANY);
		if (!d->frames[frame])
		{
			engine->session.error = PICERR_NO_MEMORY;
			return PICERR_NO_MEMORY;
		}
		CopyMem(l->canvas, d->frames[frame], d->frame_size);
	}
	return 0;
}

/* Turns the durations into ticks. */
static LONG make_timing(struct Loader *l, UWORD *fps)
{
	struct AnimData *d = l->data;
	ULONG ticks;

	if (d->nframes > PIC_MAX_TICKS)
		return PICERR_PROTOCOL;
	*fps = pic_timing_rate(l->durations, d->nframes);
	ticks = pic_timing_map(l->durations, d->nframes, *fps, 0);
	d->map = AllocVec(ticks * sizeof(UWORD), MEMF_ANY);
	if (!d->map)
		return PICERR_NO_MEMORY;
	pic_timing_map(l->durations, d->nframes, *fps, d->map);
	d->ticks = ticks;
	return 0;
}

static LONG load(Object *object, struct AnimData *d, struct TagItem *tags)
{
	struct Loader *l;
	struct PicEngine *engine;
	struct PicSink sink;
	struct BitMapHeader *header = 0;
	CONST_STRPTR name;
	BPTR file = 0;
	UWORD fps = 1;
	ULONG mode;
	LONG result;

	if (GetTagData(DTA_SourceType, DTST_FILE, tags) != DTST_FILE)
		return ERROR_OBJECT_WRONG_TYPE;
	name = (CONST_STRPTR)GetTagData(DTA_Name, 0, tags);
	GetDTAttrs(object, DTA_Handle, &file, TAG_DONE);
	if (!file)
		return ERROR_OBJECT_WRONG_TYPE;

	l = AllocVec(sizeof(*l), MEMF_ANY | MEMF_CLEAR);
	engine = pic_engine_create();
	if (!l || !engine)
	{
		if (l)
			FreeVec(l);
		pic_engine_delete(engine);
		return ERROR_NO_FREE_STORE;
	}
	l->object = object;
	l->data = d;

	sink.ctx = l;
	sink.info = sink_info;
	sink.palette = sink_palette;
	sink.pixels = sink_pixels;
	sink.durations = sink_durations;

	pic_engine_target(engine,
			  (struct Screen *)GetTagData(ADTA_Screen, 0, tags),
			  0, 1);
	result = pic_engine_load(engine, file, name, &sink, 0);
	if (!result)
		result = fetch_frames(l, engine, &sink);
	pic_report_error(engine, result);
	/* The Pi is not needed any more. */
	pic_engine_delete(engine);

	if (!result)
		result = make_timing(l, &fps);
	if (!result)
	{
		d->key = make_bitmap(d, 0);
		if (!d->key)
			result = PICERR_NO_MEMORY;
	}

	if (!result)
	{
		mode = BestModeID(BIDTAG_NominalWidth, d->width,
				  BIDTAG_NominalHeight, d->height,
				  BIDTAG_Depth, d->depth,
				  TAG_DONE);
		GetDTAttrs(object, PDTA_BitMapHeader, &header, TAG_DONE);
		if (header)
		{
			header->bmh_Width = d->width;
			header->bmh_Height = d->height;
			header->bmh_PageWidth = d->width;
			header->bmh_PageHeight = d->height;
			header->bmh_Depth = d->depth;
			header->bmh_XAspect = 1;
			header->bmh_YAspect = 1;
		}
		if (name)
			SetDTAttrs(object, 0, 0,
				   DTA_ObjName, FilePart((STRPTR)name),
				   TAG_DONE);
		if (mode != INVALID_ID)
			SetDTAttrs(object, 0, 0, ADTA_ModeID, mode, TAG_DONE);
		SetDTAttrs(object, 0, 0,
			   DTA_NominalHoriz, d->width,
			   DTA_NominalVert, d->height,
			   ADTA_Width, d->width,
			   ADTA_Height, d->height,
			   ADTA_Depth, d->depth,
			   ADTA_Frames, d->ticks,
			   ADTA_FramesPerSecond, fps,
			   ADTA_KeyFrame, d->key,
			   DTA_Repeat, TRUE,
			   TAG_DONE);
	}

	if (l->canvas)
		FreeVec(l->canvas);
	if (l->durations)
		FreeVec(l->durations);
	FreeVec(l);
	return pic_dos_error(result);
}

static ULONG load_frame(struct AnimData *d, struct adtFrame *msg)
{
	ULONG tick = msg->alf_TimeStamp;
	struct BitMap *bm;
	ULONG frame;

	if (!d->ticks)
		return 0;
	if (tick >= d->ticks)
		tick = d->ticks - 1;
	frame = d->map[tick];

	ObtainSemaphore(&d->lock);
	if (!d->bitmaps[frame])
		d->bitmaps[frame] = make_bitmap(d, frame);
	bm = d->bitmaps[frame];
	if (bm)
		d->refs[frame]++;
	ReleaseSemaphore(&d->lock);

	msg->alf_Frame = tick;
	msg->alf_Duration = 1;
	msg->alf_BitMap = bm;
	msg->alf_CMap = 0;
	msg->alf_Sample = 0;
	msg->alf_SampleLength = 0;
	msg->alf_Period = 0;
	msg->alf_UserData = bm ? (APTR)(frame + 1) : 0;
	if (!bm)
		SetIoErr(ERROR_NO_FREE_STORE);
	return bm != 0;
}

static void unload_frame(struct AnimData *d, struct adtFrame *msg)
{
	ULONG held = (ULONG)msg->alf_UserData;

	if (!held || held > d->nframes)
		return;
	held--;
	ObtainSemaphore(&d->lock);
	if (d->refs[held] && !--d->refs[held])
	{
		WaitBlit();
		FreeBitMap(d->bitmaps[held]);
		d->bitmaps[held] = 0;
	}
	ReleaseSemaphore(&d->lock);
	msg->alf_UserData = 0;
	msg->alf_BitMap = 0;
}

static void free_data(const struct AnimData *d)
{
	ULONG i;

	WaitBlit();
	for (i = 0; i < d->nframes; i++)
	{
		if (d->bitmaps && d->bitmaps[i])
			FreeBitMap(d->bitmaps[i]);
		if (d->frames && d->frames[i])
			FreeVec(d->frames[i]);
	}
	if (d->key)
		FreeBitMap(d->key);
	if (d->frames)
		FreeVec(d->frames);
	if (d->bitmaps)
		FreeVec(d->bitmaps);
	if (d->refs)
		FreeVec(d->refs);
	if (d->map)
		FreeVec(d->map);
}

ULONG dispatch(__reg("a0") Class *cl, __reg("a2") Object *object,
	       __reg("a1") Msg msg)
{
	struct AnimData *d;

	switch (msg->MethodID)
	{
	case OM_NEW:
	{
		Object *new_object = (Object *)DoSuperMethodA(cl, object, msg);
		LONG error;

		if (!new_object)
			return 0;
		d = INST_DATA(cl, new_object);
		InitSemaphore(&d->lock);
		error = load(new_object, d,
			     ((struct opSet *)msg)->ops_AttrList);
		if (error)
		{
			CoerceMethod(cl, new_object, OM_DISPOSE);
			SetIoErr(error);
			return 0;
		}
		return (ULONG)new_object;
	}

	case OM_DISPOSE:
	{
		/*
		 * The superclass stops playing and unloads frames, then frees
		 * the object: keep the pointers for what is left.
		 */
		struct AnimData copy;
		ULONG result;

		d = INST_DATA(cl, object);
		copy = *d;
		result = DoSuperMethodA(cl, object, msg);
		free_data(&copy);
		return result;
	}

	case ADTM_LOADFRAME:
		return load_frame(INST_DATA(cl, object),
				  (struct adtFrame *)msg);

	case ADTM_UNLOADFRAME:
		unload_frame(INST_DATA(cl, object), (struct adtFrame *)msg);
		return 1;

	default:
		return DoSuperMethodA(cl, object, msg);
	}
}
