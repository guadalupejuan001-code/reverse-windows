// Prueba de modo usuario dentro de Linux amd64. Se fija a cada CPU por turno.
#define _GNU_SOURCE
#include <cpuid.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

static uint8_t page[4096] __attribute__((aligned(4096)));
int main(void) {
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
    return 0;
}
