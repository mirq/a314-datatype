#include "session.h"
#include "endian.h"
#include "lz4dec.h"

#define MESSAGE(s) ((UBYTE *)(s)->message)
#define MSG_TYPE(s) (MESSAGE(s)[0])
#define MSG_FLAGS(s) (MESSAGE(s)[1])
#define MSG_SEQ(s) GET_BE16(MESSAGE(s) + 2)
/* The longword at byte offset o of the message. */
#define MSG_LONG(s, o) GET_BE32(MESSAGE(s) + (o))
#define MSG_WORD(s, o) GET_BE16(MESSAGE(s) + (o))

#define HEADER_SIZE 4
#define MAX_MESSAGE_SIZE 36

static LONG fail(struct PicSession *s, LONG error)
{
	if (!s->error)
		s->error = error;
	return s->error;
}

const char *pic_error_string(LONG error)
{
	switch (error)
	{
	case 0:				return "no error";
	case PICERR_STREAM:		return "connection to the Pi broke";
	case PICERR_TIMEOUT:		return "the Pi did not answer";
	case PICERR_PROTOCOL:		return "unexpected data from the Pi";
	case PICERR_REJECTED:		return "cannot create the picture";
	case PICERR_FILE:		return "cannot read the file";
	case PICERR_BREAK:		return "interrupted";
	case PICERR_NO_SERVICE:		return "no a314pic service";
	case PICERR_NO_MEMORY:		return "not enough memory";
	case A314PIC_ERR_PROTOCOL:	return "the Pi rejected a request";
	case A314PIC_ERR_UNSUPPORTED:	return "unsupported image format";
	case A314PIC_ERR_CORRUPT:	return "the image is damaged";
	case A314PIC_ERR_NO_MEMORY:	return "the Pi ran out of memory";
	case A314PIC_ERR_TOO_LARGE:	return "the image is too large";
	case A314PIC_ERR_NOT_FOUND:	return "file not found on the Pi";
	default:			return "decoding failed";
	}
}

/* Sends a message of nlongs longwords after the header. */
static LONG send(struct PicSession *s, UBYTE type, UBYTE flags, UWORD seq,
		 const ULONG *longs, int nlongs)
{
	ULONG buffer[MAX_MESSAGE_SIZE / 4];
	UBYTE *p = (UBYTE *)buffer;
	LONG result;
	int i;

	p[0] = type;
	p[1] = flags;
	PUT_BE16(p + 2, seq);
	for (i = 0; i < nlongs; i++)
		PUT_BE32(p + HEADER_SIZE + 4 * i, longs[i]);

	result = s->io.send(s->io.ctx, buffer, HEADER_SIZE + 4 * nlongs);
	return result ? fail(s, result) : 0;
}

/* Receives the next message; takes note of errors reported by the Pi. */
static LONG receive(struct PicSession *s)
{
	LONG length = s->io.receive(s->io.ctx, s->message);

	if (length < 0)
		return fail(s, length);
	if (length < HEADER_SIZE)
		return fail(s, PICERR_PROTOCOL);
	s->message_length = length;

	if (MSG_TYPE(s) == A314PIC_ERROR &&
	    !(MSG_FLAGS(s) & A314PIC_F_RECOVERABLE))
	{
		LONG i, n = length - (HEADER_SIZE + 4);
		LONG code;

		if (n < 0)
			return fail(s, PICERR_PROTOCOL);
		code = (LONG)MSG_LONG(s, 4);
		if (code <= 0)
			return fail(s, PICERR_PROTOCOL);
		if (n > PIC_TEXT_SIZE - 1)
			n = PIC_TEXT_SIZE - 1;
		for (i = 0; i < n; i++)
			s->error_text[i] = (char)MESSAGE(s)[8 + i];
		s->error_text[n] = 0;
		return fail(s, code);
	}
	return 0;
}

static LONG expect(struct PicSession *s, UBYTE type, LONG length)
{
	if (receive(s))
		return s->error;
	if (MSG_TYPE(s) != type || s->message_length != length)
		return fail(s, PICERR_PROTOCOL);
	return 0;
}

LONG pic_hello(struct PicSession *s)
{
	ULONG body[4];

	s->half = (s->staging_size / 2) & ~3UL;
	body[0] = A314PIC_VERSION;
	body[1] = s->staging_address;
	body[2] = s->staging_size;
	body[3] = 0;
	if (send(s, A314PIC_HELLO, 0, ++s->seq, body, 4) ||
	    expect(s, A314PIC_HELLO_ACK, sizeof(struct A314PicHelloAck)))
		return s->error;
	if (MSG_LONG(s, 4) != A314PIC_VERSION)
		return fail(s, PICERR_PROTOCOL);
	s->max_file_size = MSG_LONG(s, 12);
	return 0;
}

LONG pic_open_path(struct PicSession *s, const char *path, ULONG file_size)
{
	ULONG body[3];
	ULONG length = 0;

	while (path[length])
		length++;
	if (!length || length > s->half)
		return 1;

	s->io.stage_write(s->io.ctx, 0, path, length);
	body[0] = 0;
	body[1] = length;
	body[2] = file_size;
	if (send(s, A314PIC_OPEN_PATH, 0, ++s->seq, body, 3) || receive(s))
		return s->error;

	if (MSG_TYPE(s) == A314PIC_ERROR)	/* recoverable */
		return 1;
	if (MSG_TYPE(s) != A314PIC_CHUNK_ACK)
		return fail(s, PICERR_PROTOCOL);
	return 0;
}

/* Fills the bounce buffer; short only at the end of the file. */
static LONG read_chunk(struct PicSession *s)
{
	ULONG length = 0;

	while (length < s->half)
	{
		LONG got = s->io.file_read(s->io.file_ctx, s->bounce + length,
					   s->half - length);
		if (got < 0)
			return -1;
		if (got == 0)
			break;
		length += got;
	}
	return length;
}

LONG pic_upload(struct PicSession *s, ULONG total)
{
	UWORD busy_seq[2];
	UBYTE busy[2];
	ULONG file_offset = 0;
	int last = 0;

	busy[0] = busy[1] = 0;

	if (total > s->max_file_size)
		return fail(s, A314PIC_ERR_TOO_LARGE);

	for (;;)
	{
		int half;

		for (half = 0; half < 2 && !last; half++)
		{
			ULONG body[4];
			LONG length;

			if (busy[half])
				continue;
			length = read_chunk(s);
			if (length < 0)
				return fail(s, PICERR_FILE);
			if ((ULONG)length < s->half ||
			    (total && file_offset + length >= total))
				last = 1;

			body[0] = half * s->half;
			body[1] = length;
			body[2] = file_offset;
			body[3] = total;
			if (length)
				s->io.stage_write(s->io.ctx, body[0],
						  s->bounce, length);
			busy[half] = 1;
			busy_seq[half] = ++s->seq;
			if (send(s, A314PIC_FILE_CHUNK,
				 last ? A314PIC_F_LAST : 0, s->seq, body, 4))
				return s->error;
			file_offset += length;
		}

		if (!busy[0] && !busy[1])
			return 0;
		if (expect(s, A314PIC_CHUNK_ACK, sizeof(struct A314PicHdr)))
			return s->error;
		if (busy[0] && busy_seq[0] == MSG_SEQ(s))
			busy[0] = 0;
		else if (busy[1] && busy_seq[1] == MSG_SEQ(s))
			busy[1] = 0;
		else
			return fail(s, PICERR_PROTOCOL);
	}
}

/* Bytes per row of w pixels. */
static ULONG row_size(const struct PicInfo *info, ULONG w)
{
	switch (info->path)
	{
	case A314PIC_PATH_PLANAR:	return ((w + 15) >> 4) << 1;
	case A314PIC_PATH_CHUNKY:	return w;
	case A314PIC_PATH_RGB565:	return w * 2;
	case A314PIC_PATH_RGB24:	return w * 3;
	default:			return w * 4;
	}
}

static LONG read_info(struct PicSession *s,
		      const struct A314PicParams *params)
{
	struct PicInfo *i = &s->info;
	const UBYTE *m = MESSAGE(s);

	if (s->message_length != sizeof(struct A314PicInfo))
		return fail(s, PICERR_PROTOCOL);

	i->original_width = MSG_LONG(s, 4);
	i->original_height = MSG_LONG(s, 8);
	i->width = MSG_LONG(s, 12);
	i->height = MSG_LONG(s, 16);
	i->path = m[20];
	i->depth = m[21];
	i->flags = m[22];
	i->ncolors = MSG_WORD(s, 24);
	i->transparent = MSG_WORD(s, 26);
	i->row_bytes = MSG_LONG(s, 28);
	i->nframes = MSG_LONG(s, 32);
	i->total_ms = MSG_LONG(s, 36);

	/* Nothing here may lead to a write outside what the sink allocates. */
	if (i->width < 1 || i->width > 32767 ||
	    i->height < 1 || i->height > 32767 ||
	    (params->max_width && i->width > params->max_width) ||
	    (params->max_height && i->height > params->max_height) ||
	    i->path < A314PIC_PATH_PLANAR || i->path > A314PIC_PATH_ARGB ||
	    i->ncolors > 256 ||
	    i->row_bytes != row_size(i, i->width) ||
	    i->nframes < 1 || i->nframes > 0xffffffUL)
		return fail(s, PICERR_PROTOCOL);

	if (i->path == A314PIC_PATH_PLANAR)
	{
		if (i->depth < 1 || i->depth > 8)
			return fail(s, PICERR_PROTOCOL);
		i->planes = i->depth;
	}
	else
		i->planes = 1;

	if ((params->flags & A314PIC_P_ANIM) &&
	    (i->path != A314PIC_PATH_PLANAR ||
	     i->nframes > A314PIC_MAX_FRAMES))
		return fail(s, PICERR_PROTOCOL);
	return 0;
}

static LONG take_band(struct PicSession *s, struct PicSink *sink)
{
	const struct PicInfo *i = &s->info;
	const UBYTE *m = MESSAGE(s);
	ULONG offset, length, x, y, w, h;
	UWORD seq;
	UBYTE kind, plane, codec;
	const UBYTE *data;

	if (s->message_length != sizeof(struct A314PicBand))
		return fail(s, PICERR_PROTOCOL);

	seq = MSG_SEQ(s);
	offset = MSG_LONG(s, 4);
	length = MSG_LONG(s, 8);
	x = MSG_WORD(s, 12);
	y = MSG_WORD(s, 14);
	w = MSG_WORD(s, 16);
	h = MSG_WORD(s, 18);
	kind = m[20];
	plane = m[21];
	codec = m[22];

	if ((offset != 0 && offset != s->half) ||
	    length < 1 || length > s->half)
		return fail(s, PICERR_PROTOCOL);

	s->io.stage_read(s->io.ctx, s->bounce, offset, length);
	/* The half is free again as soon as it has been copied. */
	if (send(s, A314PIC_BAND_ACK, 0, seq, 0, 0))
		return s->error;
	data = s->bounce;

	if (kind == A314PIC_BAND_PALETTE)
	{
		if (codec != A314PIC_CODEC_RAW || length != w * 3 ||
		    x + w > i->ncolors)
			return fail(s, PICERR_PROTOCOL);
		sink->palette(sink->ctx, x, w, data);
	}
	else if (kind == A314PIC_BAND_DURATIONS)
	{
		if (codec != A314PIC_CODEC_RAW || length != w * 2 ||
		    x + w > i->nframes)
			return fail(s, PICERR_PROTOCOL);
		if (sink->durations)
			sink->durations(sink->ctx, x, w, data);
	}
	else if (kind == A314PIC_BAND_PIXELS)
	{
		ULONG row_pixels = i->width;
		ULONG size;

		if (i->path == A314PIC_PATH_PLANAR)
		{
			row_pixels = i->row_bytes * 8;
			if ((x & 15) || (w & 15))
				return fail(s, PICERR_PROTOCOL);
		}
		if (w < 1 || h < 1 || x + w > row_pixels ||
		    y + h > i->height || plane >= i->planes)
			return fail(s, PICERR_PROTOCOL);
		/* Cannot overflow: both sides are at most 32768. */
		size = row_size(i, w) * h;

		if (codec == A314PIC_CODEC_LZ4)
		{
			if (!s->raw || size > s->raw_size ||
			    lz4_decompress(s->bounce, length, s->raw, size)
				    != (LONG)size)
				return fail(s, PICERR_PROTOCOL);
			data = s->raw;
		}
		else if (codec != A314PIC_CODEC_RAW || length != size)
			return fail(s, PICERR_PROTOCOL);

		sink->pixels(sink->ctx, x, y, w, h, plane, data);
	}
	else
		return fail(s, PICERR_PROTOCOL);
	return 0;
}

static LONG take_bands(struct PicSession *s, struct PicSink *sink)
{
	for (;;)
	{
		if (receive(s))
			return s->error;
		if (MSG_TYPE(s) == A314PIC_DONE)
			return 0;
		if (MSG_TYPE(s) != A314PIC_BAND)
			return fail(s, PICERR_PROTOCOL);
		if (take_band(s, sink))
			return s->error;
	}
}

LONG pic_decode(struct PicSession *s, const struct A314PicParams *params,
		const UBYTE *locked, struct PicSink *sink)
{
	UBYTE block[sizeof(struct A314PicParams)];
	ULONG body[2];
	ULONG ncolors = 0;
	int i;

	if (params->palette_mode == A314PIC_PALETTE_LOCKED)
		ncolors = params->ncolors;

	for (i = 0; i < (int)sizeof(block); i++)
		block[i] = 0;
	PUT_BE32(block + 0, params->max_width);
	PUT_BE32(block + 4, params->max_height);
	PUT_BE32(block + 8, params->max_planar_bytes);
	PUT_BE32(block + 12, params->max_deep_bytes);
	block[16] = params->path;
	block[17] = params->depth;
	block[18] = params->dither;
	block[19] = params->palette_mode;
	PUT_BE16(block + 20, params->flags);
	PUT_BE16(block + 22, ncolors);
	PUT_BE32(block + 24, params->background);
	block[28] = params->screen_depth;
	/* Offer LZ4 only with somewhere to decompress into. */
	if (!s->raw)
		PUT_BE16(block + 20, params->flags & ~A314PIC_P_LZ4);
	PUT_BE32(block + 32, s->raw ? s->raw_size : 0);

	/* The buffer holds at least 1024 bytes: block and 256 colours fit. */
	s->io.stage_write(s->io.ctx, 0, block, sizeof(block));
	if (ncolors)
		s->io.stage_write(s->io.ctx, sizeof(block), locked,
				  ncolors * 3);

	body[0] = 0;
	body[1] = sizeof(block) + ncolors * 3;
	if (send(s, A314PIC_DECODE, 0, ++s->seq, body, 2) || receive(s))
		return s->error;
	if (MSG_TYPE(s) != A314PIC_INFO)
		return fail(s, PICERR_PROTOCOL);
	if (read_info(s, params))
		return s->error;
	if (sink->info(sink->ctx, &s->info))
		return fail(s, PICERR_REJECTED);
	return take_bands(s, sink);
}

LONG pic_get_frame(struct PicSession *s, ULONG index, ULONG base,
		   struct PicSink *sink, ULONG *duration_ms)
{
	ULONG body[2];

	if (s->error)
		return s->error;
	body[0] = index;
	body[1] = base;
	if (send(s, A314PIC_GET_FRAME, 0, ++s->seq, body, 2) ||
	    expect(s, A314PIC_FRAME, sizeof(struct A314PicFrame)))
		return s->error;
	if (MSG_LONG(s, 4) != index)
		return fail(s, PICERR_PROTOCOL);
	if (duration_ms)
		*duration_ms = MSG_LONG(s, 8);
	return take_bands(s, sink);
}

LONG pic_abort(struct PicSession *s)
{
	int limit;

	/* With a dead stream there is nobody to ask. */
	if (s->error == PICERR_STREAM || s->error == PICERR_TIMEOUT)
		return 1;

	/*
	 * A failure reported by the Pi: a314d handles its requests in order,
	 * so every write has happened by the time the report arrives.
	 */
	if (s->error > 0)
		return 0;

	if (s->io.send(s->io.ctx, "\x0c\0\0\0", 4))
		return 1;
	/* Skip whatever was on its way; at most a couple of messages. */
	for (limit = 0; limit < 16; limit++)
	{
		LONG length = s->io.receive(s->io.ctx, s->message);

		if (length < 0)
			return 1;
		if (length >= 8 && MSG_TYPE(s) == A314PIC_ERROR &&
		    MSG_LONG(s, 4) == A314PIC_ERR_ABORTED)
			return 0;
	}
	return 1;
}
