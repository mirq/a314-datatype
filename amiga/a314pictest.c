/*
 * A314PicTest: loads a picture through the a314pic service, reports what
 * happened and how long it took, and shows it. For testing without the
 * datatypes.
 *
 *   A314PicTest FILE/A,ANIM/S,NOSHOW/S,SAVE/K,SET/M
 *
 * SET takes preference settings such as path=rgb24, depth=5, ham=8, lz4=no
 * (or "path rgb24": ReadArgs() splits at the equals sign).
 * SAVE writes an ILBM for planar pictures, a PPM otherwise.
 * ANIM plays an animation, fetching each frame as it is shown.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/libraries.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <graphics/gfxbase.h>
#include <graphics/modeid.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>

#include <string.h>

#include "cgx.h"
#include "endian.h"
#include "engine.h"
#include "timing.h"

struct GfxBase *GfxBase;
struct IntuitionBase *IntuitionBase;

static const char version_tag[] = "$VER: A314PicTest 1.0 (30.11.2026)";

struct Picture
{
	struct PicInfo info;
	struct BitMap *bitmap;		/* planar */
	UBYTE *pixels;			/* chunky, RGB or ARGB */
	ULONG bytes_per_pixel;
	ULONG colors[256 * 3 + 2];	/* LoadRGB32() table */
	UWORD *durations;
	ULONG received;
};

static int sink_info(void *ctx, const struct PicInfo *info)
{
	struct Picture *p = ctx;

	p->info = *info;
	if (info->nframes > 1)
	{
		p->durations = AllocVec(info->nframes * sizeof(UWORD),
					MEMF_ANY | MEMF_CLEAR);
		if (!p->durations)
			return 1;
	}
	if (info->path == A314PIC_PATH_PLANAR)
	{
		p->bitmap = AllocBitMap(info->width, info->height,
					info->depth, BMF_CLEAR, 0);
		return !p->bitmap;
	}
	p->bytes_per_pixel =
		info->path == A314PIC_PATH_CHUNKY ? 1 :
		info->path == A314PIC_PATH_ARGB ? 4 : 3;
	p->pixels = AllocVec(info->width * info->height * p->bytes_per_pixel,
			     MEMF_ANY | MEMF_CLEAR);
	return !p->pixels;
}

static void sink_palette(void *ctx, UWORD first, UWORD count, const UBYTE *rgb)
{
	struct Picture *p = ctx;
	ULONG i;

	for (i = 0; i < (ULONG)count * 3; i++)
		p->colors[1 + (ULONG)first * 3 + i] = rgb[i] * 0x01010101UL;
}

static void sink_pixels(void *ctx, UWORD x, UWORD y, UWORD w, UWORD h,
			UBYTE plane, const UBYTE *data)
{
	struct Picture *p = ctx;
	ULONG row = p->info.width * p->bytes_per_pixel;
	ULONG n = (ULONG)w * p->bytes_per_pixel;
	UBYTE *dst;

	if (p->info.path == A314PIC_PATH_PLANAR)
	{
		p->received += (ULONG)(w >> 3) * h;
		pic_planar_to_bitmap(p->bitmap, x, y, w, h, plane, data);
		return;
	}
	dst = p->pixels + (ULONG)y * row + (ULONG)x * p->bytes_per_pixel;
	while (h--)
	{
		if (p->info.path == A314PIC_PATH_RGB565)
		{
			ULONG i;

			for (i = 0; i < w; i++, data += 2)
			{
				UWORD v = GET_BE16(data);
				UBYTE r = v >> 11, g = (v >> 5) & 63;
				UBYTE b = v & 31;

				dst[i * 3] = (r << 3) | (r >> 2);
				dst[i * 3 + 1] = (g << 2) | (g >> 4);
				dst[i * 3 + 2] = (b << 3) | (b >> 2);
			}
			p->received += (ULONG)w * 2;
		}
		else
		{
			CopyMem((APTR)data, dst, n);
			data += n;
			p->received += n;
		}
		dst += row;
	}
}

static void sink_durations(void *ctx, UWORD first, UWORD count,
			   const UBYTE *ms)
{
	struct Picture *p = ctx;
	UWORD i;

	if (p->durations)
		for (i = 0; i < count; i++)
			p->durations[first + i] = GET_BE16(ms + 2 * i);
}

/* Fiftieths of a second since an arbitrary moment. */
static ULONG ticks(void)
{
	struct DateStamp now;

	DateStamp(&now);
	return ((ULONG)now.ds_Days * 1440 + now.ds_Minute) *
		(60 * TICKS_PER_SECOND) + now.ds_Tick;
}

/* --- Saving ------------------------------------------------------------- */

static int write_long(BPTR file, ULONG value)
{
	UBYTE b[4];

	PUT_BE32(b, value);
	return Write(file, b, 4) == 4;
}

static int write_chunk_header(BPTR file, const char *id, ULONG length)
{
	return Write(file, (APTR)id, 4) == 4 && write_long(file, length);
}

static int save_ilbm(BPTR file, struct Picture *p)
{
	const struct PicInfo *i = &p->info;
	ULONG cmap = (ULONG)i->ncolors * 3;
	ULONG body = i->row_bytes * i->height * i->depth;
	ULONG camg = (i->flags & A314PIC_I_HAM) ? 0x800 : 0;
	UBYTE bmhd[20];
	ULONG n, y;
	UBYTE plane;

	if (i->width > 640)
		camg |= 0x8000;
	if (i->height > 400)
		camg |= 0x4;

	memset(bmhd, 0, sizeof(bmhd));
	PUT_BE16(bmhd, i->width);
	PUT_BE16(bmhd + 2, i->height);
	bmhd[8] = i->depth;
	if (i->transparent != A314PIC_NO_TRANSPARENT)
	{
		bmhd[9] = 2;
		PUT_BE16(bmhd + 12, i->transparent);
	}
	bmhd[14] = bmhd[15] = 1;
	PUT_BE16(bmhd + 16, i->width);
	PUT_BE16(bmhd + 18, i->height);

	if (!write_chunk_header(file, "FORM", 4 + 28 + 12 + 8 +
				((cmap + 1) & ~1UL) + 8 + body) ||
	    Write(file, "ILBM", 4) != 4 ||
	    !write_chunk_header(file, "BMHD", 20) ||
	    Write(file, bmhd, 20) != 20 ||
	    !write_chunk_header(file, "CAMG", 4) || !write_long(file, camg) ||
	    !write_chunk_header(file, "CMAP", cmap))
		return 0;
	for (n = 0; n < cmap + (cmap & 1); n++)
	{
		UBYTE c = n < cmap ? p->colors[1 + n] >> 24 : 0;

		if (FPutC(file, c) < 0)
			return 0;
	}
	Flush(file);
	if (!write_chunk_header(file, "BODY", body))
		return 0;
	for (y = 0; y < i->height; y++)
		for (plane = 0; plane < i->depth; plane++)
			if (FWrite(file, p->bitmap->Planes[plane] +
				   y * p->bitmap->BytesPerRow,
				   i->row_bytes, 1) != 1)
				return 0;
	return 1;
}

static int save_ppm(BPTR file, struct Picture *p)
{
	const struct PicInfo *i = &p->info;
	LONG args[2];
	ULONG n, count = i->width * i->height;
	const UBYTE *src = p->pixels;

	args[0] = i->width;
	args[1] = i->height;
	VFPrintf(file, "P6\n%ld %ld\n255\n", args);
	for (n = 0; n < count; n++, src += p->bytes_per_pixel)
	{
		const UBYTE *rgb = src;
		UBYTE c[3];
		int k;

		if (i->path == A314PIC_PATH_CHUNKY)
		{
			for (k = 0; k < 3; k++)
				c[k] = p->colors[1 + *src * 3 + k] >> 24;
			rgb = c;
		}
		else if (i->path == A314PIC_PATH_ARGB)
			rgb = src + 1;
		if (FWrite(file, (APTR)rgb, 3, 1) != 1)
			return 0;
	}
	return 1;
}

static void save(struct Picture *p, CONST_STRPTR name)
{
	BPTR file = Open((STRPTR)name, MODE_NEWFILE);
	int ok = 0;

	if (file)
	{
		ok = p->bitmap ? save_ilbm(file, p) : save_ppm(file, p);
		if (!Close(file))
			ok = 0;
	}
	if (ok)
		Printf("Saved %s\n", (LONG)name);
	else
		Printf("Cannot save %s\n", (LONG)name);
}

/* --- Showing ------------------------------------------------------------ */

struct Display
{
	struct Screen *screen;
	struct Window *window;
	struct Library *cgx;
};

static void close_view(struct Display *v)
{
	if (v->window)
		CloseWindow(v->window);
	if (v->screen)
		CloseScreen(v->screen);
	if (v->cgx)
		CloseLibrary(v->cgx);
}

static int open_view(struct Display *v, struct Picture *p)
{
	const struct PicInfo *i = &p->info;
	int deep = i->path >= A314PIC_PATH_RGB565;
	ULONG depth = deep ? 24 :
		i->path == A314PIC_PATH_CHUNKY ? 8 : i->depth;
	ULONG width = i->width < 320 ? 320 : i->width;
	ULONG height = i->height < 200 ? 200 : i->height;
	int ham = (i->flags & A314PIC_I_HAM) != 0;
	ULONG mode;

	memset(v, 0, sizeof(*v));
	if (deep)
	{
		v->cgx = OpenLibrary(CGX_NAME, 40);
		if (!v->cgx)
		{
			PutStr("Showing truecolour needs "
			       "cybergraphics.library\n");
			return 0;
		}
	}
	mode = BestModeID(BIDTAG_NominalWidth, width > 640 ? 640 : width,
			  BIDTAG_NominalHeight, height > 512 ? 512 : height,
			  BIDTAG_Depth, depth,
			  ham ? BIDTAG_DIPFMustHave : TAG_IGNORE, DIPF_IS_HAM,
			  TAG_DONE);
	if (mode == INVALID_ID)
	{
		PutStr("No screen mode for this picture\n");
		close_view(v);
		return 0;
	}
	v->screen = OpenScreenTags(0,
		SA_DisplayID, mode,
		SA_Width, width,
		SA_Height, height,
		SA_Depth, depth,
		SA_AutoScroll, TRUE,
		SA_Overscan, OSCAN_TEXT,
		SA_Quiet, TRUE,
		SA_ShowTitle, FALSE,
		TAG_DONE);
	if (v->screen)
		v->window = OpenWindowTags(0,
			WA_CustomScreen, v->screen,
			WA_Left, 0, WA_Top, 0,
			WA_Width, v->screen->Width,
			WA_Height, v->screen->Height,
			WA_Backdrop, TRUE, WA_Borderless, TRUE,
			WA_Activate, TRUE, WA_RMBTrap, TRUE,
			WA_IDCMP, IDCMP_MOUSEBUTTONS | IDCMP_VANILLAKEY,
			TAG_DONE);
	if (!v->window)
	{
		PutStr("Cannot open a screen\n");
		close_view(v);
		return 0;
	}
	if (!deep)
	{
		p->colors[0] = (ULONG)i->ncolors << 16;
		p->colors[1 + (ULONG)i->ncolors * 3] = 0;
		LoadRGB32(&v->screen->ViewPort, p->colors);
	}
	return 1;
}

static void draw(struct Display *v, struct Picture *p)
{
	struct RastPort *rp = v->window->RPort;
	const struct PicInfo *i = &p->info;

	if (p->bitmap)
		BltBitMapRastPort(p->bitmap, 0, 0, rp, 0, 0, i->width,
				  i->height, 0xc0);
	else if (i->path == A314PIC_PATH_CHUNKY)
		WriteChunkyPixels(rp, 0, 0, i->width - 1, i->height - 1,
				  p->pixels, i->width);
	else
		__WritePixelArray(v->cgx, p->pixels, 0, 0,
				  i->width * p->bytes_per_pixel, rp, 0, 0,
				  i->width, i->height,
				  p->bytes_per_pixel == 4 ?
					RECTFMT_ARGB : RECTFMT_RGB);
}

/* A click, a key or Ctrl-C. */
static int stop_wanted(struct Display *v)
{
	struct IntuiMessage *msg;
	int stop = (SetSignal(0, 0) & SIGBREAKF_CTRL_C) != 0;

	while ((msg = (struct IntuiMessage *)GetMsg(v->window->UserPort)))
	{
		if (msg->Class == IDCMP_VANILLAKEY ||
		    msg->Code == SELECTDOWN)
			stop = 1;
		ReplyMsg((struct Message *)msg);
	}
	return stop;
}

static void play(struct PicEngine *e, struct Picture *p, struct PicSink *sink,
		 int show)
{
	struct Display v;
	ULONG frame = 0, previous = A314PIC_NO_FRAME, shown = 0;
	ULONG start;
	LONG args[2];

	if (show && !open_view(&v, p))
		show = 0;
	start = ticks();
	for (;;)
	{
		ULONG ms = 0, begun = ticks(), wait;
		LONG error = pic_get_frame(&e->session, frame, previous, sink,
					   &ms);

		if (error)
		{
			Printf("Frame %ld: %s\n", frame,
			       (LONG)pic_error_string(error));
			break;
		}
		shown++;
		if (show)
		{
			WaitTOF();
			draw(&v, p);
			wait = ms / 20;
			if (ticks() - begun < wait)
				Delay(wait - (ticks() - begun));
			if (stop_wanted(&v))
				break;
		}
		else if (shown >= p->info.nframes)
			break;
		previous = frame;
		frame = (frame + 1) % p->info.nframes;
	}
	args[0] = shown;
	args[1] = (ticks() - start) * 20;
	VPrintf("%ld frames in %ld ms\n", args);
	if (show)
		close_view(&v);
}

static void report(struct PicEngine *e, struct Picture *p, ULONG ms)
{
	static const char *const paths[] =
		{ "?", "planar", "chunky", "RGB565", "RGB24", "ARGB" };
	const struct PicInfo *i = &p->info;

	Printf("Original %ld x %ld, ", i->original_width,
	       i->original_height);
	Printf("delivered %ld x %ld\n", i->width, i->height);
	Printf("Path %s, depth %ld, ", (LONG)paths[i->path], (LONG)i->depth);
	Printf("%ld colours, %ld frame(s)\n", (LONG)i->ncolors, i->nframes);
	Printf("Staging %ld bytes of A314 memory, LZ4 %s, bands %s\n",
	       e->staging_size, (LONG)(!e->session.raw ? "off" :
	       e->session.linked ? "linked" : "offered"),
	       (LONG)(e->session.polled ? "polled" : "by message"));
	Printf("File %s\n", (LONG)(e->from_pi ?
	       "read by the Pi" : "sent from the Amiga"));
	Printf("%ld ms, %ld pixel bytes\n", ms, p->received);
}

int main(void)
{
	static const char template[] = "FILE/A,ANIM/S,NOSHOW/S,SAVE/K,SET/M";
	LONG args[5];
	struct RDArgs *rdargs = 0;
	struct PicEngine *e = 0;
	struct Picture *p = 0;
	struct Library *picture_dt = 0;
	struct PicSink sink;
	BPTR file = 0;
	int rc = RETURN_FAIL;
	ULONG start;
	LONG error;
	char **set;

	memset(args, 0, sizeof(args));
	GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 40);
	IntuitionBase = (struct IntuitionBase *)
		OpenLibrary("intuition.library", 39);
	if (!GfxBase || !IntuitionBase)
	{
		PutStr("AmigaOS 3.1 or later is needed\n");
		goto done;
	}
	rdargs = ReadArgs(template, args, 0);
	if (!rdargs)
	{
		PrintFault(IoErr(), "A314PicTest");
		goto done;
	}
	e = pic_engine_create();
	p = AllocVec(sizeof(*p), MEMF_ANY | MEMF_CLEAR);
	if (!e || !p)
	{
		PutStr("Out of memory\n");
		goto done;
	}
	for (set = (char **)args[4]; set && *set; set++)
	{
		char *key = *set;
		int ok;

		if (strchr(key, '='))
			ok = !pic_parse_prefs(&e->prefs, key, strlen(key));
		else
			ok = set[1] && pic_set_pref(&e->prefs, key, *++set);
		if (!ok)
		{
			Printf("Unknown setting: %s\n", (LONG)key);
			goto done;
		}
	}
	file = Open((STRPTR)args[0], MODE_OLDFILE);
	if (!file)
	{
		PrintFault(IoErr(), (STRPTR)args[0]);
		goto done;
	}

	picture_dt = OpenLibrary("datatypes/picture.datatype", 39);
	pic_engine_target(e, 0,
			  picture_dt ? picture_dt->lib_Version : 40,
			  args[1] != 0);

	sink.ctx = p;
	sink.info = sink_info;
	sink.palette = sink_palette;
	sink.pixels = sink_pixels;
	sink.durations = sink_durations;

	start = ticks();
	error = pic_engine_load(e, file, (CONST_STRPTR)args[0], &sink,
				SIGBREAKF_CTRL_C);
	if (error)
	{
		Printf("Failed: %s", (LONG)pic_error_string(error));
		if (error > 0 && e->session.error_text[0])
			Printf(": %s", (LONG)e->session.error_text);
		PutStr("\n");
		pic_report_error(e, error);
		goto done;
	}
	report(e, p, (ticks() - start) * 20);
	rc = RETURN_OK;

	if (args[1])
		play(e, p, &sink, !args[2]);
	else
	{
		if (args[3])
			save(p, (CONST_STRPTR)args[3]);
		if (!args[2])
		{
			struct Display v;

			/* The channel is not needed while looking. */
			pic_engine_delete(e);
			e = 0;
			if (open_view(&v, p))
			{
				draw(&v, p);
				do
					Wait((1UL << v.window->UserPort->
					      mp_SigBit) | SIGBREAKF_CTRL_C);
				while (!stop_wanted(&v));
				close_view(&v);
			}
		}
	}

done:
	pic_engine_delete(e);
	if (p)
	{
		if (p->bitmap)
		{
			WaitBlit();
			FreeBitMap(p->bitmap);
		}
		if (p->pixels)
			FreeVec(p->pixels);
		if (p->durations)
			FreeVec(p->durations);
		FreeVec(p);
	}
	if (file)
		Close(file);
	if (picture_dt)
		CloseLibrary(picture_dt);
	if (rdargs)
		FreeArgs(rdargs);
	if (IntuitionBase)
		CloseLibrary((struct Library *)IntuitionBase);
	if (GfxBase)
		CloseLibrary((struct Library *)GfxBase);
	return rc;
}
