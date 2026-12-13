// Terminal-X amd64. Sólo los filtros de gzip que indican -c sin otras opciones.
// La ruta de archivos, permisos y tuberías permanece en el Linux invitado.
#include <cpuid.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#include <unistd.h>
#define LEAF 0x4c505831u
#define BLOCK 65536u
static unsigned char in[BLOCK] __attribute__((aligned(4096)));
static unsigned char out[BLOCK] __attribute__((aligned(4096)));

static int fallback(char **argv, const char *name) {
    char path[80];
    if (strcmp(name,"pigz")) name="gzip";
    snprintf(path,sizeof(path),"/usr/bin/%s",name);
    execv(path,argv);
    perror(path);
    return 127;
}
static int available(void) {
    unsigned a,b,c,d;
    __cpuid_count(LEAF,0,a,b,c,d);
    return a==LEAF && b==1 && c==BLOCK;
}
static int stream(int fd,unsigned op) {
    unsigned len=0, handle=0, offset=0;
    for (;;) {
        if (!len) {
            ssize_t r;
            do { r=read(fd,in,BLOCK); } while(r<0 && errno==EINTR);
            if (r<0) { perror("read"); return 1; }
            len=(unsigned)r; offset=0;
        }
        unsigned a,b,c,d;
        for (int attempt=0;;++attempt) {
            // Resolver COW y páginas perezosas antes de que Laplace valide el rango.
            // Una página que otro procesador acaba de mover (reclamo, migración,
            // páginas grandes) se rechaza con 2: se vuelve a tocar, también con
            // escritura en la entrada (el mismo byte), y se reintenta.
            for (unsigned i=0;i<BLOCK;i+=4096)
                *(volatile unsigned char *)(out+i)=0;
            for (unsigned i=offset&~4095u;i<offset+len;i+=4096) {
                volatile unsigned char *p=(volatile unsigned char *)(in+i);
                if (attempt) *p=*p; else (void)*p;
            }
            a=LEAF; b=handle; c=op|(len?0:0x100); d=len;
            __asm__ volatile ("cpuid" : "+a"(a),"+b"(b),"+c"(c),"+d"(d) : "S"(in+offset),"D"(out) : "memory");
            if (a!=2 || attempt>=31) break;
            sched_yield();
        }
        if (a!=LEAF || c>len || d>BLOCK || (b && !c && !d) || (!b && len)) {
            fprintf(stderr,"laplace-gzip: error %u en el flujo, resultado incompleto\n",a);
            return 1;
        }
        for(unsigned i=0;i<d;) {
            const ssize_t w=write(STDOUT_FILENO,out+i,d-i);
            if(w<0 && errno==EINTR) continue;
            if(w<=0) { perror("write"); return 1; }
            i+=(unsigned)w;
        }
        if(!b) return 0;
        handle=b;
        len-=c;
        offset+=c;
    }
}
int main(int argc,char **argv) {
    const char *name=strrchr(argv[0],'/');
    name=name ? name+1 : argv[0];
    if (argc==2 && !strcmp(argv[1],"--laplace")) {
        if(!available()) return 1;
        puts("Laplace gzip 1");
        return 0;
    }
    if (argc<2 || argc>3 || (strcmp(argv[1],"-dc") && strcmp(argv[1],"-cd") && strcmp(argv[1],"-c")) ||
        (argc==3 && argv[2][0]=='-') || getenv("GZIP") || getenv("PIGZ") || !available())
        return fallback(argv,name);
    unsigned op=!strcmp(argv[1],"-c") ? 1 : 2;
    int fd=argc==3 ? open(argv[2],O_RDONLY) : STDIN_FILENO;
    if(fd<0) { perror(argv[2]); return 1; }
    if(isatty(fd) || (op==1 && isatty(STDOUT_FILENO))) return fallback(argv,name);
    return stream(fd,op);
}
