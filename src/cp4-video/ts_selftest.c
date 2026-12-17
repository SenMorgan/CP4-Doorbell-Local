/* Offline check: PS file -> same remux path as GET /live.ts -> TS on stdout. */
#define main server_main
#include "cp4-video.c"
#undef main
int main(int argc,char **argv) {
    FILE *f=fopen(argv[1],"rb"); if(!f) return 2;
    Client c; memset(&c,0,sizeof c); c.queue=malloc(QUEUE); c.ts=calloc(1,sizeof(Ts));
    unsigned char buf[7000]; size_t n;   /* odd chunk size to exercise unit reassembly */
    while((n=fread(buf,1,sizeof buf,f))>0) {
        if(stream_data(&c,buf,n)) {fprintf(stderr,"overflow\n");return 1;}
        fwrite(c.queue+c.sent,1,c.len-c.sent,stdout); c.len=c.sent=0;
    }
    return 0;
}
