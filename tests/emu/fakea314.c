/*
 * A stand-in for the TF4060's a314.device, for testing under an emulator with
 * bsdsocket.library. Run it in the background: it adds an a314.device with a
 * 14 KB MEMF_A314 region, and tunnels channels and memory requests over TCP to
 * bridge.py on the host, which runs the real a314pic service.
 *
 *   fakea314 [port]
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/devices.h>
#include <exec/execbase.h>
#include <exec/errors.h>
#include <dos/dos.h>

#include <proto/exec.h>
#include <proto/dos.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../a314/a314.h"

#define SRAM_SIZE (14 * 1024)
#define CHANNELS 16
#define BUFFER_SIZE (32 * 1024)

/* Messages, as between a314d and its clients, but big-endian. */
enum {
	MSG_READ_MEM_REQ = 5, MSG_READ_MEM_RES = 6,
	MSG_WRITE_MEM_REQ = 7, MSG_WRITE_MEM_RES = 8,
	MSG_CONNECT = 9, MSG_CONNECT_RESPONSE = 10,
	MSG_DATA = 11, MSG_EOS = 12, MSG_RESET = 13
};

struct SockAddr
{
	UBYTE length, family;
	UWORD port;
	ULONG address;
	UBYTE zero[8];
};

struct Library *SocketBase;

LONG __socket(__reg("a6") struct Library *, __reg("d0") LONG,
	      __reg("d1") LONG, __reg("d2") LONG) = "\tjsr\t-30(a6)";
LONG __connect(__reg("a6") struct Library *, __reg("d0") LONG,
	       __reg("a0") void *, __reg("d1") LONG) = "\tjsr\t-54(a6)";
LONG __send(__reg("a6") struct Library *, __reg("d0") LONG,
	    __reg("a0") const void *, __reg("d1") LONG,
	    __reg("d2") LONG) = "\tjsr\t-66(a6)";
LONG __recv(__reg("a6") struct Library *, __reg("d0") LONG,
	    __reg("a0") void *, __reg("d1") LONG,
	    __reg("d2") LONG) = "\tjsr\t-78(a6)";
LONG __CloseSocket(__reg("a6") struct Library *,
		   __reg("d0") LONG) = "\tjsr\t-120(a6)";
LONG __WaitSelect(__reg("a6") struct Library *, __reg("d0") LONG,
		  __reg("a0") ULONG *, __reg("a1") ULONG *,
		  __reg("a2") ULONG *, __reg("a3") void *,
		  __reg("d1") ULONG *) = "\tjsr\t-126(a6)";

struct Queued
{
	struct Queued *next;
	ULONG length;
	UBYTE data[256];
};

struct Channel
{
	int used;
	struct Task *task;
	ULONG socket, stream;
	struct A314_IORequest *connect, *read;
	struct Queued *head, *tail;
	int eos_received, eos_sent, eos_given;
};

static struct Channel channels[CHANNELS];
static struct MsgPort *port;
static UBYTE *sram;
static LONG host;
static ULONG next_stream = 1;

static void to_host(const void *data, ULONG length)
{
	const UBYTE *p = data;

	while (length)
	{
		LONG sent = __send(SocketBase, host, p, length, 0);

		if (sent <= 0)
		{
			puts("fakea314: the bridge is gone");
			exit(20);
		}
		p += sent;
		length -= sent;
	}
}

static void send_message(UBYTE type, ULONG stream, const void *data,
			 ULONG length)
{
	UBYTE head[9];

	memcpy(head, &length, 4);
	memcpy(head + 4, &stream, 4);
	head[8] = type;
	to_host(head, 9);
	if (length)
		to_host(data, length);
}

static void reply(struct A314_IORequest *io, int error)
{
	io->a314_Request.io_Error = error;
	ReplyMsg(&io->a314_Request.io_Message);
}

static void close_channel(struct Channel *c)
{
	if (c->connect)
		reply(c->connect, A314_CONNECT_RESET);
	if (c->read)
	{
		c->read->a314_Length = 0;
		reply(c->read, A314_READ_RESET);
	}
	while (c->head)
	{
		struct Queued *q = c->head;

		c->head = q->next;
		FreeMem(q, sizeof(*q));
	}
	memset(c, 0, sizeof(*c));
}

static void maybe_finished(struct Channel *c)
{
	if (c->eos_sent && c->eos_given)
		close_channel(c);
}

static void deliver(struct Channel *c)
{
	struct A314_IORequest *io = c->read;

	if (!io)
		return;
	if (c->head)
	{
		struct Queued *q = c->head;

		if ((ULONG)io->a314_Length < q->length)
		{
			/* The real driver resets the channel for this. */
			puts("fakea314: a read buffer is too small");
			send_message(MSG_RESET, c->stream, 0, 0);
			close_channel(c);
			return;
		}
		c->head = q->next;
		if (!c->head)
			c->tail = 0;
		memcpy(io->a314_Buffer, q->data, q->length);
		io->a314_Length = q->length;
		c->read = 0;
		reply(io, A314_READ_OK);
		FreeMem(q, sizeof(*q));
	}
	else if (c->eos_received)
	{
		io->a314_Length = 0;
		c->read = 0;
		c->eos_given = 1;
		reply(io, A314_READ_EOS);
		maybe_finished(c);
	}
}

static void request(struct A314_IORequest *io)
{
	struct Task *task = io->a314_Request.io_Message.mn_ReplyPort->mp_SigTask;
	struct Channel *c = 0;
	int i;

	for (i = 0; i < CHANNELS; i++)
		if (channels[i].used && channels[i].task == task &&
		    channels[i].socket == io->a314_Socket)
			c = &channels[i];

	switch (io->a314_Request.io_Command)
	{
	case A314_CONNECT:
		if (c)
		{
			reply(io, A314_CONNECT_SOCKET_IN_USE);
			return;
		}
		for (i = 0; i < CHANNELS && channels[i].used; i++)
			;
		if (i == CHANNELS)
		{
			reply(io, A314_CONNECT_RESET);
			return;
		}
		c = &channels[i];
		/* A leak of A314 memory shows here. */
		printf("fakea314: connect, %lu bytes of A314 memory free\n",
		       AvailMem(MEMF_A314));
		fflush(stdout);
		c->used = 1;
		c->task = task;
		c->socket = io->a314_Socket;
		c->stream = next_stream;
		next_stream += 2;
		c->connect = io;
		send_message(MSG_CONNECT, c->stream, io->a314_Buffer,
			     io->a314_Length);
		return;

	case A314_READ:
		if (!c || c->read || c->connect)
		{
			io->a314_Length = 0;
			reply(io, A314_READ_RESET);
			return;
		}
		c->read = io;
		deliver(c);
		return;

	case A314_WRITE:
		if (!c || c->connect || c->eos_sent || io->a314_Length > 252)
		{
			reply(io, A314_WRITE_RESET);
			return;
		}
		send_message(MSG_DATA, c->stream, io->a314_Buffer,
			     io->a314_Length);
		reply(io, A314_WRITE_OK);
		return;

	case A314_EOS:
		if (!c || c->eos_sent)
		{
			reply(io, A314_EOS_RESET);
			return;
		}
		send_message(MSG_EOS, c->stream, 0, 0);
		c->eos_sent = 1;
		reply(io, A314_EOS_OK);
		maybe_finished(c);
		return;

	case A314_RESET:
		reply(io, A314_RESET_OK);
		if (c)
		{
			send_message(MSG_RESET, c->stream, 0, 0);
			close_channel(c);
		}
		return;

	default:
		reply(io, IOERR_NOCMD);
	}
}

static void from_host(UBYTE type, ULONG stream, UBYTE *data, ULONG length)
{
	struct Channel *c = 0;
	ULONG address, size;
	int i;

	if (type == MSG_READ_MEM_REQ)
	{
		memcpy(&address, data, 4);
		memcpy(&size, data + 4, 4);
		if (address + size > SRAM_SIZE)
		{
			puts("fakea314: read outside the memory");
			exit(20);
		}
		send_message(MSG_READ_MEM_RES, 0, sram + address, size);
		return;
	}
	if (type == MSG_WRITE_MEM_REQ)
	{
		memcpy(&address, data, 4);
		if (address + length - 4 > SRAM_SIZE)
		{
			puts("fakea314: write outside the memory");
			exit(20);
		}
		CopyMem(data + 4, sram + address, length - 4);
		send_message(MSG_WRITE_MEM_RES, 0, 0, 0);
		return;
	}

	for (i = 0; i < CHANNELS; i++)
		if (channels[i].used && channels[i].stream == stream)
			c = &channels[i];
	if (!c)
		return;

	switch (type)
	{
	case MSG_CONNECT_RESPONSE:
		if (c->connect)
		{
			struct A314_IORequest *io = c->connect;

			c->connect = 0;
			if (data[0])
			{
				reply(io, A314_CONNECT_UNKNOWN_SERVICE);
				close_channel(c);
			}
			else
				reply(io, A314_CONNECT_OK);
		}
		break;
	case MSG_DATA:
	{
		struct Queued *q = AllocMem(sizeof(*q), MEMF_ANY);

		if (!q || length > sizeof(q->data))
			exit(20);
		q->next = 0;
		q->length = length;
		memcpy(q->data, data, length);
		if (c->tail)
			c->tail->next = q;
		else
			c->head = q;
		c->tail = q;
		deliver(c);
		break;
	}
	case MSG_EOS:
		c->eos_received = 1;
		deliver(c);
		break;
	case MSG_RESET:
		close_channel(c);
		break;
	}
}

/*
 * Takes the region off the top of fast memory, so that no other memory header
 * covers it: FreeMem() picks the header by address, and the TF4060's SRAM is
 * an address range of its own.
 */
static UBYTE *private_region(ULONG size)
{
	UBYTE *p;
	struct Node *node;
	int found = 0;

	Forbid();
	p = AllocMem(size, MEMF_FAST | MEMF_REVERSE);
	for (node = SysBase->MemList.lh_Head; p && node->ln_Succ;
	     node = node->ln_Succ)
	{
		struct MemHeader *mh = (struct MemHeader *)node;

		if ((UBYTE *)mh->mh_Upper == p + size)
		{
			mh->mh_Upper = p;
			found = 1;
			break;
		}
	}
	Permit();
	if (!found)
		return 0;
	memset(p, 0, size);
	return p;
}

/* --- The device --------------------------------------------------------- */

static void dev_open(__reg("a6") struct Library *base,
		     __reg("a1") struct IORequest *io)
{
	base->lib_OpenCnt++;
	io->io_Error = 0;
	io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
}

static ULONG dev_close(__reg("a6") struct Library *base)
{
	base->lib_OpenCnt--;
	return 0;
}

static ULONG dev_nothing(void)
{
	return 0;
}

static void dev_begin_io(__reg("a1") struct IORequest *io)
{
	io->io_Flags &= ~IOF_QUICK;
	PutMsg(port, &io->io_Message);
}

static ULONG dev_translate(__reg("a0") UBYTE *address)
{
	if (address >= sram && address < sram + SRAM_SIZE)
		return address - sram;
	return INVALID_A314_ADDRESS;
}

static ULONG dev_alloc(__reg("d0") ULONG length)
{
	UBYTE *p = AllocMem(length, MEMF_A314);

	return p ? (ULONG)(p - sram) : INVALID_A314_ADDRESS;
}

static void dev_free(__reg("d0") ULONG address, __reg("d1") ULONG length)
{
	FreeMem(sram + address, length);
}

static void dev_write(__reg("d0") ULONG address, __reg("a0") void *src,
		      __reg("d1") ULONG length)
{
	CopyMem(src, sram + address, length);
}

static void dev_read(__reg("a0") void *dst, __reg("d0") ULONG address,
		     __reg("d1") ULONG length)
{
	CopyMem(sram + address, dst, length);
}

static const APTR vectors[] =
{
	(APTR)dev_open, (APTR)dev_close, (APTR)dev_nothing, (APTR)dev_nothing,
	(APTR)dev_begin_io, (APTR)dev_nothing, (APTR)dev_translate,
	(APTR)dev_alloc, (APTR)dev_free, (APTR)dev_write, (APTR)dev_read,
	(APTR)-1
};

static char device_name[] = "a314.device";
static char memory_name[] = "A314-fake";

int main(int argc, char **argv)
{
	static UBYTE buffer[BUFFER_SIZE];
	struct SockAddr addr = { 0 };
	struct Library *device;
	ULONG have = 0;

	SocketBase = OpenLibrary("bsdsocket.library", 0);
	if (!SocketBase)
	{
		puts("fakea314: no bsdsocket.library");
		return 20;
	}
	host = __socket(SocketBase, 2, 1, 0);
	addr.length = sizeof(addr);
	addr.family = 2;
	addr.port = argc > 1 ? atoi(argv[1]) : 4314;
	addr.address = 0x7f000001;
	if (host < 0 || __connect(SocketBase, host, &addr, sizeof(addr)))
	{
		puts("fakea314: cannot reach the bridge");
		return 20;
	}

	port = CreateMsgPort();
	sram = private_region(SRAM_SIZE);
	device = (struct Library *)MakeLibrary((APTR)vectors, 0, 0,
					       sizeof(struct Device), 0);
	if (!port || !sram || !device)
		return 20;
	AddMemList(SRAM_SIZE, MEMF_A314, -128, sram, memory_name);
	device->lib_Node.ln_Type = NT_DEVICE;
	device->lib_Node.ln_Name = device_name;
	device->lib_Version = 40;
	AddDevice((struct Device *)device);
	puts("fakea314: ready");
	fflush(stdout);

	/* The device and its memory stay: this never returns normally. */
	for (;;)
	{
		ULONG readable[8] = { 0 };
		ULONG signals = 1UL << port->mp_SigBit;
		struct Message *msg;

		readable[host >> 5] |= 1UL << (host & 31);
		__WaitSelect(SocketBase, host + 1, readable, 0, 0, 0,
			     &signals);
		while ((msg = GetMsg(port)))
			request((struct A314_IORequest *)msg);

		if (readable[host >> 5] & (1UL << (host & 31)))
		{
			LONG got = __recv(SocketBase, host, buffer + have,
					  BUFFER_SIZE - have, 0);
			ULONG used = 0;

			if (got <= 0)
			{
				puts("fakea314: the bridge closed");
				return 20;
			}
			have += got;
			while (have - used >= 9)
			{
				ULONG length, stream;

				memcpy(&length, buffer + used, 4);
				memcpy(&stream, buffer + used + 4, 4);
				if (have - used < 9 + length)
					break;
				from_host(buffer[used + 8], stream,
					  buffer + used + 9, length);
				used += 9 + length;
			}
			have -= used;
			memmove(buffer, buffer + used, have);
		}
	}
}
