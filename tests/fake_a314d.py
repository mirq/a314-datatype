"""Stands in for a314d and the Amiga, to test the real a314pic service.

The service is started the way a314d starts on-demand services, with one end
of a socket pair. SRAM is a bytearray the size of the TF4060's window.
"""

import os
import random
import select
import socket
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
PI_DIR = os.path.join(HERE, '..', 'pi')
sys.path.insert(0, PI_DIR)
sys.path.append(os.path.join(HERE, '..', 'a314'))

from a314d import A314d                         # noqa: E402

import a314pic_protocol as proto                # noqa: E402

HEADER = struct.Struct('=IIB')
SRAM_SIZE = 15 * 1024


class FakeA314d:
    def __init__(self, fsconf=None, stall=0.0, seed=1, log=None):
        self.sram = bytearray(b'\xaa' * SRAM_SIZE)
        self.stall = stall          # chance of a slow memory transfer
        self.random = random.Random(seed)
        self.clients = {}           # stream id -> FakeAmiga
        self.bytes_moved = 0
        self.largest_transfer = 0
        self.rbuf = bytearray()
        ours, theirs = socket.socketpair()
        self.sock = ours
        env = dict(os.environ)
        if fsconf:
            env['A314PIC_FSCONF'] = fsconf
        self.log = log or subprocess.DEVNULL
        self.proc = subprocess.Popen(
            [sys.executable, os.path.join(PI_DIR, 'a314pic.py'),
             '-ondemand', str(theirs.fileno())],
            pass_fds=[theirs.fileno()], env=env,
            stdout=self.log, stderr=self.log)
        theirs.close()

    def close(self):
        # Let the service finish what it is saying before the socket goes.
        try:
            self.sock.shutdown(socket.SHUT_WR)
            self.sock.settimeout(5)
            while self.sock.recv(65536):
                pass
        except OSError:
            pass
        self.sock.close()
        try:
            self.proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def send(self, msg_type, stream_id, payload=b''):
        self.sock.sendall(HEADER.pack(len(payload), stream_id, msg_type)
                          + payload)

    def _mem(self, address, length):
        assert 0 <= address and address + length <= SRAM_SIZE, \
            f'memory access outside SRAM: {address}+{length}'
        self.bytes_moved += length
        self.largest_transfer = max(self.largest_transfer, length)
        if self.random.random() < self.stall:
            time.sleep(0.03)

    def _handle(self, msg_type, stream_id, payload):
        if msg_type == A314d.MSG_READ_MEM_REQ:
            address, length = struct.unpack('=II', payload)
            self._mem(address, length)
            self.send(A314d.MSG_READ_MEM_RES, 0,
                      bytes(self.sram[address:address + length]))
        elif msg_type == A314d.MSG_WRITE_MEM_REQ:
            address = struct.unpack_from('=I', payload)[0]
            data = payload[4:]
            self._mem(address, len(data))
            for client in self.clients.values():
                client.check_write(address, len(data))
            self.sram[address:address + len(data)] = data
            self.send(A314d.MSG_WRITE_MEM_RES, 0)
            for client in list(self.clients.values()):
                client.wrote()
        elif stream_id in self.clients:
            if msg_type == A314d.MSG_DATA:
                assert len(payload) <= proto.MAX_MESSAGE, 'message too long'
            self.clients[stream_id].receive(msg_type, payload)

    def pump(self, timeout=1.0):
        """Handles what the service has sent. False if nothing came."""
        ready, _, _ = select.select([self.sock], [], [], timeout)
        if not ready:
            return False
        data = self.sock.recv(65536)
        if not data:
            raise RuntimeError('the service exited')
        self.rbuf += data
        while len(self.rbuf) >= HEADER.size:
            length, stream_id, msg_type = HEADER.unpack_from(self.rbuf)
            end = HEADER.size + length
            if len(self.rbuf) < end:
                break
            payload = bytes(self.rbuf[HEADER.size:end])
            del self.rbuf[:end]
            self._handle(msg_type, stream_id, payload)
        return True

    def run(self, clients, timeout=30.0):
        """Runs the clients' sessions until each has finished."""
        for client in clients:
            self.clients[client.stream_id] = client
            client.start(self)
        deadline = time.monotonic() + timeout
        rested = time.monotonic()
        while not all(c.finished for c in clients):
            # A service that polls is never quiet: lazy clients also get
            # their turn after a while.
            if not self.pump(0.05) or time.monotonic() - rested > 0.02:
                rested = time.monotonic()
                for client in clients:
                    if client.lazy and not client.finished:
                        client.idle()
            if time.monotonic() > deadline:
                raise TimeoutError('sessions did not finish: ' + ', '.join(
                    f'{c.stream_id}' for c in clients if not c.finished))
