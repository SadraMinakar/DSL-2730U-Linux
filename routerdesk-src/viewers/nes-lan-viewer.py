#!/usr/bin/env python3
"""Tk viewer and PCM audio player for the router NES stream."""
import argparse
from array import array
import shutil
import os
import socket
import struct
import subprocess
import sys
import threading
import time
import tkinter as tk

HOST, ROUTER, PORT = '192.168.1.2', '192.168.1.1', 9092
HOST = os.environ.get("ROUTERDESK_BIND", HOST)
ROUTER = os.environ.get("ROUTERDESK_PEER", ROUTER)
WIDTH, HEIGHT = 256, 240
FRAME_SIZE = WIDTH * HEIGHT * 2
INDEXED_SIZE = 768 * 2 + HEIGHT + WIDTH * HEIGHT
PPM = b'P6\n256 240\n255\n'
RGB = [bytes(((v >> 11) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31)) for v in range(65536)]
KEYS = {'z': 0, 'x': 8, 'return': 3, 'shift_l': 2, 'shift_r': 2,
        'up': 4, 'down': 5, 'left': 6, 'right': 7,
        'w': 4, 's': 5, 'a': 6, 'd': 7, 'space': 8}


def read(sock, count):
    buf = bytearray(count)
    view = memoryview(buf)
    used = 0
    while used < count:
        n = sock.recv_into(view[used:])
        if n == 0:
            raise EOFError('D-Link disconnected')
        used += n
    return buf


def rgb(data):
    words = array('H')
    words.frombytes(data)
    if sys.byteorder != 'little':
        words.byteswap()
    return b''.join(RGB[v] for v in words)


def rgb_indexed(data):
    palette = array('H')
    palette.frombytes(data[:1536])
    if sys.byteorder != 'little':
        palette.byteswap()
    table = [RGB[v] for v in palette]
    pixels = memoryview(data)[1536 + HEIGHT:]
    if not any(data[1536:1536 + HEIGHT]):
        return b''.join(table[v] for v in pixels)
    rows = []
    for y, mode in enumerate(data[1536:1536 + HEIGHT]):
        scanline = pixels[y * WIDTH:(y + 1) * WIDTH]
        if mode:
            bank = 256 + ((mode & 7) << 6)
            rows.append(b''.join(table[bank + (v & 63)] for v in scanline))
        else:
            rows.append(b''.join(table[v] for v in scanline))
    return b''.join(rows)


class Audio:
    def __init__(self, rate, mute):
        self.proc = None
        self.cv = threading.Condition()
        self.pending = bytearray()
        self.chunk_bytes = max(2, (rate // 50) * 2)
        self.tick_seconds = (self.chunk_bytes // 2) / rate
        self.prefill = self.chunk_bytes * 5
        self.max_buffer = self.chunk_bytes * 12
        self.closed = False
        self.status = 'muted' if mute else 'audio unavailable'
        player = shutil.which('aplay') if not mute else None
        if player:
            try:
                self.proc = subprocess.Popen([player, '-q', '-t', 'raw', '-f', 'S16_LE', '-c', '1',
                                              '-r', str(rate), '--buffer-time=160000', '--period-time=20000'],
                                             stdin=subprocess.PIPE, bufsize=0, stdout=subprocess.DEVNULL)
                self.status = 'audio buffering'
                threading.Thread(target=self.feed, daemon=True).start()
            except OSError as exc:
                print(f'Audio disabled: {exc}', file=sys.stderr)
        elif not mute:
            print('Audio disabled: install alsa-utils for aplay', file=sys.stderr)

    def push(self, data):
        if self.proc is None:
            return
        with self.cv:
            self.pending.extend(data)
            excess = len(self.pending) - self.max_buffer
            if excess > 0:
                del self.pending[:excess]
            self.cv.notify()

    def feed(self):
        try:
            with self.cv:
                self.cv.wait_for(lambda: self.closed or len(self.pending) >= self.prefill, timeout=0.6)
            deadline = time.monotonic()
            last_pad = -1e6
            while True:
                with self.cv:
                    if self.closed:
                        return
                    chunk = bytes(self.pending[:self.chunk_bytes])
                    del self.pending[:len(chunk)]
                now = time.monotonic()
                if len(chunk) < self.chunk_bytes:
                    last_pad = now
                    chunk = chunk.ljust(self.chunk_bytes, b'\0')
                self.status = 'audio gaps padded' if now - last_pad < 1 else 'audio on'
                view = memoryview(chunk)
                while view:
                    n = self.proc.stdin.write(view)
                    if not n:
                        raise OSError('short audio write')
                    view = view[n:]
                deadline += self.tick_seconds
                now = time.monotonic()
                if deadline < now - self.tick_seconds:
                    deadline = now
                if deadline > now:
                    time.sleep(deadline - now)
        except (OSError, ValueError):
            with self.cv:
                if not self.closed:
                    self.status = 'audio error (see terminal)'
        finally:
            self.proc.stdin.close()

    def close(self):
        with self.cv:
            self.closed = True
            self.pending.clear()
            self.cv.notify_all()
        if self.proc:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=1)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()


class Stream:
    def __init__(self, mute=False):
        self.lock = threading.Lock()
        self.peer = self.frame = self.audio = None
        self.rx = self.emu_fps = self.target_fps = 0
        self.mute = mute
        self.closed = False
        self.status = f'Listening on {HOST}:{PORT}'
        self.server = socket.socket()
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind((HOST, PORT))
        self.server.listen(2)
        print(self.status, flush=True)
        threading.Thread(target=self.listen, daemon=True).start()

    def listen(self):
        while not self.closed:
            try:
                peer, addr = self.server.accept()
            except OSError:
                return
            if addr[0] != ROUTER:
                peer.close()
                continue
            sound = None
            try:
                peer.settimeout(5)
                magic, rate, target = struct.unpack('!4sII', read(peer, 12))
                if magic not in (b'NES1', b'NES2') or not 8000 <= rate <= 96000 or not 40000 <= target <= 75000:
                    raise ValueError('unexpected NES LAN header')
                peer.settimeout(10)
                peer.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                sound = Audio(rate, self.mute)
                with self.lock:
                    if self.closed:
                        return
                    self.peer, self.audio = peer, sound
                    self.target_fps = target / 1000
                    self.status = f'Connected to {addr[0]}'
                print(f'{self.status} · target {target / 1000:.2f} FPS · {rate} Hz', flush=True)
                while not self.closed:
                    tag = read(peer, 1)
                    if (magic, tag) in ((b'NES1', b'F'), (b'NES2', b'I')):
                        frame = read(peer, INDEXED_SIZE if tag == b'I' else FRAME_SIZE)
                        with self.lock:
                            self.frame = (tag, frame)
                            self.rx += 1
                    elif tag == b'A':
                        count, = struct.unpack('!H', read(peer, 2))
                        if not 0 < count <= 2048:
                            raise ValueError('invalid PCM length')
                        sound.push(read(peer, count * 2))
                    elif tag == b'S':
                        milli, = struct.unpack('!I', read(peer, 4))
                        with self.lock:
                            self.emu_fps = milli / 1000
                    else:
                        raise ValueError(f'unexpected NES record: {bytes(tag)!r}')
            except (OSError, EOFError, ValueError) as exc:
                if not self.closed:
                    print(f'{exc}; listening for reconnect', flush=True)
                    with self.lock:
                        self.status = f'{exc}; waiting for reconnect'
            finally:
                with self.lock:
                    self.peer = self.audio = self.frame = None
                    self.rx = self.emu_fps = self.target_fps = 0
                peer.close()
                if sound:
                    sound.close()

    def key(self, button, value):
        with self.lock:
            peer = self.peer
        if peer:
            try:
                peer.sendall(bytes((button, value)))
            except OSError:
                pass

    def close(self):
        with self.lock:
            self.closed = True
            peer = self.peer
            audio = self.audio
        if peer:
            try:
                peer.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        if audio:
            audio.close()
        self.server.close()


class Viewer:
    def __init__(self, root, stream):
        self.root, self.stream = root, stream
        self.held, self.release_jobs = {}, {}
        self.last = time.monotonic()
        self.received = self.drawn = 0
        self.rx_fps = self.draw_fps = 0.0
        self.scale = max(1, min(3, (root.winfo_screenwidth()-32)//WIDTH,
                                (root.winfo_screenheight()-135)//HEIGHT))
        root.title('NES · D-Link LAN')
        self.canvas = tk.Canvas(root, width=WIDTH*self.scale, height=HEIGHT*self.scale,
                                bg='#121519', highlightthickness=0)
        self.canvas.pack()
        self.item = self.canvas.create_image(0, 0, anchor='nw')
        self.status = tk.Label(root, anchor='w')
        self.status.pack(fill='x')
        tk.Label(root, text='Arrows / WASD: D-pad    X: A    Z: B    Enter: Start    Shift: Select', anchor='w').pack(fill='x')
        root.bind('<KeyPress>', self.press)
        root.bind('<KeyRelease>', self.release)
        root.bind('<FocusOut>', self.clear)
        self.canvas.bind('<Button-1>', lambda e: root.focus_set())
        root.protocol('WM_DELETE_WINDOW', self.close)
        self.tick()

    def press(self, e):
        k = e.keycode
        if k in self.release_jobs:
            self.root.after_cancel(self.release_jobs.pop(k))
        btn = KEYS.get(e.keysym.lower())
        if btn is not None and k not in self.held:
            if btn not in self.held.values():
                self.stream.key(btn, 1)
            self.held[k] = btn
        return 'break'

    def release(self, e):
        k = e.keycode
        if k in self.held and k not in self.release_jobs:
            self.release_jobs[k] = self.root.after_idle(self.finish_release, k)
        return 'break'

    def finish_release(self, k):
        self.release_jobs.pop(k, None)
        btn = self.held.pop(k, None)
        if btn is not None and btn not in self.held.values():
            self.stream.key(btn, 0)

    def clear(self, e=None):
        for job in self.release_jobs.values():
            self.root.after_cancel(job)
        self.held.clear()
        self.release_jobs.clear()
        self.stream.key(255, 0)

    def tick(self):
        with self.stream.lock:
            frame, self.stream.frame = self.stream.frame, None
            self.received += self.stream.rx
            self.stream.rx = 0
            emu, target = self.stream.emu_fps, self.stream.target_fps
            audio = self.stream.audio.status if self.stream.audio else ''
            status = self.stream.status
        if frame is not None:
            tag, data = frame
            pixels = rgb_indexed(data) if tag == b'I' else rgb(data)
            self.image = tk.PhotoImage(data=PPM + pixels, format='PPM').zoom(self.scale)
            self.canvas.itemconfigure(self.item, image=self.image)
            self.drawn += 1
        now = time.monotonic()
        if now - self.last >= 1:
            self.rx_fps = self.received / (now - self.last)
            self.draw_fps = self.drawn / (now - self.last)
            self.last = now
            self.received = self.drawn = 0
        timing = f' · emu {emu:.0f}/{target:.0f} · video {self.rx_fps:.0f} in / {self.draw_fps:.0f} shown · {audio}' if target else ''
        self.status.config(text=status+timing)
        self.root.after(12, self.tick)

    def close(self):
        self.clear()
        self.stream.close()
        self.root.destroy()


if __name__ == '__main__':
    import signal
    def on_terminate(sig, frame):
        raise KeyboardInterrupt
    signal.signal(signal.SIGTERM, on_terminate)
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--mute', action='store_true', help='decode video and ignore audio')
    args = p.parse_args()
    try:
        root = tk.Tk()
        viewer = Viewer(root, Stream(args.mute))
        try:
            root.mainloop()
        except KeyboardInterrupt:
            viewer.close()
    except (OSError, tk.TclError) as exc:
        raise SystemExit(f'Cannot start NES viewer: {exc}')
