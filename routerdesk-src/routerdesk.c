/* RouterDesk: router-side indexed framebuffer, file browser and PTY desktop. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "vterm.h"
#include "font.h"

#define W 480
#define H 272
#define PORT 9093
#define FONT_W 6
#define FONT_H 10
#define TX 112
#define TY 64
#define COLS 59
#define ROWS 18
#define PATH_CAP 512
#define MAX_FILES 220
#define FILE_ROWS 10
#define PREVIEW_CAP 8192
#define COLOR_COUNT 32
#define BG 0
#define PANEL 1
#define SIDE 2
#define WHITE 3
#define MUTED 4
#define TEAL 5
#define BORDER 6
#define ACTIVE 7
#define GREEN 8
#define AMBER 9
#define RED 10
#define VIOLET 11
#define INK 12
#define BLACK 13
#define PURPLE 14
#define BLUE 15

static const unsigned char palette[COLOR_COUNT][3] = {
    {12,18,30},{22,32,50},{17,25,41},{231,238,246},{157,177,198},{70,223,203},{42,58,79},{32,68,81},
    {146,228,156},{251,196,110},{255,108,127},{174,158,255},{5,12,21},{0,0,0},{211,137,235},{110,176,255},
    {207,85,97},{101,182,112},{221,164,78},{92,139,222},{168,117,219},{79,172,187},{188,198,210},{99,113,132},
    {255,145,153},{168,246,169},{255,225,146},{155,194,255},{219,175,253},{143,232,240},{255,255,255},{57,76,101}
};
static unsigned char screen[W*H], previous[W*H], update[9+W*H];
static int peer=-1, master=-1, game_fd=-1;
static volatile sig_atomic_t stopping;
static bool dirty=true, first_frame=true;
static pid_t shell_pid=-1, game_pid=-1;
static VTerm *vt;
static VTermScreen *vscreen;
static VTermState *vstate;
static unsigned char pty_pending[8192];
static size_t pty_len;
static char cwd[PATH_CAP]="/tmp", preview_path[PATH_CAP], game_rom[PATH_CAP];
static char status[192]="Local desktop  /  RAM workspace", game_log[172];
static char preview[PREVIEW_CAP+1];
static size_t document_len,doc_cursor;
static unsigned doc_top=1,doc_left;
static bool doc_editable,doc_modified,doc_confirm;
static struct stat doc_stat;
static bool view_text, keep_game_line;
static char home[PATH_CAP];
static enum { NO_EDIT, MKDIR_EDIT, RENAME_EDIT, DELETE_EDIT, NEWFILE_EDIT } edit;
static char edit_name[121];
static size_t edit_len;
static unsigned char input[6];
static size_t input_len;
static int mouse_x=-1, mouse_y=-1;
static unsigned running_game, asked_game;
static uint64_t ask_until, kill_at, next_draw;
static int page, file_count, selected=-1;
static uint64_t last_file_click;
static int last_file=-1;
static enum {FILES,TERM,GAMES} app;
static struct E { char name[256]; bool dir, reg; off_t size; } files[MAX_FILES];
static const char *const game_names[]={"", "Doom", "ClassiCube", "NES"};
static const char *const scripts[]={"", "doom.sh", "classicube.sh", "nes-v2.sh"};

static void quit(int sig) { (void)sig; stopping=1; }
static uint64_t last_game_paint;

static uint64_t ms(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC,&t)<0) { perror("clock"); exit(1); }
    return (uint64_t)t.tv_sec*1000u+(unsigned)t.tv_nsec/1000000u;
}
static void put16(unsigned char *p,unsigned n) { p[0]=n>>8;p[1]=n; }
static unsigned get16(const unsigned char *p) { return ((unsigned)p[0]<<8)|p[1]; }
static bool send_all(const void *buf,size_t len) {
    const unsigned char *p=buf;
    while (len && !stopping) {
        ssize_t n=send(peer,p,len,MSG_NOSIGNAL);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) { if (n<0) perror("send desktop"); stopping=1; return false; }
        p+=n;len-=(size_t)n;
    }
    return len==0;
}
static int nonblock(int fd) {
    int f=fcntl(fd,F_GETFL);
    return f>=0 ? fcntl(fd,F_SETFL,f|O_NONBLOCK) : -1;
}
static bool connect_desktop(void) {
    const char *host=getenv("ROUTERDESK_HOST");
    struct sockaddr_in addr={0};
    struct timeval timeout={3,0};
    int one=1;
    unsigned char header[8]={'R','D','K','1'};
    if (!host) host="192.168.1.2";
    addr.sin_family=AF_INET; addr.sin_port=htons(PORT);
    if (inet_pton(AF_INET,host,&addr.sin_addr)!=1) { fprintf(stderr,"Invalid viewer IPv4: %s\n",host);return false; }
    peer=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);
    if(peer<0 || connect(peer,(struct sockaddr*)&addr,sizeof(addr))<0) { perror("RouterDesk viewer (TCP 9093)");return false; }
    setsockopt(peer,IPPROTO_TCP,TCP_NODELAY,&one,sizeof(one));
    setsockopt(peer,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout));
    put16(header+4,W);put16(header+6,H);
    return send_all(header,sizeof(header)) && send_all(palette,sizeof(palette));
}

static void rectangle(int x,int y,int w,int h,unsigned c) {
    if (x<0) {w+=x;x=0;} if (y<0) {h+=y;y=0;}
    if (x+w>W) w=W-x;
    if (y+h>H) h=H-y;
    if (w<=0||h<=0) return;
    for (int j=0;j<h;j++) memset(screen+(y+j)*W+x,c,(size_t)w);
}
static void glyph(int x,int y,unsigned ch,unsigned c) {
    if (ch<32||ch>126) ch='?';
    if (x<0||y<0||x+FONT_W>W||y+FONT_H>H) return;
    const unsigned char *g=glyphs[ch-32];
    for (int j=0;j<FONT_H;j++) for(int i=0;i<FONT_W;i++)
        if (g[j]&(1u<<i)) screen[(y+j)*W+x+i]=(unsigned char)c;
}
static void text_n(int x,int y,const char *s,int n,unsigned c) {
    for (int i=0;i<n && s[i] && x<W-FONT_W;i++,x+=FONT_W) glyph(x,y,(unsigned char)s[i],c);
}
static void text(int x,int y,const char *s,unsigned c) { text_n(x,y,s,120,c); }
static void note(const char *s) { snprintf(status,sizeof(status),"%s",s); dirty=true; }
static bool inside(int x,int y,int a,int b,int w,int h) {return x>=a&&y>=b&&x<a+w&&y<b+h;}
static void button(int x,int y,int w,const char *s,unsigned c) {
    rectangle(x,y,w,17,c); text_n(x+6,y+4,s,(w-6)/FONT_W,WHITE);
}
static void folder_icon(int x,int y,unsigned c) {
    rectangle(x,y+2,7,4,c); rectangle(x,y+5,13,7,c);
}
static void tab(int y,const char *s,char id,bool on,unsigned accent) {
    rectangle(10,y,74,28,on?ACTIVE:SIDE);
    if (on) rectangle(10,y,2,28,accent);
    rectangle(16,y+7,14,14,on?accent:BORDER);
    glyph(20,y+9,id,on?INK:WHITE);
    text(35,y+9,s,on?WHITE:MUTED);
}
static void frame_base(void) {
    rectangle(0,0,W,H,BG);
    rectangle(0,0,W,29,SIDE);rectangle(0,28,W,1,BORDER);
    rectangle(11,7,14,14,TEAL);rectangle(14,10,8,5,INK);rectangle(16,17,4,1,INK);
    text(32,10,"RouterDesk",WHITE);text(110,10,"/  DSL-2730U",MUTED);
    rectangle(395,7,74,15,ACTIVE);text(402,10,"RAM SESSION",TEAL);
    rectangle(0,29,92,H-45,SIDE);rectangle(91,29,1,H-45,BORDER);
    text(12,40,"WORKSPACE",MUTED);
    tab(55,"Files",'F',app==FILES,TEAL);
    tab(89,"Shell",'>',app==TERM,GREEN);
    tab(123,"Games",'+',app==GAMES,VIOLET);
    text(13,217,"F1 / F2 / F3",MUTED);text(13,230,"Switch apps",MUTED);
    rectangle(0,H-17,W,17,SIDE);rectangle(0,H-17,W,1,BORDER);
    text_n(11,H-13,status,76,MUTED);
}

static bool tmp_path(const char *p) {
    return !strcmp(p,"/tmp") || !strncmp(p,"/tmp/",5);
}
static int compare(const void *a,const void *b) {
    const struct E *x=a,*y=b;
    if (x->dir!=y->dir) return x->dir?-1:1;
    return strcmp(x->name,y->name);
}
static bool join(char *buf,size_t cap,const char *base,const char *name) {
    int n=snprintf(buf,cap,"%s/%s",base,name);
    return n>=0 && (size_t)n<cap;
}
static void list(void) {
    DIR *d=opendir(cwd);
    file_count=0; selected=last_file=-1; page=0;
    if (!d) { note("Cannot list this folder");return; }
    struct dirent *e;
    int dfd=dirfd(d);
    while (file_count<MAX_FILES && (e=readdir(d))) {
        if (!strcmp(e->d_name,".")||!strcmp(e->d_name,"..")) continue;
        struct stat st;
        if (fstatat(dfd,e->d_name,&st,AT_SYMLINK_NOFOLLOW)<0) continue;
        struct E *f=files+file_count++;
        snprintf(f->name,sizeof(f->name),"%s",e->d_name);
        f->dir=S_ISDIR(st.st_mode);f->reg=S_ISREG(st.st_mode);f->size=st.st_size;
    }
    closedir(d);qsort(files,(size_t)file_count,sizeof(files[0]),compare);
    dirty=true;
}
static bool ends(const char *s,const char *ext) {
    size_t a=strlen(s),b=strlen(ext);return a>=b&&!strcasecmp(s+a-b,ext);
}
static size_t line_start(size_t at) {
    while(at && preview[at-1]!='\n')at--;
    return at;
}
static size_t line_end(size_t at) {
    while(at<document_len && preview[at]!='\n')at++;
    return at;
}
static bool continuation(size_t at) {return ((unsigned char)preview[at]&0xc0)==0x80;}
static size_t char_back(size_t at) {
    if(at) {at--;while(at && continuation(at))at--;}
    return at;
}
static size_t char_next(size_t at) {
    if(at<document_len) {at++;while(at<document_len&&continuation(at))at++;}
    return at;
}
static unsigned visual_pos(size_t start,size_t end) {
    unsigned n=0;
    for(size_t p=start;p<end;p=char_next(p)) n+=preview[p]=='\t'?4-(n&3):1;
    return n;
}
static size_t at_visual(size_t start,unsigned col) {
    size_t end=line_end(start);
    unsigned n=0;
    while(start<end && n<col) {
        unsigned width=preview[start]=='\t'?4-(n&3):1;
        if(n+width>col)break;
        n+=width;start=char_next(start);
    }
    return start;
}
static unsigned line_number(size_t at) {
    unsigned n=1;
    for(size_t p=0;p<at;p++)if(preview[p]=='\n')n++;
    return n;
}
static void follow_cursor(void) {
    unsigned line=line_number(doc_cursor),col=visual_pos(line_start(doc_cursor),doc_cursor);
    if(line<doc_top)doc_top=line;
    if(line>=doc_top+14)doc_top=line-13;
    if(col<doc_left)doc_left=col;
    if(col>=doc_left+54)doc_left=col-53;
    dirty=true;
}
static bool writable_text(const char *path) {
    return ends(path,".txt")||ends(path,".sh")||ends(path,".md")||
           ends(path,".conf")||ends(path,".cfg")||ends(path,".ini")||ends(path,".log");
}
static int doc_dir(const char *path,char name[256]) {
    const char *slash=strrchr(path,'/');
    if(!slash||!slash[1]||strlen(slash+1)>=256||(size_t)(slash-path)>=PATH_CAP)return -1;
    char parent[PATH_CAP];size_t n=(size_t)(slash-path);
    memcpy(parent,path,n);parent[n]=0;strcpy(name,slash+1);
    char *actual=realpath(parent,NULL);
    if(!actual||!tmp_path(actual)||strcmp(actual,parent)) {free(actual);return -1;}
    int d=open(actual,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);free(actual);return d;
}
static void close_doc(void) {
    if(doc_modified){doc_confirm=true;dirty=true;return;}
    view_text=false;doc_confirm=false;dirty=true;
}
static void discard_doc(void) {doc_modified=false;close_doc();note("Changes discarded");}
static bool write_file(int fd,const char *buf,size_t n) {
    while(n) {
        ssize_t made=write(fd,buf,n);
        if(made<0&&errno==EINTR)continue;
        if(made<=0)return false;
        buf+=made;n-=(size_t)made;
    }
    return true;
}
static bool save_doc(void) {
    if(!doc_editable){note("Preview only: open a text or .sh file to edit");return false;}
    char name[256];int d=doc_dir(preview_path,name);
    if(d<0){note("Save failed: the RAM folder moved");return false;}
    struct stat old;
    if(fstatat(d,name,&old,AT_SYMLINK_NOFOLLOW)<0||!S_ISREG(old.st_mode)||
       old.st_dev!=doc_stat.st_dev||old.st_ino!=doc_stat.st_ino||old.st_size!=doc_stat.st_size||
       old.st_mtim.tv_sec!=doc_stat.st_mtim.tv_sec||old.st_mtim.tv_nsec!=doc_stat.st_mtim.tv_nsec||
       old.st_ctim.tv_sec!=doc_stat.st_ctim.tv_sec||old.st_ctim.tv_nsec!=doc_stat.st_ctim.tv_nsec) {
        close(d);note("Save refused: file changed outside RouterDesk. Reopen it first.");return false;
    }
    char tmp[64];int fd=-1;
    for(unsigned k=0;k<24;k++) {
        snprintf(tmp,sizeof(tmp),".rdk-save-%ld-%u",(long)getpid(),k);
        fd=openat(d,tmp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
        if(fd>=0||errno!=EEXIST)break;
    }
    if(fd<0){close(d);note("Save failed: cannot create a temporary file");return false;}
    bool ok=write_file(fd,preview,document_len)&&fchmod(fd,old.st_mode&0777)==0&&fsync(fd)==0;
    if(close(fd)<0)ok=false;
    if(ok)ok=renameat(d,tmp,d,name)==0;
    if(!ok){int e=errno;unlinkat(d,tmp,0);close(d);char why[150];snprintf(why,sizeof(why),"Save failed: %s",strerror(e));note(why);return false;}
    if(fstatat(d,name,&doc_stat,AT_SYMLINK_NOFOLLOW)<0)doc_editable=false;
    close(d);doc_modified=false;note("Saved in /tmp  /  executable bits preserved");return true;
}
static void insert_doc(const char *data,size_t n) {
    if(n>PREVIEW_CAP-document_len){note("Editor limit: 8 KiB");return;}
    memmove(preview+doc_cursor+n,preview+doc_cursor,document_len-doc_cursor+1);
    memcpy(preview+doc_cursor,data,n);document_len+=n;doc_cursor+=n;doc_modified=true;follow_cursor();
}
static void erase_doc(size_t from,size_t to) {
    if(from==to)return;
    memmove(preview+from,preview+to,document_len-to+1);
    document_len-=to-from;doc_cursor=from;doc_modified=true;follow_cursor();
}
static void document_key(unsigned key,unsigned mods) {
    if(doc_confirm) {
        if(key==0x120004||key=='c'||key=='C'){doc_confirm=false;dirty=true;}
        else if(key=='d'||key=='D')discard_doc();
        else if(key=='s'||key=='S'){if(save_doc())close_doc();}
        return;
    }
    if((mods&1)&&(key=='s'||key=='S')) {save_doc();return;}
    if(key==0x120004){close_doc();return;}
    if(!doc_editable) {
        int delta=key==0x120005?-1:key==0x120006?1:key==0x12000d?-12:key==0x12000e?12:0;
        if(delta) {
            int next=(int)doc_top+delta,max=(int)line_number(document_len);
            doc_top=(unsigned)(next<1?1:next>max?max:next);dirty=true;
        }
        return;
    }
    if(mods&3)return;
    if(key==0x120003)erase_doc(char_back(doc_cursor),doc_cursor);
    else if(key==0x12000a)erase_doc(doc_cursor,char_next(doc_cursor));
    else if(key==0x120007)doc_cursor=char_back(doc_cursor);
    else if(key==0x120008)doc_cursor=char_next(doc_cursor);
    else if(key==0x12000b)doc_cursor=line_start(doc_cursor);
    else if(key==0x12000c)doc_cursor=line_end(doc_cursor);
    else if(key==0x120005||key==0x120006||key==0x12000d||key==0x12000e) {
        size_t start=line_start(doc_cursor);unsigned col=visual_pos(start,doc_cursor);
        int lines=(key==0x12000d||key==0x12000e)?12:1;
        if(key==0x120005||key==0x12000d)while(lines--&&start)start=line_start(start-1);
        else while(lines--){size_t e=line_end(start);if(e==document_len)break;start=e+1;}
        doc_cursor=at_visual(start,col);
    } else if(key==0x120001)insert_doc("\n",1);
    else if(key==0x120002)insert_doc("\t",1);
    else if(key>=32 && key<=0x10ffff && key!=127 && !(key>=0xd800&&key<=0xdfff)) {
        char bytes[4];size_t n;
        if(key<0x80){bytes[0]=(char)key;n=1;}
        else if(key<0x800){bytes[0]=(char)(0xc0|(key>>6));bytes[1]=(char)(0x80|(key&63));n=2;}
        else if(key<0x10000){bytes[0]=(char)(0xe0|(key>>12));bytes[1]=(char)(0x80|((key>>6)&63));bytes[2]=(char)(0x80|(key&63));n=3;}
        else {bytes[0]=(char)(0xf0|(key>>18));bytes[1]=(char)(0x80|((key>>12)&63));bytes[2]=(char)(0x80|((key>>6)&63));bytes[3]=(char)(0x80|(key&63));n=4;}
        insert_doc(bytes,n);
    }
    follow_cursor();
}
static void render_document(void) {
    text(106,38,doc_editable?"TEXT EDITOR":"TEXT PREVIEW",TEAL);
    button(108,53,50,"Back",ACTIVE);
    if(doc_editable)button(163,53,42,"Save",PANEL);
    else {button(163,53,37,"Prev",PANEL);button(204,53,37,"Next",PANEL);}
    if(doc_modified)text(214,57,"*",AMBER);
    text_n(230,57,strrchr(preview_path,'/')+1,38,WHITE);
    rectangle(106,75,362,165,PANEL);rectangle(136,76,330,163,INK);
    size_t pos=0;
    for(unsigned n=1;n<doc_top&&pos<document_len;n++){size_t e=line_end(pos);pos=e<document_len?e+1:e;}
    unsigned cursor_line=line_number(doc_cursor);
    for(int row=0;row<14;row++) {
        int y=78+11*row;unsigned n=doc_top+(unsigned)row;
        char num[16];snprintf(num,sizeof(num),"%4u",n);text(109,y,num,MUTED);
        size_t end=line_end(pos);unsigned col=0;
        for(size_t j=pos;j<end&&col<doc_left+54;j=char_next(j)) {
            unsigned c=(unsigned char)preview[j];
            if(c=='\t'){col+=4-(col&3);continue;}
            if(col>=doc_left)glyph(139+(int)(col-doc_left)*6,y,c,WHITE);
            col++;
        }
        if(doc_editable&&n==cursor_line) {
            unsigned c=visual_pos(pos,doc_cursor);
            if(c>=doc_left&&c<doc_left+54)rectangle(139+(int)(c-doc_left)*6,y+9,5,1,TEAL);
        }
        if(end==document_len)break;
        pos=end+1;
    }
    if(doc_editable)text(107,243,"Ctrl+S Save  /  Esc Back  /  Arrows move cursor",MUTED);
    else text(107,243,"Preview only  /  first 8 KiB  /  PgUp and PgDn",MUTED);
    if(doc_confirm) {
        rectangle(117,110,337,83,BORDER);rectangle(118,111,335,81,SIDE);
        text(127,120,"UNSAVED CHANGES",AMBER);text(127,139,"Save this file before leaving?",WHITE);
        button(126,166,62,"Cancel",PANEL);button(271,166,72,"Discard",PANEL);button(382,166,61,"Save",ACTIVE);
    }
}

static void up_folder(void) {
    if (view_text) {close_doc();return;}
    if (!strcmp(cwd,"/tmp")) return;
    char *slash=strrchr(cwd,'/');if (slash && slash>cwd+3) *slash=0;
    else strcpy(cwd,"/tmp");
    list();
}
static void begin_game(unsigned id,const char *rom);
static void open_file(int i) {
    if (i<0||i>=file_count) return;
    char path[PATH_CAP];
    struct E *e=&files[i];
    if(!join(path,sizeof(path),cwd,e->name)) {note("Path is too long");return;}
    if (e->dir) {
        char *real=realpath(path,NULL);
        if (!real||!tmp_path(real)||strlen(real)>=sizeof(cwd)) {free(real);note("Folder is outside /tmp or unavailable");return;}
        strcpy(cwd,real);free(real);list();return;
    }
    if (!e->reg) {note("Only regular files and folders can be opened");return;}
    if (ends(path,".nes")) {
        char *real=realpath(path,NULL);
        if(!real||!tmp_path(real)||strcmp(real,path)) {free(real);note("Choose a regular ROM inside /tmp");return;}
        free(real);
        begin_game(3,path);return;
    }
    int dir=open(cwd,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(dir<0) {note("Folder disappeared");return;}
    int fd=openat(dir,e->name,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);close(dir);
    if(fd<0) {note("Could not open this file");return;}
    struct stat st;
    if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)) {close(fd);note("Not a regular file");return;}
    size_t used=0;
    while(used<PREVIEW_CAP) {
        ssize_t n=read(fd,preview+used,PREVIEW_CAP-used);
        if(n<0&&errno==EINTR)continue;
        if(n<0){close(fd);note("Read failed");return;}
        if(n==0)break;
        used+=(size_t)n;
    }
    close(fd);
    if(memchr(preview,0,used)) {note("Binary data: text preview not available");return;}
    preview[used]=0;document_len=used;doc_cursor=doc_left=0;doc_top=1;
    doc_stat=st;doc_modified=doc_confirm=false;
    doc_editable=st.st_size<=PREVIEW_CAP&&writable_text(path);
    snprintf(preview_path,sizeof(preview_path),"%s",path);view_text=true;
    note(doc_editable?"Editor ready  /  saves stay in RAM":"Text preview  /  non-editable type or file exceeds 8 KiB");
}
static void list_page(int delta) {
    if(view_text) {
        int next=(int)doc_top+delta,max=(int)line_number(document_len);
        doc_top=(unsigned)(next<1?1:next>max?max:next);
    } else {
        page+=delta;
        if(page<0)page=0;
        int maxpage=file_count? (file_count-1)/FILE_ROWS:0;
        if(page>maxpage)page=maxpage;
        selected=-1;
    }
    dirty=true;
}
static bool valid_name(const char *name) {
    if(!*name||!strcmp(name,".")||!strcmp(name,".."))return false;
    for(const unsigned char *p=(const unsigned char *)name;*p;p++)
        if(*p<32||*p>126||*p=='/')return false;
    return true;
}
static void begin_edit(int mode) {
    if(mode!=MKDIR_EDIT&&mode!=NEWFILE_EDIT&&(selected<0||selected>=file_count)) {note("Select an item first");return;}
    edit=mode;
    edit_name[0]=0;
    if(edit==RENAME_EDIT)snprintf(edit_name,sizeof(edit_name),"%.120s",files[selected].name);
    edit_len=strlen(edit_name);dirty=true;
}
static void apply_edit(void) {
    if(edit!=DELETE_EDIT&&!valid_name(edit_name)) {note("Enter a name with no slash");return;}
    if(edit!=MKDIR_EDIT&&edit!=NEWFILE_EDIT&&(selected<0||selected>=file_count)) {edit=NO_EDIT;note("Selection is no longer available");return;}
    char resolved[PATH_CAP];
    /* realpath(NULL) avoids passing a fixed buffer smaller than PATH_MAX. */
    char *actual=realpath(cwd,NULL);
    if(!actual||!tmp_path(actual)||strcmp(actual,cwd)||strlen(actual)>=sizeof(resolved)) {
        free(actual);edit=NO_EDIT;note("Directory changed; refresh and try again");return;
    }
    snprintf(resolved,sizeof(resolved),"%s",actual);free(actual);
    int d=open(resolved,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(d<0) {edit=NO_EDIT;note("Could not open this folder");return;}
    int result;
    if(edit==NEWFILE_EDIT) {
        if(!writable_text(edit_name)){close(d);note("Use a text filename, for example notes.txt or script.sh");return;}
        int f=openat(d,edit_name,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
        if(f<0)result=-1;
        else {close(f);result=0;}
    } else if(edit==MKDIR_EDIT)result=mkdirat(d,edit_name,0700);
    else if(edit==DELETE_EDIT)result=unlinkat(d,files[selected].name,files[selected].dir?AT_REMOVEDIR:0);
    else if(!strcmp(edit_name,files[selected].name))result=0;
    else {
        struct stat st;
        if(fstatat(d,edit_name,&st,AT_SYMLINK_NOFOLLOW)==0){errno=EEXIST;result=-1;}
        else if(errno==ENOENT)result=renameat(d,files[selected].name,d,edit_name);
        else result=-1;
    }
    int error=errno;bool created=edit==NEWFILE_EDIT;
    close(d);edit=NO_EDIT;
    if(result<0){char msg[160];snprintf(msg,sizeof(msg),"File operation failed: %s",strerror(error));note(msg);return;}
    list();note("File operation completed in /tmp");
    if(created)for(int j=0;j<file_count;j++)if(!strcmp(files[j].name,edit_name)){selected=j;page=j/FILE_ROWS;open_file(j);break;}
}
static void render_edit(void) {
    rectangle(114,112,347,84,BORDER);rectangle(115,113,345,82,SIDE);
    text(123,120,edit==MKDIR_EDIT?"NEW FOLDER":edit==NEWFILE_EDIT?"NEW TEXT FILE":edit==RENAME_EDIT?"RENAME ITEM":"DELETE ITEM",edit==DELETE_EDIT?RED:TEAL);
    if(edit==DELETE_EDIT) {
        text_n(123,136,files[selected].name,53,WHITE);
        text(123,151,"Folders must be empty. This cannot be undone.",AMBER);
    } else {
        rectangle(122,135,330,19,INK);
        size_t off=edit_len>51?edit_len-51:0;
        text_n(127,140,edit_name+off,51,WHITE);
        rectangle(127+(int)(edit_len-off)*6,150,5,1,TEAL);
    }
    button(123,171,60,"Cancel",PANEL);
    button(382,171,68,edit==DELETE_EDIT?"Delete":"OK",edit==DELETE_EDIT?RED:ACTIVE);
}
static void render_files(void) {
    if(view_text){render_document();return;}
    text(106,38,"FILE MANAGER",TEAL);text_n(222,38,cwd,39,MUTED);
    button(108,53,32,"Up",ACTIVE);button(144,53,56,"Refresh",PANEL);
    button(204,53,42,"Open",PANEL);button(250,53,48,"+ Dir",PANEL);
    button(302,53,51,"+ Text",PANEL);button(357,53,53,"Rename",PANEL);button(414,53,51,"Delete",PANEL);
    rectangle(106,75,362,165,PANEL);
    text(112,78,"NAME",MUTED);text(406,78,"SIZE",MUTED);
    rectangle(110,90,354,1,BORDER);
    for(int row=0;row<FILE_ROWS;row++) {
        int i=page*FILE_ROWS+row,y=92+row*14;
        if(i>=file_count)break;
        const struct E *e=files+i;
        if(i==selected)rectangle(109,y,356,14,ACTIVE);
        if(e->dir)folder_icon(113,y-1,AMBER);
        else {rectangle(115,y+2,9,10,e->reg?BLUE:MUTED);rectangle(117,y+5,5,1,INK);}
        text_n(132,y+2,e->name,43,WHITE);
        char size[20];
        if(e->dir)strcpy(size,"<DIR>");
        else if(!e->reg)strcpy(size,"LINK");
        else if(e->size>=1024*1024)snprintf(size,sizeof(size),"%lluM",(unsigned long long)e->size/(1024*1024));
        else if(e->size>=1024)snprintf(size,sizeof(size),"%lluK",(unsigned long long)e->size/1024);
        else snprintf(size,sizeof(size),"%lluB",(unsigned long long)e->size);
        text_n(406,y+2,size,9,MUTED);
    }
    if (!file_count) text(130,108,"No files in this folder",MUTED);
    char count[90];snprintf(count,sizeof(count),"%d items  /  page %d of %d",file_count,page+1,file_count?(file_count-1)/FILE_ROWS+1:1);
    text(108,243,count,MUTED);button(381,239,38,"Prev",PANEL);button(424,239,41,"Next",PANEL);
    if(edit!=NO_EDIT)render_edit();
}

static unsigned term_color(VTermColor color,bool fg) {
    if (VTERM_COLOR_IS_DEFAULT_FG(&color)) return WHITE;
    if (VTERM_COLOR_IS_DEFAULT_BG(&color)) return INK;
    (void)fg;
    vterm_screen_convert_color_to_rgb(vscreen,&color);
    int min=1<<30, chosen=0;
    for(int j=0;j<COLOR_COUNT;j++) {
        int r=color.rgb.red-palette[j][0],g=color.rgb.green-palette[j][1],b=color.rgb.blue-palette[j][2];
        int d=r*r+g*g+b*b;
        if(d<min) {min=d;chosen=j;}
    }
    return (unsigned)chosen;
}
static void term_output(const char *s,size_t n,void *user) {
    (void)user;
    if(master<0 || n>sizeof(pty_pending)-pty_len)return;
    memcpy(pty_pending+pty_len,s,n);pty_len+=n;
}
static int term_cursor_visible=1;
static int term_prop(VTermProp prop,VTermValue *value,void *user) {
    (void)user;
    if(prop==VTERM_PROP_CURSORVISIBLE)term_cursor_visible=value->boolean;
    return 1;
}
static const VTermScreenCallbacks term_callbacks={.settermprop=term_prop};
static void start_term(void) {
    struct winsize ws={.ws_row=ROWS,.ws_col=COLS};
    if(shell_pid>0||master>=0)return;
    if(vt) vterm_free(vt);
    vt=vterm_new(ROWS,COLS);
    if(!vt) {note("Could not allocate terminal");return;}
    vterm_set_utf8(vt,1);
    vscreen=vterm_obtain_screen(vt);vstate=vterm_obtain_state(vt);
    vterm_screen_enable_altscreen(vscreen,1);
    vterm_screen_set_callbacks(vscreen,&term_callbacks,NULL);
    vterm_screen_reset(vscreen,1);
    vterm_output_set_callback(vt,term_output,NULL);term_cursor_visible=1;
    shell_pid=forkpty(&master,NULL,NULL,&ws);
    if(shell_pid<0) {master=-1;note("PTY unavailable: check /dev/pts on OpenWrt");return;}
    if(shell_pid==0) {
        close(peer);
        if(game_fd>=0) close(game_fd);
        if(chdir("/tmp")<0) _exit(126);
        setenv("TERM","xterm-256color",1);setenv("PWD","/tmp",1);setenv("PS1","rdk$ ",1);unsetenv("ENV");
        char bin[PATH_CAP],path[1024];
        if(join(bin,sizeof(bin),home,"../bin")) {
            int k=snprintf(path,sizeof(path),"%s:/usr/sbin:/usr/bin:/sbin:/bin",bin);
            if(k>0&&(size_t)k<sizeof(path))setenv("PATH",path,1);
        }
        execl("/bin/sh","sh","-i",(char*)NULL);perror("/bin/sh");_exit(127);
    }
    fcntl(master,F_SETFD,FD_CLOEXEC);nonblock(master);
    pty_len=0;note("Interactive PTY  /  /bin/sh");
}
static void render_term(void) {
    text(106,37,"TERMINAL",GREEN);
    text(178,37,"/bin/sh  /  ANSI / VT",MUTED);
    if(master<0)button(409,34,55,"Restart",ACTIVE);
    rectangle(106,53,362,193,PANEL);rectangle(110,61,355,184,INK);
    if(!vt) {text(115,73,"Click Restart to open a shell",MUTED);return;}
    VTermPos cursor={0};vterm_state_get_cursorpos(vstate,&cursor);
    for(int y=0;y<ROWS;y++) for(int x=0;x<COLS;x++) {
        VTermScreenCell cell={0};
        if(!vterm_screen_get_cell(vscreen,(VTermPos){y,x},&cell))continue;
        unsigned fg=term_color(cell.fg,true),bg=term_color(cell.bg,false);
        if(cell.attrs.reverse){unsigned t=fg;fg=bg;bg=t;}
        int xx=TX+x*FONT_W,yy=TY+y*FONT_H;
        if(bg!=INK)rectangle(xx,yy,FONT_W,FONT_H,bg);
        if(cell.chars[0]&&cell.chars[0]!=(uint32_t)-1)glyph(xx,yy,cell.chars[0],fg);
        if(cell.attrs.underline)rectangle(xx,yy+9,FONT_W,1,fg);
        if(master>=0&&term_cursor_visible&&cursor.row==y&&cursor.col==x)rectangle(xx,yy+9,FONT_W,1,GREEN);
    }
    if(master<0)text(113,232,"Shell ended  /  click Restart",AMBER);
}
static void render_games(void) {
    text(106,37,"GAME LAUNCHER",VIOLET);
    text(106,52,"One game at a time  /  opens its LAN viewer",MUTED);
    const char *desc[]={"", "DoomGeneric  /  RGB565 + audio", "ClassiCube  /  320x180", "FCEUmm  /  indexed + audio"};
    const unsigned accents[]={0,RED,GREEN,VIOLET};
    for(unsigned i=1;i<=3;i++) {
        int y=69+46*(int)(i-1);
        rectangle(106,y,362,38,PANEL);rectangle(106,y,3,38,accents[i]);
        rectangle(115,y+9,19,19,accents[i]);glyph(122,y+14,game_names[i][0],INK);
        text(142,y+6,game_names[i],WHITE);text(142,y+21,desc[i],MUTED);
        if(running_game==i||asked_game==i) button(409,y+11,47,"Stop",BORDER);
        else button(409,y+11,47,"Play",(running_game||asked_game)?SIDE:ACTIVE);
    }
    rectangle(106,209,362,37,INK);
    text(113,213,"GAME LOG",MUTED);
    text_n(113,229,*game_log?game_log:"NES Play checks app-share/nes on the EliteBook.",58,WHITE);
}
static void paint(void) {
    frame_base();
    if(app==FILES)render_files();else if(app==TERM)render_term();else render_games();
    int left=W,right=-1,top=H,bottom=-1;
    if(first_frame) {left=0;right=W-1;top=0;bottom=H-1;}
    else for(int y=0;y<H;y++) {
        const unsigned char *a=screen+y*W,*b=previous+y*W;
        if(memcmp(a,b,W)==0) continue;
        if(y<top)top=y;
        bottom=y;
        int x=0;while(x<left&&a[x]==b[x])x++;
        if(x<left)left=x;
        x=W-1;while(x>right&&a[x]==b[x])x--;
        if(x>right)right=x;
    }
    dirty=false;
    if(right<left||bottom<top)return;
    int w=right-left+1,h=bottom-top+1;
    update[0]='R';put16(update+1,left);put16(update+3,top);put16(update+5,w);put16(update+7,h);
    for(int y=0;y<h;y++)memcpy(update+9+y*w,screen+(top+y)*W+left,(size_t)w);
    if(send_all(update,9+(size_t)w*h)) {memcpy(previous,screen,sizeof(previous));first_frame=false;}
}

static void begin_game(unsigned id,const char *rom) {
    if(id<1||id>3)return;
    if(running_game||asked_game) {note("Stop the current game first");return;}
    if(rom&&(!tmp_path(rom)||strlen(rom)>=sizeof(game_rom))) {note("Choose a ROM inside /tmp");return;}
    snprintf(game_rom,sizeof(game_rom),"%s",rom?rom:"");
    game_log[0]=0;keep_game_line=false;
    app=GAMES;asked_game=id;ask_until=ms()+(id==3&&!rom?120000:9000);
    unsigned char msg[2]={id==3&&!rom?'N':'L',id};send_all(msg,sizeof(msg));
    note(id==3&&!rom?"Choose a NES ROM on the EliteBook ...":"Starting the game viewer on the EliteBook ...");
}
static void stop_game(void) {
    if(asked_game) {
        unsigned char msg[2]={'X',asked_game};
        asked_game=0;send_all(msg,sizeof(msg));note("Game launch cancelled");
    } else if(game_pid>0) {
        kill(-game_pid,SIGTERM);kill_at=ms()+1500;note("Stopping game ...");
    }
}
static void launch_reply(unsigned id,bool ok) {
    if(!asked_game||id!=asked_game)return;
    asked_game=0;
    if(!ok) {note("Viewer did not start  /  check the EliteBook terminal");return;}
    char path[PATH_CAP];int fds[2];
    if(!join(path,sizeof(path),home,scripts[id])||pipe(fds)<0) {note("Cannot launch the game script");goto failed;}
    game_pid=fork();
    if(game_pid==0) {
        setpgid(0,0);close(fds[0]);close(peer);
        if(master>=0)close(master);
        int null=open("/dev/null",O_RDONLY);
        if(null>=0){dup2(null,STDIN_FILENO);if(null!=STDIN_FILENO)close(null);}
        dup2(fds[1],STDOUT_FILENO);dup2(fds[1],STDERR_FILENO);close(fds[1]);
        if(*game_rom)execl("/bin/sh","sh",path,game_rom,(char*)NULL);
        else execl("/bin/sh","sh",path,(char*)NULL);
        perror("game script");_exit(127);
    }
    close(fds[1]);
    if(game_pid<0) {close(fds[0]);note("Cannot fork game script");goto failed;}
    setpgid(game_pid,game_pid);game_fd=fds[0];nonblock(game_fd);fcntl(game_fd,F_SETFD,FD_CLOEXEC);
    running_game=id;kill_at=0;note("Game running  /  close its viewer or click Stop");return;
 failed: {
    unsigned char msg[2]={'X',id};send_all(msg,sizeof(msg));
 }
}
static void select_app(int id) {
    if(id<0||id>2)return;
    app=id;edit=NO_EDIT;dirty=true;
    if(app==TERM&&master<0)start_term();
    else if(app==FILES)note("RAM browser  /  double-click to open  /  changes stay in /tmp");
    else if(app==GAMES&&!running_game&&!asked_game)note("Launch a game or open a .nes file from Files");
}
static void click(int x,int y) {
    if(inside(x,y,10,55,74,28)){select_app(FILES);return;}
    if(inside(x,y,10,89,74,28)){select_app(TERM);return;}
    if(inside(x,y,10,123,74,28)){select_app(GAMES);return;}
    if(app==TERM&&master<0&&inside(x,y,409,34,55,17)){start_term();return;}
    if(app==GAMES) {
        for(unsigned j=1;j<=3;j++)if(inside(x,y,408,80+46*(j-1),49,18)) {
            if(running_game==j||asked_game==j)stop_game();else begin_game(j,NULL);return;
        }
        return;
    }
    if(app!=FILES)return;
    if(edit!=NO_EDIT) {
        if(inside(x,y,123,171,60,17)){edit=NO_EDIT;dirty=true;}
        else if(inside(x,y,382,171,68,17))apply_edit();
        return;
    }
    if(view_text) {
        if(doc_confirm) {
            if(inside(x,y,126,166,62,17)){doc_confirm=false;dirty=true;}
            else if(inside(x,y,271,166,72,17))discard_doc();
            else if(inside(x,y,382,166,61,17)){if(save_doc())close_doc();}
            return;
        }
        if(inside(x,y,108,53,50,17))close_doc();
        else if(doc_editable&&inside(x,y,163,53,42,17))save_doc();
        else if(!doc_editable&&inside(x,y,163,53,37,17))list_page(-12);
        else if(!doc_editable&&inside(x,y,204,53,37,17))list_page(12);
        else if(doc_editable&&inside(x,y,139,78,324,154)) {
            unsigned row=doc_top+(unsigned)(y-78)/11;
            size_t pos=0;
            for(unsigned j=1;j<row&&pos<document_len;j++){size_t e=line_end(pos);pos=e<document_len?e+1:e;}
            doc_cursor=at_visual(pos,doc_left+(unsigned)(x-139)/6);follow_cursor();
        }
        return;
    }
    if(inside(x,y,108,53,32,17)){up_folder();return;}
    if(inside(x,y,144,53,56,17)){list();return;}
    if(inside(x,y,204,53,42,17)){open_file(selected);return;}
    if(inside(x,y,250,53,48,17)){begin_edit(MKDIR_EDIT);return;}
    if(inside(x,y,302,53,51,17)){begin_edit(NEWFILE_EDIT);return;}
    if(inside(x,y,357,53,53,17)){begin_edit(RENAME_EDIT);return;}
    if(inside(x,y,414,53,51,17)){begin_edit(DELETE_EDIT);return;}
    if(inside(x,y,381,239,38,17)){list_page(-1);return;}
    if(inside(x,y,424,239,41,17)){list_page(1);return;}
    if(inside(x,y,108,92,357,FILE_ROWS*14)) {
        int row=(y-92)/14,i=page*FILE_ROWS+row;
        if(i>=file_count)return;
        uint64_t now=ms();selected=i;dirty=true;
        if(last_file==i&&now-last_file_click<=500){last_file=-1;open_file(i);return;}
        last_file=i;last_file_click=now;
    }
}
static void key(unsigned key,unsigned mods) {
    if(key>=0x110001&&key<=0x110003) {select_app((int)key-0x110001);return;}
    if(app==TERM&&master>=0&&vt) {
        VTermModifier m=0;
        if(mods&1)m|=VTERM_MOD_CTRL;
        if(mods&2)m|=VTERM_MOD_ALT;
        if(mods&4)m|=VTERM_MOD_SHIFT;
        if(key>0x120000&&key<=0x12000e)vterm_keyboard_key(vt,(VTermKey)(key-0x120000),m);
        else if(key>=32&&key<=0x10ffff&&!(key>=0xd800&&key<=0xdfff))vterm_keyboard_unichar(vt,key,m);
        return;
    }
    if(app==FILES) {
        if(view_text){document_key(key,mods);return;}
        if(edit!=NO_EDIT) {
            if(key==0x120004){edit=NO_EDIT;dirty=true;}
            else if(key==0x120001)apply_edit();
            else if(edit!=DELETE_EDIT) {
                if(key==0x120003&&edit_len)edit_name[--edit_len]=0;
                else if(key>=32&&key<=126&&edit_len+1<sizeof(edit_name)){edit_name[edit_len++]=(char)key;edit_name[edit_len]=0;}
                dirty=true;
            }
            return;
        }
        if(key==0x120003||key==0x120004)up_folder();
        else if(key==0x120001)open_file(selected);
        else if(key==0x12000d||key==0x12000e)list_page(key==0x12000d?-1:1);
        else if(key==0x120005||key==0x120006) {
            int delta=key==0x120005?-1:1;
            if(file_count) {
                int j=selected<0?page*FILE_ROWS:selected+delta;
                if(j>=0&&j<file_count){selected=j;page=j/FILE_ROWS;dirty=true;}
            }
        }
    }
}
static void read_input(void) {
    for (int i=0;i<512;i++) {
        ssize_t n=recv(peer,input+input_len,sizeof(input)-input_len,MSG_DONTWAIT);
        if(n<0&&errno==EINTR)continue;
        if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return;
        if(n<=0){stopping=1;return;}
        input_len+=(size_t)n;if(input_len!=sizeof(input))continue;
        input_len=0;
        switch(input[0]) {
        case 'K': key(((uint32_t)input[2]<<24)|((uint32_t)input[3]<<16)|((uint32_t)input[4]<<8)|input[5],input[1]);break;
        case 'C': mouse_x=get16(input+2);mouse_y=get16(input+4);if(input[1]==1)click(mouse_x,mouse_y);break;
        case 'W': if(app==FILES&&edit==NO_EDIT&&!doc_confirm)list_page((input[1]?1:-1)*(view_text?3:1));break;
        case 'G':
            if(input[1]==3&&asked_game==3&&input[2]==2) {
                asked_game=0;
                snprintf(game_log,sizeof(game_log),"Put a .nes ROM in app-share/nes on the PC.");
                note("No NES ROMs found  /  add a ROM on the EliteBook and click Play again");
            } else if(input[1]==3&&asked_game==3&&input[2]==3) {
                asked_game=0;note("NES selection cancelled");
            } else launch_reply(input[1],input[2]==1);
            break;
        case 'S': if(input[1]==running_game||input[1]==asked_game)stop_game();break;
        default: break;
        }
    }
}
static void pump_term(short events) {
    if(master<0)return;
    if((events&POLLOUT)&&pty_len) {
        ssize_t n=write(master,pty_pending,pty_len);
        if(n>0){pty_len-=(size_t)n;memmove(pty_pending,pty_pending+n,pty_len);}
    }
    if(events&(POLLIN|POLLHUP|POLLERR)) {
        char buf[4096];
        for(int j=0;j<8;j++) {
            ssize_t n=read(master,buf,sizeof(buf));
            if(n<0&&errno==EINTR)continue;
            if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK))break;
            if(n<=0){close(master);master=-1;pty_len=0;dirty=true;break;}
            vterm_input_write(vt,buf,(size_t)n);if(app==TERM)dirty=true;
        }
        vterm_screen_flush_damage(vscreen);
    }
}
static void pump_game(void) {
    if(game_fd<0)return;
    char buf[1024];
    for(int k=0;k<8;k++) {
        ssize_t n=read(game_fd,buf,sizeof(buf));
        if(n<0&&errno==EINTR)continue;
        if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return;
        if(n<=0){close(game_fd);game_fd=-1;return;}
        size_t len=strlen(game_log);
        for(ssize_t j=0;j<n;j++) {
            unsigned char c=buf[j];
            if(c=='\n'||c=='\r'){keep_game_line=true;continue;}
            if(c<32||c>=127)continue;
            if(keep_game_line){len=0;keep_game_line=false;}
            if(len<sizeof(game_log)-1)game_log[len++]=(char)c;
            game_log[len]=0;
        }
        /* Avoid redrawing the entire desktop at game log rates. */
        if(app==GAMES&&ms()-last_game_paint>=300){last_game_paint=ms();dirty=true;}
    }
}
static void check_children(void) {
    int st;
    if(shell_pid>0&&waitpid(shell_pid,&st,WNOHANG)==shell_pid)shell_pid=-1;
    if(game_pid>0&&waitpid(game_pid,&st,WNOHANG)==game_pid) {
        pump_game();if(game_fd>=0){close(game_fd);game_fd=-1;}
        unsigned char msg[2]={'X',running_game};send_all(msg,sizeof(msg));
        char detail[90];
        snprintf(detail,sizeof(detail),"%s exited%s  /  desktop ready",game_names[running_game],WIFEXITED(st)&&WEXITSTATUS(st)==0?"":" (see log)");
        game_pid=-1;running_game=0;kill_at=0;note(detail);
    }
}
static void end_children(void) {
    if(shell_pid>0){kill(-shell_pid,SIGHUP);kill(shell_pid,SIGHUP);}
    if(master>=0)close(master);
    if(game_pid>0)kill(-game_pid,SIGTERM);
    for(int i=0;i<20 && (shell_pid>0||game_pid>0);i++) {
        if(shell_pid>0&&waitpid(shell_pid,NULL,WNOHANG)==shell_pid)shell_pid=-1;
        if(game_pid>0&&waitpid(game_pid,NULL,WNOHANG)==game_pid)game_pid=-1;
        struct timespec t={0,25000000};nanosleep(&t,NULL);
    }
    if(shell_pid>0){kill(-shell_pid,SIGKILL);kill(shell_pid,SIGKILL);waitpid(shell_pid,NULL,0);}
    if(game_pid>0){kill(-game_pid,SIGKILL);waitpid(game_pid,NULL,0);}
    if(game_fd>=0)close(game_fd);
}
int main(int argc,char **argv) {
    const char *dir=argc>1?argv[1]:"/tmp/routerdesk/games";
    if(strlen(dir)>=sizeof(home)){fputs("Game script path too long\n",stderr);return 2;}
    strcpy(home,dir);signal(SIGINT,quit);signal(SIGTERM,quit);signal(SIGPIPE,SIG_IGN);
    if(!connect_desktop())return 1;
    puts("RouterDesk connected; file browser rooted at /tmp.");fflush(stdout);
    list();
    while(!stopping) {
        uint64_t now=ms();
        if(asked_game&&now>=ask_until)stop_game();
        if(kill_at&&now>=kill_at&&game_pid>0){kill(-game_pid,SIGKILL);kill_at=0;}
        check_children();
        if(dirty&&now>=next_draw){paint();next_draw=ms()+35;}
        struct pollfd p[3]={{.fd=peer,.events=POLLIN},{.fd=master,.events=POLLIN|(pty_len?POLLOUT:0)},{.fd=game_fd,.events=POLLIN}};
        int n=poll(p,3,dirty?20:100);
        if(n<0){if(errno==EINTR)continue;perror("poll");break;}
        /* Drain the descriptors before input can close or replace them. */
        if(p[1].revents)pump_term(p[1].revents);
        if(p[2].revents)pump_game();
        if(p[0].revents)read_input();
    }
    end_children();if(vt)vterm_free(vt);close(peer);
    puts("RouterDesk stopped.");return 0;
}
