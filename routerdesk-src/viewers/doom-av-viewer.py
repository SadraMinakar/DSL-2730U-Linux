#!/usr/bin/env python3
"""DLK2 viewer: RGB565 video, remote keys, and local Doom WAD sound effects."""
import argparse
from array import array
from collections import deque
from pathlib import Path
import io
import os
import socket
import struct
import sys
import threading
import time
import tkinter as tk

HOST, PORT = "192.168.1.2", 9090
ROUTER = "192.168.1.1"
HOST = os.environ.get("ROUTERDESK_BIND", HOST)
ROUTER = os.environ.get("ROUTERDESK_PEER", ROUTER)
WIDTH, HEIGHT = 320, 200
FRAME_BYTES = WIDTH * HEIGHT * 2
PPM = f"P6\n{WIDTH} {HEIGHT}\n255\n".encode("ascii")
KEYS = {
    "up": 0xAD, "w": 0xAD, "down": 0xAF, "s": 0xAF,
    "left": 0xAC, "right": 0xAE, "a": 0xA0, "d": 0xA1,
    "control_l": 0xA3, "control_r": 0xA3, "space": 0xA2,
    "shift_l": 0xB6, "shift_r": 0xB6, "alt_l": 0xB8, "alt_r": 0xB8,
    "escape": 27, "return": 13, "tab": 9, "backspace": 127,
    "y": ord("y"), "n": ord("n"),
    **{str(i): ord(str(i)) for i in range(1, 8)},
}


RGB = [bytes((((p >> 11) * 255 + 15) // 31,
              (((p >> 5) & 63) * 255 + 31) // 63,
              ((p & 31) * 255 + 15) // 31)) for p in range(65536)]


RGB_REMAP = [bytes((b, r, g)) for r, g, b in RGB]


def unpack_rgb(frame, remap=False):
    pixels = array("H")
    pixels.frombytes(frame)
    if sys.byteorder != "little":
        pixels.byteswap()
    table = RGB_REMAP if remap else RGB
    return b"".join(table[p] for p in pixels)


def read_exact(conn, size):
    data = bytearray(size)
    view = memoryview(data)
    pos = 0
    while pos < size:
        n = conn.recv_into(view[pos:])
        if not n:
            raise EOFError
        pos += n
    return data


def mus_to_midi(data):
    if data.startswith(b"MThd"):
        return data
    if len(data) < 16 or not data.startswith(b"MUS\x1a"):
        raise ValueError("not a MUS or MIDI track")
    size, start = struct.unpack_from("<HH", data, 4)
    if start < 16 or start + size > len(data):
        raise ValueError("invalid MUS score bounds")
    score = iter(data[start:start + size])
    controllers = (0, 32, 1, 7, 10, 11, 91, 93, 64, 67, 120, 123, 126, 127, 121)
    velocity = [127] * 16
    track = bytearray()
    delta = 0

    def emit(*event):
        nonlocal delta
        vlq = [delta & 127]
        delta >>= 7
        while delta:
            vlq.append(128 | (delta & 127))
            delta >>= 7
        track.extend(reversed(vlq))
        track.extend(event)

    try:
        while True:
            descriptor = next(score)
            kind = (descriptor >> 4) & 7
            ch = descriptor & 15
            midi_ch = 9 if ch == 15 else ch + (ch >= 9)
            if kind == 0:
                emit(0x80 | midi_ch, next(score) & 127, 0)
            elif kind == 1:
                key = next(score)
                if key & 128:
                    velocity[ch] = next(score) & 127
                emit(0x90 | midi_ch, key & 127, velocity[ch])
            elif kind == 2:
                pitch = next(score) << 6
                emit(0xe0 | midi_ch, pitch & 127, pitch >> 7)
            elif kind == 3:
                ctrl = next(score)
                if not 10 <= ctrl <= 14:
                    raise ValueError("invalid MUS system event")
                emit(0xb0 | midi_ch, controllers[ctrl], 0)
            elif kind == 4:
                ctrl, value = next(score), next(score)
                if ctrl == 0:
                    emit(0xc0 | midi_ch, value & 127)
                elif ctrl <= 9:
                    emit(0xb0 | midi_ch, controllers[ctrl], min(value, 127))
                else:
                    raise ValueError("invalid MUS controller")
            elif kind == 6:
                emit(0xff, 0x2f, 0)
                break
            else:
                raise ValueError("unknown MUS event")
            if descriptor & 128:
                for _ in range(4):
                    b = next(score)
                    delta = (delta << 7) | (b & 127)
                    if b < 128:
                        break
                else:
                    raise ValueError("MUS delay is too long")
    except StopIteration as exc:
        raise ValueError("truncated MUS score") from exc
    # Default MIDI tempo is 500 ms per quarter note; 70 PPQN gives 140 MUS ticks/sec.
    return b"MThd" + struct.pack(">IHHH", 6, 0, 1, 70) + b"MTrk" + struct.pack(">I", len(track)) + track


class Audio:
    def __init__(self, wad_path):
        self.mixer = None
        self.status = "SFX off"
        self.cache = {}
        self.music_file = None
        self.music_volume = 0.6
        self.music_status = "Music idle"
        try:
            self.wad = wad_path.read_bytes()
            magic, count, start = struct.unpack_from("<4sII", self.wad)
            if magic != b"IWAD" or start > len(self.wad) or count > (len(self.wad) - start) // 16:
                raise ValueError("invalid IWAD directory")
            self.lumps = {}
            for i in range(count):
                offset, size, name = struct.unpack_from("<II8s", self.wad, start + 16 * i)
                if offset <= len(self.wad) and size <= len(self.wad) - offset:
                    self.lumps[name.rstrip(b"\0").upper()] = (offset, size)
            os.environ.setdefault("PYGAME_HIDE_SUPPORT_PROMPT", "1")
            for sf in ("/usr/share/sounds/sf2/FluidR3_GM.sf2", "/usr/share/sounds/sf2/default-GM.sf2"):
                if Path(sf).is_file():
                    os.environ.setdefault("SDL_SOUNDFONTS", sf)
                    break
            import pygame
            pygame.mixer.init(frequency=22050, size=-16, channels=2, buffer=512, allowedchanges=0)
            pygame.mixer.set_num_channels(32)
            self.mixer = pygame.mixer
            self.status = "SFX on"
        except Exception as exc:
            print(f"Audio disabled: {exc}", file=sys.stderr)

    def sound(self, name):
        if name in self.cache:
            return self.cache[name]
        sound = None
        if name in self.lumps:
            off, length = self.lumps[name]
            if length >= 8:
                fmt, rate, count = struct.unpack_from("<HHI", self.wad, off)
                if fmt == 3 and 4000 <= rate <= 48000 and 48 < count <= length - 8:
                    samples = self.wad[off + 24:off + 8 + count - 16]
                    pcm = array("h")
                    output_count = len(samples) * 22050 // rate
                    for i in range(output_count):
                        sample = (samples[i * rate // 22050] - 128) << 8
                        pcm.extend((sample, sample))
                    sound = self.mixer.Sound(buffer=pcm.tobytes())
        self.cache[name] = sound
        return sound

    @staticmethod
    def pan(channel, vol, sep):
        vol = min(vol, 127) / 127
        sep = min(sep, 254) / 254
        channel.set_volume(vol * min(1, 2 * (1 - sep)), vol * min(1, 2 * sep))

    def music(self, kind, packet):
        if self.mixer is None:
            return
        player = self.mixer.music
        try:
            if kind == b"M":
                name = bytes(packet[1:]).rstrip(b"\0").upper()
                off, size = self.lumps[name]
                source = io.BytesIO(mus_to_midi(self.wad[off:off + size]))
                player.load(source, "mid")
                self.music_file = source
                player.set_volume(self.music_volume)
                player.play(-1 if packet[0] else 0)
                self.music_status = name.decode("ascii", "replace")
            elif kind == b"T":
                player.stop()
                self.music_status = "Music idle"
            elif kind == b"P":
                player.pause()
            elif kind == b"R":
                player.unpause()
            elif kind == b"V":
                self.music_volume = min(packet[0], 127) / 127
                player.set_volume(self.music_volume)
        except Exception as exc:
            self.music_status = "Music error (see terminal)"
            print(f"Music: {exc}", file=sys.stderr, flush=True)

    def event(self, kind, packet):
        if kind in (b"M", b"T", b"P", b"R", b"V"):
            self.music(kind, packet)
            return
        if self.mixer is None or packet[0] >= 32:
            return
        channel = self.mixer.Channel(packet[0])
        if kind == b"S":
            sound = self.sound(bytes(packet[3:]).rstrip(b"\0").upper())
            if sound is not None:
                channel.play(sound)
                self.pan(channel, packet[1], packet[2])
        elif kind == b"U":
            self.pan(channel, packet[1], packet[2])
        else:
            channel.stop()


class Stream:
    def __init__(self):
        self.lock = threading.Lock()
        self.latest = None
        self.received_frames = 0
        self.audio = deque(maxlen=512)
        self.peer = None
        self.closed = False
        self.status = f"Waiting for D-Link on {HOST}:{PORT}"
        self.server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind((HOST, PORT))
        self.server.listen(4)
        print(f"Listening on {HOST}:{PORT} (D-Link {ROUTER})", flush=True)
        threading.Thread(target=self.receive, daemon=True).start()

    def receive(self):
        while not self.closed:
            try:
                conn, address = self.server.accept()
            except OSError as exc:
                if not self.closed:
                    self.report(f"Listener stopped: {exc}")
                return
            with conn:
                if address[0] != ROUTER:
                    print(f"Ignoring unexpected client {address[0]} (expected {ROUTER})", flush=True)
                    continue
                try:
                    # Don't let an incomplete handshake monopolize the listener.
                    conn.settimeout(5)
                    if read_exact(conn, 4) != b"DLK2":
                        raise ValueError("wrong router build; start doom-av, not doom-lan")
                    conn.settimeout(None)
                    conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    with self.lock:
                        if self.closed:
                            return
                        self.peer = conn
                    self.report(f"Connected to {address[0]} (DLK2)")
                    while True:
                        kind = bytes(read_exact(conn, 1))
                        if kind == b"F":
                            data = read_exact(conn, FRAME_BYTES)
                            with self.lock:
                                self.latest = data
                                self.received_frames += 1
                        else:
                            size = {b"S": 11, b"U": 3, b"X": 1, b"M": 9, b"T": 0, b"P": 0, b"R": 0, b"V": 1}.get(kind)
                            if size is None:
                                raise ValueError(f"unknown record type {kind!r}")
                            packet = read_exact(conn, size)
                            with self.lock:
                                self.audio.append((kind, packet))
                except EOFError:
                    if not self.closed:
                        self.report("D-Link disconnected; listening for reconnect")
                except (OSError, ValueError) as exc:
                    if not self.closed:
                        self.report(f"Session ended: {exc}; listening for reconnect")
                finally:
                    with self.lock:
                        self.peer = None
                        self.latest = None
                        self.audio.clear()
                        self.audio.append((b"T", b""))

    def report(self, message):
        with self.lock:
            self.status = message
        print(message, flush=True)

    def key(self, code, pressed):
        with self.lock:
            peer = self.peer
        if peer is None:
            return
        try:
            peer.sendall(bytes((int(pressed), code)))
        except OSError:
            pass  # The receiver thread reports disconnects.

    def close(self):
        with self.lock:
            self.closed = True
            peer = self.peer
        if peer is not None:
            try:
                peer.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            peer.close()
        self.server.close()


class Viewer:
    def __init__(self, root, stream, audio, remap=False):
        self.root, self.stream, self.audio = root, stream, audio
        self.remap = remap
        self.held, self.releases = {}, {}
        self.image = None
        self.fps = 0.0
        self.count = 0
        self.since = time.monotonic()
        root.title("D-Link Doom")
        root.resizable(False, False)
        self.picture = tk.Label(root, bg="black", bd=0)
        self.picture.pack()
        self.image = tk.PhotoImage(width=WIDTH * 2, height=HEIGHT * 2)
        self.picture.configure(image=self.image)
        self.status = tk.Label(root, anchor="w", padx=8)
        self.status.pack(fill="x")
        tk.Label(root, text="Click to focus · W/S move · A/D strafe · ←/→ turn · Ctrl fire · Space use · Esc menu").pack(pady=(0, 6))
        self.picture.bind("<Button-1>", lambda event: root.focus_set())
        root.bind("<KeyPress>", self.press)
        root.bind("<KeyRelease>", self.release)
        root.bind("<FocusOut>", self.release_all)
        root.protocol("WM_DELETE_WINDOW", self.close)
        self.received, self.wire_fps = 0, 0.0
        self.refresh()

    def press(self, event):
        pending = self.releases.pop(event.keycode, None)
        if pending is not None:
            self.root.after_cancel(pending)
        code = KEYS.get(event.keysym.lower())
        if code is None or event.keycode in self.held:
            return
        first = code not in self.held.values()
        self.held[event.keycode] = code
        if first:
            self.stream.key(code, True)

    def release(self, event):
        k = event.keycode
        if k in self.held and k not in self.releases:
            self.releases[k] = self.root.after_idle(lambda: self.finish_release(k))

    def finish_release(self, keycode):
        self.releases.pop(keycode, None)
        code = self.held.pop(keycode, None)
        if code is not None and code not in self.held.values():
            self.stream.key(code, False)

    def release_all(self, event=None):
        for pending in self.releases.values():
            self.root.after_cancel(pending)
        self.releases.clear()
        for code in set(self.held.values()):
            self.stream.key(code, False)
        self.held.clear()

    def refresh(self):
        with self.stream.lock:
            frame = self.stream.latest
            self.stream.latest = None
            status = self.stream.status
            received = self.stream.received_frames
            self.stream.received_frames = 0
            events = list(self.stream.audio)
            self.stream.audio.clear()
        self.received += received
        for kind, packet in events:
            self.audio.event(kind, packet)
        if frame is not None:
            self.image = tk.PhotoImage(data=PPM + unpack_rgb(frame, self.remap), format="PPM").zoom(2)
            self.picture.configure(image=self.image)
            self.count += 1
        now = time.monotonic()
        if now - self.since >= 1:
            self.fps = self.count / (now - self.since)
            self.wire_fps = self.received / (now - self.since)
            self.received = 0
            self.count, self.since = 0, now
        self.status.configure(text=f"{status}  |  {self.wire_fps:.1f} in / {self.fps:.1f} shown FPS  |  {self.audio.status}  |  {self.audio.music_status}")
        self.root.after(8, self.refresh)

    def close(self):
        self.release_all()
        self.stream.close()
        self.root.destroy()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--remap-colors", action="store_true", help="Correct displayed green→red, blue→green, red→blue")
    parser.add_argument("wad", type=Path, nargs="?", default=Path.home() / "Dlink-linux/app-share/doom1.wad")
    args = parser.parse_args()
    try:
        root = tk.Tk()
        stream = Stream()
    except (OSError, tk.TclError) as exc:
        raise SystemExit(f"Cannot start Doom viewer: {exc}")
    Viewer(root, stream, Audio(args.wad), remap=args.remap_colors)
    root.mainloop()
