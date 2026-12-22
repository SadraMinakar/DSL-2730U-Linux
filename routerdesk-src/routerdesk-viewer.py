#!/usr/bin/env python3
"""RouterDesk display/input relay and local game-viewer supervisor."""
import argparse
import os
from pathlib import Path
import queue
import socket
import struct
import tempfile
import subprocess
import sys
import threading
import tkinter as tk
from tkinter import messagebox

HOST, ROUTER, PORT = '192.168.1.2', '192.168.1.1', 9093
WIDTH, HEIGHT = 480, 272
GAME_PORTS = {1: 9090, 2: 9091, 3: 9092}
GAME_SCRIPTS = {1: 'doom-av-viewer.py', 2: 'classicube-lan-viewer.py', 3: 'nes-lan-viewer.py'}
GAME_NAMES = {1: 'Doom', 2: 'ClassiCube', 3: 'NES'}
SPECIAL = dict(zip(('Return', 'Tab', 'BackSpace', 'Escape', 'Up', 'Down', 'Left', 'Right',
                    'Insert', 'Delete', 'Home', 'End', 'Prior', 'Next'), range(0x120001, 0x12000f)))
SPECIAL.update({f'F{i}': 0x110000+i for i in range(1,4)})


def recv(sock, n):
    buf = bytearray(n)
    view = memoryview(buf)
    pos = 0
    while pos < n:
        got = sock.recv_into(view[pos:])
        if got == 0:
            raise EOFError('D-Link disconnected')
        pos += got
    return buf


class Stream:
    def __init__(self, host=HOST, router=ROUTER):
        self.host, self.router = host, router
        self.lock = threading.Lock()
        self.peer = None
        self.palette = b''
        self.frame = bytearray(WIDTH*HEIGHT)
        self.dirty = None
        self.closed = False
        self.serial = 0
        self.events = queue.SimpleQueue()
        self.status = f'Listening on {host}:{PORT}'
        self.server = socket.socket()
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind((host, PORT))
        self.server.listen(2)
        self.server.settimeout(0.5)
        print(self.status, flush=True)
        threading.Thread(target=self.listen, daemon=True).start()

    def listen(self):
        while not self.closed:
            try:
                peer, addr = self.server.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            if addr[0] != self.router:
                peer.close()
                continue
            with peer:
                connected = False
                try:
                    peer.settimeout(5)
                    magic, w, h = struct.unpack('!4sHH', recv(peer, 8))
                    if magic != b'RDK1' or (w, h) != (WIDTH, HEIGHT):
                        raise ValueError('unexpected RouterDesk header')
                    pal = recv(peer, 32*3)
                    peer.settimeout(None)
                    peer.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    with self.lock:
                        if self.closed:
                            return
                        self.peer = peer
                        self.serial += 1
                        serial = self.serial
                        self.frame[:] = bytes(len(self.frame))
                        self.palette = pal
                        self.dirty = (0, 0, WIDTH, HEIGHT)
                        self.status = f'Connected to {addr[0]}'
                    connected = True
                    print(self.status, flush=True)
                    while not self.closed:
                        tag = recv(peer, 1)
                        if tag == b'R':
                            x,y,rw,rh = struct.unpack('!HHHH', recv(peer, 8))
                            if not rw or not rh or x+rw>WIDTH or y+rh>HEIGHT:
                                raise ValueError('rectangle is outside the desktop')
                            colors = recv(peer, rw*rh)
                            if max(colors) > 31:
                                raise ValueError('invalid palette index')
                            with self.lock:
                                for j in range(rh):
                                    start=(y+j)*WIDTH+x
                                    self.frame[start:start+rw] = colors[j*rw:(j+1)*rw]
                                if self.dirty is None:
                                    self.dirty = (x,y,x+rw,y+rh)
                                else:
                                    l,t,r,b = self.dirty
                                    self.dirty = (min(l,x),min(t,y),max(r,x+rw),max(b,y+rh))
                        elif tag in (b'L', b'X', b'N'):
                            game_id = recv(peer,1)[0]
                            if game_id not in GAME_PORTS:
                                raise ValueError('invalid game ID')
                            self.events.put((bytes(tag), game_id, serial))
                        else:
                            raise ValueError(f'invalid RouterDesk message: {bytes(tag)!r}')
                except (OSError, EOFError, ValueError) as exc:
                    if not self.closed:
                        print(f'{exc}; listening for reconnect', flush=True)
                        with self.lock:
                            self.status = f'{exc}; waiting for reconnect'
                finally:
                    with self.lock:
                        self.peer = None
                        self.dirty = None
                    if connected:
                        self.events.put((b'Q', 0, serial))

    def send(self, packet, serial=None):
        with self.lock:
            peer = self.peer if serial is None or self.serial == serial else None
        if peer is None:
            return False
        try:
            peer.sendall(packet)
            return True
        except OSError:
            return False

    def close(self):
        with self.lock:
            self.closed = True
            peer = self.peer
        if peer:
            try:
                peer.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        self.server.close()


class Desktop:
    def __init__(self, root, stream, mute=False):
        self.root, self.stream, self.mute = root, stream, mute
        self.games = {}
        self.local_roms = {}
        self.serial = 0
        self.game_dir = Path(__file__).resolve().parent / 'viewers'
        self.scale = max(1, min(3, (root.winfo_screenwidth()-40)//WIDTH,
                                (root.winfo_screenheight()-105)//HEIGHT))
        root.title('RouterDesk | D-Link DSL-2730U')
        root.configure(bg='#0c121e')
        root.resizable(False,False)
        self.canvas = tk.Canvas(root,width=WIDTH*self.scale,height=HEIGHT*self.scale,
                                bg='#0c121e',highlightthickness=0,takefocus=True)
        self.canvas.pack()
        self.image = tk.PhotoImage(width=WIDTH*self.scale,height=HEIGHT*self.scale)
        self.canvas.create_image(0,0,anchor='nw',image=self.image)
        self.label = tk.Label(root,anchor='w',padx=10,pady=5,fg='#9db1c6',bg='#111929')
        self.label.pack(fill='x')
        root.bind('<KeyPress>',self.key)
        self.canvas.bind('<Button-1>',self.click)
        self.canvas.bind('<MouseWheel>',lambda e:self.wheel(e.delta<0))
        self.canvas.bind('<Button-4>',lambda e:self.wheel(False))
        self.canvas.bind('<Button-5>',lambda e:self.wheel(True))
        root.protocol('WM_DELETE_WINDOW',self.close)
        self.tick()

    def click(self,event):
        self.canvas.focus_set()
        x,y=event.x//self.scale,event.y//self.scale
        if 0<=x<WIDTH and 0<=y<HEIGHT:
            self.stream.send(struct.pack('!ccHH',b'C',b'\x01',x,y))
        return 'break'

    def wheel(self,down):
        self.stream.send(bytes((ord('W'),int(down),0,0,0,0)))
        return 'break'

    def key(self,event):
        ctrl=bool(event.state&0x4)
        alt=bool(event.state&(0x8|0x80))
        shift=bool(event.state&0x1)
        mods=ctrl | (alt<<1) | (shift<<2)
        key=SPECIAL.get(event.keysym)
        if key is None:
            if ctrl and len(event.keysym)==1:
                key=ord(event.keysym.lower())
            elif len(event.char)==1 and ord(event.char)>=32:
                key=ord(event.char)
                mods &= ~4    # event.char already incorporates Shift
            else:
                return
        self.stream.send(struct.pack('!ccI',b'K',bytes((mods,)),key))
        return 'break'

    def signal_game(self,game,serial,result):
        self.stream.send(bytes((ord('G'),game,int(result),0,0,0)),serial=serial)

    def prepare_rom(self, serial):
        """Choose a local ROM and atomically publish only that file as one fixed URL."""
        folder=Path.home()/'Dlink-linux'/'app-share'/'nes'
        try:
            roms=sorted((x for x in folder.iterdir()
                         if x.suffix.lower()=='.nes' and not x.name.startswith('.')
                         and x.name.lower()!='nes-lan-test.nes'
                         and not x.is_symlink() and x.is_file()), key=lambda x:x.name.casefold())
        except OSError:
            roms=[]
        if not roms:
            print(f'No NES ROMs. Put .nes files in {folder} and click Play again.',flush=True)
            self.signal_game(3,serial,2)
            messagebox.showinfo('No NES ROMs found',
                                f'Put an uncompressed .nes ROM in this EliteBook folder:\n\n{folder}\n\nThen click Play again.',parent=self.root)
            return
        picker=tk.Toplevel(self.root)
        picker.title('Play a NES ROM');picker.transient(self.root);picker.resizable(True,True)
        tk.Label(picker,text='Choose a ROM from the EliteBook',padx=12,pady=10).pack(anchor='w')
        box=tk.Listbox(picker,width=58,height=min(12,len(roms)),exportselection=False)
        box.pack(fill='both',expand=True,padx=12)
        for rom in roms:box.insert('end',rom.name)
        box.selection_set(0);box.activate(0);box.focus_set()
        buttons=tk.Frame(picker);buttons.pack(fill='x',padx=12,pady=10)

        def done(play):
            chosen=box.curselection()
            if not play or not chosen:
                picker.destroy();self.signal_game(3,serial,3);return
            rom=roms[chosen[0]]
            target=folder/'.routerdesk-selected.nes'
            temp=None
            try:
                # NES ROMs are copied to RAM on the router. Avoid a large mistaken file.
                with rom.open('rb') as src:
                    data=src.read(8*1024*1024+1)
                if len(data)<16 or not data.startswith(b'NES\x1a') or len(data)>8*1024*1024:
                    raise ValueError('Expected an uncompressed iNES/NES 2.0 cartridge ROM, up to 8 MiB.')
                with tempfile.NamedTemporaryFile(dir=folder,prefix='.rdk-stage-',delete=False) as f:
                    temp=Path(f.name);f.write(data)
                os.replace(temp,target);temp=None
            except (OSError,ValueError) as exc:
                if temp: temp.unlink(missing_ok=True)
                messagebox.showerror('Cannot stage this ROM',str(exc),parent=picker);return
            picker.destroy()
            self.local_roms[serial]=target
            print(f'RouterDesk selected NES ROM: {rom.name}',flush=True)
            self.start_game(3,serial)

        tk.Button(buttons,text='Cancel',command=lambda:done(False)).pack(side='left')
        tk.Button(buttons,text='Play',command=lambda:done(True)).pack(side='right')
        box.bind('<Double-Button-1>',lambda e:done(True))
        box.bind('<Return>',lambda e:done(True))
        picker.bind('<Escape>',lambda e:done(False));picker.protocol('WM_DELETE_WINDOW',lambda:done(False))
        # The picker can remain open while the desktop keeps receiving updates.
        self.rom_picker=(picker,serial)

    def clean_rom(self,serial):
        target=self.local_roms.pop(serial,None)
        if target is not None:
            try: target.unlink(missing_ok=True)
            except OSError as exc: print(f'Could not remove staged ROM: {exc}',file=sys.stderr)
        picker=getattr(self,'rom_picker',None)
        if picker and picker[1]==serial and picker[0].winfo_exists():picker[0].destroy()

    def start_game(self,game,serial):
        # Verify an old viewer is not already occupying the selected port.
        # The readiness probe is closed before spawning the bundled viewer.
        try:
            with socket.socket() as probe:
                probe.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)
                probe.bind((self.stream.host,GAME_PORTS[game]))
                probe.listen(1)
        except OSError as exc:
            print(f'{GAME_NAMES[game]} port {GAME_PORTS[game]} unavailable: {exc}. Close the old viewer.',file=sys.stderr,flush=True)
            self.signal_game(game,serial,False)
            if game==3:self.clean_rom(serial)
            return
        path=self.game_dir/GAME_SCRIPTS[game]
        cmd=[sys.executable,'-u',str(path)]
        env=dict(os.environ,ROUTERDESK_BIND=self.stream.host,ROUTERDESK_PEER=self.stream.router)
        if game==3 and self.mute:
            cmd+=['--mute']
        try:
            proc=subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=None,text=True,bufsize=1,env=env)
        except OSError as exc:
            print(f'Could not start {GAME_NAMES[game]} viewer: {exc}',file=sys.stderr,flush=True)
            self.signal_game(game,serial,False)
            if game==3:self.clean_rom(serial)
            return
        self.games[game]=(proc,serial,False)
        def monitor():
            with proc.stdout:
                for line in proc.stdout:
                    print(f'[{GAME_NAMES[game]}] {line.rstrip()}',flush=True)
                    if line.startswith('Listening on '):
                        self.stream.events.put((b'Y',game,serial))
        threading.Thread(target=monitor,daemon=True).start()

    def stop_game(self,game,serial):
        item=self.games.get(game)
        if item is None or item[1]!=serial:
            return
        proc,_,_=self.games.pop(game)
        if proc.poll() is None:
            proc.terminate()
            # Do not block rendering or input while a child viewer exits.
            def reap():
                try:
                    proc.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    proc.kill();proc.wait()
            threading.Thread(target=reap,daemon=True).start()

    def tick(self):
        with self.stream.lock:
            rect=self.stream.dirty
            self.stream.dirty=None
            status=self.stream.status
            self.serial=self.stream.serial
            if rect is not None:
                x,y,right,bottom=rect
                w,h=right-x,bottom-y
                frame=b''.join(self.stream.frame[(y+j)*WIDTH+x:(y+j)*WIDTH+right] for j in range(h))
                pal=[self.stream.palette[i:i+3] for i in range(0,96,3)]
        if rect is not None:
            ppm=f'P6\n{w} {h}\n255\n'.encode()+b''.join(pal[c] for c in frame)
            tile=tk.PhotoImage(data=ppm,format='PPM')
            if self.scale>1: tile=tile.zoom(self.scale)
            self.root.tk.call(self.image,'copy',tile,'-to',x*self.scale,y*self.scale)
        for _ in range(16):
            try:
                action,game,serial=self.stream.events.get_nowait()
            except queue.Empty:
                break
            if action==b'L' and serial==self.serial and game not in self.games:
                self.start_game(game,serial)
            elif action==b'N' and serial==self.serial and game==3 and game not in self.games:
                self.prepare_rom(serial)
            elif action==b'X':
                self.stop_game(game,serial)
                if game==3:self.clean_rom(serial)
            elif action==b'Q':
                for child in list(self.games): self.stop_game(child,serial)
                self.clean_rom(serial)
            elif action==b'Y':
                item=self.games.get(game)
                if item and item[1]==serial and not item[2] and item[0].poll() is None:
                    self.games[game]=(item[0],serial,True)
                    self.signal_game(game,serial,True)
        for game,(proc,serial,ready) in list(self.games.items()):
            if proc.poll() is not None:
                del self.games[game]
                if ready:
                    self.stream.send(bytes((ord('S'),game,0,0,0,0)),serial=serial)
                else:
                    self.signal_game(game,serial,False)
        self.label.config(text=status+'  |  F1 Files   F2 Shell   F3 Games')
        self.root.after(16,self.tick)

    def close(self):
        self.stream.close()
        for game,(_,serial,_) in list(self.games.items()): self.stop_game(game,serial)
        for serial in list(self.local_roms):self.clean_rom(serial)
        self.root.destroy()


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mute-nes',action='store_true',help='disable sound on the PC NES viewer')
    args=parser.parse_args()
    try:
        root=tk.Tk()
        Desktop(root,Stream(),args.mute_nes)
        root.mainloop()
    except (OSError,tk.TclError) as exc:
        raise SystemExit(f'Cannot start RouterDesk viewer: {exc}')
