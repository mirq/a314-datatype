/*
 * Runs the Amiga's portable code (session, prefs, LZ4) on the host, with the
 * stream and staging buffer reached over stdin and stdout. The Python test
 * passes everything on to the real service. Also built for a 68k under vamos.
 *
 * usage: harness address staging picture_version rtg screen_depth anim
 *        path-string-or-"-" file-size [key=value ...]
 *
 * Requests (stdout), each "<op> <a> <b>\n" followed by b bytes for S and W:
 *   S 0 n    send a message
 *   R 0 0    receive: reply is "n\n" and n bytes, or a negative n
 *   W off n  write staging
 *   Q off n  read staging: reply n bytes
 *   I c 0    idle while polling: reply "1\n" if a message waits, else "0\n"
 *   F 0 n    read the file: reply "n\n" and n bytes
 *   O 0 n    output: n bytes of result records
 *   X c 0    exit with session error c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "prefs.h"
#include "session.h"
#include "endian.h"

/*
 * vamos translates the characters of its standard streams, so the 68k build
 * is compiled with -DHEX_IO and exchanges data as hex digits.
 */
static void put_data(const void *data, ULONG n)
{
#ifdef HEX_IO
	const UBYTE *p = data;

	while (n--)
		printf("%02x", *p++);
#else
	if (n)
		fwrite(data, 1, n, stdout);
#endif
}

#ifdef HEX_IO
static int digit(void)
{
	int c = getchar();

	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	exit(2);
}
#endif

static void request(char op, ULONG a, ULONG n, const void *data)
{
	printf("%c %lu %lu\n", op, (unsigned long)a, (unsigned long)n);
	if (data)
		put_data(data, n);
	fflush(stdout);
}

static long reply_number(void)
{
	char line[32];

	if (!fgets(line, sizeof(line), stdin))
		exit(2);
	return atol(line);
}

static void reply_bytes(void *dst, ULONG n)
{
#ifdef HEX_IO
	UBYTE *d = dst;

	while (n--)
	{
		int high = digit();

		*d++ = (UBYTE)(high << 4 | digit());
	}
#else
	if (n && fread(dst, 1, n, stdin) != n)
		exit(2);
#endif
}

static LONG io_send(void *ctx, const void *message, ULONG length)
{
	request('S', 0, length, message);
	return 0;
}

static LONG io_receive(void *ctx, void *buffer)
{
	long n;

	request('R', 0, 0, 0);
	n = reply_number();
	if (n > A314PIC_READ_SIZE)
		exit(2);
	if (n > 0)
		reply_bytes(buffer, n);
	return n;
}

static void io_stage_write(void *ctx, ULONG offset, const void *src, ULONG n)
{
	request('W', offset, n, src);
}

static void io_stage_read(void *ctx, void *dst, ULONG offset, ULONG n)
{
	request('Q', offset, n, 0);
	reply_bytes(dst, n);
}

static UBYTE io_stage_peek(void *ctx, ULONG offset)
{
	UBYTE value;

	io_stage_read(ctx, &value, offset, 1);
	return value;
}

static LONG io_idle(void *ctx, ULONG count)
{
	request('I', count, 0, 0);
	return reply_number();
}

static LONG io_file_read(void *ctx, void *dst, ULONG n)
{
	long got;

	request('F', 0, n, 0);
	got = reply_number();
	if (got > 0)
		reply_bytes(dst, got);
	return got;
}

/* Records: tag byte, five longwords, then data. */
static void record(char tag, ULONG a, ULONG b, ULONG c, ULONG d,
		   const void *data, ULONG n)
{
	UBYTE head[21];

	head[0] = tag;
	PUT_BE32(head + 1, a);
	PUT_BE32(head + 5, b);
	PUT_BE32(head + 9, c);
	PUT_BE32(head + 13, d);
	PUT_BE32(head + 17, n);
	printf("O 0 %lu\n", (unsigned long)(sizeof(head) + n));
	put_data(head, sizeof(head));
	put_data(data, n);
	fflush(stdout);
}

static struct PicInfo info;

static int sink_info(void *ctx, const struct PicInfo *i)
{
	ULONG v[12];
	UBYTE data[48];
	int n;

	info = *i;
	v[0] = i->original_width;
	v[1] = i->original_height;
	v[2] = i->width;
	v[3] = i->height;
	v[4] = i->path;
	v[5] = i->depth;
	v[6] = i->flags;
	v[7] = i->ncolors;
	v[8] = i->transparent;
	v[9] = i->row_bytes;
	v[10] = i->nframes;
	v[11] = i->total_ms;
	for (n = 0; n < 12; n++)
		PUT_BE32(data + 4 * n, v[n]);
	record('I', 0, 0, 0, 0, data, sizeof(data));
	return 0;
}

static void sink_palette(void *ctx, UWORD first, UWORD count, const UBYTE *rgb)
{
	record('P', first, count, 0, 0, rgb, count * 3);
}

static void sink_pixels(void *ctx, UWORD x, UWORD y, UWORD w, UWORD h,
			UBYTE plane, const UBYTE *data)
{
	ULONG row = info.path == A314PIC_PATH_PLANAR ? w / 8 :
		(ULONG)w * (info.row_bytes / info.width);

	record('B', ((ULONG)x << 16) | y, ((ULONG)w << 16) | h, plane, 0,
	       data, row * h);
}

static void sink_durations(void *ctx, UWORD first, UWORD count,
			   const UBYTE *ms)
{
	record('D', first, count, 0, 0, ms, count * 2);
}

int main(int argc, char **argv)
{
	static ULONG bounce[8192 / 4], raw[(65536 + 32768) / 4];
	static ULONG pack[8192 / 4];
	static UBYTE locked[768];
	struct PicSession s;
	struct PicPrefs prefs;
	struct PicTarget target;
	struct A314PicParams params;
	struct PicSink sink;
	const UBYTE *palette;
	int anim, i, from_pi = 0;
	ULONG size;
	LONG error;

	if (argc < 9)
		return 2;

	memset(&s, 0, sizeof(s));
	s.io.send = io_send;
	s.io.receive = io_receive;
	s.io.stage_write = io_stage_write;
	s.io.stage_read = io_stage_read;
	s.io.file_read = io_file_read;
	s.io.stage_peek = io_stage_peek;
	s.io.idle = io_idle;
	s.staging_address = strtoul(argv[1], 0, 0);
	s.staging_size = strtoul(argv[2], 0, 0);
	s.bounce = (UBYTE *)bounce;
	s.raw = (UBYTE *)raw;
	s.raw_size = sizeof(raw);
	s.pack = (UBYTE *)pack;
	s.pack_size = sizeof(pack);

	memset(&target, 0, sizeof(target));
	target.picture_version = atoi(argv[3]);
	target.rtg = atoi(argv[4]);
	target.screen_depth = atoi(argv[5]);
	target.aga = 1;
	anim = atoi(argv[6]);
	target.animation = anim;
	target.chip_free = 1024 * 1024;
	target.fast_free = 32 * 1024 * 1024;
	size = strtoul(argv[8], 0, 0);

	pic_default_prefs(&prefs);
	for (i = 9; i < argc; i++)
	{
		char *equals = strchr(argv[i], '=');

		if (!equals)
			return 2;
		*equals = 0;
		if (!strcmp(argv[i], "lockcolors"))
		{
			int n, c = atoi(equals + 1);

			for (n = 0; n < c * 3; n++)
				locked[n] = (UBYTE)(n / 3 * 255 / (c - 1));
			target.palette = locked;
			target.ncolors = c;
		}
		else if (!pic_set_pref(&prefs, argv[i], equals + 1))
			return 2;
	}
	palette = pic_make_params(&params, &prefs, &target);
	if (!prefs.polled)
		s.io.stage_peek = 0;
	if (!prefs.linked)
		s.pack = 0;

	sink.ctx = 0;
	sink.info = sink_info;
	sink.palette = sink_palette;
	sink.pixels = sink_pixels;
	sink.durations = sink_durations;

	error = pic_hello(&s);
	if (!error && strcmp(argv[7], "-"))
	{
		LONG result = pic_open_path(&s, argv[7], size);

		from_pi = result == 0;
		error = result < 0 || s.error ? s.error : 0;
	}
	if (!error && !from_pi)
		error = pic_upload(&s, size);
	if (!error)
		error = pic_decode(&s, &params, palette, &sink);
	if (!error && anim)
	{
		ULONG frame, previous = A314PIC_NO_FRAME;

		/* Every frame once, then the first again. */
		for (frame = 0; !error && frame <= info.nframes; frame++)
		{
			ULONG index = frame % info.nframes, ms = 0;

			error = pic_get_frame(&s, index, previous, &sink, &ms);
			if (!error)
				record('F', index, ms, 0, 0, 0, 0);
			previous = index;
		}
	}
	if (error)
	{
		record('E', error, from_pi, pic_abort(&s), 0,
		       s.error_text, strlen(s.error_text));
	}
	else
		record('E', 0, from_pi, 0, 0, 0, 0);
	request('X', 0, 0, 0);
	return 0;
}
