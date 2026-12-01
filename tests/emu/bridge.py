#!/usr/bin/env python3
"""Joins fakea314 in an emulated Amiga to the real a314pic service.

usage: bridge.py [port]

Only byte order and framing are translated; the service runs as it does under
a314d, and the memory it reads and writes is the emulated Amiga's.
"""

import os
import select
import socket
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SERVICE = os.path.join(HERE, '..', '..', 'pi', 'a314pic.py')

READ_MEM_REQ, WRITE_MEM_REQ = 5, 7


def messages(buffer, header):
    while len(buffer) >= header.size:
        length, stream, kind = header.unpack_from(buffer)
        end = header.size + length
        if len(buffer) < end:
            return
        payload = bytes(buffer[header.size:end])
        del buffer[:end]
        yield kind, stream, payload


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 4314
    amiga_header = struct.Struct('>IIB')
    pi_header = struct.Struct('=IIB')

    server = socket.socket()
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(('127.0.0.1', port))
    server.listen(1)
    print(f'bridge: waiting on port {port}', flush=True)

    while True:
        amiga, _ = server.accept()
        print('bridge: the Amiga connected', flush=True)
        pi, theirs = socket.socketpair()
        service = subprocess.Popen(
            [sys.executable, SERVICE, '-ondemand', str(theirs.fileno())],
            pass_fds=[theirs.fileno()])
        theirs.close()
        buffers = {amiga: bytearray(), pi: bytearray()}
        counts = {}
        open_ = True
        while open_:
            ready, _, _ = select.select([amiga, pi], [], [])
            for source in ready:
                try:
                    data = source.recv(65536)
                except ConnectionResetError:
                    data = b''
                if not data:
                    open_ = False
                    break
                buffers[source] += data
                from_amiga = source is amiga
                header = amiga_header if from_amiga else pi_header
                for kind, stream, payload in messages(buffers[source], header):
                    counts[kind] = counts.get(kind, 0) + 1
                    if not from_amiga and kind == READ_MEM_REQ:
                        payload = struct.pack(
                            '>II', *struct.unpack('=II', payload))
                    elif not from_amiga and kind == WRITE_MEM_REQ:
                        payload = struct.pack(
                            '>I', struct.unpack_from('=I', payload)[0]
                        ) + payload[4:]
                    out = pi_header if from_amiga else amiga_header
                    try:
                        (pi if from_amiga else amiga).sendall(
                            out.pack(len(payload), stream, kind) + payload)
                    except (BrokenPipeError, ConnectionResetError):
                        open_ = False
                        break
        print(f'bridge: closed; messages by type: {counts}', flush=True)
        amiga.close()
        pi.close()
        service.wait(timeout=20)


if __name__ == '__main__':
    main()
