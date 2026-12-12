// Prueba de modo usuario dentro de Linux amd64. Se fija a cada CPU por turno.
#define _GNU_SOURCE
#include <cpuid.h>
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

static uint8_t page[4096] __attribute__((aligned(4096)));

// Se ejecuta exclusivamente en el invitado. Las direcciones del proceso y
// las físicas de la VM son distintas. Pedir un mapa disperso grande por sí
// solo no demuestra que el invitado escribiera por encima de los 4 GiB.
static int high_pages(void) {
    const size_t GiB=(size_t)1<<30;
    const size_t count=64, span=count*GiB;
    if (sysconf(_SC_PAGESIZE)!=4096) return 10;
    int fd=open("/proc/self/pagemap",O_RDONLY|O_CLOEXEC);
    if (fd<0) return 11;
    uint8_t *p=mmap(NULL,span,PROT_READ|PROT_WRITE,
                    MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE,-1,0);
    if(p==MAP_FAILED) { close(fd); return 12; }
    madvise(p,span,MADV_NOHUGEPAGE);
    int result=0;
    size_t high=0, max_gib=0;
    uint64_t pfns[64];
    for(size_t i=0;i<count;i++) {
        volatile uint8_t *q=p+i*GiB;
        if (q[0] || q[4095]) { result=13; goto done; }
        for(size_t j=0;j<4096;j++) q[j]=(uint8_t)(1+37*i+13*j);
    }
    for(size_t i=0;i<count;i++) {
        const volatile uint8_t *q=p+i*GiB;
        for(size_t j=0;j<4096;j++)
            if(q[j]!=(uint8_t)(1+37*i+13*j)) { result=14; goto done; }
        uint64_t entry=0;
        off_t offset=(off_t)((uintptr_t)q/4096*8);
        if(pread(fd,&entry,sizeof(entry),offset)!=sizeof(entry) || !(entry>>63)) {
            result=15; goto done;
        }
        pfns[i]=entry & ((UINT64_C(1)<<55)-1);
        if(!pfns[i]) { result=16; goto done; }
        for(size_t j=0;j<i;j++)
            if(pfns[j]==pfns[i]) { result=17; goto done; }
        size_t gib=pfns[i] >> 18;
        high+=gib>=4;
        if(gib>max_gib) max_gib=gib;
    }
    if(!high) result=18;
done:
    munmap(p,span);
    close(fd);
    if(!result)
        printf("TX_QRAM_PASS distinct_pages=%zu bytes=%zu above_4GiB=%zu highest_GiB_index=%zu\n",
               count,count*4096,high,max_gib);
    else printf("TX_QRAM_UNVERIFIED code=%d above_4GiB=%zu\n",result,high);
    return result;
}

int main(void) {
    unsigned sig,version,limit,reserved;
    __cpuid_count(0x4c505831u,0,sig,version,limit,reserved);
    if(sig!=0x4c505831u || version!=1 || limit!=65536) return 4;
    int memory=high_pages();
    if(memory) printf("TX_QRAM_STATUS %d\n",memory);
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof(allowed), &allowed) || CPU_COUNT(&allowed)!=16) return 1;
    unsigned total=0, mask=0;
    for(unsigned cpu=0;cpu<16;cpu++) {
        cpu_set_t one;
        CPU_ZERO(&one);
        CPU_SET(cpu, &one);
        if (sched_setaffinity(0, sizeof(one), &one)) return 2;
        unsigned actual=0;
        if(syscall(SYS_getcpu, &actual, NULL, NULL) || actual!=cpu) return 3;
        unsigned a,b,c,d;
        __cpuid_count(0x4c505831u,0,a,b,c,d);
        if(a!=0x4c505831u || b!=1 || c!=65536) return 4;
        for(unsigned period=1;period<=127;period=period*2+1) {
            memset(page,0xda,sizeof page);
            for(unsigned i=0;i<period;i++) page[i]=(uint8_t)(i*37+cpu);
            uint8_t *dst=page+period;
            const uint8_t *src=page;
            size_t n=sizeof(page)-period;
            __asm__ volatile("cld; rep movsb" : "+D"(dst),"+S"(src),"+c"(n) :: "memory","cc");
            if(n || src!=page+sizeof(page)-period || dst!=page+sizeof(page)) return 5;
            for(unsigned i=0;i<sizeof(page);i++)
                if(page[i]!=(uint8_t)((i%period)*37+cpu)) return 6;
            total+=sizeof(page)-period;
        }
        mask|=1u<<cpu;
    }
    printf("TX_VCPU_PASS mask=%04x periodic_bytes=%u\n",mask,total);
    return memory;
}
