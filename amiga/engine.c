#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/var.h>
#include <graphics/gfxbase.h>
#include <graphics/view.h>
#include <intuition/screens.h>
#include <datatypes/datatypes.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>

#include <string.h>

#include "engine.h"
#include "cgx.h"

#define PREFS_SIZE 2048
#define PATH_SIZE 256
/* Largest band after decompression; also the size of that buffer. */
#define RAW_SIZE 16384UL
/* For linked LZ4 blocks: a rectangle in parts, and room behind the history. */
#define PACK_SIZE 16384UL
#define WINDOW_SIZE (A314PIC_HISTORY + 8 * PACK_SIZE)

void pic_load_prefs(struct PicPrefs *prefs)
{
	struct Process *me = (struct Process *)FindTask(0);
	APTR window = me->pr_WindowPtr;
	char *text;
	BPTR file;

	pic_default_prefs(prefs);
	text = AllocVec(PREFS_SIZE, MEMF_ANY);
	if (!text)
		return;
	/* No "insert volume ENV:" requester. */
	me->pr_WindowPtr = (APTR)-1;
	file = Open(PIC_PREFS_FILE, MODE_OLDFILE);
	if (file)
	{
		LONG length = Read(file, text, PREFS_SIZE);

		if (length > 0)
			pic_parse_prefs(prefs, text, length);
		Close(file);
	}
	me->pr_WindowPtr = window;
	FreeVec(text);
}

struct PicEngine *pic_engine_create(void)
{
	struct PicEngine *e = AllocVec(sizeof(*e), MEMF_ANY | MEMF_CLEAR);

	if (e)
		pic_load_prefs(&e->prefs);
	return e;
}

static void read_palette(struct PicEngine *e, struct ColorMap *map,
			 ULONG ncolors)
{
	ULONG rgb[3];
	ULONG i;

	for (i = 0; i < ncolors; i++)
	{
		GetRGB32(map, i, 1, rgb);
		e->colors[i * 3] = rgb[0] >> 24;
		e->colors[i * 3 + 1] = rgb[1] >> 24;
		e->colors[i * 3 + 2] = rgb[2] >> 24;
	}
	e->target.palette = e->colors;
	e->target.ncolors = ncolors;
}

void pic_engine_target(struct PicEngine *e, struct Screen *screen,
		       UWORD picture_version, int animation)
{
	struct PicTarget *t = &e->target;
	struct Screen *locked = 0;

	memset(t, 0, sizeof(*t));
	t->picture_version = picture_version;
	t->animation = animation;
	t->aga = (GfxBase->ChipRevBits0 & GFXF_AA_ALICE) != 0;
	t->screen_depth = t->aga ? 8 : 5;
	t->chip_free = AvailMem(MEMF_CHIP | MEMF_LARGEST);
	t->fast_free = AvailMem(MEMF_FAST | MEMF_LARGEST);

	if (!screen)
		screen = locked = LockPubScreen(0);
	if (screen)
	{
		struct BitMap *bm = screen->RastPort.BitMap;
		ULONG depth = GetBitMapAttr(bm, BMA_DEPTH);

		t->screen_depth = depth > 32 ? 32 : depth;
		t->rtg = pic_bitmap_is_rtg(bm);
		/*
		 * HAM and half-brite screens show other colours than the
		 * colour map lists: do not lock to those.
		 */
		if (depth <= 8 && screen->ViewPort.ColorMap &&
		    !(GetVPModeID(&screen->ViewPort) & (0x800UL | 0x80UL)))
			read_palette(e, screen->ViewPort.ColorMap,
				     1UL << depth);
	}
	if (locked)
		UnlockPubScreen(0, locked);
}

static LONG upload_read(void *ctx, void *dst, ULONG length)
{
	struct PicEngine *e = ctx;

	return Read(e->file, dst, length);
}

/* The size of the open file, 0 if the file system cannot tell. */
static ULONG file_size(BPTR file)
{
	struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, 0);
	ULONG size = 0;

	if (fib)
	{
		if (ExamineFH(file, fib))
			size = fib->fib_Size;
		FreeDosObject(DOS_FIB, fib);
	}
	return size;
}

/*
 * "Volume:dir/file" of name. a314fs does not answer ACTION_PARENT_FH, so this
 * goes through a lock on the name rather than NameFromFH().
 */
static int full_name(CONST_STRPTR name, char *buffer)
{
	int ok = 0;
	BPTR lock;

	if (!name)
		return 0;
	lock = Lock((STRPTR)name, SHARED_LOCK);
	if (lock)
	{
		ok = NameFromLock(lock, buffer, PATH_SIZE);
		UnLock(lock);
	}
	return ok;
}

static LONG send_file(struct PicEngine *e, CONST_STRPTR name)
{
	struct PicSession *s = &e->session;
	ULONG size = file_size(e->file);

	if (e->prefs.pi_path && size)
	{
		char *path = AllocVec(PATH_SIZE, MEMF_ANY);

		if (path)
		{
			LONG result = 1;

			if (full_name(name, path))
				result = pic_open_path(s, path, size);
			FreeVec(path);
			if (s->error)
				return s->error;
			if (result == 0)
			{
				e->from_pi = 1;
				return 0;
			}
		}
	}
	if (Seek(e->file, 0, OFFSET_BEGINNING) < 0)
		return PICERR_FILE;
	return pic_upload(s, size);
}

LONG pic_engine_load(struct PicEngine *e, BPTR file, CONST_STRPTR name,
		     struct PicSink *sink, ULONG break_mask)
{
	struct PicSession *s = &e->session;
	const UBYTE *locked;
	LONG error = 0;

	e->file = file;
	locked = pic_make_params(&e->params, &e->prefs, &e->target);

	e->link = pic_link_open(e->prefs.hello_timeout, break_mask, &error);
	if (!e->link)
		return error;
	error = pic_link_alloc_staging(e->link,
				       (ULONG)e->prefs.staging_kb * 1024);
	if (error)
		return error;
	pic_link_attach(e->link, s);
	if (!e->prefs.polled)
		s->io.stage_peek = 0;
	e->staging_size = s->staging_size;

	s->bounce = AllocVec(s->staging_size / 2, MEMF_ANY);
	if (!s->bounce)
		return PICERR_NO_MEMORY;
	if (e->prefs.lz4)
	{
		s->pack = e->prefs.linked ? AllocVec(PACK_SIZE, MEMF_ANY) : 0;
		s->raw = s->pack ? AllocVec(WINDOW_SIZE, MEMF_ANY) : 0;
		if (s->raw)
		{
			s->pack_size = PACK_SIZE;
			s->raw_size = WINDOW_SIZE;
		}
		else
		{
			/* Short of memory: single bands only. */
			if (s->pack)
				FreeVec(s->pack);
			s->pack = 0;
			s->raw = AllocVec(RAW_SIZE, MEMF_ANY);
			s->raw_size = s->raw ? RAW_SIZE : 0;
		}
	}

	if (pic_hello(s))
		return s->error;
	/* The service has started; decoding may take longer than that did. */
	pic_link_set_timeout(e->link, e->prefs.timeout);

	s->io.file_read = upload_read;
	s->io.file_ctx = e;
	error = send_file(e, name);
	if (error)
	{
		if (!s->error)
			s->error = error;
		return error;
	}
	return pic_decode(s, &e->params, locked, sink);
}

void pic_engine_delete(struct PicEngine *e)
{
	if (!e)
		return;
	if (e->link)
	{
		int clean = 1;

		if (e->session.error)
		{
			/* Without a working stream there is nothing to ask. */
			clean = e->session.staging_size &&
				pic_abort(&e->session) == 0;
		}
		pic_link_close(e->link, clean);
	}
	if (e->session.bounce)
		FreeVec(e->session.bounce);
	if (e->session.raw)
		FreeVec(e->session.raw);
	if (e->session.pack)
		FreeVec(e->session.pack);
	FreeVec(e);
}

void pic_report_error(const struct PicEngine *e, LONG error)
{
	char text[PIC_TEXT_SIZE + 48];

	if (!error)
		return;
	strcpy(text, pic_error_string(error));
	if (e && error > 0 && e->session.error_text[0])
	{
		strcat(text, ": ");
		strncat(text, e->session.error_text,
			sizeof(text) - strlen(text) - 1);
	}
	SetVar(PIC_ERROR_VAR, text, -1, GVF_GLOBAL_ONLY);
}

LONG pic_dos_error(LONG error)
{
	switch (error)
	{
	case 0:				return 0;
	case A314PIC_ERR_UNSUPPORTED:	return ERROR_OBJECT_WRONG_TYPE;
	case A314PIC_ERR_CORRUPT:	return DTERROR_INVALID_DATA;
	case A314PIC_ERR_NO_MEMORY:
	case A314PIC_ERR_TOO_LARGE:
	case PICERR_NO_MEMORY:
	case PICERR_REJECTED:		return ERROR_NO_FREE_STORE;
	case PICERR_FILE:		return DTERROR_NOT_ENOUGH_DATA;
	case PICERR_BREAK:		return ERROR_BREAK;
	case PICERR_NO_SERVICE:		return ERROR_OBJECT_NOT_FOUND;
	default:			return DTERROR_COULDNT_OPEN;
	}
}

void pic_planar_to_bitmap(struct BitMap *bm, UWORD x, UWORD y, UWORD w,
			  UWORD h, UBYTE plane, const UBYTE *data)
{
	UWORD n = w >> 3;
	UBYTE *dst = bm->Planes[plane] + (ULONG)y * bm->BytesPerRow + (x >> 3);

	while (h--)
	{
		CopyMem((APTR)data, dst, n);
		data += n;
		dst += bm->BytesPerRow;
	}
}
