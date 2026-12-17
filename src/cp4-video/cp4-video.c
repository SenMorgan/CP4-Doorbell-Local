/*
 * cp4-video: local HTTP video server for the EZVIZ CP4 (CP4 V5.3.3 build 251118).
 * Serves the stock encoder output as /<key>/live.ps, live.ts and sub.ts, and
 * plays audio posted to /<key>/talk on the outdoor speaker.
 * Usage: cp4-video PORT BIND_IP KEYFILE   (the access key is required)
 *
 * Based on the video server proof of concept from cp4re by Tarun (@ptaru),
 * https://github.com/ptaru/cp4re (tools/video_server/cp4-video.c), MIT License,
 * Copyright (c) 2026 EZVIZ CP4 Reverse Engineering contributors.
 * Added here: MPEG-TS remux, decrypted 720p sub stream, access key, talk.
 */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/shm.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include "cp4aes.h"

/* Exact CP4 V5.3.3 build 251118 layout. The media segment is never written;
 * the control segment only in its talk ring, and only during a talk session. */
#define ARENA_KEY 0x650100c1
#define CONTROL_KEY 0x640100c1
#define RING_SIZE 0x400000u
#define DESC 0x8c370
#define SLEEP_ADDR 6753236
#define CLIENTS 8
/* Sub stream (1280x720) written by /bin/ezdsp as indexed records into the same
 * arena: record = {len, type, stream 0x1a2, timestamp} + one PS chunk; type
 * 0x11 key frame (with PSM/VPS), 0x12 other video, 0x21 audio. Records are
 * contiguous (next = off + 16 + len). Video NALs are AES-128 encrypted with
 * the device key held by ezdsp; audio is clear. Read-only, like the main ring. */
#define R3_BASE 0x904028u
#define R3_SIZE 0x100000u
#define R3_IDX 0x979b0u           /* control: uint32 record offsets */
#define R3_N 1460u
#define ARENA_MIN (R3_BASE+R3_SIZE)
#define CONTROL_MIN (R3_IDX+4*R3_N)
#define EZDSP_MD5 "6a4e282615eca3fe7f8cd06170e10562"
#define EZDSP_KEY 0x19e5c8         /* first 16 bytes = AES key */
#define EZDSP_AES_FLAG 0x1a1760    /* int32, 1 = video encrypted */
#define QUEUE (1024*1024)
/* Talk (POST /<key>/talk). ezdsp plays raw s16 16 kHz frames from a ring in
 * the control segment while its talk flag is set: write index (0..49) at
 * TALK_WIDX, 50 slots of {int32 length, payload <= 1020 bytes}. The flag and
 * the speaker amplifier are switched by the guardian, without ezdsp's command
 * channel (that channel has no cross-process lock and is used by ezapp).
 * There is no echo cancellation on this path, so half duplex by voice: while
 * the talk audio is above the voice threshold (and TALK_VAD_HOLD_MS after),
 * live.ts and sub.ts carry silent AAC instead of the microphone, and only then
 * is the talk audio played; silence in the talk stream is not amplified. */
#define EZDSP_TALK 0x1a928cu       /* int32 talk flag read by the audio-out thread */
#define EZDSP_TALK_ENC 0x1ca6d8u   /* int32 set together with it by the stock talk start */
#define AMP_PIN 40                 /* outdoor speaker amplifier, active high */
#define GPIO_SET 0x40044704u       /* /dev/hikio: {pin, value} */
#define GPIO_GET 0x80044703u       /* /dev/hikio: {pin, -> value} */
#define TALK_WIDX 0x53c
#define TALK_SLOT0 0x544
#define TALK_SLOTS 50u
#define TALK_SLOT_SIZE 1024
#define TALK_FRAME 320             /* 20 ms at 16 kHz */
#define TALK_FIFO 16000            /* 1 s */
#define TALK_PREBUF (16*200)       /* start (and restart after an underrun) at 200 ms */
#define TALK_MAXBUF (16*300)       /* drop the oldest audio beyond 300 ms */
#define TALK_LEAD 5                /* frames handed to the DSP ahead of time: it takes
                                      one per pass and sleeps 20 ms when the ring is empty */
#define TALK_TAIL 3                /* silent frames after the audio, before the amplifier goes off
                                      (an output left at a non-zero level clicks at the next start) */
#define TALK_IDLE_MS 3000
#define TALK_STATE "/tmp/cp4-talk.state"     /* 1/0, read by cp4-mqtt */
#define TALK_VOLUME "/tmp/cp4-talk-volume"   /* 0..100, written by cp4-mqtt */
#define TALK_VOLUME_DEFAULT 60               /* 0 mute, 50 unchanged, 100 = x4 (+12 dB, limited) */
#define TALK_VAD "/tmp/cp4-talk-vad"         /* voice threshold, dBFS, written by cp4-mqtt */
#define TALK_VAD_DEFAULT (-42)
#define TALK_VAD_HOLD_MS 400                 /* voice keeps counting this long after the level drops */
#define TALK_LIMIT 29000                     /* limiter ceiling */
static volatile sig_atomic_t stopping;
static void stop(int sig) { (void)sig; stopping = 1; }
static uint64_t now_ms(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}
static int find_proc(const char *name);
static int find_app(void) { return find_proc("/dav/ezapp"); }
static int find_proc(const char *name) {
    DIR *d=opendir("/proc"); struct dirent *e; int pid=-1;
    if (!d) return -1;
    while ((e=readdir(d))) {
        if (e->d_name[0]<'0'||e->d_name[0]>'9') continue;
        char path[128], cmd[128]={0};
        snprintf(path,sizeof path,"/proc/%s/cmdline",e->d_name);
        int f=open(path,O_RDONLY); if(f<0) continue;
        ssize_t n=read(f,cmd,sizeof(cmd)-1); close(f);
        if(n>0 && !strcmp(cmd,name)) {pid=atoi(e->d_name); break;}
    }
    closedir(d); return pid;
}
static int exe_is(int pid,const char *md5) {
    char cmd[64], hash[80]={0}; if(pid<=0) return 0;
    snprintf(cmd,sizeof cmd,"md5sum /proc/%d/exe",pid);
    FILE *fp=popen(cmd,"r"); if(!fp) return 0;
    if(!fgets(hash,sizeof hash,fp)) hash[0]=0;
    pclose(fp);
    return !strncmp(hash,md5,32);
}
static int gpio_set(int hk,uint32_t pin,uint32_t v) {uint32_t a[2]={pin,v};return ioctl(hk,GPIO_SET,a);}
static int gpio_get(int hk,uint32_t pin) {uint32_t a[2]={pin,0xff};return ioctl(hk,GPIO_GET,a)==-1?-1:(int)a[1];}
/* Talk on/off. Flags in the stock order: talk, then encoder. The amplifier is
 * switched while the output is settled (100 ms after the flags on the way in,
 * before them on the way out), which keeps the switching click out. */
static int talk_switch(int dsp,int hk,uint32_t on) {
    int ok=1;
    if(!on&&gpio_set(hk,AMP_PIN,0)==-1) ok=0;
    if(pwrite(dsp,&on,4,EZDSP_TALK)!=4||pwrite(dsp,&on,4,EZDSP_TALK_ENC)!=4) ok=0;
    if(on) {usleep(100000); if(gpio_set(hk,AMP_PIN,1)==-1) ok=0;}
    return ok;
}
/* The guardian owns the only writable process-memory FDs. This service owns
 * the sleep hold exclusively: release/EOF restores sleep permission to 1.
 * It also owns the talk state: 'T'/'t' switch it, EOF switches it off. */
static int guardian(int *command, int *reply) {
    int p[2], a[2]; if(pipe(p)||pipe(a)) return -1;
    pid_t child=fork(); if(child<0) return -1;
    if(child) {close(p[0]);close(a[1]);*command=p[1];*reply=a[0];return child;}
    close(p[1]);close(a[0]);
    signal(SIGINT,SIG_IGN);signal(SIGTERM,SIG_IGN);signal(SIGHUP,SIG_IGN);
    int mem=-1; uint32_t saved=1; int held=0;
    int dsp=-1, hk=-1, talk=0;
    for(;;) {
        struct pollfd f={p[0],POLLIN,0}; int rc=poll(&f,1,talk?500:2000);
        if(rc<0 && errno==EINTR) continue;
        if(rc==0) {
            uint32_t zero=0;
            if(held && pwrite(mem,&zero,4,SLEEP_ADDR)!=4) break;
            /* ezapp switches the amplifier off after its own sounds. */
            if(talk && gpio_get(hk,AMP_PIN)==0) gpio_set(hk,AMP_PIN,1);
            continue;
        }
        char cmd; if(read(p[0],&cmd,1)!=1) break;
        char ok=1;
        if(cmd=='H'&&!held) {
            int pid=find_app(); char path[128], hash[80]={0};
            snprintf(path,sizeof path,"md5sum /proc/%d/exe",pid);
            FILE *fp=pid>0?popen(path,"r"):NULL;
            if(fp) {if(!fgets(hash,sizeof hash,fp)) hash[0]=0; pclose(fp);}
            if(strncmp(hash,"8a4f3c1bf4f850318a17fae01305c20b",32)) ok=0;
            snprintf(path,sizeof path,"/proc/%d/mem",pid);
            if(ok) mem=open(path,O_RDWR);
            if(mem<0) ok=0;
            uint32_t observed;
            if(ok && (pread(mem,&observed,4,SLEEP_ADDR)!=4 || observed>1)) ok=0;
            uint32_t zero=0;
            if(ok) {held=1;if(pwrite(mem,&zero,4,SLEEP_ADDR)!=4) ok=0;}
            if(!ok) {
                if(held) pwrite(mem,&saved,4,SLEEP_ADDR);
                held=0; if(mem>=0)close(mem);mem=-1;
            }
        } else if(cmd=='R'&&held) {
            if(pwrite(mem,&saved,4,SLEEP_ADDR)!=4) ok=0;
            if(ok) {held=0;close(mem);mem=-1;}
        } else if(cmd=='T'&&!talk) {
            int pid=find_proc("/bin/ezdsp"); char path[64]; uint32_t v=1;
            if(!exe_is(pid,EZDSP_MD5)) ok=0;
            snprintf(path,sizeof path,"/proc/%d/mem",pid);
            if(ok&&((dsp=open(path,O_RDWR))<0||(hk=open("/dev/hikio",O_RDWR))<0)) ok=0;
            /* A set flag means the vendor app is talking: leave it alone. */
            if(ok&&(pread(dsp,&v,4,EZDSP_TALK)!=4||v!=0)) ok=0;
            if(ok) {talk=1; if(!talk_switch(dsp,hk,1)) ok=0;}
            if(!ok) {
                if(talk) talk_switch(dsp,hk,0);
                talk=0; if(dsp>=0)close(dsp); if(hk>=0)close(hk); dsp=hk=-1;
            }
        } else if(cmd=='t'&&talk) {
            if(!talk_switch(dsp,hk,0)) ok=0;
            talk=0; close(dsp); close(hk); dsp=hk=-1;
        }
        if(write(a[1],&ok,1)!=1) break;
    }
    if(talk) talk_switch(dsp,hk,0);
    if(held) pwrite(mem,&saved,4,SLEEP_ADDR);
    _exit(0);
}
static int hold_command(int command,int reply,char c) {
    char ok=0; return write(command,&c,1)==1 && read(reply,&ok,1)==1 && ok;
}
/* PS -> MPEG-TS remux state (GET /live.ts). The PS from ezapp carries HEVC
 * (PSM stream_type 0x24) on 0xE0 and AAC/ADTS (0x0F) on 0xC0. A video PES
 * with a PTS starts an access unit; following PTS-less PES continue it, so
 * video is streamed as unbounded TS PES without buffering whole frames. */
#define PID_PMT 0x100
#define PID_VID 0x101
#define PID_AUD 0x102
#define AU_MAX (512*1024)
typedef struct {
    unsigned char unit[6+65536]; size_t ulen;   /* one PS unit being assembled */
    uint8_t cc_pat, cc_pmt, cc_v, cc_a;
    uint64_t scr; int have_scr, vopen;
    uint8_t vtype;                              /* PSM video stream_type: 0x24 HEVC, 0x1b H.264 */
    /* Sub stream (GET /sub.ts): the encoder output is AES-128-ECB encrypted per
     * NAL, so whole access units are buffered, decrypted, then sent as one PES. */
    int sub, aes_on; Aes aes;
    uint8_t *au; size_t aulen, auhl; uint64_t auscr; int auscr_ok;
    uint32_t r3pos, r3ts; int r3on; uint64_t r3seen;
} Ts;
/* One talk request: body framing (Content-Length, chunked, or until EOF) and
 * input codec: 0 A-law 8 kHz, 1 mu-law 8 kHz, 2 s16le 16 kHz. */
typedef struct {
    int codec, vol, expect, chunked, cstate, cext, done, has_carry;
    int64_t clen; uint64_t left; uint8_t carry; int16_t prev;
} Talk;
typedef struct {
    int fd, stream, aligned, primed, fin;
    size_t len, sent, request_len;
    char request[2048];
    unsigned char *queue;
    uint64_t since;
    Ts *ts;
    Talk *talk;
} Client;
static void disconnect(Client *c) {
    close(c->fd); free(c->queue); if(c->ts) free(c->ts->au); free(c->ts); free(c->talk);
    memset(c,0,sizeof *c);c->fd=-1;
}
static int talk_on;                /* the DSP is in talk mode (session or draining) */
static uint64_t talk_voice_until;  /* the speaker may carry voice until then: mute the microphone */
static int talk_muting(void) { return talk_on && now_ms()<talk_voice_until; }
static int enqueue(Client *c,const void *data,size_t n) {
    if(c->sent) {memmove(c->queue,c->queue+c->sent,c->len-c->sent);c->len-=c->sent;c->sent=0;}
    if(n>QUEUE-c->len) return -1;
    memcpy(c->queue+c->len,data,n);c->len+=n;return 0;
}
static uint32_t crc32_mpeg(const uint8_t *p,size_t n) {
    uint32_t c=0xffffffffu;
    while(n--) {c^=(uint32_t)*p++<<24;for(int k=0;k<8;k++)c=c&0x80000000u?(c<<1)^0x04c11db7u:c<<1;}
    return c;
}
/* Write payload p[0..n) on pid as TS packets; first packet gets PUSI (if pusi)
 * and an optional PCR; the last packet is padded with adaptation stuffing. */
static int ts_write(Client *c,int pid,int pusi,uint8_t *cc,const uint8_t *p,size_t n,int with_pcr,uint64_t pcr) {
    int first=1;
    while(n||first) {
        uint8_t k[188]; int need_pcr=first&&with_pcr;
        size_t af=need_pcr?8:0, room=184-af, take=n<room?n:room;
        if(take<room||(af&&take<184-af)) af=184-take;
        k[0]=0x47; k[1]=(uint8_t)((pusi&&first?0x40:0)|((pid>>8)&0x1f)); k[2]=(uint8_t)pid;
        k[3]=(uint8_t)((af?0x30:0x10)|(*cc&0x0f)); (*cc)++;
        if(af) {
            k[4]=(uint8_t)(af-1);
            if(af>1) {
                k[5]=need_pcr?0x10:0x00; size_t o=6;
                if(need_pcr) {
                    k[6]=(uint8_t)(pcr>>25);k[7]=(uint8_t)(pcr>>17);k[8]=(uint8_t)(pcr>>9);
                    k[9]=(uint8_t)(pcr>>1);k[10]=(uint8_t)(((pcr&1)<<7)|0x7e);k[11]=0;o=12;
                }
                memset(k+o,0xff,4+af-o);
            }
        }
        memcpy(k+4+af,p,take);
        if(enqueue(c,k,188)) return -1;
        p+=take;n-=take;first=0;
    }
    return 0;
}
static int ts_psi(Client *c) {
    static const uint8_t pat[]={0x00,0xb0,0x0d,0x00,0x01,0xc1,0x00,0x00,0x00,0x01,0xe0|(PID_PMT>>8),PID_PMT&0xff};
    uint8_t pmt[]={0x02,0xb0,0x17,0x00,0x01,0xc1,0x00,0x00,0xe0|(PID_VID>>8),PID_VID&0xff,0xf0,0x00,
        0x24,0xe0|(PID_VID>>8),PID_VID&0xff,0xf0,0x00, 0x0f,0xe0|(PID_AUD>>8),PID_AUD&0xff,0xf0,0x00};
    if(c->ts->vtype) pmt[12]=c->ts->vtype;
    const uint8_t *sec[2]={pat,pmt}; size_t len[2]={sizeof pat,sizeof pmt};
    int pid[2]={0,PID_PMT}; uint8_t *cc[2]={&c->ts->cc_pat,&c->ts->cc_pmt};
    for(int s=0;s<2;s++) {
        uint8_t k[188]; memset(k,0xff,sizeof k);
        k[0]=0x47;k[1]=(uint8_t)(0x40|(pid[s]>>8));k[2]=(uint8_t)pid[s];k[3]=(uint8_t)(0x10|(*cc[s]&0x0f));(*cc[s])++;
        k[4]=0; memcpy(k+5,sec[s],len[s]);
        uint32_t crc=crc32_mpeg(sec[s],len[s]);
        k[5+len[s]]=(uint8_t)(crc>>24);k[6+len[s]]=(uint8_t)(crc>>16);k[7+len[s]]=(uint8_t)(crc>>8);k[8+len[s]]=(uint8_t)crc;
        if(enqueue(c,k,188)) return -1;
    }
    return 0;
}
/* Decrypt every NAL of the buffered access unit in place: the first
 * min(len,4096) bytes after the NAL header, rounded down to 16, emulation
 * prevention bytes included; NALs shorter than one block stay clear. */
/* H.264 variant: NALs are split on 4-byte start codes only (ciphertext holds
 * stray 00 00 01), SPS/PPS are clear, and slices are encrypted from the NAL
 * header byte itself. A NAL counts as encrypted when its first decrypted
 * block starts with a slice header (type 1 or 5, forbidden bit 0). */
static void au_decrypt_h264(Ts *t) {
    uint8_t *p=t->au+t->auhl; size_t n=t->aulen-t->auhl, prev=(size_t)-1;
    for(size_t i=0;;i++) {
        int at_end=i+4>n, sc=!at_end&&!p[i]&&!p[i+1]&&!p[i+2]&&p[i+3]==1;
        if(!sc&&!at_end) continue;
        if(prev!=(size_t)-1) {
            size_t st=prev+4, end=at_end?n:i;
            if(end>st&&end-st>=16) {
                size_t len=end-st; if(len>4096) len=4096; len&=~(size_t)15;
                uint8_t probe[16]; memcpy(probe,p+st,16); aes_decrypt_block(&t->aes,probe);
                uint8_t ty=probe[0]&0x9f;
                if(ty==0x01||ty==0x05) {
                    memcpy(p+st,probe,16);
                    for(size_t b=16;b<len;b+=16) aes_decrypt_block(&t->aes,p+st+b);
                }
            }
        }
        if(at_end) break;
        prev=i; i+=3;
    }
}
static void au_decrypt(Ts *t) {
    if(t->vtype==0x1b) {au_decrypt_h264(t);return;}
    uint8_t *p=t->au+t->auhl; size_t n=t->aulen-t->auhl, hdr=2, prev=(size_t)-1;
    for(size_t i=0;;i++) {
        int at_end=i+3>n, sc=!at_end&&!p[i]&&!p[i+1]&&p[i+2]==1;
        if(!sc&&!at_end) continue;
        if(prev!=(size_t)-1) {
            size_t end=at_end?n:i;
            if(end>0&&!p[end-1]) end--;
            size_t st=prev+3+hdr;
            if(end>st) {
                size_t len=end-st; if(len>4096) len=4096; len&=~(size_t)15;
                for(size_t b=0;b<len;b+=16) aes_decrypt_block(&t->aes,p+st+b);
            }
        }
        if(at_end) break;
        prev=i; i+=2;
    }
}
static int au_flush(Client *c) {
    Ts *t=c->ts; int rc=0;
    if(!t->aulen) return 0;
    if(t->aes_on) au_decrypt(t);
    if(!(rc=ts_psi(c))) {
        t->au[4]=0;t->au[5]=0;                 /* unbounded video PES */
        rc=ts_write(c,PID_VID,1,&t->cc_v,t->au,t->aulen,t->auscr_ok,t->auscr);
    }
    t->aulen=0; return rc;
}
/* Half duplex: replace every ADTS frame of an audio PES with a silent mono
 * AAC-LC frame (same header, new length), keeping the PES timing. Anything
 * that does not parse as mono ADTS is dropped, never passed through. */
static int ts_audio_silent(Client *c,const uint8_t *u,size_t n,size_t hl) {
    static const uint8_t silence[4]={0x01,0x18,0x20,0x07};
    static uint8_t o[6+65536];
    size_t ol=hl, i=hl;
    memcpy(o,u,hl);
    while(i+7<=n&&u[i]==0xff&&(u[i+1]&0xf6)==0xf0) {
        size_t fl=((size_t)(u[i+3]&3)<<11)|((size_t)u[i+4]<<3)|(u[i+5]>>5);
        int ch=((u[i+2]&1)<<2)|(u[i+3]>>6);
        if(fl<7||i+fl>n||ch!=1) return 0;
        size_t nl=7+sizeof silence;
        if(ol+nl>sizeof o) return 0;
        memcpy(o+ol,u+i,7);
        o[ol+1]|=1;                                /* no CRC */
        o[ol+3]=(uint8_t)((o[ol+3]&0xfc)|(nl>>11));
        o[ol+4]=(uint8_t)(nl>>3);
        o[ol+5]=(uint8_t)(((nl&7)<<5)|(o[ol+5]&0x1f));
        o[ol+6]&=0xfc;                             /* one raw data block */
        memcpy(o+ol+7,silence,sizeof silence);
        ol+=nl; i+=fl;
    }
    if(ol==hl) return 0;
    o[4]=(uint8_t)((ol-6)>>8); o[5]=(uint8_t)(ol-6);
    return ts_write(c,PID_AUD,1,&c->ts->cc_a,o,ol,0,0);
}
static int ts_unit(Client *c,uint8_t *u,size_t n) {
    Ts *t=c->ts; uint8_t sid=u[3];
    if(sid==0xbc&&n>=12) {                     /* PSM: learn the video codec */
        size_t il=((size_t)u[8]<<8)|u[9], o=10+il;
        if(o+2<=n) {
            size_t ml=((size_t)u[o]<<8)|u[o+1], e=o+2, end=e+ml; if(end>n) end=n;
            while(e+4<=end) {
                if(u[e+1]==0xe0) t->vtype=u[e];
                e+=4+(((size_t)u[e+2]<<8)|u[e+3]);
            }
        }
        return 0;
    }
    if(sid==0xba) {
        t->scr=((uint64_t)((u[4]>>3)&7)<<30)|((uint64_t)(u[4]&3)<<28)|((uint64_t)u[5]<<20)|
               ((uint64_t)((u[6]>>3)&0x1f)<<15)|((uint64_t)(u[6]&3)<<13)|((uint64_t)u[7]<<5)|(u[8]>>3);
        t->have_scr=1; return 0;
    }
    if((sid!=0xe0&&sid!=0xc0)||n<9) return 0;
    size_t hl=9+(size_t)u[8]; if(hl>n) return 0;
    int has_pts=(u[7]&0x80)!=0;
    if(sid==0xc0) return talk_muting()?ts_audio_silent(c,u,n,hl):ts_write(c,PID_AUD,1,&t->cc_a,u,n,0,0);
    if(t->sub) {
        if(has_pts) {
            int rc=au_flush(c); if(rc) return rc;
            if(n>AU_MAX) {t->vopen=0;return 0;}
            memcpy(t->au,u,n); t->auhl=hl; t->aulen=n; t->auscr=t->scr; t->auscr_ok=t->have_scr; t->vopen=1;
            return 0;
        }
        if(!t->vopen) return 0;
        if(t->aulen+(n-hl)>AU_MAX) {t->aulen=0;t->vopen=0;return 0;}
        memcpy(t->au+t->aulen,u+hl,n-hl); t->aulen+=n-hl;
        return 0;
    }
    if(has_pts) {
        if(ts_psi(c)) return -1;
        u[4]=0;u[5]=0;                         /* unbounded video PES */
        t->vopen=1;
        return ts_write(c,PID_VID,1,&t->cc_v,u,n,t->have_scr,t->scr);
    }
    if(!t->vopen) return 0;                    /* continuation of a unit we never started */
    return ts_write(c,PID_VID,0,&t->cc_v,u+hl,n-hl,0,0);
}
static int ts_feed(Client *c,const unsigned char *data,size_t n) {
    Ts *t=c->ts;
    while(n) {
        size_t take=sizeof t->unit-t->ulen; if(take>n) take=n;
        memcpy(t->unit+t->ulen,data,take); t->ulen+=take; data+=take; n-=take;
        size_t o=0;
        for(;;) {
            uint8_t *u=t->unit+o; size_t left=t->ulen-o;
            if(left<4) break;
            if(u[0]||u[1]||u[2]!=1) {o++;continue;}            /* resync */
            size_t need;
            if(u[3]==0xba) {if(left<14) break; need=14+(u[13]&7);}
            else if(u[3]==0xb9) need=4;                       /* program end, no length */
            else if(u[3]>0xb9) {if(left<6) break; need=6+(((size_t)u[4]<<8)|u[5]);}
            else {o++;continue;}
            if(left<need) break;
            if(ts_unit(c,u,need)) return -1;
            o+=need;
        }
        memmove(t->unit,t->unit+o,t->ulen-o); t->ulen-=o;
    }
    return 0;
}
static int out(Client *c,const void *data,size_t n) {
    return c->ts?ts_feed(c,data,n):enqueue(c,data,n);
}
static int stream_data(Client *c,const unsigned char *data,size_t n) {
    if(c->aligned) return out(c,data,n);
    /* Wait for a complete header-bearing pack if history had no usable GOP.
     * This firmware places system header at +20 and program map at +44. */
    for(size_t i=0;i<n;i++) {
        if(c->request_len==48) {memmove(c->request,c->request+1,47);c->request_len=47;}
        c->request[c->request_len++]=(char)data[i];
        if(c->request_len==48 && !memcmp(c->request,"\0\0\1\xba",4) &&
           !memcmp(c->request+20,"\0\0\1\xbb",4) &&
           !memcmp(c->request+44,"\0\0\1\xbc",4)) {
            c->aligned=1;
            if(out(c,c->request,48)) return -1;
            return out(c,data+i+1,n-i-1);
        }
    }
    return 0;
}
static void *attach(int key,size_t minimum) {
    int id=shmget(key,1,0); struct shmid_ds info;
    if(id<0 || shmctl(id,IPC_STAT,&info) || info.shm_segsz<minimum) return NULL;
    void *p=shmat(id,NULL,SHM_RDONLY); return p==(void*)-1?NULL:p;
}
/* Read the sub-stream key from ezdsp (read-only, exact binary only). */
static int load_sub_key(Aes *aes,int *on) {
    int pid=find_proc("/bin/ezdsp"); char path[64], hash[80]={0};
    if(pid<=0) return -1;
    snprintf(path,sizeof path,"md5sum /proc/%d/exe",pid);
    FILE *fp=popen(path,"r"); if(!fp) return -1;
    if(!fgets(hash,sizeof hash,fp)) hash[0]=0; pclose(fp);
    if(strncmp(hash,EZDSP_MD5,32)) {fprintf(stderr,"ezdsp: unsupported binary\n");return -1;}
    snprintf(path,sizeof path,"/proc/%d/mem",pid);
    int m=open(path,O_RDONLY); if(m<0) return -1;
    uint8_t key[16]; int32_t flag=0;
    int ok=pread(m,key,16,EZDSP_KEY)==16 && pread(m,&flag,4,EZDSP_AES_FLAG)==4;
    close(m); if(!ok) return -1;
    aes_init(aes,key); memset(key,0,sizeof key); *on=flag!=0;
    return 0;
}
/* Validate the record header at pos; 1 = plausible complete-looking header. */
static int r3_rec(const unsigned char *arena,uint32_t pos,uint32_t *len,uint32_t *type,uint32_t *ts) {
    uint32_t h[4];
    if(pos>R3_SIZE-16) return 0;
    memcpy(h,arena+R3_BASE+pos,16); __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if(h[2]!=0x1a2||(h[1]!=0x11&&h[1]!=0x12&&h[1]!=0x21)||!h[0]||h[0]>R3_SIZE-16-pos) return 0;
    *len=h[0];*type=h[1];*ts=h[3];return 1;
}
/* Successor of the record at pos (len, ts): contiguous, or the ring start. */
static int r3_next(const unsigned char *arena,uint32_t pos,uint32_t len,uint32_t ts,uint32_t *nxt) {
    uint32_t l,t,s,cand=pos+16+len;
    if(r3_rec(arena,cand,&l,&t,&s)&&s>=ts&&s-ts<60000) {*nxt=cand;return 1;}
    if(cand&&r3_rec(arena,0,&l,&t,&s)&&s>=ts&&s-ts<60000) {*nxt=0;return 1;}
    return 0;
}
/* Join at the newest key frame listed in the record index. */
static int r3_join(const unsigned char *arena,const unsigned char *control,Ts *t) {
    uint32_t best=0,bts=0; int found=0;
    for(uint32_t k=0;k<R3_N;k++) {
        uint32_t off,l,ty,s; memcpy(&off,control+R3_IDX+4*k,4);
        if(r3_rec(arena,off,&l,&ty,&s)&&ty==0x11&&(!found||s>bts)) {best=off;bts=s;found=1;}
    }
    if(!found) return 0;
    t->r3pos=best;t->r3ts=bts;t->r3on=1;return 1;
}
/* Emit every complete record (one whose successor already exists). */
static int r3_pump(Client *c,const unsigned char *arena,uint64_t now) {
    Ts *t=c->ts; uint32_t l,ty,s,nxt; int n=0;
    while(n<256&&r3_rec(arena,t->r3pos,&l,&ty,&s)&&s>=t->r3ts&&r3_next(arena,t->r3pos,l,s,&nxt)) {
        if(ts_feed(c,arena+R3_BASE+t->r3pos+16,l)) return -1;
        t->r3ts=s;t->r3pos=nxt;t->r3seen=now;n++;
    }
    return 0;
}
static uint32_t cursor(const unsigned char *control) {
    uint32_t w=*(volatile const uint32_t *)(control+DESC+8);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return w;
}
/* A bounded history snapshot lets a join start at the most recent PS system
 * header / program map / IDR rather than waiting with undecodable P frames.
 * Copy only bytes behind our current cursor; never move a producer cursor. */
static void prime(Client *c,const unsigned char *arena,uint32_t end) {
    const size_t size=768*1024;
    unsigned char *history=malloc(size);
    c->primed=1;
    if(!history)return;
    uint32_t start=(end-size)&(RING_SIZE-1);
    size_t first=RING_SIZE-start;if(first>size)first=size;
    memcpy(history,arena+8+start,first);
    memcpy(history+first,arena+8,size-first);
    size_t chosen=size;
    for(size_t i=0;i+48<size;i++) {
        if(!memcmp(history+i,"\0\0\1\xba",4) &&
           !memcmp(history+i+20,"\0\0\1\xbb",4) &&
           !memcmp(history+i+44,"\0\0\1\xbc",4)) chosen=i;
    }
    if(chosen<size && !out(c,history+chosen,size-chosen))c->aligned=1;
    free(history);
}
/* Access key: every stream URL must start with /<key>/. Read from a file so it
 * stays out of argv. The key is mandatory: without a usable key file the
 * server refuses to start. */
static char access_key[65]; static size_t access_len;
static int load_access_key(const char *path) {
    int f=open(path,O_RDONLY); if(f<0) return -1;
    char b[128]; ssize_t n=read(f,b,sizeof b-1); close(f);
    if(n<=0) return -1;
    b[n]=0; size_t len=strcspn(b,"\r\n \t");
    if(len<16||len>=sizeof access_key) return -1;
    for(size_t i=0;i<len;i++) if(!((b[i]>='0'&&b[i]<='9')||(b[i]>='a'&&b[i]<='f')||(b[i]>='A'&&b[i]<='F'))) return -1;
    memcpy(access_key,b,len); access_key[len]=0; access_len=len; return 0;
}
/* "<METHOD> /<key>/" with a constant-time key compare; returns what follows. */
static const char *keyed(const char *req,const char *method) {
    size_t ml=strlen(method);
    if(!access_len||strncmp(req,method,ml)||strncmp(req+ml," /",2)) return NULL;
    const char *p=req+ml+2;
    unsigned diff=0; size_t i=0;
    for(;i<access_len&&p[i];i++) diff|=(unsigned)(p[i]^access_key[i]);
    if(i<access_len||diff||p[access_len]!='/') return NULL;
    return p+access_len+1;
}
/* "GET /<key>/<name> HTTP/1." */
static int want_path(const char *req,const char *name) {
    const char *p=keyed(req,"GET"); size_t ln=strlen(name);
    return p&&!strncmp(p,name,ln)&&!strncmp(p+ln," HTTP/1.",8);
}
/* "POST (or PUT) /<key>/talk[?codec=pcma|pcmu|s16le16k][&volume=0..100] HTTP/1.x"
 * plus its headers. 1 talk request, 0 not one, -1 talk request with bad values. */
static int talk_request(const char *req,Talk *t) {
    const char *p=keyed(req,"POST"); if(!p) p=keyed(req,"PUT");
    if(!p||strncmp(p,"talk",4)||(p[4]!=' '&&p[4]!='?')) return 0;
    memset(t,0,sizeof *t); t->vol=-1; t->clen=-1; p+=4;
    if(*p=='?') {
        p++;
        while(*p&&*p!=' ') {
            const char *e=p+strcspn(p,"& \r\n");
            if(!strncmp(p,"codec=",6)) {
                const char *v=p+6; size_t l=(size_t)(e-v);
                if(l==4&&!strncmp(v,"pcma",4)) t->codec=0;
                else if(l==4&&!strncmp(v,"pcmu",4)) t->codec=1;
                else if(l==8&&!strncmp(v,"s16le16k",8)) t->codec=2;
                else return -1;
            } else if(!strncmp(p,"volume=",7)) {
                char *end; long v=strtol(p+7,&end,10);
                if(end==p+7||end!=e||v<0||v>100) return -1;
                t->vol=(int)v;
            }
            if(*e!='&'&&*e!=' ') return -1;
            p=*e=='&'?e+1:e;
        }
    }
    if(strncmp(p," HTTP/1.",8)) return -1;
    for(const char *h=strstr(p,"\r\n");h&&h[2]!='\r';h=strstr(h+2,"\r\n")) {
        const char *l=h+2; size_t len=strcspn(l,"\r\n");
        if(!strncasecmp(l,"content-length:",15)) t->clen=strtoll(l+15,NULL,10);
        else if(!strncasecmp(l,"transfer-encoding:",18)&&memmem(l,len,"chunked",7)) t->chunked=1;
        else if(!strncasecmp(l,"expect:",7)&&memmem(l,len,"100-continue",12)) t->expect=1;
    }
    if(t->chunked) t->clen=-1;
    return 1;
}
/* Talk pipeline: decoded audio goes to a 16 kHz FIFO; after the start buffer,
 * frames leave it for the DSP ring, which is kept TALK_LEAD frames ahead. */
static int16_t tfifo[TALK_FIFO]; static size_t thead, tn;
static int talk_owner=-1, talk_draining, talk_playing, talk_ahead, talk_tail, talk_vol=TALK_VOLUME_DEFAULT, talk_vol_fixed;
static uint64_t talk_due, talk_rx, talk_vol_read, talk_last_frame;
static unsigned talk_voiced; static unsigned talk_frames, talk_underruns, talk_dropped, talk_gap_max, talk_gaps[3];
static uint8_t *talkctl;
static int16_t alaw(uint8_t a) {
    a^=0x55; int t=(a&15)<<4, s=(a&0x70)>>4;
    t+=s?0x108:8; if(s>1) t<<=s-1;
    return (int16_t)((a&0x80)?t:-t);
}
static int16_t ulaw(uint8_t u) {
    u=(uint8_t)~u; int t=(((u&15)<<3)+0x84)<<((u&0x70)>>4);
    return (int16_t)((u&0x80)?0x84-t:t-0x84);
}
static void fifo_push(int16_t s) {
    if(tn==TALK_FIFO) {thead=(thead+1)%TALK_FIFO;tn--;}
    tfifo[(thead+tn)%TALK_FIFO]=s; tn++;
}
static void talk_payload(Talk *t,const uint8_t *p,size_t n) {
    for(size_t i=0;i<n;i++) {
        if(t->codec==2) {
            if(t->has_carry) {fifo_push((int16_t)(t->carry|p[i]<<8));t->has_carry=0;}
            else {t->carry=p[i];t->has_carry=1;}
            continue;
        }
        int16_t x=t->codec?ulaw(p[i]):alaw(p[i]);   /* 8 -> 16 kHz: midpoint, sample */
        fifo_push((int16_t)((t->prev+x)/2)); fifo_push(x); t->prev=x;
    }
}
/* Unframe the body; sets t->done at its end (or on a broken chunk header). */
static void talk_body(Talk *t,const uint8_t *p,size_t n) {
    while(n&&!t->done) {
        if(!t->chunked) {
            size_t k=n; if(t->clen>=0&&(int64_t)k>t->clen) k=(size_t)t->clen;
            talk_payload(t,p,k); p+=k; n-=k;
            if(t->clen>=0&&!(t->clen-=(int64_t)k)) t->done=1;
        } else if(t->cstate==0) {                  /* chunk size line */
            uint8_t ch=*p++; n--;
            int d=ch>='0'&&ch<='9'?ch-'0':ch>='a'&&ch<='f'?ch-'a'+10:ch>='A'&&ch<='F'?ch-'A'+10:-1;
            if(ch=='\n') {if(!t->left) t->done=1; else t->cstate=1;}
            else if(d<0) t->cext=1;
            else if(!t->cext) {t->left=t->left*16+(uint64_t)d; if(t->left>(1u<<24)) t->done=1;}
        } else if(t->cstate==1) {                  /* chunk data */
            size_t k=n; if(k>t->left) k=(size_t)t->left;
            talk_payload(t,p,k); p+=k; n-=k; t->left-=k;
            if(!t->left) t->cstate=2;
        } else {                                   /* CRLF after the data */
            uint8_t ch=*p++; n--;
            if(ch=='\n') {t->cstate=0;t->cext=0;t->left=0;}
        }
    }
}
static void talk_state(int on) {
    int f=open(TALK_STATE,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(f<0) return;
    if(write(f,on?"1\n":"0\n",2)!=2) {}
    close(f);
}
static void talk_volume_file(uint64_t now) {
    if(talk_vol_fixed||now-talk_vol_read<1000) return;
    talk_vol_read=now;
    char b[16]={0}; int f=open(TALK_VOLUME,O_RDONLY); if(f<0) return;
    ssize_t n=read(f,b,sizeof b-1); close(f);
    if(n>0) {int v=atoi(b); if(v>=0&&v<=100) talk_vol=v;}
}
/* Gain in 1/256: volume 0..50 linear up to x1, 50..100 exponential up to x4. */
static int32_t talk_gain(int vol) {
    if(vol<=50) return vol*256/50;
    int32_t g=256; for(int v=50;v<vol;v+=5) g=g*294/256;  /* +1.2 dB per 5 */
    return g;
}
/* Voice threshold as a mean square over a frame of full-scale-relative samples. */
static int talk_vad_db=TALK_VAD_DEFAULT; static uint64_t talk_vad_read; static double talk_vad_ms;
static void talk_vad_set(int db) {     /* full scale squared x 10^(db/10), without libm */
    talk_vad_db=db; talk_vad_ms=32768.0*32768.0;
    for(int i=0;i>db;i--) talk_vad_ms*=0.7943282347;
}
static void talk_vad_file(uint64_t now) {
    if(now-talk_vad_read<1000) return;
    talk_vad_read=now;
    char b[16]={0}; int f=open(TALK_VAD,O_RDONLY); if(f<0) return;
    ssize_t n=read(f,b,sizeof b-1); close(f);
    if(n>0) {int v=atoi(b); if(v>=-90&&v<=0&&v!=talk_vad_db) talk_vad_set(v);}
}
/* Peak limiter: instant attack, ~80 ms release; gain changes are smooth, so
 * loud input is turned down instead of being clipped into distortion. */
static float talk_lim=1.0f;
static int16_t talk_limit(int32_t s) {
    float a=(float)(s<0?-s:s);
    if(a*talk_lim>TALK_LIMIT) talk_lim=TALK_LIMIT/a;
    float y=(float)s*talk_lim;
    talk_lim+=(1.0f-talk_lim)*(1.0f/1280);
    if(y>32767) y=32767; if(y<-32768) y=-32768;
    return (int16_t)y;
}
static int talk_gate_open;
static void talk_frame(void) {
    int16_t pcm[TALK_FRAME]; int32_t in[TALK_FRAME]; size_t k=tn<TALK_FRAME?tn:TALK_FRAME;
    int32_t g=talk_gain(talk_vol); double ms=0;
    for(size_t i=0;i<TALK_FRAME;i++) {
        in[i]=0;
        if(i<k) {in[i]=tfifo[thead]; thead=(thead+1)%TALK_FIFO;}
        ms+=(double)in[i]*in[i];
    }
    tn-=k; uint64_t now=now_ms(); talk_last_frame=now;
    /* Voice: open the output gate and mute the microphone; the microphone stays
     * muted until this frame has left the DSP queue, plus the hold. */
    int voice=ms/TALK_FRAME>talk_vad_ms;
    if(voice) {talk_voice_until=now+TALK_LEAD*20+TALK_VAD_HOLD_MS; talk_voiced++;}
    int open=voice||now+TALK_LEAD*20<talk_voice_until;
    for(size_t i=0;i<TALK_FRAME;i++) {
        int32_t s=in[i]*g/256;
        if(open!=talk_gate_open) s=s*(int32_t)(open?i:TALK_FRAME-i)/TALK_FRAME;   /* 20 ms fade */
        else if(!open) s=0;
        pcm[i]=talk_limit(s);
    }
    talk_gate_open=open;
    volatile uint32_t *wi=(volatile uint32_t *)(talkctl+TALK_WIDX);
    uint32_t s=*wi; if(s>=TALK_SLOTS) s=0;
    uint8_t *slot=talkctl+TALK_SLOT0+s*TALK_SLOT_SIZE; uint32_t len=sizeof pcm;
    memcpy(slot,&len,4); memcpy(slot+4,pcm,len);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    *wi=(s+1)%TALK_SLOTS;
}
static void talk_tick(uint64_t now) {
    if(!talk_on) return;
    talk_volume_file(now); talk_vad_file(now);
    if(now>talk_due+200) {talk_due=now; talk_ahead=0;}   /* scheduling gap: the DSP ran dry */
    while(now>=talk_due) {
        talk_due+=20;
        if(talk_ahead>0) talk_ahead--;               /* the DSP plays one frame per 20 ms */
        while(tn>TALK_MAXBUF) {thead=(thead+1)%TALK_FIFO;tn--;talk_dropped++;}
        if(!talk_playing&&tn>=(talk_draining?1:TALK_PREBUF)) talk_playing=1;
        if(!talk_playing) continue;
        /* Keep TALK_LEAD frames queued in the DSP ring; the FIFO and that queue
         * together absorb input jitter. Audible underrun only when both are empty. */
        while(talk_ahead<TALK_LEAD&&(tn>=TALK_FRAME||(talk_draining&&(tn||talk_tail<TALK_TAIL)))) {
            if(!tn) talk_tail++;                     /* trailing silence: output back to zero */
            talk_frame();talk_frames++;talk_ahead++;
        }
        if(!talk_ahead&&!talk_draining) {talk_playing=0;talk_underruns++;}   /* rebuffer */
    }
}
static int talk_start(int command,int reply) {
    int id=shmget(CONTROL_KEY,1,0); struct shmid_ds info;
    if(id<0||shmctl(id,IPC_STAT,&info)||info.shm_segsz<CONTROL_MIN) return -1;
    talkctl=shmat(id,NULL,0); if(talkctl==(void*)-1) {talkctl=NULL;return -1;}
    if(!hold_command(command,reply,'T')) {shmdt(talkctl);talkctl=NULL;return -1;}
    /* Silence every slot (only once the guardian has confirmed that nobody else
     * is talking): the DSP reads a slot only after the write index moves. */
    for(uint32_t s=0;s<TALK_SLOTS;s++) {
        uint8_t *slot=talkctl+TALK_SLOT0+s*TALK_SLOT_SIZE; uint32_t len=TALK_FRAME*2;
        memset(slot+4,0,len); memcpy(slot,&len,4);
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    talk_on=1; talk_draining=0; talk_playing=0; talk_ahead=0; talk_tail=0; thead=tn=0; talk_vol_read=0;
    talk_frames=talk_underruns=talk_dropped=talk_gap_max=talk_voiced=0; talk_lim=1.0f; talk_gate_open=0; talk_voice_until=0; talk_vad_read=0; talk_vad_set(talk_vad_db); memset(talk_gaps,0,sizeof talk_gaps);
    talk_state(1); fprintf(stderr,"talk on\n");
    return 0;
}
static void talk_stop(int command,int reply) {
    if(!talk_on) return;
    if(!hold_command(command,reply,'t')) fprintf(stderr,"talk off failed\n");
    shmdt(talkctl); talkctl=NULL; talk_on=0; talk_owner=-1; tn=0;
    talk_state(0);
    fprintf(stderr,"talk off: %u frames (%u voice at %d dBFS), %u underruns, %u samples dropped, volume %d; "
            "input gaps max %u ms, >60 ms %u, >120 ms %u, >200 ms %u\n",talk_frames,talk_voiced,talk_vad_db,
            talk_underruns,talk_dropped,talk_vol,talk_gap_max,talk_gaps[0],talk_gaps[1],talk_gaps[2]);
}
/* End of a talk request: answer 200 and close once it is sent. */
static void talk_finish(Client *c,const char *why) {
    char h[128]; int n=snprintf(h,sizeof h,"HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\n%s\n",why);
    enqueue(c,h,(size_t)n); c->fin=1;
}
static void reply_close(Client *c,const char *status) {
    char h[160]; int n=snprintf(h,sizeof h,"HTTP/1.0 %s\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\n",status);
    if(send(c->fd,h,(size_t)n,MSG_NOSIGNAL)<0) {}
    disconnect(c);
}
int main(int argc,char **argv) {
    if(argc!=4) {fprintf(stderr,"usage: cp4-video PORT BIND_IP KEYFILE\n");return 2;}
    int port=atoi(argv[1]);
    const char *bind_ip=argv[2];
    if(port<1||port>65535) return 2;
    if(load_access_key(argv[3])) {fprintf(stderr,"unusable access key file; refusing startup\n");return 2;}
    signal(SIGPIPE,SIG_IGN);signal(SIGINT,stop);signal(SIGTERM,stop);signal(SIGHUP,stop);
    int command,reply,guard=guardian(&command,&reply);if(guard<0)return 1;
    int listener=socket(AF_INET,SOCK_STREAM,0),one=1;
    struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(port)};
    if(inet_pton(AF_INET,bind_ip,&addr.sin_addr)!=1) {close(command);return 2;}
    setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&one,sizeof one);
    if(bind(listener,(void*)&addr,sizeof addr)||listen(listener,8)) {perror("listen");close(command);return 1;}
    fcntl(listener,F_SETFL,O_NONBLOCK);
    Client clients[CLIENTS];memset(clients,0,sizeof clients);
    for(int i=0;i<CLIENTS;i++)clients[i].fd=-1;
    unsigned char *arena=NULL,*control=NULL, data[65536];
    uint32_t read_at=0;int positioned=0,held=0,ever_connected=0;uint64_t last_read=0,last_attach=0;
    /* Brief startup grace gives the first viewer time to connect after a
     * manual launch. After that, only actual streaming clients hold sleep. */
    uint64_t startup_until=now_ms()+10000;
    held=hold_command(command,reply,'H');
    if(!held) {
        fprintf(stderr,"cannot acquire verified sleep hold; refusing startup\n");
        close(listener);close(command);close(reply);waitpid(guard,NULL,0);return 1;
    }
    talk_state(0);
    fprintf(stderr,"cp4-video listening %s:%d GET /<key>/live.ps|live.ts|sub.ts, POST /<key>/talk\n",bind_ip,port);
    while(!stopping) {
        if(waitpid(guard,NULL,WNOHANG)==guard) {
            fprintf(stderr,"sleep guardian exited; closing streams\n");break;
        }
        struct pollfd f[CLIENTS+1];f[0]=(struct pollfd){listener,POLLIN,0};
        for(int i=0;i<CLIENTS;i++) f[i+1]=(struct pollfd){clients[i].fd,
            POLLIN|(clients[i].len>clients[i].sent?POLLOUT:0),0};
        if(poll(f,CLIENTS+1,talk_on?10:20)<0 && errno!=EINTR) break;
        uint64_t now=now_ms();
        if(f[0].revents&POLLIN) {
            int fd=accept(listener,NULL,NULL),slot=-1;
            for(int i=0;i<CLIENTS;i++) if(clients[i].fd<0) {slot=i;break;}
            if(fd>=0) {
                if(slot<0)close(fd);
                else {
                    fcntl(fd,F_SETFL,O_NONBLOCK);
                    clients[slot].fd=fd;clients[slot].since=now;
                    clients[slot].queue=malloc(QUEUE);
                    if(!clients[slot].queue)disconnect(&clients[slot]);
                }
            }
        }
        for(int i=0;i<CLIENTS;i++) {
            Client *c=&clients[i]; if(c->fd<0)continue;
            short re=f[i+1].revents;
            if(re&(POLLERR|POLLHUP|POLLNVAL)) {disconnect(c);continue;}
            if(re&POLLIN) {
                char buf[1024];ssize_t n=recv(c->fd,buf,sizeof buf,0);
                if(n==0 || (n<0 && errno!=EAGAIN && errno!=EINTR)) {disconnect(c);continue;}
                if(n>0&&c->talk) {
                    if(!c->fin) {
                        unsigned gap=(unsigned)(now-talk_rx);
                        if(gap>talk_gap_max) talk_gap_max=gap;
                        talk_gaps[0]+=gap>60; talk_gaps[1]+=gap>120; talk_gaps[2]+=gap>200;
                        talk_rx=now; talk_body(c->talk,(uint8_t *)buf,(size_t)n);
                        if(c->talk->done) talk_finish(c,"ok");
                    }
                } else if(n>0&&!c->stream) {
                    if((size_t)n>=sizeof(c->request)-c->request_len) {disconnect(c);continue;}
                    memcpy(c->request+c->request_len,buf,n);c->request_len+=n;c->request[c->request_len]=0;
                    if(strstr(c->request,"\r\n\r\n")) {
                        Talk tq; int tr=talk_request(c->request,&tq);
                        if(tr<0) {reply_close(c,"400 Bad Request");continue;}
                        if(tr>0) {
                            if(!held) {
                                if(!hold_command(command,reply,'H')) {reply_close(c,"503 Service Unavailable");continue;}
                                held=1;fprintf(stderr,"sleep hold acquired\n");
                            }
                            /* One session at a time: a new one replaces the old one. */
                            if(talk_owner>=0&&talk_owner!=i&&clients[talk_owner].talk) {
                                fprintf(stderr,"talk preempted\n"); reply_close(&clients[talk_owner],"409 Conflict");
                            }
                            if(!talk_on&&talk_start(command,reply)) {reply_close(c,"503 Service Unavailable");continue;}
                            if(!(c->talk=malloc(sizeof tq))) {reply_close(c,"503 Service Unavailable");continue;}
                            *c->talk=tq; talk_owner=i; talk_draining=0; talk_playing=0; talk_ahead=0; talk_tail=0; thead=tn=0;
                            talk_vol_fixed=tq.vol>=0; if(talk_vol_fixed) talk_vol=tq.vol;
                            c->stream=1; c->aligned=1; c->primed=1; ever_connected=1; talk_rx=now;
                            if(tq.expect) enqueue(c,"HTTP/1.1 100 Continue\r\n\r\n",25);
                            char *body=strstr(c->request,"\r\n\r\n")+4;
                            size_t blen=c->request_len-(size_t)(body-c->request);
                            c->request_len=0;
                            if(!tq.chunked&&tq.clen==0) c->talk->done=1;
                            if(blen) talk_body(c->talk,(uint8_t *)body,blen);
                            if(c->talk->done) talk_finish(c,"ok");
                            continue;
                        }
                        int want_sub=want_path(c->request,"sub.ts");
                        int want_ts=want_sub||want_path(c->request,"live.ts");
                        if(!want_ts&&!want_path(c->request,"live.ps")) {disconnect(c);continue;}
                        if(want_ts&&!(c->ts=calloc(1,sizeof(Ts)))) {disconnect(c);continue;}
                        if(want_sub) {
                            Ts *t=c->ts; t->sub=1; c->aligned=1; c->primed=1; t->r3seen=now;
                            if(!(t->au=malloc(AU_MAX))||load_sub_key(&t->aes,&t->aes_on)) {
                                const char *e="HTTP/1.0 503 Service Unavailable\r\nConnection: close\r\n\r\n";
                                if(send(c->fd,e,strlen(e),MSG_NOSIGNAL)<0) {}
                                disconnect(c);continue;
                            }
                        }
                        if(!held) {
                            if(!hold_command(command,reply,'H')) {fprintf(stderr,"sleep hold failed; refusing stream\n");disconnect(c);continue;}
                            held=1;fprintf(stderr,"sleep hold acquired\n");
                        }
                        c->stream=1;c->request_len=0;
                        ever_connected=1;
                        const char *h=c->ts?"HTTP/1.0 200 OK\r\nContent-Type: video/mp2t\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n"
                                           :"HTTP/1.0 200 OK\r\nContent-Type: video/mpeg\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
                        enqueue(c,h,strlen(h));
                    }
                }
            }
            if(c->len>c->sent) {
                ssize_t n=send(c->fd,c->queue+c->sent,c->len-c->sent,MSG_NOSIGNAL);
                if(n>0) {c->sent+=n;c->since=now;}
                else if(n<0&&errno!=EAGAIN&&errno!=EINTR) {disconnect(c);continue;}
            }
            if(c->fin&&c->len==c->sent) {disconnect(c);continue;}
            if(c->talk&&!c->fin&&now-talk_rx>TALK_IDLE_MS) talk_finish(c,"idle");
            if((!c->stream||c->len>c->sent)&&now-c->since>5000)disconnect(c);
        }
        /* The session ends when its request is complete or its client is gone;
         * the buffered audio still plays out, then the DSP leaves talk mode. */
        if(talk_on&&!talk_draining&&(talk_owner<0||clients[talk_owner].fd<0||!clients[talk_owner].talk||
                                     clients[talk_owner].talk->done||clients[talk_owner].fin)) talk_draining=1;
        talk_tick(now);
        /* Leave talk mode only after the DSP has played the ring out. */
        if(talk_on&&talk_draining&&!tn&&now-talk_last_frame>=400) talk_stop(command,reply);
        int active=talk_on;for(int i=0;i<CLIENTS;i++)active+=clients[i].fd>=0&&clients[i].stream;
        if(!active) {
            positioned=0;
            if(held) {
                if(!ever_connected&&now<startup_until)continue;
                if(!hold_command(command,reply,'R')) {fprintf(stderr,"sleep restore failed\n");break;}
                held=0;fprintf(stderr,"sleep hold released\n");
            }
            if(arena) {shmdt(arena);arena=NULL;} if(control) {shmdt(control);control=NULL;}
            continue;
        }
        if(!arena||!control) {
            if(now-last_attach<250)continue;last_attach=now;
            if(!arena)arena=attach(ARENA_KEY,ARENA_MIN);
            if(!control)control=attach(CONTROL_KEY,CONTROL_MIN);
            if(!arena||!control)continue;
            fprintf(stderr,"attached media/control read-only\n");
        }
        uint32_t w=cursor(control);
        if(w>=RING_SIZE) {fprintf(stderr,"invalid cursor %x\n",w);break;}
        if(!positioned) {read_at=w;positioned=1;last_read=now;}
        for(int i=0;i<CLIENTS;i++)if(clients[i].fd>=0&&clients[i].stream&&!clients[i].primed)
            prime(&clients[i],arena,read_at);
        for(int i=0;i<CLIENTS;i++) {
            Client *c=&clients[i];
            if(c->fd<0||!c->stream||!c->ts||!c->ts->sub) continue;
            if(!c->ts->r3on) r3_join(arena,control,c->ts);
            if(c->ts->r3on&&r3_pump(c,arena,now)) {disconnect(c);continue;}
            if(now-c->ts->r3seen>5000) {fprintf(stderr,"sub stream stalled\n");disconnect(c);}
        }
        /* A scheduling gap can hide a full lap. Drop clients rather than splice
         * old/new data. Normal polling is 20 ms; observed ring slack >30 s. */
        if(now-last_read>2000) {
            for(int i=0;i<CLIENTS;i++)if(clients[i].fd>=0)disconnect(&clients[i]);
            positioned=0;continue;
        }
        last_read=now;
        size_t available=(w-read_at)&(RING_SIZE-1);
        if(w<read_at)fprintf(stderr,"ring wrap %x -> %x\n",read_at,w);
        while(available) {
            size_t n=available;if(n>sizeof data)n=sizeof data;
            if(n>RING_SIZE-read_at)n=RING_SIZE-read_at;
            memcpy(data,arena+8+read_at,n);
            for(int i=0;i<CLIENTS;i++)if(clients[i].fd>=0&&clients[i].stream&&!clients[i].talk&&!(clients[i].ts&&clients[i].ts->sub))
                if(stream_data(&clients[i],data,n))disconnect(&clients[i]);
            read_at=(read_at+n)&(RING_SIZE-1);available-=n;
        }
    }
    for(int i=0;i<CLIENTS;i++)if(clients[i].fd>=0)disconnect(&clients[i]);
    talk_stop(command,reply);
    close(listener);if(arena)shmdt(arena);if(control)shmdt(control);
    close(command);close(reply);waitpid(guard,NULL,0);return 0;
}
