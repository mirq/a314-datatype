/*
 * What a datatype class library consists of. library.c provides the library;
 * picclass.c and animclass.c each provide the rest.
 */
#ifndef A314PIC_CLASSLIB_H
#define A314PIC_CLASSLIB_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <intuition/classes.h>

#define CLASS_VERSION	40
#define CLASS_REVISION	1
#define CLASS_DATE	"(30.11.2026)"

extern const char library_name[];	/* also the class name */
extern const char id_string[];
extern const char superclass_library[];	/* "datatypes/....datatype" */
extern const char superclass_name[];
extern const ULONG instance_size;

/* The library of the superclass, opened by library.c. */
extern struct Library *SuperClassBase;

ULONG dispatch(__reg("a0") Class *cl, __reg("a2") Object *object,
	       __reg("a1") Msg msg);

#endif /* A314PIC_CLASSLIB_H */
