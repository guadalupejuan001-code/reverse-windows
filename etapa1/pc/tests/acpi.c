/* Standalone EFI x64 validation of the public PC interface after ExitBootServices.
   No files, disk writes, external interrupts or OS code required from the host. */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
static inline void out8(u16 p,u8 v){__asm__ volatile("outb %0,%w1"::"a"(v),"d"(p):"memory");}
static inline void out16(u16 p,u16 v){__asm__ volatile("outw %0,%w1"::"a"(v),"d"(p):"memory");}
static inline u16 in16(u16 p){u16 b;__asm__ volatile("inw %w1,%0":"=a"(b):"d"(p):"memory");return b;}
static void serial(const char* p){while(*p)out8(0x3f8,*p++);}
static void __attribute__((noreturn)) stop(const char* text){
    serial(text);
    for(;;)__asm__ volatile("cli; hlt");
}
static u64 get(const u8* b,unsigned n) {
    u64 v=0;while(n)v=(v<<8)+b[--n];return v;
}
static void valid(const u8* b,unsigned size){
    if(!b || size<36 || size>4096)stop("ACPI_SIZE");
    u8 sum=0;for(unsigned i=0;i<size;++i)sum+=b[i];
    if(sum) stop("ACPI_CHECKSUM");
}
static u8 map[32768] __attribute__((aligned(16)));
#ifndef RESET_PROBE
static volatile u32 *lapic,*io;
static u16 event,control;
static u64 idt[512] __attribute__((aligned(16)));
static struct __attribute__((packed)){u16 limit; u64 base;} idtr;
static void __attribute__((used,noreturn)) service(void){
    const u16 pending=in16(event);
    if(!(pending&256) || !(io[4]&0x4000))stop("BAD_SCI");
    out16(event,256);
    if(in16(event)&256)stop("BAD_W1C");
    lapic[0xb0/4]=0;
    if(!(io[4]&0x4000))stop("BAD_SUPPRESSION");
    io[0x40/4]=0x51;
    if(io[4]&0x4000)stop("BAD_EOI");
    serial("PC_POWER_OK");
    out16(control,0x3400);
    stop("AFTER_S5");
}
static void __attribute__((naked)) handler(void){
    __asm__ volatile("andq $-16, %rsp; subq $32, %rsp; call service; ud2");
}
#endif
u64 efi_main(void* image,void** st){
    const u8 *rsdp=0,*f=0,*m=0;
    const u8* cfg=st[14];
    for(u64 i=0;i<(u64)st[13];i++,cfg+=24) {
        if(get(cfg,8)==0x11d3e4f18868e871ULL && get(cfg+8,8)==0x81883cc7800022bcULL)
            rsdp=(const u8*)get(cfg+16,8);
    }
    valid(rsdp,36);
    const u8* x=(const u8*)get(rsdp+24,8);
    unsigned n=get(x+4,4);
    valid(x,n);
    for(unsigned i=36;i+8<=n;i+=8){
        const u8* entry=(const u8*)get(x+i,8);
        if(get(entry,4)==0x50434146) f=entry;
        if(get(entry,4)==0x43495041) m=entry;
    }
    if(!f||!m)stop("NO_ACPI");
    valid(f,get(f+4,4));valid(m,get(m+4,4));
    void **bs=st[12];
    u64 bytes=sizeof(map),key=0,desc=0;u32 ver=0;
    typedef u64 (*memory_map)(u64*,void*,u64*,u64*,u32*);
    typedef u64 (*exit_boot)(void*,u64);
    if(((memory_map)bs[7])(&bytes,map,&key,&desc,&ver) || ((exit_boot)bs[29])(image,key))stop("EXIT_FAILED");
    __asm__ volatile("cli");
#ifdef RESET_PROBE
    if(!(get(f+112,4)&1024) || get(f+116,4)!=0x01000801)stop("NO_RESET");
    out8(get(f+120,8),f[128]);
    stop("AFTER_RESET");
#else
    if(get(f+112,4)&16)stop("NO_PWR");
    event=get(f+56,4);control=get(f+64,4);
    unsigned gsi=get(f+46,2),cpus=0;
    lapic=(volatile u32*)get(m+36,4);
    for(unsigned i=44;i<get(m+4,4);i+=m[i+1]){
        if(m[i+1]<2)stop("MADT_SIZE");
        if(!m[i] && (m[i+4]&1))cpus++;
        if(m[i]==1)io=(volatile u32*)get(m+i+4,4);
        if(m[i]==2 && m[i+3]==gsi && get(m+i+8,2)==15)gsi=get(m+i+4,4);
    }
    if(cpus!=16||!io||gsi!=9||!(lapic[0x30/4]&(1U<<24)))stop("MADT_HW");
    const u64 p=(u64)handler;
    u16 cs;
    __asm__ volatile("mov %%cs,%0":"=r"(cs));
    idt[2*0x51]=(p&65535)|((u64)cs<<16)|0x8e0000000000ULL|((p&0xffff0000ULL)<<32);
    idt[2*0x51+1]=p>>32;
    idtr.limit=sizeof(idt)-1;idtr.base=(u64)idt;
    __asm__ volatile("lidt %0"::"m"(idtr):"memory");
    out8(0x21,255);out8(0xa1,255);
    lapic[0x80/4]=0;lapic[0xf0/4]=0x11ff;
    io[0]=0x11+2*gsi;io[4]=lapic[0x20/4];
    io[0]=0x10+2*gsi;io[4]=0xa051;
    out16(event+2,256);
    serial("PC_POWER_READY ");
    for(;;)__asm__ volatile("sti; hlt");
#endif
}
