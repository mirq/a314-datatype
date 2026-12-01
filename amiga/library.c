/*
 * The library around a datatype class. datatypes.library opens it and asks
 * for the class through its first function, ObtainEngine().
 */
#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/libraries.h>
#include <exec/memory.h>
#include <intuition/classes.h>
#include <dos/dos.h>
#include <graphics/gfxbase.h>

#include <proto/exec.h>
#include <proto/intuition.h>

#include "classlib.h"

struct ExecBase *SysBase;
struct DosLibrary *DOSBase;
struct GfxBase *GfxBase;
struct IntuitionBase *IntuitionBase;
struct Library *UtilityBase;
struct Library *DataTypesBase;
struct Library *SuperClassBase;

struct ClassBase
{
	struct Library lib;
	UWORD pad;
	BPTR seg_list;
	Class *class;
};

static void close_libraries(void)
{
	if (SuperClassBase)
		CloseLibrary(SuperClassBase);
	if (DataTypesBase)
		CloseLibrary(DataTypesBase);
	if (UtilityBase)
		CloseLibrary(UtilityBase);
	if (IntuitionBase)
		CloseLibrary((struct Library *)IntuitionBase);
	if (GfxBase)
		CloseLibrary((struct Library *)GfxBase);
	if (DOSBase)
		CloseLibrary((struct Library *)DOSBase);
}

static int open_libraries(void)
{
	DOSBase = (struct DosLibrary *)OpenLibrary("dos.library", 39);
	GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
	IntuitionBase = (struct IntuitionBase *)
		OpenLibrary("intuition.library", 39);
	UtilityBase = OpenLibrary("utility.library", 39);
	DataTypesBase = OpenLibrary("datatypes.library", 39);
	SuperClassBase = OpenLibrary(superclass_library, 39);
	return DOSBase && GfxBase && IntuitionBase && UtilityBase &&
	       DataTypesBase && SuperClassBase;
}

static void free_base(struct ClassBase *base)
{
	FreeMem((UBYTE *)base - base->lib.lib_NegSize,
		base->lib.lib_NegSize + base->lib.lib_PosSize);
}

static struct Library *init_library(__reg("a6") struct ExecBase *sys_base,
				    __reg("a0") BPTR seg_list,
				    __reg("d0") struct ClassBase *base)
{
	SysBase = sys_base;

	base->seg_list = seg_list;
	base->lib.lib_Node.ln_Type = NT_LIBRARY;
	base->lib.lib_Node.ln_Name = (char *)library_name;
	base->lib.lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
	base->lib.lib_Version = CLASS_VERSION;
	base->lib.lib_Revision = CLASS_REVISION;
	base->lib.lib_IdString = (APTR)id_string;

	if (open_libraries())
	{
		base->class = MakeClass((STRPTR)library_name,
					(STRPTR)superclass_name, 0,
					instance_size, 0);
		if (base->class)
		{
			base->class->cl_Dispatcher.h_Entry =
				(ULONG (*)())dispatch;
			/* datatypes.library closes this when an object dies. */
			base->class->cl_UserData = (ULONG)base;
			AddClass(base->class);
			return &base->lib;
		}
	}
	close_libraries();
	free_base(base);
	return 0;
}

static struct Library *open_library(__reg("a6") struct ClassBase *base)
{
	base->lib.lib_OpenCnt++;
	base->lib.lib_Flags &= ~LIBF_DELEXP;
	return &base->lib;
}

static BPTR expunge_library(__reg("a6") struct ClassBase *base)
{
	BPTR seg_list;

	/* FreeClass() refuses while objects or subclasses remain. */
	if (base->lib.lib_OpenCnt || !base->class)
	{
		base->lib.lib_Flags |= LIBF_DELEXP;
		return 0;
	}
	if (!FreeClass(base->class))
	{
		/* FreeClass() has taken it off the public list. */
		AddClass(base->class);
		base->lib.lib_Flags |= LIBF_DELEXP;
		return 0;
	}
	seg_list = base->seg_list;
	Remove(&base->lib.lib_Node);
	close_libraries();
	free_base(base);
	return seg_list;
}

static BPTR close_library(__reg("a6") struct ClassBase *base)
{
	base->lib.lib_OpenCnt--;
	if (!base->lib.lib_OpenCnt && (base->lib.lib_Flags & LIBF_DELEXP))
		return expunge_library(base);
	return 0;
}

static ULONG reserved(void)
{
	return 0;
}

static Class *obtain_engine(__reg("a6") struct ClassBase *base)
{
	return base->class;
}

static const ULONG vectors[] =
{
	(ULONG)open_library,
	(ULONG)close_library,
	(ULONG)expunge_library,
	(ULONG)reserved,
	(ULONG)obtain_engine,
	(ULONG)-1,
};

const ULONG auto_init_tables[] =
{
	sizeof(struct ClassBase),
	(ULONG)vectors,
	0,
	(ULONG)init_library,
};
