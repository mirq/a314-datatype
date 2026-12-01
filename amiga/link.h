/*
 * The a314.device side of struct PicIO: one logical channel to the a314pic
 * service, with time limits, and the staging buffer in A314 memory.
 *
 * A link belongs to the task that opened it: a314.device identifies channels
 * by the task, and replies signal it.
 */
#ifndef A314PIC_LINK_H
#define A314PIC_LINK_H

#include <exec/types.h>

#include "session.h"

struct PicLink;

/*
 * Opens a314.device and connects to the service. timeout is in seconds;
 * break_mask are the signals that interrupt waiting (0 for none). Returns
 * NULL with a PICERR_ code in *error.
 */
struct PicLink *pic_link_open(ULONG timeout, ULONG break_mask, LONG *error);

void pic_link_set_timeout(struct PicLink *link, ULONG timeout);

/*
 * Allocates a staging buffer of about wanted bytes, less if A314 memory is
 * short, waiting up to the time limit for some to become free.
 */
LONG pic_link_alloc_staging(struct PicLink *link, ULONG wanted);

/* Sets up the io and staging fields of a session. */
void pic_link_attach(struct PicLink *link, struct PicSession *session);

/*
 * Closes the channel and frees everything. clean says that the session ended
 * in good order, or that pic_abort() confirmed that the Pi has stopped.
 */
void pic_link_close(struct PicLink *link, int clean);

#endif /* A314PIC_LINK_H */
