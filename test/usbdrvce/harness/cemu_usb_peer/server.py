"""TCP server that answers CEmu bridge events with a Python peer model."""
from __future__ import annotations

import socket
import struct
import threading
import traceback
from typing import Callable, List, Optional

from .protocol import Event, EventType, decode, frame


class BridgeServer:
    """Accepts bridge connections; one fresh model per connection (per plug).

    ``factory`` builds the peer model; the model's ``handle(event)`` returns
    the reply event. Every exchange is appended to ``trace`` as text.
    """

    def __init__(self, factory: Callable[[], object], host: str = "127.0.0.1", port: int = 0,
                 trace: bool = True):
        self.factory = factory
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind((host, port))
        self.sock.listen(4)
        self.address = "%s:%d" % self.sock.getsockname()
        self.trace_enabled = trace
        self.trace: List[str] = []
        self.models: List[object] = []
        self.errors: List[str] = []
        self.lock = threading.Lock()
        self._thread = threading.Thread(target=self._accept_loop, daemon=True)
        self._closing = False
        self._thread.start()

    @property
    def model(self) -> Optional[object]:
        """The model of the most recent connection."""
        return self.models[-1] if self.models else None

    def _accept_loop(self) -> None:
        while not self._closing:
            try:
                conn, _ = self.sock.accept()
            except OSError:
                return
            conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            model = self.factory()
            with self.lock:
                self.models.append(model)
            # The emulator is blocked while we answer, so serve inline.
            self._serve(conn, model)

    def _recv(self, conn: socket.socket, size: int) -> bytes:
        data = bytearray()
        while len(data) < size:
            chunk = conn.recv(size - len(data))
            if not chunk:
                raise EOFError
            data += chunk
        return bytes(data)

    def _serve(self, conn: socket.socket, model) -> None:
        try:
            while True:
                (size,) = struct.unpack("<I", self._recv(conn, 4))
                ev = decode(self._recv(conn, size))
                try:
                    reply = model.handle(ev)
                except Exception:  # a model bug must not wedge the emulator
                    self.errors.append(traceback.format_exc())
                    reply = ev.reply(EventType.DESTROY if ev.type != EventType.DESTROY
                                     else EventType.NO_EVENT)
                if self.trace_enabled and (ev.type != EventType.NO_EVENT or
                                           reply.type != EventType.NO_EVENT):
                    with self.lock:
                        self.trace.append(f"<- {ev.describe()}  -> {reply.describe()}")
                conn.sendall(frame(reply))
                if ev.type == EventType.DESTROY:
                    break
        except (EOFError, ConnectionError):
            pass
        finally:
            conn.close()

    def close(self) -> None:
        self._closing = True
        try:
            self.sock.close()
        except OSError:
            pass
