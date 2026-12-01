/*
 * The comparison code of the animation descriptors (their DTCD chunk): lets an
 * animated GIF or WebP match, so that stills go on to the picture descriptor.
 *
 * datatypes.library calls the first instruction of the file: animationHook()
 * must stay the first function here, and this object first when linking.
 */
#include <exec/types.h>
#include <dos/dos.h>
#include <datatypes/datatypes.h>

#include <proto/dos.h>

#include "animdetect.h"

static LONG hook_read(void *ctx, void *dst, ULONG length);
static BOOL check(struct DTHookContext *context);

BOOL __saveds animationHook(__reg("a0") struct DTHookContext *context)
{
	return check(context);
}

struct DosLibrary *DOSBase;

static LONG hook_read(void *ctx, void *dst, ULONG length)
{
	return Read((BPTR)ctx, dst, length);
}

static BOOL check(struct DTHookContext *context)
{
	BPTR file = context->dthc_FileHandle;
	UBYTE buffer[256];
	struct PicReader reader;
	LONG position;
	BOOL result;

	DOSBase = (struct DosLibrary *)context->dthc_DOSBase;
	if (!file)
		return FALSE;
	position = Seek(file, 0, OFFSET_BEGINNING);
	if (position < 0)
		return FALSE;

	reader.ctx = (void *)file;
	reader.read = hook_read;
	reader.buffer = buffer;
	reader.size = sizeof(buffer);
	reader.have = 0;
	reader.used = 0;
	reader.total = 0;
	result = pic_is_animated(&reader) != 0;

	Seek(file, position, OFFSET_BEGINNING);
	return result;
}
