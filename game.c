#define _POSIX_C_SOURCE 200809L
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/Xutil.h>
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/soundcard.h>
#endif

#define W 640
#define H 400
#define MW 32
#define MH 32
#define PI 3.14159265358979323846f
#define NEARZ .12f
#define SAVEFILE "save.dat"

typedef struct { float x,y,z; } V3;
typedef struct { float x,y,z,wx,wy,wz; } CV;
typedef struct { char key[24], value[512]; } Entry;
static uint32_t pixels[W*H];
static float depthbuf[W*H];
static char map[MH][MW+1];
static int mapw, maph;
static Entry story[32];
static int nstory;
static float px=1.5f,pz=1.5f,yaw=0,pitch=0,playtime;
static int relay,logfound,terminal,ending,interactions,steps;
static bool keys[65536],showmsg=true,finished;
static char message[512]="";
static Display *display;
static Window window;
static XImage *image;
static unsigned long rmask,gmask,bmask;
static int audiofd=-1,sfxleft;
static float sfxhz=660.f,sfxphase,musicphase;

static void setmsg(const char *s) { snprintf(message,sizeof message,"%s",s); showmsg=true; }
static void data_error(const char *s) { fprintf(stderr,"Night Signal: %s\n",s); }

static int load_map(void) {
    FILE *f=fopen("station.map","r"); char line[128]; int row=0;
    if(!f) { data_error("cannot open station.map"); return 0; }
    while(fgets(line,sizeof line,f)) {
        size_t n=strcspn(line,"\r\n"); line[n]=0;
        if(!n) continue;
        if(row>=MH || n>=MW) { data_error("station.map exceeds 32x32"); fclose(f); return 0; }
        if(!mapw) mapw=(int)n;
        if((int)n!=mapw) { data_error("station.map rows have different widths"); fclose(f); return 0; }
        for(int x=0;x<(int)n;x++) {
            if(line[x]!='#' && line[x]!='.') { data_error("station.map accepts only # and ."); fclose(f); return 0; }
            map[row][x]=line[x];
        }
        map[row][n]=0; row++;
    }
    fclose(f); maph=row;
    if(mapw<4 || maph<4) { data_error("station.map must be at least 4x4"); return 0; }
    for(int x=0;x<mapw;x++) if(map[0][x]!='#'||map[maph-1][x]!='#') { data_error("map boundary must be walled"); return 0; }
    for(int z=0;z<maph;z++) if(map[z][0]!='#'||map[z][mapw-1]!='#') { data_error("map boundary must be walled"); return 0; }
    return 1;
}

static int load_story(void) {
    FILE *f=fopen("story.txt","r"); char line[600];
    if(!f) { data_error("cannot open story.txt"); return 0; }
    while(fgets(line,sizeof line,f)) {
        char *sep=strchr(line,'|'); if(!sep) continue;
        *sep++=0; sep[strcspn(sep,"\r\n")]=0;
        if(nstory>=32) { data_error("too many story entries"); fclose(f); return 0; }
        if(strlen(line)>=sizeof story[nstory].key||strlen(sep)>=sizeof story[nstory].value) {
            data_error("story key or text is too long"); fclose(f); return 0;
        }
        strcpy(story[nstory].key,line);
        snprintf(story[nstory].value,sizeof story[nstory].value,"%s",sep); nstory++;
    }
    fclose(f);
    if(!nstory) { data_error("story.txt has no KEY|text entries"); return 0; }
    return 1;
}
static const char *say(const char *key) {
    for(int i=0;i<nstory;i++) if(!strcmp(story[i].key,key)) return story[i].value;
    return "The recording is damaged.";
}
static int solid(int x,int z) { return x<0||z<0||x>=mapw||z>=maph||map[z][x]=='#'; }

static CV camera(V3 p) {
    float cy=cosf(yaw),sy=sinf(yaw),cp=cosf(pitch),sp=sinf(pitch);
    float dx=p.x-px,dz=p.z-pz;
    float x=dx*cy-dz*sy,z=dx*sy+dz*cy,dy=p.y-1.55f;
    CV c={x,dy*cp-z*sp,dy*sp+z*cp,p.x,p.y,p.z}; return c;
}
static unsigned channel(unsigned c,unsigned long mask) {
    if(!mask) return 0;
    unsigned shift=0; while(((mask>>shift)&1ul)==0) shift++;
    unsigned long max=mask>>shift;
    return (unsigned)((((unsigned long)c*max+127)/255)<<shift);
}
static uint32_t rgb(unsigned r,unsigned g,unsigned b) {
    return (uint32_t)(channel(r,rmask)|channel(g,gmask)|channel(b,bmask));
}
static void rect(int x,int y,int w,int h,uint32_t c) {
    int x0=x<0?0:x,y0=y<0?0:y,x1=x+w>W?W:x+w,y1=y+h>H?H:y+h;
    for(int j=y0;j<y1;j++) for(int i=x0;i<x1;i++) pixels[j*W+i]=c;
}
static float clampf(float v,float a,float b) { return v<a?a:v>b?b:v; }
static int clip_poly(CV *in,int n,CV *out) {
    int m=0;
    for(int i=0;i<n;i++) {
        CV a=in[i],b=in[(i+1)%n]; bool ia=a.z>=NEARZ,ib=b.z>=NEARZ;
        if(ia) out[m++]=a;
        if(ia!=ib) {
            float t=(NEARZ-a.z)/(b.z-a.z);
            out[m++]=(CV){a.x+(b.x-a.x)*t,a.y+(b.y-a.y)*t,NEARZ,
                a.wx+(b.wx-a.wx)*t,a.wy+(b.wy-a.wy)*t,a.wz+(b.wz-a.wz)*t};
        }
    }
    return m;
}
static void raster(CV a,CV b,CV c,int kind,uint32_t base,float light) {
    float f=300.f,cx=W*.5f,cy=H*.5f;
    float ax=cx+f*a.x/a.z,ay=cy-f*a.y/a.z;
    float bx=cx+f*b.x/b.z,by=cy-f*b.y/b.z;
    float cxp=cx+f*c.x/c.z,cyp=cy-f*c.y/c.z;
    float area=(bx-ax)*(cyp-ay)-(by-ay)*(cxp-ax);
    if(fabsf(area)<.0001f) return;
    int minx=(int)fmaxf(0,floorf(fminf(ax,fminf(bx,cxp))));
    int maxx=(int)fminf(W-1,ceilf(fmaxf(ax,fmaxf(bx,cxp))));
    int miny=(int)fmaxf(0,floorf(fminf(ay,fminf(by,cyp))));
    int maxy=(int)fminf(H-1,ceilf(fmaxf(ay,fmaxf(by,cyp))));
    for(int y=miny;y<=maxy;y++) for(int x=minx;x<=maxx;x++) {
        float sx=x+.5f,sy=y+.5f;
        float u=((bx-sx)*(cyp-sy)-(by-sy)*(cxp-sx))/area;
        float v=((cxp-sx)*(ay-sy)-(cyp-sy)*(ax-sx))/area;
        float w=1-u-v;
        if(u<0||v<0||w<0) continue;
        float iz=u/a.z+v/b.z+w/c.z; if(iz<=0) continue;
        int idx=y*W+x; float z=1/iz; if(z>=depthbuf[idx]) continue;
        float wx=(u*a.wx/a.z+v*b.wx/b.z+w*c.wx/c.z)/iz;
        float wy=(u*a.wy/a.z+v*b.wy/b.z+w*c.wy/c.z)/iz;
        float wz=(u*a.wz/a.z+v*b.wz/b.z+w*c.wz/c.z)/iz;
        float pat=1.f;
        if(kind==0) pat=(((int)floorf(wx*2)+(int)floorf(wz*2))&1)?1.05f:.78f;
        else if(kind==1) {
            int seam=(int)floorf(wx*3.f+(wy>.9f?0:0))+(int)floorf(wy*4.f);
            pat=(seam&1)?1.f:.77f;
        } else if(kind==2) pat=.8f+.2f*sinf(wy*24.f+playtime*5.f);
        float k=clampf(light*pat,.18f,1.25f);
        unsigned r=(base>>16)&255,g=(base>>8)&255,bl=base&255;
        pixels[idx]=rgb((unsigned)fminf(255,r*k),(unsigned)fminf(255,g*k),(unsigned)fminf(255,bl*k));
        depthbuf[idx]=z;
    }
}
static void triangle(V3 a,V3 b,V3 c,int kind,uint32_t base,float light) {
    CV in[3]={camera(a),camera(b),camera(c)},out[5]; int n=clip_poly(in,3,out);
    for(int i=1;i+1<n;i++) raster(out[0],out[i],out[i+1],kind,base,light);
}
static void quad(V3 a,V3 b,V3 c,V3 d,int kind,uint32_t base,float light) {
    triangle(a,b,c,kind,base,light); triangle(a,c,d,kind,base,light);
}
static void render_scene(void) {
    uint32_t floorc=0x46534d,wallc=0x677078;
    quad((V3){0,0,0},(V3){mapw,0,0},(V3){mapw,0,maph},(V3){0,0,maph},0,floorc,.8f);
    for(int z=0;z<maph;z++) for(int x=0;x<mapw;x++) if(solid(x,z)) {
        float xa=x,xb=x+1,za=z,zb=z+1,top=2.2f;
        if(!solid(x,z-1)) quad((V3){xa,0,za},(V3){xb,0,za},(V3){xb,top,za},(V3){xa,top,za},1,wallc,.69f);
        if(!solid(x,z+1)) quad((V3){xb,0,zb},(V3){xa,0,zb},(V3){xa,top,zb},(V3){xb,top,zb},1,wallc,.82f);
        if(!solid(x-1,z)) quad((V3){xa,0,zb},(V3){xa,0,za},(V3){xa,top,za},(V3){xa,top,zb},1,wallc,.58f);
        if(!solid(x+1,z)) quad((V3){xb,0,za},(V3){xb,0,zb},(V3){xb,top,zb},(V3){xb,top,za},1,wallc,.9f);
        quad((V3){xa,top,za},(V3){xb,top,za},(V3){xb,top,zb},(V3){xa,top,zb},0,0x59645f,.72f);
    }
}
static void beacon(float x,float z,uint32_t color) {
    float rx=cosf(yaw)*.24f,rz=-sinf(yaw)*.24f;
    quad((V3){x-rx,.12f,z-rz},(V3){x+rx,.12f,z+rz},
         (V3){x+rx,1.15f,z+rz},(V3){x-rx,1.15f,z-rz},2,color,1.1f);
}
static void render_beacons(void) {
    if(!relay) beacon(5.5f,2.5f,0x66d4e4);
    if(!logfound) beacon(11.5f,2.5f,0xe2ba65);
    if(!ending) beacon(13.5f,12.5f,0xc17be8);
}

static const unsigned char font[36][7]={
 {14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{14,17,16,16,16,17,14},
 {30,17,17,17,17,17,30},{31,16,16,30,16,16,31},{31,16,16,30,16,16,16},
 {14,17,16,23,17,17,15},{17,17,17,31,17,17,17},{14,4,4,4,4,4,14},
 {7,2,2,2,18,18,12},{17,18,20,24,20,18,17},{16,16,16,16,16,16,31},
 {17,27,21,21,17,17,17},{17,25,21,19,17,17,17},{14,17,17,17,17,17,14},
 {30,17,17,30,16,16,16},{14,17,17,17,21,18,13},{30,17,17,30,20,18,17},
 {15,16,16,14,1,1,30},{31,4,4,4,4,4,4},{17,17,17,17,17,17,14},
 {17,17,17,17,17,10,4},{17,17,17,21,21,21,10},{17,17,10,4,10,17,17},
 {17,17,10,4,4,4,4},{31,1,2,4,8,16,31},
 {14,17,19,21,25,17,14},{4,12,4,4,4,4,14},{14,17,1,2,4,8,31},
 {30,1,1,14,1,1,30},{2,6,10,18,31,2,2},{31,16,16,30,1,1,30},
 {14,16,16,30,17,17,14},{31,1,2,4,8,8,8},{14,17,17,14,17,17,14},
 {14,17,17,15,1,1,14}
};
static void drawchar(int x,int y,char ch,uint32_t color,int scale) {
    unsigned char c=(unsigned char)ch; const unsigned char *g=NULL;
    if(c>='a'&&c<='z') c-=32;
    if(c>='A'&&c<='Z') g=font[c-'A'];
    else if(c>='0'&&c<='9') g=font[26+c-'0'];
    if(g) {
        for(int r=0;r<7;r++) for(int col=0;col<5;col++)
            if(g[r]&(1<<(4-col))) rect(x+col*scale,y+r*scale,scale,scale,color);
    } else if(ch=='.') rect(x+2*scale,y+6*scale,scale,scale,color);
    else if(ch==':') { rect(x+2*scale,y+2*scale,scale,scale,color); rect(x+2*scale,y+5*scale,scale,scale,color); }
    else if(ch=='!') { rect(x+2*scale,y,scale,5*scale,color); rect(x+2*scale,y+6*scale,scale,scale,color); }
    else if(ch=='-') rect(x+1*scale,y+3*scale,3*scale,scale,color);
    else if(ch=='\'') rect(x+2*scale,y,scale,2*scale,color);
}
static void drawtext(int x,int y,const char *s,uint32_t color,int scale) {
    for(;*s;s++,x+=6*scale) drawchar(x,y,*s,color,scale);
}
static void draw_wrapped(const char *s,int x,int y,int cols,int lines,uint32_t c,int scale) {
    char line[128]; int n=0,row=0;
    while(*s && row<lines) {
        while(*s==' ') s++;
        if(!*s) break;
        int word=0; while(s[word]&&s[word]!=' ') word++;
        if(n && n+1+word>cols) { line[n]=0; drawtext(x,y+row*16*scale,line,c,scale); row++; n=0; if(row>=lines) break; }
        if(n) line[n++]=' ';
        while(*s&&*s!=' '&&n<cols) line[n++]=*s++;
        if(!*s) { line[n]=0; drawtext(x,y+row*16*scale,line,c,scale); break; }
        if(n>=cols) { line[n]=0; drawtext(x,y+row*16*scale,line,c,scale); row++; n=0; }
    }
    if(n&&row<lines) { line[n]=0; drawtext(x,y+row*16*scale,line,c,scale); }
}
static float dist2(float x,float z,float tx,float tz) { float a=x-tx,b=z-tz; return a*a+b*b; }
static int nearest(void) {
    float best=2.2f; int id=-1; float d;
    d=dist2(px,pz,5.5f,2.5f); if(d<best){best=d;id=0;}
    d=dist2(px,pz,11.5f,2.5f); if(d<best){best=d;id=1;}
    d=dist2(px,pz,13.5f,12.5f); if(d<best){best=d;id=2;}
    return id;
}
static void hud(void) {
    uint32_t white=rgb(220,229,224),dim=rgb(134,157,160),cyan=rgb(88,209,221),amber=rgb(226,186,101);
    rect(0,0,W,31,rgb(10,18,23)); rect(0,31,W,1,rgb(44,76,79));
    drawtext(12,9,"NIGHT SIGNAL",cyan,1);
    char status[96]; snprintf(status,sizeof status,"RELAY %s  LOG %s  TIME %03d",
        relay?"ON":"OFF",logfound?"FOUND":"---",(int)playtime);
    drawtext(347,9,status,dim,1);
    rect(0,H-30,W,30,rgb(10,18,23)); rect(0,H-31,W,1,rgb(44,76,79));
    int near=nearest();
    if(showmsg) drawtext(12,H-19,"E CLOSE",amber,1);
    else if(near==0) drawtext(12,H-19,"E INSPECT RELAY",amber,1);
    else if(near==1) drawtext(12,H-19,"E READ CREW LOG",amber,1);
    else if(near==2) drawtext(12,H-19,"E USE TRANSMITTER",amber,1);
    else drawtext(12,H-19,"WASD MOVE   ARROWS LOOK   ESC QUIT",dim,1);
    drawtext(497,H-19,"F5 SAVE  F9 LOAD",dim,1);
    rect(W/2-5,H/2,11,1,cyan); rect(W/2,H/2-5,1,11,cyan);
    if(showmsg) {
        rect(22,270,596,105,rgb(9,17,22)); rect(22,270,596,1,rgb(88,159,165));
        draw_wrapped(message,38,284,72,5,white,1);
        drawtext(38,358,ending?"ESC QUIT":"E CONTINUE",cyan,1);
        if(terminal&&relay&&logfound&&!ending) drawtext(450,358,"1 DESTROY  2 ANSWER",amber,1);
    }
    drawtext(12,44,ending?"TRANSMISSION TERMINATED":"THE SIGNAL IS STILL THERE",dim,1);
}

static int savegame(void) {
    FILE *f=fopen(SAVEFILE,"w");
    if(!f) { snprintf(message,sizeof message,"SAVE FAILED: %s",strerror(errno)); showmsg=true; return 0; }
    int chapter=ending?4:terminal?3:logfound?2:relay?1:0;
    int ok=fprintf(f,"NIGHT1\n%d %.4f %.4f %.4f %.4f %d %d %d %d %d %d %.2f\n",
        chapter,px,pz,yaw,pitch,relay,logfound,terminal,ending,interactions,steps,playtime)>=0;
    if(fclose(f)!=0) ok=0;
    if(!ok) { setmsg("SAVE FAILED: disk write error."); return 0; }
    setmsg("PROGRESS SAVED."); return 1;
}
static int loadgame(void) {
    FILE *f=fopen(SAVEFILE,"r"); char magic[16]; int chapter,r,l,t,e,in,st; float x,z,y,pi,tm;
    if(!f) { snprintf(message,sizeof message,"LOAD FAILED: %s",strerror(errno)); showmsg=true; return 0; }
    int n=fscanf(f,"%15s%d%f%f%f%f%d%d%d%d%d%d%f",magic,&chapter,&x,&z,&y,&pi,&r,&l,&t,&e,&in,&st,&tm);
    fclose(f);
    if(n!=13||strcmp(magic,"NIGHT1")||chapter<0||chapter>4||!isfinite(x)||!isfinite(z)||
       !isfinite(y)||!isfinite(pi)||!isfinite(tm)||solid((int)x,(int)z)||x<1||z<1||
       x>=mapw-1||z>=maph-1||r<0||r>1||l<0||l>1||t<0||t>1||e<0||e>2) {
        setmsg("LOAD FAILED: save data is invalid."); return 0;
    }
    px=x;pz=z;yaw=y;pitch=clampf(pi,-1.1f,1.1f);relay=r;logfound=l;terminal=t;
    ending=e;interactions=in;steps=st;playtime=tm;setmsg("PROGRESS RESTORED."); return 1;
}
static void interact(void) {
    int id=nearest(); if(id<0) { setmsg("ONLY STATIC ANSWERS."); return; }
    interactions++;
    if(id==0) {
        if(!relay) { relay=1; setmsg(say("RELAY2")); sfxhz=760; }
        else setmsg(say("RELAY"));
    } else if(id==1) {
        if(!logfound) { logfound=1; setmsg(say("LOG2")); sfxhz=920; }
        else setmsg(say("LOG"));
    } else if(!relay||!logfound) setmsg(say("LOCKED"));
    else {
        terminal=1; setmsg(say("FINAL")); sfxhz=520;
    }
    sfxleft=2400;
}
static void choose_ending(int e) {
    if(!terminal||!relay||!logfound||ending) return;
    ending=e; finished=true; setmsg(say(e==1?"END1":"END2")); sfxhz=e==1?160:880; sfxleft=9000;
}
static void action(KeySym k) {
    if(k==XK_Escape) { if(showmsg&& !ending) showmsg=false; else finished=true; }
    else if(k==XK_e||k==XK_E) { if(showmsg) showmsg=false; else interact(); }
    else if(k==XK_F5) savegame();
    else if(k==XK_F9) loadgame();
    else if(k==XK_1) choose_ending(1);
    else if(k==XK_2) choose_ending(2);
}
static void movement(float dt) {
    float turn=1.65f*dt,dx=0,dz=0,speed=2.35f*dt;
    if(keys[XK_Left]) yaw-=turn;
    if(keys[XK_Right]) yaw+=turn;
    if(keys[XK_Up]) pitch=clampf(pitch+turn,-1.08f,1.08f);
    if(keys[XK_Down]) pitch=clampf(pitch-turn,-1.08f,1.08f);
    float f=0,s=0;
    if(keys[XK_w]||keys[XK_W]) f+=1;
    if(keys[XK_s]||keys[XK_S]) f-=1;
    if(keys[XK_a]||keys[XK_A]) s-=1;
    if(keys[XK_d]||keys[XK_D]) s+=1;
    if(f&&s) speed*=.7071f;
    dx=(s*cosf(yaw)+f*sinf(yaw))*speed; dz=(-s*sinf(yaw)+f*cosf(yaw))*speed;
    float nx=px+dx,nz=pz+dz;
    if(!solid((int)floorf(nx-.18f),(int)floorf(pz-.18f))&&
       !solid((int)floorf(nx+.18f),(int)floorf(pz+.18f))) px=nx;
    if(!solid((int)floorf(px-.18f),(int)floorf(nz-.18f))&&
       !solid((int)floorf(px+.18f),(int)floorf(nz+.18f))) pz=nz;
    if(f||s) steps++;
}

static void audio_init(void) {
#ifdef __linux__
    audiofd=open("/dev/dsp",O_WRONLY|O_NONBLOCK);
    if(audiofd<0) return;
    int fmt=AFMT_U8,channels=1,rate=16000;
    if(ioctl(audiofd,SNDCTL_DSP_SETFMT,&fmt)<0||fmt!=AFMT_U8||
       ioctl(audiofd,SNDCTL_DSP_CHANNELS,&channels)<0||
       ioctl(audiofd,SNDCTL_DSP_SPEED,&rate)<0) { close(audiofd); audiofd=-1; }
#endif
}
static void audio_tick(void) {
#ifdef __linux__
    if(audiofd<0) return;
    unsigned char buf[256]; static const float notes[]={110,130.81f,164.81f,146.83f,98,123.47f,155.56f,130.81f};
    int stage=relay+logfound+terminal; int note=(int)(playtime*1.25f+stage*3)%8;
    for(int i=0;i<(int)sizeof buf;i++) {
        float hz=notes[note]; musicphase+=hz/16000.f; if(musicphase>=1) musicphase-=1;
        float v=musicphase<.5f?1.f:-1.f;
        int sample=128+(int)(v*7);
        if(sfxleft>0) {
            sfxphase+=sfxhz/16000.f; if(sfxphase>=1) sfxphase-=1;
            float env=(float)sfxleft/9000.f; if(env>1)env=1;
            sample+=(int)((sfxphase<.5f?1:-1)*36*env); sfxleft--;
        }
        buf[i]=(unsigned char)(sample<0?0:sample>255?255:sample);
    }
    ssize_t n=write(audiofd,buf,sizeof buf);
    if(n<0&&errno!=EAGAIN&&errno!=EWOULDBLOCK) { close(audiofd); audiofd=-1; }
#endif
}
static void present(void) {
    for(int i=0;i<W*H;i++) depthbuf[i]=1e20f;
    for(int i=0;i<W*H;i++) pixels[i]=rgb(12,19,25);
    render_scene(); render_beacons(); hud();
    int bpp=image->bits_per_pixel/8; if(bpp<2||bpp>4) return;
    for(int y=0;y<H;y++) {
        unsigned char *row=(unsigned char*)image->data+y*image->bytes_per_line;
        for(int x=0;x<W;x++) {
            uint32_t v=pixels[y*W+x]; unsigned char *p=row+x*bpp;
            for(int j=0;j<bpp;j++) p[j]=image->byte_order==LSBFirst?(unsigned char)(v>>(8*j)):(unsigned char)(v>>(8*(bpp-1-j)));
        }
    }
    XPutImage(display,window,DefaultGC(display,DefaultScreen(display)),image,0,0,0,0,W,H);
    XFlush(display);
}
static int open_window(void) {
    display=XOpenDisplay(NULL);
    if(!display) { data_error("cannot open X display; run inside a graphical Linux session"); return 0; }
    int screen=DefaultScreen(display); Visual *visual=DefaultVisual(display,screen);
    rmask=visual->red_mask;gmask=visual->green_mask;bmask=visual->blue_mask;
    window=XCreateSimpleWindow(display,RootWindow(display,screen),0,0,W,H,0,
        BlackPixel(display,screen),BlackPixel(display,screen));
    XStoreName(display,window,"Night Signal");
    XSelectInput(display,window,ExposureMask|KeyPressMask|KeyReleaseMask|StructureNotifyMask);
    XSizeHints hints={0}; hints.flags=PMinSize|PMaxSize; hints.min_width=hints.max_width=W; hints.min_height=hints.max_height=H;
    XSetWMNormalHints(display,window,&hints);
    XMapWindow(display,window);
    image=XCreateImage(display,visual,(unsigned)DefaultDepth(display,screen),ZPixmap,0,NULL,W,H,32,0);
    if(!image) { data_error("could not create X11 image"); return 0; }
    image->data=calloc((size_t)image->bytes_per_line,H);
    if(!image->data) { data_error("out of memory for display image"); return 0; }
    return 1;
}
int main(int argc,char **argv) {
    if(!load_map()||!load_story()) return 1;
    if(argc>1&&!strcmp(argv[1],"--check")) {
        printf("Night Signal data OK: %dx%d map, %d story entries.\n",mapw,maph,nstory); return 0;
    }
    if(!open_window()) return 1;
    audio_init(); setmsg(say("INTRO"));
    struct timespec last,now,delay={0,16000000}; clock_gettime(CLOCK_MONOTONIC,&last);
    while(!finished) {
        while(XPending(display)) {
            XEvent ev; XNextEvent(display,&ev);
            if(ev.type==KeyPress||ev.type==KeyRelease) {
                KeySym k=XLookupKeysym(&ev.xkey,0);
                if(k<65536) {
                    if(ev.type==KeyPress) { if(!keys[k]) action(k); keys[k]=true; }
                    else keys[k]=false;
                }
            }
        }
        clock_gettime(CLOCK_MONOTONIC,&now);
        float dt=(now.tv_sec-last.tv_sec)+(now.tv_nsec-last.tv_nsec)*1e-9f;
        last=now; dt=clampf(dt,0,.05f); playtime+=dt;
        movement(dt); audio_tick(); present(); nanosleep(&delay,NULL);
    }
    if(audiofd>=0) close(audiofd);
    if(image) { XDestroyImage(image); image=NULL; }
    if(display) { XDestroyWindow(display,window); XCloseDisplay(display); }
    return 0;
}
