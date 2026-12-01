/*
 * Loading a picture on the Amiga, shared by the datatypes and the test tool:
 * preferences, the target screen, the file and the session.
 *
 * The program provides SysBase, DOSBase, GfxBase and IntuitionBase.
 */
#ifndef A314PIC_ENGINE_H
#define A314PIC_ENGINE_H

#include <exec/types.h>
#include <dos/dos.h>
#include <graphics/gfx.h>
#include <intuition/screens.h>

#include "link.h"
#include "prefs.h"
#include "session.h"

#define PIC_PREFS_FILE	"ENV:A314Pic.prefs"
#define PIC_ERROR_VAR	"A314Pic.error"

struct PicEngine
{
	struct PicPrefs prefs;
	struct PicLink *link;
	struct PicSession session;
	struct PicTarget target;
	struct A314PicParams params;
	BPTR file;
	ULONG staging_size;
	UBYTE from_pi;		/* the Pi read the file itself */
	UBYTE colors[256 * 3];	/* the screen's palette */
};

/* Defaults, then the preferences file if there is one. */
void pic_load_prefs(struct PicPrefs *prefs);

/* Returns NULL if out of memory. */
struct PicEngine *pic_engine_create(void);

/*
 * Describes the screen (NULL: the default public screen) in engine->target.
 */
void pic_engine_target(struct PicEngine *engine, struct Screen *screen,
		       UWORD picture_version, int animation);

/*
 * Connects, sends the file (name is used to let the Pi read it itself) and
 * decodes into the sink. Returns 0 or an error; either way the engine must be
 * deleted. After success an animation can go on to pic_get_frame().
 */
LONG pic_engine_load(struct PicEngine *engine, BPTR file, CONST_STRPTR name,
		     struct PicSink *sink, ULONG break_mask);

void pic_engine_delete(struct PicEngine *engine);

/*
 * The error in words, also kept in the variable PIC_ERROR_VAR (an empty
 * engine pointer is allowed).
 */
void pic_report_error(const struct PicEngine *engine, LONG error);

/* What a datatype reports through IoErr(). */
LONG pic_dos_error(LONG error);

/* Copies a planar rectangle (x and w multiples of 16) into a bitmap. */
void pic_planar_to_bitmap(struct BitMap *bitmap, UWORD x, UWORD y, UWORD w,
			  UWORD h, UBYTE plane, const UBYTE *data);

#endif /* A314PIC_ENGINE_H */
