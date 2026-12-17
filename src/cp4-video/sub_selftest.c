/* Offline check: encrypted sub-stream PS -> GET /sub.ts path -> TS on stdout.
 * argv[1] = PS file, argv[2] = file with the 32-hex-digit key (never printed). */
#define main server_main
#include "cp4-video.c"
#undef main
int main(int argc,char **argv) {
    if(argc<3) return 2;
    FILE *f=fopen(argv[1],"rb"), *k=fopen(argv[2],"r"); if(!f||!k) return 2;
    char hex[64]={0}; if(!fgets(hex,sizeof hex,k)) return 2;
    uint8_t key[16]; for(int i=0;i<16;i++) {unsigned v; if(sscanf(hex+2*i,"%2x",&v)!=1) return 2; key[i]=(uint8_t)v;}
    Client c; memset(&c,0,sizeof c); c.queue=malloc(QUEUE); c.ts=calloc(1,sizeof(Ts));
    c.ts->sub=1; c.ts->aes_on=1; aes_init(&c.ts->aes,key); c.ts->au=malloc(AU_MAX);
    unsigned char buf[7000]; size_t n;
    while((n=fread(buf,1,sizeof buf,f))>0) {
        if(stream_data(&c,buf,n)) {fprintf(stderr,"overflow\n");return 1;}
        fwrite(c.queue+c.sent,1,c.len-c.sent,stdout); c.len=c.sent=0;
    }
    return 0;
}
