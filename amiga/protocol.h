/*
 * Wire protocol between a314pic.datatype (Amiga) and the "a314pic" service
 * (Raspberry Pi). The Pi side mirror is pi/a314pic_protocol.py; a test
 * checks that the two agree. The session flow is described in ../README.md.
 *
 * Every field is big-endian and naturally aligned, so the structures have no
 * padding and may be used directly on a 68k. Message buffers must be longword
 * aligned.
 *
 * Control messages travel over the a314 stream (never more than 252 bytes).
 * Everything of variable size (file data, decode parameters, palette, pixels)
 * goes through the staging buffer in A314 shared memory.
 *
 * Bands are handed over in one of two ways. With messages: a BAND message
 * per band, answered by BAND_ACK, and DONE at the end. Polled, if both sides
 * said so in HELLO and HELLO_ACK: no message at all, see struct A314PicSlot.
 * A stream message costs a314d some ten SPI transfers, which is most of the
 * time a small band takes.
 */
#ifndef A314PIC_PROTOCOL_H
#define A314PIC_PROTOCOL_H

#include <exec/types.h>

#define A314PIC_SERVICE		"a314pic"
#define A314PIC_VERSION		1

/* The staging buffer is used as two halves (each rounded down to 4 bytes). */
#define A314PIC_MIN_STAGING	1024
#define A314PIC_MAX_MESSAGE	252
#define A314PIC_READ_SIZE	255	/* always post reads of this size */

/* Message types. */
#define A314PIC_HELLO		1	/* Amiga -> Pi */
#define A314PIC_HELLO_ACK	2	/* Pi -> Amiga */
#define A314PIC_FILE_CHUNK	3	/* Amiga -> Pi */
#define A314PIC_CHUNK_ACK	4	/* Pi -> Amiga, also answers OPEN_PATH */
#define A314PIC_OPEN_PATH	5	/* Amiga -> Pi */
#define A314PIC_DECODE		6	/* Amiga -> Pi */
#define A314PIC_INFO		7	/* Pi -> Amiga */
#define A314PIC_BAND		8	/* Pi -> Amiga */
#define A314PIC_BAND_ACK	9	/* Amiga -> Pi */
#define A314PIC_DONE		10	/* Pi -> Amiga */
#define A314PIC_ERROR		11	/* Pi -> Amiga */
#define A314PIC_ABORT		12	/* Amiga -> Pi */
#define A314PIC_GET_FRAME	13	/* Amiga -> Pi, animations */
#define A314PIC_FRAME		14	/* Pi -> Amiga, animations */

/* Header flags. */
#define A314PIC_F_LAST		1	/* FILE_CHUNK: no more file data */
#define A314PIC_F_RECOVERABLE	2	/* ERROR: the session stays usable */

struct A314PicHdr
{
	UBYTE type;
	UBYTE flags;
	UWORD seq;	/* replies echo it; BAND_ACK echoes the BAND's */
};

/* HELLO_ACK capabilities. */
#define A314PIC_CAP_JPEG	1
#define A314PIC_CAP_PNG		2
#define A314PIC_CAP_GIF		4
#define A314PIC_CAP_WEBP	8
#define A314PIC_CAP_POLLED	0x100	/* bands will be handed over polled */

/* HELLO capabilities. */
#define A314PIC_HELLO_POLLED	1	/* the Amiga can watch the staging buffer */

/*
 * An Amiga that offers polling reports a staging size without these bytes,
 * which follow the buffer: the acknowledgement of slot 0, of slot 1, and six
 * unused ones. The Amiga clears them before HELLO; the Pi never writes them.
 */
#define A314PIC_CONTROL_SIZE	8

struct A314PicHello
{
	struct A314PicHdr hdr;
	ULONG version;
	ULONG staging_address;	/* A314 address of the staging buffer */
	ULONG staging_size;
	ULONG caps;		/* reserved, 0 */
};

struct A314PicHelloAck
{
	struct A314PicHdr hdr;
	ULONG version;
	ULONG caps;
	ULONG max_file_size;
};

struct A314PicFileChunk
{
	struct A314PicHdr hdr;
	ULONG offset;		/* into the staging buffer */
	ULONG length;
	ULONG file_offset;	/* chunks are sent in file order */
	ULONG total_size;	/* 0 if unknown */
};

/* The file is on an a314fs volume, so the Pi can read it itself. */
struct A314PicOpenPath
{
	struct A314PicHdr hdr;
	ULONG offset;		/* path "Volume:dir/file", Latin-1, no NUL */
	ULONG length;
	ULONG file_size;	/* must match, else ERROR_NOT_FOUND */
};

struct A314PicDecode
{
	struct A314PicHdr hdr;
	ULONG offset;		/* struct A314PicParams + locked palette */
	ULONG length;
};

/* Output paths (the layout of the pixels sent to the Amiga). */
#define A314PIC_PATH_AUTO	0
#define A314PIC_PATH_PLANAR	1	/* bitplanes */
#define A314PIC_PATH_CHUNKY	2	/* 8 bit indices */
#define A314PIC_PATH_RGB565	3	/* 2 bytes per pixel, big-endian */
#define A314PIC_PATH_RGB24	4	/* R, G, B */
#define A314PIC_PATH_ARGB	5	/* A, R, G, B */

#define A314PIC_DITHER_NONE	0
#define A314PIC_DITHER_ORDERED	1
#define A314PIC_DITHER_FS	2

#define A314PIC_PALETTE_FREE	0	/* the Pi chooses the colours */
#define A314PIC_PALETTE_LOCKED	1	/* use the colours given */

/* A314PicParams.flags */
#define A314PIC_P_V43		0x0001	/* picture.datatype 43+ */
#define A314PIC_P_RTG		0x0002	/* the target screen is on a gfx card */
#define A314PIC_P_FULL_QUALITY	0x0004	/* RGB24 rather than RGB565 */
#define A314PIC_P_KEEP_TRANSP	0x0008	/* a transparent colour is usable */
#define A314PIC_P_ALPHA		0x0010	/* an alpha channel is usable */
#define A314PIC_P_ANIM		0x0020	/* deliver as an animation */
#define A314PIC_P_HAM		0x0040	/* planar truecolour: depth 6 or 8 */
#define A314PIC_P_LZ4		0x0080	/* compressed bands are understood */
/* PART bands and LZ4_LINKED blocks are understood; needs P_LZ4. */
#define A314PIC_P_LINKED	0x0100

/*
 * Followed by ncolors * 3 bytes (R, G, B) when palette_mode is LOCKED.
 * Zero in a max_ field means no limit.
 */
struct A314PicParams
{
	ULONG max_width;
	ULONG max_height;
	ULONG max_planar_bytes;	/* bitmap budget for the planar path */
	/* budget for the chunky and RGB paths; for animations, all frames */
	ULONG max_deep_bytes;
	UBYTE path;
	UBYTE depth;		/* 1-8, for the planar and chunky paths */
	UBYTE dither;
	UBYTE palette_mode;
	UWORD flags;
	UWORD ncolors;		/* number of locked colours */
	ULONG background;	/* 0x00RRGGBB, under transparent pixels */
	UBYTE screen_depth;
	UBYTE reserved[3];
	/* largest rectangle in bytes, compressed as well as not */
	ULONG max_raw_band;
};

#define A314PIC_NO_TRANSPARENT	0xffff

/* A314PicInfo.flags */
#define A314PIC_I_SCALED	1
#define A314PIC_I_ANIMATED	2	/* the file has several frames */
#define A314PIC_I_HAM		4

/*
 * Output size and format. For the planar and chunky paths the palette follows
 * in PALETTE bands.
 */
struct A314PicInfo
{
	struct A314PicHdr hdr;
	ULONG original_width;
	ULONG original_height;
	ULONG width;
	ULONG height;
	UBYTE path;		/* never AUTO */
	UBYTE depth;		/* planes, or bits per pixel */
	UBYTE flags;
	UBYTE reserved;
	UWORD ncolors;
	UWORD transparent;	/* colour index, or NO_TRANSPARENT */
	ULONG row_bytes;	/* per row (per plane row if planar) */
	ULONG nframes;
	ULONG total_ms;		/* length of an animation, else 0 */
};

#define A314PIC_BAND_PALETTE	1	/* x = first colour, w = count, RGB */
#define A314PIC_BAND_PIXELS	2	/* a rectangle of pixels */

/* x = first frame, w = count, one big-endian UWORD of milliseconds each */
#define A314PIC_BAND_DURATIONS	3

/*
 * The start of a rectangle of pixels that does not fit one band: its bytes
 * go on in the next band, and the last of them is a PIXELS band. All carry
 * the same rectangle and codec. Only with A314PIC_P_LINKED, and never more
 * bytes together than max_raw_band.
 */
#define A314PIC_BAND_PART	5

#define A314PIC_CODEC_RAW	0
#define A314PIC_CODEC_LZ4	1	/* one LZ4 block */
/*
 * An LZ4 block that may copy from the pixel bytes of the rectangles before
 * it, as far back as A314PIC_HISTORY, counted from DECODE or GET_FRAME on.
 * A photograph dithered to a palette has little to offer a block on its own;
 * with the rows above in reach it shrinks by a fifth to a half.
 */
#define A314PIC_CODEC_LZ4_LINKED	2
#define A314PIC_HISTORY		65536

/*
 * Animations (A314PIC_P_ANIM, always the planar path): INFO, PALETTE bands,
 * DURATIONS bands and DONE. Then, as often as the Amiga likes, GET_FRAME is
 * answered by FRAME, the PIXELS bands that differ between the two frames, and
 * DONE.
 */
#define A314PIC_NO_FRAME	0xffffffffUL
#define A314PIC_MAX_FRAMES	2000

struct A314PicGetFrame
{
	struct A314PicHdr hdr;
	ULONG index;
	ULONG base;	/* frame held by the Amiga, or NO_FRAME: send all */
};

struct A314PicFrame
{
	struct A314PicHdr hdr;
	ULONG index;
	ULONG duration_ms;
};

/*
 * A rectangle, rows top to bottom without gaps. In the planar path x and w are
 * multiples of 16, w may include the row's padding, and a row takes w / 8
 * bytes.
 */
struct A314PicBand
{
	struct A314PicHdr hdr;
	ULONG offset;		/* into the staging buffer */
	ULONG length;		/* bytes in staging, compressed if so */
	UWORD x;
	UWORD y;
	UWORD w;
	UWORD h;
	UBYTE kind;
	UBYTE plane;
	UBYTE codec;
	UBYTE reserved;
};

/*
 * Polled bands. The two halves of the staging buffer are slots, used in turn
 * starting with slot 0 after DECODE and carrying on after GET_FRAME. A slot
 * ends in this trailer and the band's bytes come right before it, so that the
 * Pi writes both in one transfer, the sequence number last.
 *
 * The sequence numbers of a slot count 1 to 255 and round again. The first
 * one after DECODE follows whatever the slot's last byte held when DECODE was
 * sent: both sides read it then. The Amiga takes a band when it sees the
 * number it expects, copies the band and stores the number in the slot's
 * acknowledgement byte; the Pi reads those bytes and may then write the slot
 * again. A band of kind END (no data) replaces DONE.
 */
#define A314PIC_BAND_END	4

struct A314PicSlot
{
	UWORD x;
	UWORD y;
	UWORD w;
	UWORD h;
	UWORD length;		/* bytes before the trailer */
	UBYTE kind;
	UBYTE plane;
	UBYTE codec;
	UBYTE reserved[2];
	UBYTE seq;
};

#define A314PIC_ERR_PROTOCOL	1
#define A314PIC_ERR_UNSUPPORTED	2
#define A314PIC_ERR_CORRUPT	3
#define A314PIC_ERR_NO_MEMORY	4
#define A314PIC_ERR_TOO_LARGE	5
#define A314PIC_ERR_NOT_FOUND	6
#define A314PIC_ERR_INTERNAL	7
/*
 * Answers ABORT. Once it has arrived the Pi writes no more to the staging
 * buffer, so it may be freed.
 */
#define A314PIC_ERR_ABORTED	8

/* Followed by the error text, Latin-1, no NUL; its length is the rest. */
struct A314PicError
{
	struct A314PicHdr hdr;
	ULONG code;
};

#endif /* A314PIC_PROTOCOL_H */
