"""TCP live waveform stream receiver.

Talks to the firmware's ``ACQ:STREAM?`` command. While the board samples and
records to its TF card, the firmware pushes decimated binary waveform frames
over the same TCP socket. This module receives/decodes those frames for a live
plot, then consumes the trailing SCPI binary block so the host can still save
the full-resolution capture to H5/MAT.

The official serial command set and the stock ``ACQ:SAMPLE?`` TCP path are not
touched: this is an additive command handled only over TCP.

Frame layout (little endian, see firmware TcpStreamSenderTask)::

    magic[4] = b"OSLV" | n(uint16) | decim(uint16) | fs(float32) | seq(uint32)
    payload  = n * 18 bytes (8 ch x 18-bit packed, same as .OASISraw)
"""

from __future__ import annotations

import socket
import struct
from typing import Callable, Optional

import numpy as np
from PyQt6.QtCore import QThread, pyqtSignal

MAGIC = b"OSLV"
HEADER_BYTES = 16
BYTES_PER_SAMPLE = 18
_CHANNELS = 8


def decode_payload(raw_bytes: bytes, n_samples: int, voltage_range, bits_per_sample: int = 18):
    """Decode packed 18-byte frames into an (8, n) voltage array.

    Bit n of every byte belongs to channel n, most-significant bit first
    (byte 0 bit 7 -> channel-0 MSB). Same mapping as oasis_api.
    """
    raw = np.frombuffer(raw_bytes, dtype=np.uint8).reshape(n_samples, BYTES_PER_SAMPLE)
    bit_divider = 2 ** int(bits_per_sample) / 2
    vr = np.asarray(voltage_range, dtype=float)
    channel_bits = np.zeros((n_samples, _CHANNELS), dtype=np.int32)
    shifts = np.arange(17, -1, -1, dtype=np.int32)
    weights = 1 << shifts
    for n in range(_CHANNELS):
        bits = (raw & (1 << n)) >> n
        channel_bits[:, n] = np.dot(bits, weights)
    channel_bits = channel_bits.T
    return np.where(
        channel_bits / bit_divider <= 1,
        (channel_bits * vr[:, None]) / bit_divider,
        ((channel_bits - 2 * bit_divider) / bit_divider) * vr[:, None],
    )


class TcpLiveStreamThread(QThread):
    """Run one ``ACQ:STREAM?`` acquisition off the GUI thread.

    Emits one ``frame`` signal per received waveform frame and, on success,
    stores the full-resolution data into ``self.full_data`` / ``self.t`` so the
    caller can save H5/MAT exactly like a normal acquisition.
    """

    frame = pyqtSignal(object)  # dict(time, data, decim, fs, seq)
    log = pyqtSignal(str)
    progress = pyqtSignal(int)
    failed = pyqtSignal(str)
    finished_ok = pyqtSignal(object)

    def __init__(
        self,
        sock: socket.socket,
        params: str,
        voltage_range,
        bits_per_sample: int = 18,
        parent=None,
    ):
        super().__init__(parent)
        # Reuse the GUI's already-established TCP connection (board.sock).
        # The firmware TCP server is single-client and processes one socket in
        # a blocking recv loop; opening a second connection would never be
        # accepted, so the stream command would time out.
        self._sock = sock
        self.params = params
        self.voltage_range = list(voltage_range)
        self.bits_per_sample = int(bits_per_sample)
        self.full_data: Optional[np.ndarray] = None
        self.t: Optional[np.ndarray] = None
        self.frame_count = 0
        self._close_sock = False  # caller owns the socket; do not close it
        self._old_timeout = None
        self._abort = False

    def abort(self) -> None:
        self._abort = True
        # Do not shutdown() the shared board socket: the GUI reuses it for
        # subsequent commands. The reader loop checks _abort on each frame;
        # a 30 s socket timeout bounds the worst case.

    def _recv_exact(self, n: int) -> bytes:
        buf = bytearray()
        while len(buf) < n:
            chunk = self._sock.recv(n - len(buf))
            if not chunk:
                raise ConnectionError("TCP connection closed during stream")
            buf.extend(chunk)
        return bytes(buf)

    def run(self) -> None:
        try:
            self._run_impl()
        except Exception as exc:  # pragma: no cover - safety net
            self.failed.emit(str(exc))
        finally:
            # Restore the shared socket's original timeout for later commands.
            if self._sock is not None and self._old_timeout is not None:
                try:
                    self._sock.settimeout(self._old_timeout)
                except OSError:
                    pass

    def _run_impl(self) -> None:
        self.log.emit("[LIVE] Using existing device connection...")
        self._old_timeout = self._sock.gettimeout()
        self._sock.settimeout(30)
        cmd = f"ACQ:STREAM?{self.params}\n" if self.params else "ACQ:STREAM?\n"
        self._sock.sendall(cmd.encode("utf-8"))
        self.log.emit(f"[LIVE] Sent: {cmd.strip()}")

        # Status line (text) until the first binary frame or an error.
        header = bytearray()
        status_seen = False
        while not status_seen:
            b = self._recv_exact(1)
            header.extend(b)
            if header.endswith(b"Streaming..."):
                status_seen = True
                self.log.emit("[LIVE] Streaming started.")
                break
            if header.endswith(b"\n"):
                line = bytes(header).decode("utf-8", errors="replace").strip()
                if line.startswith("ERR:"):
                    self.failed.emit(line)
                    return
                header = bytearray()
            if len(header) > 512:
                header = bytearray()

        t0 = 0
        buf = bytearray()

        def fill(need: int) -> None:
            while len(buf) < need:
                chunk = self._sock.recv(65536)
                if not chunk:
                    raise ConnectionError("TCP connection closed during stream")
                buf.extend(chunk)

        def take(n: int) -> bytes:
            while len(buf) < n:
                chunk = self._sock.recv(65536)
                if not chunk:
                    raise ConnectionError("TCP connection closed during data block")
                buf.extend(chunk)
            out = bytes(buf[:n])
            del buf[:n]
            return out

        # Binary waveform frames until the SCPI binary block (#<len>...) starts.
        # The firmware mirrors its SerialPrintf log lines onto this same socket,
        # so log text, waveform frames and finally the trailing data block all
        # share one byte stream. Advance conservatively, ONE byte at a time:
        # never bulk-drop the buffer, because that used to swallow the incoming
        # data block header (and its payload), leaving recv() to block until the
        # 30 s timeout.
        saw_block = False
        while not saw_block and not self._abort:
            fill(1)
            if buf[0] == ord("#"):
                del buf[0]
                saw_block = True
                break
            magic_at = buf.find(MAGIC)
            if magic_at < 0:
                # No complete magic in the buffer. Keep a byte that might be
                # the start of a split magic; drop every other byte singly so
                # an upcoming '#' (data block) can never be discarded.
                if buf[0] == MAGIC[0]:
                    fill(len(MAGIC))
                    if bytes(buf[: len(MAGIC)]) != MAGIC:
                        del buf[0]
                else:
                    del buf[0]
                continue
            if magic_at > 0:
                del buf[:magic_at]  # drop log/garbage bytes before the magic
            del buf[: len(MAGIC)]  # consume magic
            fill(HEADER_BYTES - len(MAGIC))
            n, decim, fs, seq = struct.unpack(
                "<HHfI", bytes(buf[: HEADER_BYTES - len(MAGIC)])
            )
            del buf[: HEADER_BYTES - len(MAGIC)]
            if n <= 0 or n > 4096:
                continue
            payload = take(n * BYTES_PER_SAMPLE)
            data = decode_payload(payload, n, self.voltage_range, self.bits_per_sample)
            time_axis = (t0 + np.arange(n) * decim) / fs if fs > 0 else np.arange(n)
            t0 += n * decim
            self.frame_count += 1
            if self.frame_count == 1 or self.frame_count % 30 == 0:
                self.log.emit(
                    f"[LIVE] frame #{self.frame_count}: n={n} decim={decim} "
                    f"fs={fs:.1f} seq={seq}"
                )
            self.frame.emit(
                {"time": time_axis, "data": data, "decim": decim, "fs": fs, "seq": seq}
            )

        if self._abort:
            self.failed.emit("Aborted")
            return

        # SCPI binary block: #<numDigits><dataLen><bytes>\n. Any bytes left in
        # buf precede the digits.
        digits = int(take(1).decode("ascii"))
        data_len = int(take(digits).decode("ascii"))
        self.log.emit(f"[LIVE] Receiving full capture ({data_len} bytes)...")
        data_bytes = take(data_len)
        try:
            self._sock.recv(1)  # trailing newline
        except OSError:
            pass

        n_samples = len(data_bytes) // BYTES_PER_SAMPLE
        self.full_data = decode_payload(data_bytes, n_samples, self.voltage_range,
                                        self.bits_per_sample)
        # The recorded data uses the requested f_sample, which the caller knows;
        # it is set on the board object from its configured parameters.
        self.t = None
        self.progress.emit(100)
        self.log.emit(f"[LIVE] Received {self.frame_count} waveform frames.")
        self.log.emit("[LIVE] Acquisition finished.")
        self.finished_ok.emit(self)
