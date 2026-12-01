/*
 * Loads the comparison code of the animation descriptors the way
 * datatypes.library does and calls it for each file named. For vamos.
 */
#include <exec/types.h>
#include <dos/dos.h>
#include <datatypes/datatypes.h>

#include <proto/exec.h>
#include <proto/dos.h>

#include <stdio.h>

typedef BOOL (*Hook)(__reg("a0") struct DTHookContext *);

int main(int argc, char **argv)
{
	BPTR segment;
	Hook hook;
	int i;

	if (argc < 2 || !(segment = LoadSeg(argv[1])))
		return 2;
	hook = (Hook)((UBYTE *)BADDR(segment) + 4);

	for (i = 2; i < argc; i++)
	{
		struct DTHookContext context = { 0 };
		BPTR file = Open(argv[i], MODE_OLDFILE);
		UBYTE c = 0;
		int result;

		if (!file)
			return 3;
		context.dthc_SysBase = (struct Library *)SysBase;
		context.dthc_DOSBase = (struct Library *)DOSBase;
		context.dthc_FileHandle = file;
		/* The position must come back as it was. */
		Seek(file, 3, OFFSET_BEGINNING);
		result = hook(&context) != 0;
		if (Seek(file, 0, OFFSET_CURRENT) != 3 || Read(file, &c, 1) != 1)
			return 4;
		printf("%d\n", result);
		Close(file);
	}
	UnLoadSeg(segment);
	return 0;
}
