/* Standalone x64 EFI application used only with tests/board.cpp.
   No OS, OS headers, guest agent, firmware back door or host write service. */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef u64 (*call)(void*,...);
static void log_line(void **st, const char *s) {
    u16 wide[80];
    unsigned n=0;
    while (*s && n<77) {
        u8 c=*s++;
        __asm__ volatile("outb %0,%w1"::"a"(c),"d"(0x3f8));
        wide[n++]=c;
    }
    wide[n++]=13;wide[n++]=10;wide[n]=0;
    void **out=st[8];
    ((call)out[1])(out,wide);
}
#ifdef INSTALL
#include "sectors.h"
static u8 scratch[512] __attribute__((aligned(16)));
static u8 blockio[]={0x21,0x5b,0x4e,0x96,0x59,0x64,0xd2,0x11,0x8e,0x39,0,0xa0,0xc9,0x69,0x72,0x3b};
static const u8 marker[512]="PRIME-TEST-ONLY-b899b02e-15dc-4b72-9c7c-f918af32e1e7";
static const char *write_test(void **st){
    void **bs=st[12], **handles=0;
    u64 n=0;
    if (((call)bs[3+36])((void*)2,blockio,0ULL,&n,&handles)) return "NO_BLOCKIO";
    for (u64 i=0;i<n;i++) {
        void **dev=0;
        if (((call)bs[3+16])(handles[i],blockio,&dev)) continue;
        u8 *media=dev[1];
        if (!media || media[4] || !media[5] || media[6] || media[7] ||
            *(u32*)(media+12)!=512 || *(u64*)(media+24)!=3906249999ULL) continue;
        u64 id=*(u32*)media;
        if (((call)dev[3])(dev,id,0ULL,512ULL,scratch)) continue;
        for (unsigned j=0;j<512;j++) if(scratch[j]!=marker[j]) return "NO_TEST_CONSENT";
        for(unsigned k=0;k<sizeof(parts)/sizeof(parts[0]);k++) {
            if (((call)dev[4])(dev,id,parts[k].lba,parts[k].size,parts[k].data)) return "WRITE_FAILED";
        }
        if (((call)dev[5])(dev)) return "FLUSH_FAILED";
#ifdef VENDOR
        void **rt=st[11];
        u8 global[]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,0xaa,0x0d,0,0xe0,0x98,3,0x2b,0x8c};
        u16 entry[]={'B','o','o','t','0','0','4','2',0};
        u16 order[]={'B','o','o','t','O','r','d','e','r',0};
        u16 ids[]={0x99,0x42};
        if (((call)rt[3+8])(entry,global,7ULL,(u64)sizeof(option),option)) return "ENTRY_FAILED";
        if (((call)rt[3+8])(order,global,7ULL,(u64)sizeof(ids),ids)) return "ORDER_FAILED";
        log_line(st,"PC_NVRAM_OK ");
#endif
        return "PC_INSTALL_OK";
    }
    return "NO_NVME";
}
#endif
u64 efi_main(void *image,void **st) {
    (void)image;
#ifdef INSTALL
    log_line(st,"PC_USB_OK ");
    log_line(st,write_test(st));
#elif defined(SECOND)
    log_line(st,"PC_COLD_BOOT_OK");
#else
    log_line(st,"PC_MEDIA_OK");
#endif
    return 0;
}
