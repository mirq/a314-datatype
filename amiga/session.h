/*
 * The Amiga side of the a314pic protocol, free of OS calls: the stream, the
 * staging buffer and the file are reached through struct PicIO, and the
 * picture is delivered through struct PicSink.
 */
#ifndef A314PIC_SESSION_H
#define A314PIC_SESSION_H

#include <exec/types.h>

#include "protocol.h"

/* Local failures are negative; positive codes are A314PIC_ERR_* from the Pi. */
#define PICERR_STREAM		(-1)	/* the a314 stream broke */
#define PICERR_TIMEOUT		(-2)
#define PICERR_PROTOCOL		(-3)	/* the Pi said something nonsensical */
#define PICERR_REJECTED		(-4)	/* the sink could not take the picture */
#define PICERR_FILE		(-5)	/* the file could not be read */
#define PICERR_BREAK		(-6)	/* the user interrupted */
#define PICERR_NO_SERVICE	(-7)	/* could not connect */
#define PICERR_NO_MEMORY	(-8)

#define PIC_TEXT_SIZE 128

struct PicIO
{
	void *ctx;
	/* Sends one stream message. Returns 0, or a PICERR_ code. */
	LONG (*send)(void *ctx, const void *message, ULONG length);
	/*
	 * Receives one message into a longword aligned buffer of
	 * A314PIC_READ_SIZE bytes or more. Returns its length, or a PICERR_
	 * code.
	 */
	LONG (*receive)(void *ctx, void *buffer);
	/* Copy to and from the staging buffer. */
	void (*stage_write)(void *ctx, ULONG offset, const void *src,
			    ULONG length);
	void (*stage_read)(void *ctx, void *dst, ULONG offset, ULONG length);
	/*
	 * Returns bytes read, 0 at the end, negative on failure. Gets
	 * file_ctx rather than ctx.
	 */
	LONG (*file_read)(void *file_ctx, void *dst, ULONG length);
	void *file_ctx;
	/*
	 * For polled bands; both NULL if the staging buffer cannot be watched.
	 * stage_peek reads one byte of it, cheaply. idle is called between
	 * looks, with the number of calls so far in this wait; it returns 0 to
	 * go on, 1 if a message has arrived, or a PICERR_ code.
	 */
	UBYTE (*stage_peek)(void *ctx, ULONG offset);
	LONG (*idle)(void *ctx, ULONG count);
};

struct PicInfo
{
	ULONG original_width, original_height;
	ULONG width, height;
	ULONG row_bytes;
	ULONG nframes;
	ULONG total_ms;
	UWORD ncolors;
	UWORD transparent;
	UBYTE path;
	UBYTE depth;
	UBYTE flags;
	UBYTE planes;		/* depth if planar, else 1 */
};

struct PicSink
{
	void *ctx;
	/* The size is known: allocate. Return non-zero to give up. */
	int (*info)(void *ctx, const struct PicInfo *info);
	/* count colours of R, G, B starting at first */
	void (*palette)(void *ctx, UWORD first, UWORD count,
			const UBYTE *rgb);
	/* A rectangle, rows tightly packed; see A314PicBand. */
	void (*pixels)(void *ctx, UWORD x, UWORD y, UWORD w, UWORD h,
		       UBYTE plane, const UBYTE *data);
	/* count big-endian UWORDs of milliseconds; may be NULL */
	void (*durations)(void *ctx, UWORD first, UWORD count,
			  const UBYTE *ms);
};

struct PicSession
{
	struct PicIO io;
	ULONG staging_address;
	ULONG staging_size;
	ULONG half;
	UBYTE *bounce;		/* half bytes */
	UBYTE *raw;		/* raw_size bytes for LZ4, or NULL */
	ULONG raw_size;
	/*
	 * For rectangles that take several bands, or NULL. With it and a raw
	 * buffer of more than A314PIC_HISTORY, linked LZ4 blocks are offered.
	 */
	UBYTE *pack;
	ULONG pack_size;

	ULONG message[(A314PIC_READ_SIZE + 3) / 4];
	LONG message_length;
	UWORD seq;
	ULONG max_file_size;
	struct PicInfo info;

	UBYTE linked;		/* P_LINKED was offered */
	ULONG pack_fill;	/* bytes of the rectangle being collected */
	ULONG raw_pos;		/* where in raw the next rectangle goes */
	ULONG raw_hist;		/* pixel bytes in front of it */

	UBYTE polled;		/* bands come without messages */
	UBYTE slot;		/* the slot the next band comes in */
	UBYTE expect[2];	/* the sequence number it will have */

	LONG error;		/* first failure, 0 if none */
	char error_text[PIC_TEXT_SIZE];
};

/*
 * The caller fills io, staging_*, bounce and raw, and zeroes the rest. All
 * functions return 0 or the error, which is also kept in the session. After a
 * failure the session must be passed to pic_abort() before the staging buffer
 * is freed.
 */
LONG pic_hello(struct PicSession *s);

/*
 * Asks the Pi to read the file itself. Returns 1 if it cannot, in which case
 * the file has to be uploaded.
 */
LONG pic_open_path(struct PicSession *s, const char *path, ULONG file_size);

/* Sends the file through io.file_read. total may be 0 if unknown. */
LONG pic_upload(struct PicSession *s, ULONG total);

/* params->locked colours (3 bytes each) accompany a locked palette. */
LONG pic_decode(struct PicSession *s, const struct A314PicParams *params,
		const UBYTE *locked, struct PicSink *sink);

/* One frame of an animation, as changes to frame base. */
LONG pic_get_frame(struct PicSession *s, ULONG index, ULONG base,
		   struct PicSink *sink, ULONG *duration_ms);

/*
 * Makes sure the Pi has stopped writing to the staging buffer. Returns 0 if it
 * confirmed that, else non-zero (the stream should then be reset and some
 * time allowed to pass).
 */
LONG pic_abort(struct PicSession *s);

const char *pic_error_string(LONG error);

#endif /* A314PIC_SESSION_H */
