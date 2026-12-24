#include "retrogo/core.h"
#include "openosc/font.hpp"
#include <cstring>
#include <cmath>

namespace {
struct Track {
    uint32_t first, frames;
    uint16_t bpm, layers;
    uint32_t section;
    char title[16], style[20];
    uint8_t reserved[12];
};
struct Album {
    char magic[8];
    uint32_t rate, count;
    Track tracks[7];
    uint8_t reserved[48];
};
static_assert(sizeof(Album)==512 && RG_AUDIO_FRAME_CAPACITY>=256);
Album album;
RgHost host;
uint16_t pixels[320*240];
uint32_t track, pos, prior;
bool paused, repeat, narrow;
float z[4], bins[32], cosine[256], re[256], im[256];
constexpr uint16_t bg=0x0864, panel=0x10e7, white=0xf7de, gray=0x9576;
constexpr uint16_t colors[]={0x56f8,0xff09,0xff53,0xab9f,0x4dde,0xfa6e,0x87f0};
void box(unsigned x,unsigned y,unsigned w,unsigned h,uint16_t c) {
    if (x>=320 || y>=240 || w>320-x || h>240-y) return;
    for (unsigned j=y;j<y+h;++j)
        for(unsigned i=x;i<x+w;++i) pixels[j*320+i]=c;
}
void text(int x,int y,const char *s,int scale,uint16_t c) {
    using namespace openosc::font;
    for (;*s && x<320;s++,x+=6*scale) {
        unsigned k=0;
        while(Alphabet[k] && Alphabet[k]!=*s) k++;
        if(!Alphabet[k]) continue;
        for(int i=0;i<5;i++) for(int j=0;j<7;j++)
            if(Glyphs[k][i]&(1<<j)) box(x+i*scale,y+j*scale,scale,scale,c);
    }
}
void number(int x,int y,unsigned n,int digits,uint16_t c) {
    char a[5]={};
    for(int i=digits;i;){ a[--i]=char('0'+n%10); n/=10; }
    text(x,y,a,1,c);
}
void timecode(int x,int y,unsigned seconds) {
    number(x,y,seconds/60,2,white);
    text(x+12,y,":",1,gray);
    number(x+18,y,seconds%60,2,white);
}
// 256 point Hann-windowed FFT, then peak-hold with decay in 32 display bands.
void analyze(const int16_t *a) {
    unsigned j=0;
    for(unsigned i=0;i<256;i++){
        re[j]=a[i]*(1-cosine[i])*(.5f/32768);
        im[j]=0;
        unsigned bit=128;
        while(j&bit){j^=bit; bit>>=1;}
        j|=bit;
    }
    for(unsigned half=1;half<256;half*=2) {
        for(unsigned i=0;i<256;i+=half*2) for(unsigned k=0;k<half;k++){
            unsigned l=i+k,h=l+half,phase=k*(128/half);
            float c=cosine[phase],s=cosine[phase+64];
            float r=c*re[h]-s*im[h],q=c*im[h]+s*re[h];
            re[h]=re[l]-r; im[h]=im[l]-q;
            re[l]+=r; im[l]+=q;
        }
    }
    constexpr unsigned edge[]={1,2,3,4,5,6,7,8,9,10,11,12,13,14,16,18,20,22,25,28,32,36,40,45,50,56,63,71,80,90,101,114,128};
    for(unsigned b=0;b<32;b++){
        float peak=0;
        for(unsigned k=edge[b];k<edge[b+1];k++){
            float v=re[k]*re[k]+im[k]*im[k];
            if(v>peak) peak=v;
        }
        float level=peak>.0004f ? 8*log10f(peak/.0004f) : 0;
        if(level>52) level=52;
        bins[b]=level>bins[b]-1.4f ? level : bins[b]-1.4f;
    }
}
void draw(const Track &t, bool output) {
    const auto accent=colors[track];
    box(0,0,320,240,bg);
    box(0,0,320,26,panel);
    box(12,8,3,10,accent);
    text(22,10,"POCKET SESSIONS",1,white);
    number(267,10,track+1,2,accent); text(282,10,"/",1,gray); number(293,10,album.count,2,gray);
    text(16,35,t.title,2,white);
    text(16,59,t.style,1,accent);
    unsigned layers=t.layers;
    if(t.layers==12 && t.section){
        unsigned stage=pos/t.section;
        layers=stage==0?2:stage==1?4:stage==2?8:12;
    }
    if(layers) {
        number(180,59,layers,2,white); text(196,59,"LAYERS",1,gray);
    }
    if(t.bpm) {
        number(258,59,t.bpm,3,white); text(283,59,"BPM",1,gray);
    } else {
        number(258,59,(t.frames+32)/64,2,white); text(277,59,"SEC",1,gray);
    }
    box(12,76,296,65,panel);
    for(int j=0;j<4;j++) box(16,86+15*j,288,1,0x1949);
    for(unsigned b=0;b<32;b++) {
        unsigned h=unsigned(bins[b]);
        if(h) {box(17+b*9,134-h,7,h,accent);box(17+b*9,133-h,7,1,white);}
    }
    if(!output || paused) {
        box(67,94,186,25,bg);
        text(paused?125:79,100,paused?"PAUSED":"AUDIO IS OFF",2,white);
    }
    text(16,150,narrow?"LP 3.2 KHZ":"FULL BAND",1,narrow?0xff09:accent);
    text(120,150,"16384 HZ  MONO",1,gray);
    text(250,150,repeat?"LOOP ONE":"PLAY ALL",1,white);
    timecode(16,171,pos/64); timecode(275,171,t.frames/64);
    box(55,173,210,4,panel);
    unsigned w=pos*210/t.frames;
    box(55,173,w,4,accent); box(54+w,171,3,8,white);
    box(0,191,320,49,panel);
    text(16,201,"L/R TRACK   UP/DOWN SEEK   F4 RESTART",1,white);
    text(16,219,paused?"F1 PLAY    F2 LOOP    F3 BANDWIDTH":"F1 PAUSE   F2 LOOP    F3 BANDWIDTH",1,gray);
}
void resetFilter() { memset(z,0,sizeof z); }
int16_t lowpass(int16_t input) {
    // Fourth-order Butterworth, -3 dB at 3200 Hz for 16384 Hz input.
    float y=.04321756f*input+z[0];
    z[0]=.17287023f*input+.85564657f*y+z[1];
    z[1]=.25930535f*input-.71831873f*y+z[2];
    z[2]=.17287023f*input+.20391645f*y+z[3];
    z[3]=.04321756f*input-.03272522f*y;
    return int16_t(y>32767?32767:y< -32768?-32768:y);
}
}
extern "C" RgResult rg_open(const RgHost *in,uint32_t bytes) {
    if(!in || !in->read_rom || bytes<512 || bytes%512) return RG_BAD_ROM;
    host=*in;
    if(host.read_rom(host.context,0,&album,512)) return RG_ROM_IO;
    if(memcmp(album.magic,"ZOYIMIX1",8) || album.rate!=RG_AUDIO_RATE ||
       !album.count || album.count>7) return RG_BAD_ROM;
    uint32_t remaining=bytes/512-1;
    for(unsigned i=0;i<album.count;i++){
        const auto &t=album.tracks[i];
        if(!t.frames || t.frames>remaining || t.first!=bytes/512-1-remaining ||
           t.title[15] || t.style[19]) return RG_BAD_ROM;
        remaining-=t.frames;
    }
    if(remaining) return RG_BAD_ROM;
    for(unsigned i=0;i<256;i++) cosine[i]=cosf(.0245436926f*i);
    track=pos=prior=0;
    paused=repeat=narrow=false;
    resetFilter();
    memset(bins,0,sizeof bins);
    return RG_OK;
}
extern "C" RgResult rg_run(uint32_t keys,const uint16_t **frame,RgAudioFrame *audio) {
    uint32_t press=keys&~prior;
    prior=keys;
    if(press&(1u<<RG_A)) paused=!paused;
    if(press&(1u<<RG_B)) repeat=!repeat;
    const bool oldBand=narrow;
    if(press&(1u<<RG_START)) narrow=!narrow;
    if(press&((1u<<RG_LEFT)|(1u<<RG_RIGHT))){
        track=(track+((press&(1u<<RG_RIGHT))?1:album.count-1))%album.count;
        pos=0;
        resetFilter();
    }
    const auto &t=album.tracks[track];
    if(press&(1u<<RG_SELECT)){pos=0;resetFilter();}
    if(press&(1u<<RG_UP)) pos=(pos+320<t.frames)?pos+320:t.frames-1;
    if(press&(1u<<RG_DOWN)) pos=pos>320?pos-320:0;
    int16_t silent[256]={};
    int16_t *a=silent;
    if(audio) {
        if(!audio->samples || audio->capacity<256) return RG_BAD_ROM;
        a=audio->samples;
        audio->frames=256;
        if(paused) memset(a,0,512);
        else {
            if(host.read_rom(host.context,(t.first+pos+1)*512,a,512)) return RG_ROM_IO;
            for(int i=0;i<256;i++){
                int16_t filtered=lowpass(a[i]);
                if(oldBand!=narrow) {
                    int blend=narrow?i:255-i;
                    a[i]=int16_t(((255-blend)*a[i]+blend*filtered)/255);
                } else if(narrow) a[i]=filtered;
            }
        }
    }
    analyze(a);
    draw(t,audio!=nullptr);
    *frame=pixels;
    if(audio && !paused && ++pos>=t.frames) {
        pos=0;
        resetFilter();
        if(!repeat) track=(track+1)%album.count;
    }
    return RG_OK;
}
