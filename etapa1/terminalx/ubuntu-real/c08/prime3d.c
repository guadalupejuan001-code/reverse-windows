/* Linux userspace reference for the C08 renderer. GPL-2.0 */
#include "prime_c08.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

typedef struct { float x,y,z,w; uint32_t rgba; } Vertex;
_Static_assert(sizeof(Vertex)==sizeof(struct prime_vertex),"vertex ABI");
static int gpu;
static struct prime_info info;
static void fail(const char *s) { perror(s); exit(1); }
static void check(int ok,const char *s) {
    if(!ok) { fprintf(stderr,"C08 ERROR %s\n",s); exit(2); }
}
static uint32_t color(unsigned r,unsigned g,unsigned b) {
    return r | (g<<8) | (b<<16) | 0xff000000U;
}
static struct prime_draw frame(Vertex *v,unsigned n,unsigned w,unsigned h,uint32_t bg,unsigned char *p) {
    struct prime_draw draw={.vertices=(uintptr_t)v,.pixels=(uintptr_t)p,.count=n,
        .width=w,.height=h,.clear_rgba=bg,.capacity=w*h*4};
    if(ioctl(gpu,PRIME_C08_DRAW,&draw)<0) fail("C08 DMA");
    check(draw.ticket && draw.writes,"ticket");
    return draw;
}
static void reject(struct prime_draw bad,int expected) {
    int rc=ioctl(gpu,PRIME_C08_DRAW,&bad);
    check(rc==-1 && errno==expected,"el controlador aceptó un envío inválido");
}
static int pixel(const unsigned char *p,unsigned i,unsigned r,unsigned g,unsigned b) {
    p+=i*4;
    return p[0]==b && p[1]==g && p[2]==r && p[3]==255;
}
static void verify(void) {
    enum { w=96,h=96 };
    unsigned char first[w*h*4], next[w*h*4];
    const unsigned green=color(0,255,0),blue=color(0,0,255),red=color(255,0,0),black=color(0,0,0);
    Vertex v[]={{-.45f,-.45f,-.4f,1,green},{.45f,-.45f,-.4f,1,green},{0,.45f,-.4f,1,green},
        {-.95f,-.95f,.6f,1,red},{.95f,-.95f,.6f,1,red},{0,.95f,.6f,1,red}};
    struct prime_draw malformed={.vertices=(uintptr_t)v,.pixels=(uintptr_t)first,
        .width=w,.height=h,.capacity=sizeof(first),.count=4};
    reject(malformed,EINVAL);
    malformed.count=6; malformed.width=1921; reject(malformed,EINVAL);
    malformed.width=w; malformed.capacity=sizeof(first)-1; reject(malformed,ENOSPC);
    malformed.capacity=sizeof(first); malformed.vertices=0; reject(malformed,EFAULT);
    struct prime_draw a=frame(v,6,w,h,black,first);
    check(pixel(first,48*w+48,0,255,0),"profundidad");
    check(pixel(first,80*w+48,255,0,0),"triángulo posterior");
    check(pixel(first,0,0,0,0),"fondo");
    struct prime_draw b=frame(v,6,w,h,black,next);
    check(a.ticket!=b.ticket && memcmp(first,next,sizeof(first))==0,"repetición");
    for(int i=0;i<3;i++) v[i].rgba=blue;
    struct prime_draw c=frame(v,6,w,h,black,next);
    check(b.ticket!=c.ticket && pixel(next,48*w+48,0,0,255),"cambio de geometría");
    struct prime_draw d=frame(v,6,w,h,green,next);
    check(c.ticket!=d.ticket && pixel(next,0,0,255,0),"cambio de fondo");
    if(info.caps & 0x20000) check(b.writes==1 && c.writes==1 && d.writes==2,"puerto de cuadros");
    printf("TX_C08_PASS depth=1 repeated=1 changed=1 rejects=4 pixels=%u tickets=%u,%u,%u,%u writes=%u,%u,%u,%u\n",
           w*h,a.ticket,b.ticket,c.ticket,d.ticket,a.writes,b.writes,c.writes,d.writes);
}
static void cube(const char *file) {
    /* Six faces, homogeneous perspective. The depth buffer determines visibility. */
    unsigned w=file?640:72,h=file?400:42;
    unsigned char *out=malloc(w*h*4);
    if(!out) fail("malloc");
    const int faces[6][4]={{0,1,3,2},{4,6,7,5},{0,4,5,1},{2,3,7,6},{0,2,6,4},{1,5,7,3}};
    const int order[6]={0,1,2,0,2,3};
    uint32_t colors[6]={color(52,210,212),color(42,134,240),color(92,64,198),
        color(246,193,91),color(17,109,164),color(222,88,75)};
    Vertex pts[8],v[36];
    for(int i=0;i<8;i++) {
        float x=(i&1)?1:-1,y=(i&2)?1:-1,z=(i&4)?1:-1;
        float tx=.8f*x+.6f*z,tz=.8f*z-.6f*x;
        float ty=.8660254f*y-.5f*tz,depth=4.8f+.5f*y+.8660254f*tz;
        pts[i]=(Vertex){2.32f*tx*h/w,2.32f*ty,1.2222222f*depth-2.2222222f,depth,0};
    }
    for(int f=0;f<6;f++) for(int i=0;i<6;i++){
        v[6*f+i]=pts[faces[f][order[i]]]; v[6*f+i].rgba=colors[f];
    }
    struct prime_draw d=frame(v,36,w,h,color(12,18,35),out);
    if(file) {
        FILE *fp=fopen(file,"wbx");
        if(!fp) fail(file);
        fprintf(fp,"P6\n%u %u\n255\n",w,h);
        for(unsigned i=0;i<w*h;i++) {
            unsigned char *p=out+i*4;
            fputc(p[2],fp); fputc(p[1],fp); fputc(p[0],fp);
        }
        if(ferror(fp) || fclose(fp)) fail(file);
    } else {
        for(unsigned y=0;y<h;y+=2) {
            unsigned last=~0u;
            for(unsigned x=0;x<w;x++) {
                unsigned char *p=out+(y*w+x)*4,*q=p+w*4;
                unsigned key=p[2]*256u+q[2];
                if(key!=last) printf("\033[38;2;%u;%u;%um\033[48;2;%u;%u;%um",p[2],p[1],p[0],q[2],q[1],q[0]);
                last=key;
                fputs("▀",stdout);
            }
            puts("\033[0m");
        }
    }
    printf("C08 · 12 triángulos · %ux%u · ticket %u · %u escrituras MMIO\n",w,h,d.ticket,d.writes);
    free(out);
}
int main(int argc,char **argv) {
    gpu=open("/dev/prime-c08",O_RDWR|O_CLOEXEC);
    if(gpu<0) fail("/dev/prime-c08");
    if(ioctl(gpu,PRIME_C08_INFO,&info)<0) fail("C08 INFO");
    check(info.api==PRIME_C08_API,"versión del controlador");
    if(argc==2 && !strcmp(argv[1],"--info"))
        printf("Prime C08 · VRAM %" PRIu64 " GB · DMA · %u×%u · cuadros %" PRIu64 " · errores %" PRIu64 "\n",
            (uint64_t)(info.vram/1000000000),info.mode_width,info.mode_height,(uint64_t)info.draws,(uint64_t)info.errors);
    else if(argc==2 && !strcmp(argv[1],"--prueba")) verify();
    else if(argc==3 && !strcmp(argv[1],"--ppm")) cube(argv[2]);
    else if(argc==1) cube(NULL);
    else { fputs("prime3d [--info | --prueba | --ppm NUEVO.ppm]\n",stderr); return 2; }
    close(gpu);
    return 0;
}
