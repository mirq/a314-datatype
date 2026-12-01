#include <exec/types.h>
#include <exec/memory.h>
#include <exec/io.h>
#include <devices/timer.h>
#include <dos/dos.h>

#include <proto/exec.h>
#include <proto/dos.h>

#include <string.h>

#include "../a314/a314.h"
#include "../a314/proto_a314.h"

#include "link.h"

/* Not defined by older headers. */
#ifndef MEMF_NO_EXPUNGE
#define MEMF_NO_EXPUNGE (1UL << 31)
#endif

/* The size AllocMemA314() rounds to on the TF4060. */
#define STAGING_ROUND 64
/* A314 memory left to other drivers while a picture loads. */
#define STAGING_RESERVE 1024
/* Longest ReadMemA314/WriteMemA314: some drivers copy with interrupts off. */
#define CALL_CHUNK 2048

/* Looks at the staging buffer before a wait for a band starts to sleep. */
#define SPIN_CALLS 4096

#define CLOSE_TIMEOUT 3		/* seconds */
#define RETRY_TICKS 10

/* The requests, each with at most one use in flight. */
enum { R_CONNECT, R_READ, R_WRITE, R_EOS, R_RESET, R_COUNT };

struct Library *A314Base;

struct PicLink
{
	struct MsgPort *port;
	struct MsgPort *timer_port;
	struct timerequest *timer;
	struct A314_IORequest *io[R_COUNT];
	UBYTE pending[R_COUNT];
	UBYTE device_open;
	UBYTE timer_open;
	UBYTE connected;
	ULONG socket;
	ULONG timeout;
	ULONG break_mask;

	ULONG staging_size;
	ULONG staging_address;
	UBYTE *staging;		/* NULL if not mapped into memory */
	UBYTE staging_allocated;

	ULONG read_buffer[(A314PIC_READ_SIZE + 3) / 4];
	ULONG write_buffer[(A314PIC_MAX_MESSAGE + 3) / 4];
};

static void start(struct PicLink *l, int which, UWORD command, void *buffer,
		  WORD length)
{
	struct A314_IORequest *io = l->io[which];

	io->a314_Request.io_Command = command;
	io->a314_Request.io_Error = 0;
	io->a314_Socket = l->socket;
	io->a314_Buffer = (STRPTR)buffer;
	io->a314_Length = length;
	l->pending[which] = 1;
	SendIO((struct IORequest *)io);
}

static void finish(struct PicLink *l, int which)
{
	WaitIO((struct IORequest *)l->io[which]);
	l->pending[which] = 0;
}

/* Waits for a request, the time limit or a break signal. */
static LONG wait_for(struct PicLink *l, int which, ULONG seconds)
{
	struct IORequest *io = (struct IORequest *)l->io[which];
	struct IORequest *timer = (struct IORequest *)l->timer;
	LONG result = 0;

	if (CheckIO(io))
	{
		finish(l, which);
		return 0;
	}

	l->timer->tr_node.io_Command = TR_ADDREQUEST;
	/*
	 * Seconds and microseconds. The NDK declares them in unnamed unions,
	 * which vbcc does not accept.
	 */
	((ULONG *)&l->timer->tr_time)[0] = seconds;
	((ULONG *)&l->timer->tr_time)[1] = 0;
	SendIO(timer);

	for (;;)
	{
		ULONG signals = Wait((1UL << l->port->mp_SigBit) |
				     (1UL << l->timer_port->mp_SigBit) |
				     l->break_mask);

		if (CheckIO(io))
		{
			finish(l, which);
			break;
		}
		if (signals & l->break_mask)
		{
			result = PICERR_BREAK;
			break;
		}
		if (CheckIO(timer))
		{
			result = PICERR_TIMEOUT;
			break;
		}
	}

	if (!CheckIO(timer))
		AbortIO(timer);
	WaitIO(timer);
	return result;
}

static LONG link_send(void *ctx, const void *message, ULONG length)
{
	struct PicLink *l = ctx;
	LONG result;

	if (!l->connected || l->pending[R_WRITE] ||
	    length > A314PIC_MAX_MESSAGE)
		return PICERR_STREAM;

	memcpy(l->write_buffer, message, length);
	start(l, R_WRITE, A314_WRITE, l->write_buffer, (WORD)length);
	result = wait_for(l, R_WRITE, l->timeout);
	if (result)
		return result;
	return l->io[R_WRITE]->a314_Request.io_Error == A314_WRITE_OK ?
		0 : PICERR_STREAM;
}

static LONG link_receive(void *ctx, void *buffer)
{
	struct PicLink *l = ctx;
	LONG result, length;

	if (!l->connected)
		return PICERR_STREAM;
	/* A read left over from an interrupted wait is simply waited for. */
	if (!l->pending[R_READ])
		start(l, R_READ, A314_READ, l->read_buffer, A314PIC_READ_SIZE);
	result = wait_for(l, R_READ, l->timeout);
	if (result)
		return result;
	if (l->io[R_READ]->a314_Request.io_Error != A314_READ_OK)
		return PICERR_STREAM;
	length = l->io[R_READ]->a314_Length;
	memcpy(buffer, l->read_buffer, length);
	return length;
}

/*
 * A314 memory on the TF4060 is uncached I/O space: copy with plain longword
 * moves, aligned on the A314 side. CopyMem() may be patched to use MOVE16,
 * which must not touch it.
 */
static void copy_io(UBYTE *dst, const UBYTE *src, ULONG n,
		    const UBYTE *io_side)
{
	/* 68020 and later handle the other side being misaligned. */
	while (n && ((ULONG)io_side & 3))
	{
		*(volatile UBYTE *)dst = *(const volatile UBYTE *)src;
		dst++;
		src++;
		io_side++;
		n--;
	}
#ifndef __mc68020__
	if (((ULONG)dst | (ULONG)src) & 1)
	{
		/* A plain 68000 cannot move longwords at odd addresses. */
		while (n--)
			*dst++ = *src++;
		return;
	}
#endif
	while (n >= 4)
	{
		*(volatile ULONG *)dst = *(const volatile ULONG *)src;
		dst += 4;
		src += 4;
		n -= 4;
	}
	while (n--)
	{
		*(volatile UBYTE *)dst = *(const volatile UBYTE *)src;
		dst++;
		src++;
	}
}

static void link_stage_write(void *ctx, ULONG offset, const void *src,
			     ULONG length)
{
	struct PicLink *l = ctx;

	if (l->staging)
	{
		copy_io(l->staging + offset, src, length, l->staging + offset);
		return;
	}
	while (length)
	{
		ULONG n = length > CALL_CHUNK ? CALL_CHUNK : length;

		WriteMemA314(l->staging_address + offset, (void *)src, n);
		offset += n;
		src = (const UBYTE *)src + n;
		length -= n;
	}
}

static void link_stage_read(void *ctx, void *dst, ULONG offset, ULONG length)
{
	struct PicLink *l = ctx;

	if (l->staging)
	{
		copy_io(dst, l->staging + offset, length, l->staging + offset);
		return;
	}
	while (length)
	{
		ULONG n = length > CALL_CHUNK ? CALL_CHUNK : length;

		ReadMemA314(dst, l->staging_address + offset, n);
		offset += n;
		dst = (UBYTE *)dst + n;
		length -= n;
	}
}

/* One attempt. Returns non-zero if size bytes were had. */
static int try_alloc(struct PicLink *l, ULONG size)
{
	UBYTE *p = AllocMem(size, MEMF_A314 | MEMF_NO_EXPUNGE);

	if (p)
	{
		ULONG address = TranslateAddressA314(p);

		if (address != INVALID_A314_ADDRESS)
		{
			l->staging = p;
			l->staging_address = address;
			l->staging_size = size;
			l->staging_allocated = 1;
			return 1;
		}
		FreeMem(p, size);
	}
	return 0;
}

LONG pic_link_alloc_staging(struct PicLink *l, ULONG wanted)
{
	ULONG waited = 0;

	wanted &= ~(ULONG)(STAGING_ROUND - 1);
	if (wanted < A314PIC_MIN_STAGING)
		wanted = A314PIC_MIN_STAGING;

	for (;;)
	{
		ULONG largest = AvailMem(MEMF_A314 | MEMF_LARGEST);
		ULONG size = wanted;

		if (largest)
		{
			/*
			 * Bands as large as possible: the time goes into the
			 * round trip of each. Leave the others a little.
			 */
			if (size + STAGING_RESERVE > largest)
				size = (largest > STAGING_RESERVE ?
					largest - STAGING_RESERVE : 0) &
					~(ULONG)(STAGING_ROUND - 1);
			if (size < A314PIC_MIN_STAGING)
				size = A314PIC_MIN_STAGING;
			if (try_alloc(l, size))
				return 0;
		}
		else
		{
			/* Clockport: the memory cannot be addressed. */
			for (; size >= A314PIC_MIN_STAGING;
			     size -= A314PIC_MIN_STAGING)
			{
				ULONG address = AllocMemA314(size);

				if (address != INVALID_A314_ADDRESS)
				{
					l->staging = 0;
					l->staging_address = address;
					l->staging_size = size;
					l->staging_allocated = 1;
					return 0;
				}
			}
		}

		/* Another picture may be loading; wait for it to finish. */
		if (waited >= l->timeout * TICKS_PER_SECOND)
			return PICERR_NO_MEMORY;
		if (SetSignal(0, 0) & l->break_mask)
			return PICERR_BREAK;
		Delay(RETRY_TICKS);
		waited += RETRY_TICKS;
	}
}

void pic_link_set_timeout(struct PicLink *l, ULONG timeout)
{
	l->timeout = timeout;
}

static UBYTE link_stage_peek(void *ctx, ULONG offset)
{
	struct PicLink *l = ctx;

	return *(volatile UBYTE *)(l->staging + offset);
}

/*
 * Between two looks at the staging buffer. Bands follow each other within a
 * millisecond or two, so this spins at first; a Pi that takes longer is
 * waited for a tick at a time.
 */
static LONG link_idle(void *ctx, ULONG count)
{
	struct PicLink *l = ctx;

	if (!l->connected)
		return PICERR_STREAM;
	/* A posted read notices what the Pi has to say meanwhile. */
	if (!l->pending[R_READ])
		start(l, R_READ, A314_READ, l->read_buffer, A314PIC_READ_SIZE);
	if (CheckIO((struct IORequest *)l->io[R_READ]))
		return 1;
	if (SetSignal(0, 0) & l->break_mask)
		return PICERR_BREAK;
	if (count >= SPIN_CALLS)
	{
		if (count - SPIN_CALLS >= l->timeout * TICKS_PER_SECOND)
			return PICERR_TIMEOUT;
		Delay(1);
	}
	return 0;
}

void pic_link_attach(struct PicLink *l, struct PicSession *s)
{
	s->io.ctx = l;
	s->io.send = link_send;
	s->io.receive = link_receive;
	s->io.stage_write = link_stage_write;
	s->io.stage_read = link_stage_read;
	/* Only memory the processor reaches itself can be watched. */
	s->io.stage_peek = l->staging ? link_stage_peek : 0;
	s->io.idle = l->staging ? link_idle : 0;
	s->staging_address = l->staging_address;
	s->staging_size = l->staging_size;
}

struct PicLink *pic_link_open(ULONG timeout, ULONG break_mask, LONG *error)
{
	static UWORD counter;
	struct DateStamp now;
	struct PicLink *l;
	int i;

	*error = PICERR_NO_MEMORY;
	l = AllocVec(sizeof(*l), MEMF_PUBLIC | MEMF_CLEAR);
	if (!l)
		return 0;
	l->timeout = timeout;
	l->break_mask = break_mask;

	l->port = CreateMsgPort();
	l->timer_port = CreateMsgPort();
	if (!l->port || !l->timer_port)
		goto fail;
	l->timer = (struct timerequest *)
		CreateIORequest(l->timer_port, sizeof(struct timerequest));
	for (i = 0; i < R_COUNT; i++)
	{
		l->io[i] = (struct A314_IORequest *)CreateIORequest(
			l->port, sizeof(struct A314_IORequest));
		if (!l->io[i])
			goto fail;
	}
	if (!l->timer)
		goto fail;
	if (OpenDevice(TIMERNAME, UNIT_VBLANK, (struct IORequest *)l->timer, 0))
		goto fail;
	l->timer_open = 1;

	*error = PICERR_NO_SERVICE;
	if (OpenDevice(A314_NAME, 0, (struct IORequest *)l->io[R_CONNECT], 0))
		goto fail;
	l->device_open = 1;
	A314Base = &l->io[R_CONNECT]->a314_Request.io_Device->dd_Library;
	for (i = 0; i < R_COUNT; i++)
	{
		if (i == R_CONNECT)
			continue;
		l->io[i]->a314_Request.io_Device =
			l->io[R_CONNECT]->a314_Request.io_Device;
		l->io[i]->a314_Request.io_Unit =
			l->io[R_CONNECT]->a314_Request.io_Unit;
	}

	/* Unique among this task's channels, including ones still closing. */
	DateStamp(&now);
	Forbid();
	counter++;
	l->socket = ((ULONG)counter << 16) ^ (ULONG)l ^
		    (ULONG)now.ds_Tick;
	Permit();

	start(l, R_CONNECT, A314_CONNECT, A314PIC_SERVICE,
	      sizeof(A314PIC_SERVICE) - 1);
	*error = wait_for(l, R_CONNECT, timeout);
	if (!*error &&
	    l->io[R_CONNECT]->a314_Request.io_Error != A314_CONNECT_OK)
		*error = PICERR_NO_SERVICE;
	if (*error)
		goto fail;
	l->connected = 1;
	return l;

fail:
	pic_link_close(l, 0);
	return 0;
}

/* Both directions end with EOS. Returns 0 if that did not work out. */
static int end_stream(struct PicLink *l)
{
	int limit;

	l->break_mask = 0;
	start(l, R_EOS, A314_EOS, 0, 0);
	if (wait_for(l, R_EOS, CLOSE_TIMEOUT) ||
	    l->io[R_EOS]->a314_Request.io_Error != A314_EOS_OK)
		return 0;

	for (limit = 0; limit < 16; limit++)
	{
		UBYTE error;

		if (!l->pending[R_READ])
			start(l, R_READ, A314_READ, l->read_buffer,
			      A314PIC_READ_SIZE);
		if (wait_for(l, R_READ, CLOSE_TIMEOUT))
			return 0;
		error = l->io[R_READ]->a314_Request.io_Error;
		if (error == A314_READ_EOS)
			return 1;
		if (error != A314_READ_OK)
			return 0;
	}
	return 0;
}

void pic_link_close(struct PicLink *l, int clean)
{
	int i;

	if (!l)
		return;

	if (l->connected || l->pending[R_CONNECT])
	{
		if (!clean || !l->connected || l->pending[R_WRITE] ||
		    !end_stream(l))
		{
			/*
			 * A reset is answered at once and returns every other
			 * request on the channel.
			 */
			start(l, R_RESET, A314_RESET, 0, 0);
			finish(l, R_RESET);
			/*
			 * Writes the Pi had already queued may still arrive:
			 * give them time before the staging buffer is reused.
			 */
			if (!clean)
				Delay(TICKS_PER_SECOND);
		}
		for (i = 0; i < R_COUNT; i++)
			if (l->pending[i])
				finish(l, i);
	}

	if (l->staging_allocated)
	{
		if (l->staging)
			FreeMem(l->staging, l->staging_size);
		else
			FreeMemA314(l->staging_address, l->staging_size);
	}
	if (l->device_open)
		CloseDevice((struct IORequest *)l->io[R_CONNECT]);
	if (l->timer_open)
		CloseDevice((struct IORequest *)l->timer);
	for (i = 0; i < R_COUNT; i++)
		if (l->io[i])
			DeleteIORequest(l->io[i]);
	if (l->timer)
		DeleteIORequest(l->timer);
	if (l->port)
		DeleteMsgPort(l->port);
	if (l->timer_port)
		DeleteMsgPort(l->timer_port);
	FreeVec(l);
}
