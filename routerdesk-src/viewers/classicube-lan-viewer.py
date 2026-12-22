#!/usr/bin/env python3
"""ClassiCube LAN viewer: Python 3 + Tk, no extra pip packages."""
from array import array
import re
import os
import socket
import struct
import sys
import threading
import time
import tkinter as tk
from tkinter import messagebox, simpledialog

MODES = {(160, 120), (320, 180), (426, 240), (640, 480)}
HOST, ROUTER, PORT = '192.168.1.2', '192.168.1.1', 9091
HOST = os.environ.get("ROUTERDESK_BIND", HOST)
ROUTER = os.environ.get("ROUTERDESK_PEER", ROUTER)
RGB = [bytes(((v >> 11) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31)) for v in range(65536)]
SPECIAL = {'escape': 1, 'return': 2, 'shift_l': 3, 'shift_r': 3, 'control_l': 4,
           'control_r': 4, 'backspace': 5, 'tab': 9, 'space': 32}
ARROWS = {'Left': (-5, 0), 'Right': (5, 0), 'Up': (0, -5), 'Down': (0, 5)}
PRESETS = {'1': (24, 16, 24), '2': (32, 24, 32), '3': (48, 24, 48), '4': (64, 32, 64)}


def world_size(text):
    m = re.fullmatch(r'\s*([0-9]{1,3})\s*[x×,]\s*([0-9]{1,3})\s*[x×,]\s*([0-9]{1,3})\s*', text, re.I)
    if not m:
        raise ValueError('Enter width × height × length, for example 48x24x64.')
    w, h, l = map(int, m.groups())
    if not (16 <= w <= 128 and 16 <= l <= 128 and 16 <= h <= 64 and w*h*l <= 262144):
        raise ValueError('Width and length: 16–128. Height: 16–64. Maximum: 262,144 blocks.')
    return w, h, l


def read(sock, size):
    data = bytearray(size)
    view = memoryview(data)
    pos = 0
    while pos < size:
        n = sock.recv_into(view[pos:])
        if not n:
            raise EOFError('D-Link disconnected')
        pos += n
    return data


class Stream:
    def __init__(self):
        self.lock = threading.Lock()
        self.peer = self.frame = None
        self.dimensions = None
        self.look = False
        self.count = 0
        self.status = f'Listening on {HOST}:{PORT}'
        self.server = socket.socket()
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind((HOST, PORT))
        self.server.listen()
        print(self.status, flush=True)
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while True:
            try:
                peer, addr = self.server.accept()
            except OSError:
                return
            with peer:
                if addr[0] != ROUTER:
                    continue
                try:
                    peer.settimeout(4)
                    magic, w, h = struct.unpack('!4sHH', read(peer, 8))
                    if magic != b'CCL2' or (w, h) not in MODES:
                        raise ValueError('wrong ClassiCube LAN build (expected CCL2)')
                    peer.settimeout(30)
                    peer.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    with self.lock:
                        self.peer = peer
                        self.dimensions = (w, h)
                        self.look = False
                        self.status = f'Connected to {addr[0]} · {w}×{h}'
                    print(self.status, flush=True)
                    while True:
                        packet = read(peer, 1 + w * h * 2)
                        with self.lock:
                            self.frame = packet[1:]
                            self.look = bool(packet[0] & 1)
                            self.count += 1
                except (EOFError, OSError, ValueError) as exc:
                    with self.lock:
                        self.peer = None
                        self.dimensions = None
                        self.frame = None
                        self.look = False
                        self.status = f'{exc}; waiting for reconnect'
                    print(self.status, flush=True)

    def send(self, kind, a=0, b=0):
        with self.lock:
            peer = self.peer
        if peer:
            try:
                peer.sendall(struct.pack('!chh', kind, a, b))
            except OSError:
                pass


    def generate(self, size):
        with self.lock:
            peer = self.peer
            ready = self.look
        if peer is None or not ready:
            return False
        try:
            peer.sendall(struct.pack('!cBBBB', b'G', *size, 0))
            return True
        except OSError:
            return False


class Viewer:
    def __init__(self, root, stream):
        self.root, self.stream = root, stream
        self.held, self.arrows, self.releases = {}, set(), {}
        self.dimensions = None
        self.scale = 1
        self.look = False
        self.wants_lock = self.locked = False
        self.local_buttons = set()
        self.world_dialog = False
        self.rx = self.shown = 0
        self.fps = (0.0, 0.0)
        self.last = time.monotonic()
        root.title('ClassiCube · D-Link LAN')
        self.canvas = tk.Canvas(root, width=640, height=360, bg='black', highlightthickness=0)
        self.canvas.pack()
        self.item = self.canvas.create_image(0, 0, anchor='nw')
        self.status = tk.Label(root, text='Starting…', anchor='w')
        self.status.pack(fill='x')
        root.bind('<KeyPress>', self.press)
        root.bind('<KeyRelease>', self.release)
        root.bind('<FocusOut>', self.clear)
        self.canvas.bind('<Motion>', self.motion)
        for button, key in ((1, 6), (3, 7), (2, 8)):
            self.canvas.bind(f'<ButtonPress-{button}>', lambda e, k=key: self.click(e, k, 1))
            self.canvas.bind(f'<ButtonRelease-{button}>', lambda e, k=key: self.click(e, k, 0))
        self.help = tk.Label(root, text='Click to capture · F8 to release · Ctrl+1–4: world presets · Ctrl+0: custom world', anchor='w')
        self.help.pack(fill='x')
        self.tick()

    def configure_video(self, dimensions):
        self.dimensions = dimensions
        w, h = dimensions
        self.scale = max(1, min(4, (self.root.winfo_screenwidth() - 48) // w,
                                 (self.root.winfo_screenheight() - 120) // h))
        self.canvas.configure(width=w * self.scale, height=h * self.scale)
        self.ppm = f'P6\n{w} {h}\n255\n'.encode()

    def centre(self):
        w, h = self.dimensions
        return w * self.scale // 2, h * self.scale // 2

    def warp(self):
        x, y = self.centre()
        self.canvas.event_generate('<Motion>', warp=True, x=x, y=y, when='tail')

    def set_lock(self, enabled):
        if self.locked == enabled:
            return
        self.locked = enabled
        self.canvas.configure(cursor='none' if enabled else '')
        if enabled:
            self.warp()

    def click(self, event, key, down):
        self.root.focus_set()
        if not self.dimensions:
            return
        if not down and key in self.local_buttons:
            self.local_buttons.discard(key)
            return
        if down and self.look and not self.locked:
            self.wants_lock = True
            self.set_lock(True)
            self.local_buttons.add(key)
            return
        if not self.look:
            self.stream.send(b'A', event.x // self.scale, event.y // self.scale)
            if down:
                self.wants_lock = True
        self.stream.send(b'K', key, down)

    def choose_world(self, hotkey):
        if self.world_dialog or not self.dimensions or not self.look:
            return
        self.world_dialog = True
        self.clear()
        size = PRESETS.get(hotkey)
        try:
            if size is None:
                while True:
                    text = simpledialog.askstring('Custom flat world', 'Width × height × length:',
                                                  initialvalue='48x24x48', parent=self.root)
                    if text is None:
                        return
                    try:
                        size = world_size(text)
                        break
                    except ValueError as exc:
                        messagebox.showerror('Invalid world size', str(exc), parent=self.root)
            label = ' × '.join(map(str, size))
            if not messagebox.askyesno('Replace current world?',
                    f'Generate a {label} flat world? Unsaved changes to the current world will be lost.',
                    parent=self.root):
                return
            if not self.stream.generate(size):
                messagebox.showwarning('World not generated', 'Return to the game and try again.', parent=self.root)
        finally:
            self.world_dialog = False

    def press(self, event):
        if event.keycode in self.releases:
            self.root.after_cancel(self.releases.pop(event.keycode))
        if event.keycode in self.held:
            return 'break'
        if getattr(event, "state", 0) & 0x0004 and event.keysym in ('0', *PRESETS):
            self.held[event.keycode] = 'world'
            self.root.after_idle(self.choose_world, event.keysym)
            return 'break'
        if event.keysym in ('F8', 'Escape'):
            if event.keysym == 'F8':
                self.wants_lock = self.look and not self.locked
                self.set_lock(self.wants_lock)
                self.held[event.keycode] = 'F8'
                return 'break'
            self.wants_lock = False
            self.set_lock(False)
        key = SPECIAL.get(event.keysym.lower())
        if key is None and len(event.keysym) == 1 and event.keysym.upper() in 'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789':
            key = ord(event.keysym.upper())
        if event.keysym in ARROWS:
            self.arrows.add(event.keysym)
            self.held[event.keycode] = event.keysym
        elif key is not None:
            if key not in self.held.values():
                self.stream.send(b'K', key, 1)
            self.held[event.keycode] = key
        return 'break'

    def release(self, event):
        code = event.keycode
        if code in self.held and code not in self.releases:
            self.releases[code] = self.root.after_idle(self.finish_release, code)
        return 'break'

    def finish_release(self, code):
        self.releases.pop(code, None)
        key = self.held.pop(code, None)
        if isinstance(key, str):
            self.arrows.discard(key)
        elif key is not None and key not in self.held.values():
            self.stream.send(b'K', key, 0)

    def clear(self, event=None):
        for job in self.releases.values():
            self.root.after_cancel(job)
        self.releases.clear()
        self.held.clear()
        self.arrows.clear()
        self.local_buttons.clear()
        self.wants_lock = False
        self.set_lock(False)
        self.stream.send(b'C')

    def motion(self, event):
        if not self.dimensions:
            return
        if self.locked:
            x, y = self.centre()
            dx, dy = event.x - x, event.y - y
            if dx or dy:
                self.stream.send(b'D', dx, dy)
                self.warp()
        elif not self.look:
            self.stream.send(b'A', event.x // self.scale, event.y // self.scale)

    def tick(self):
        with self.stream.lock:
            frame, self.stream.frame = self.stream.frame, None
            count, self.stream.count = self.stream.count, 0
            status = self.stream.status
            dimensions, self.look = self.stream.dimensions, self.stream.look
        if dimensions and dimensions != self.dimensions:
            self.configure_video(dimensions)
        if dimensions is None:
            self.dimensions = None
            self.wants_lock = False
        self.set_lock(bool(dimensions and self.look and self.wants_lock))
        self.rx += count
        for arrow in self.arrows:
            self.stream.send(b'D', *ARROWS[arrow])
        if frame is not None:
            words = array('H')
            words.frombytes(frame)
            if sys.byteorder != 'little':
                words.byteswap()
            self.image = tk.PhotoImage(data=self.ppm+b''.join(RGB[v] for v in words), format='PPM').zoom(self.scale)
            self.canvas.itemconfigure(self.item, image=self.image)
            self.shown += 1
        now = time.monotonic()
        if now - self.last >= 1:
            elapsed = now - self.last
            self.fps = (self.rx / elapsed, self.shown / elapsed)
            self.last, self.rx, self.shown = now, 0, 0
        mouse = 'Mouse locked' if self.locked else 'Mouse free'
        self.status.config(text=f'{status}   |   {self.fps[0]:.1f} in / {self.fps[1]:.1f} shown FPS   |   {mouse}')
        self.root.after(16, self.tick)


if __name__ == '__main__':
    try:
        root = tk.Tk()
        Viewer(root, Stream())
        root.mainloop()
    except (OSError, tk.TclError) as exc:
        raise SystemExit(f'Cannot start ClassiCube viewer: {exc}')
