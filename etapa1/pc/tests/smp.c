/* Disposable x64 EFI guest. All communication is guest RAM, APIC and COM1.
   The only outputs are a serial marker and a request for ACPI S5. */
#define RESET_PROBE
#define efi_main unused_reset_probe
#include "acpi.c"
#undef efi_main
#include "answers.h"

#define WORD(a) (*(volatile u32 *)(u64)(a))
#define QWORD(a) (*(volatile u64 *)(u64)(a))
#define READY WORD(0x7200)
#define DONE WORD(0x7240)
#define RESULT(i) WORD(0x7300+(i)*64)
extern const u8 trampoline[],trampoline_end[];
__asm__(
    ".p2align 4\ntrampoline:\n.code16\n"
    "cli\nxorw %ax,%ax\nmovw %ax,%ds\nlgdt 0x7000\n"
    "movl %cr4,%eax\norl $0x20,%eax\nmovl %eax,%cr4\n"
    "movl 0x7040,%eax\nmovl %eax,%cr3\n"
    "movl $0xc0000080,%ecx\nrdmsr\norl $0x100,%eax\nwrmsr\n"
    "movl %cr0,%eax\norl $0x80000001,%eax\nmovl %eax,%cr0\n"
    "ljmpl $8,$(0x8000+ap_long-trampoline)\n"
    ".code64\nap_long:\nmovw $16,%ax\nmovw %ax,%ss\nmovw %ax,%ds\n"
    "movl $0xfee00020,%eax\nmovl (%rax),%ecx\nshrl $24,%ecx\n"
    "movl %ecx,%edx\nshll $12,%edx\nmovl $0x80000,%esp\nsubl %edx,%esp\n"
    "subq $32,%rsp\ncall *0x7048\ncli\nhlt\ntrampoline_end:\n");

static __attribute__((noinline)) void compute(u32 id){
    __asm__ volatile("lock incl %0":"+m"(READY)::"cc","memory");
    while(READY!=16)__asm__ volatile("pause":::"memory");
    u32 x=id,count=ROUNDS;
#ifdef RAM_PROBE
    volatile u32 *cell=(volatile u32*)(0x30000ULL+id*4096ULL);
    *cell=x;
    __asm__ volatile("1: movl (%2),%0; imull $1103515245,%0,%0; addl $12345,%0;"
                     "xorl $0x45d9f3b,%0; movl %0,(%2); decl %1; jnz 1b"
                     :"=&r"(x),"+&r"(count):"r"(cell):"cc","memory");
    if(*cell!=x)stop("BAD_STORE");
#else
    __asm__ volatile("1: imull $1664525,%0,%0; addl $1013904223,%0; rorl $9,%0; decl %1; jnz 1b"
                     :"+&r"(x),"+r"(count)::"cc");
#endif
    RESULT(id)=x;
    __asm__ volatile("lock incl %0":"+m"(DONE)::"cc","memory");
}
static __attribute__((noreturn)) void ap_main(u32 id){
    compute(id);
    for(;;)__asm__ volatile("cli; hlt");
}
u64 efi_main(void* image,void** st){
    void **bs=st[12];
    u64 bytes=sizeof(map),key=0,desc=0,cr3;u32 ver=0;
    typedef u64 (*memory_map)(u64*,void*,u64*,u64*,u32*);
    typedef u64 (*exit_boot)(void*,u64);
    if(((memory_map)bs[7])(&bytes,map,&key,&desc,&ver)||((exit_boot)bs[29])(image,key))
        stop("BAD_EBS");
    __asm__ volatile("cli;movq %%cr3,%0":"=r"(cr3));
    if(cr3>>32||trampoline_end-trampoline>4096)stop("BAD_AP_BOOT");
    out8(0x21,255);out8(0xa1,255);
    WORD(0x7000)=23;WORD(0x7002)=0x7010;QWORD(0x7010)=0;
    QWORD(0x7018)=0x00af9a000000ffffULL;QWORD(0x7020)=0x00cf92000000ffffULL;
    WORD(0x7040)=cr3;QWORD(0x7048)=(u64)&ap_main;
    for(u64 i=0;i<(u64)(trampoline_end-trampoline);i++)((volatile u8*)0x8000)[i]=trampoline[i];
    READY=0;DONE=0;
    for(unsigned i=0;i<16;i++)RESULT(i)=0;
    serial("PC_SMP_START ");
    WORD(0xfee000f0)=0x1ff;
    WORD(0xfee00300)=0x000c0608;
    compute(0);
    while(DONE!=16)__asm__ volatile("pause":::"memory");
    for(unsigned i=0;i<16;i++)if(RESULT(i)!=expected[i])stop("BAD_ARITHMETIC");
    serial("PC_SMP_OK");
    out16(0x604,0x3400);
    stop("BAD_SHUTDOWN");
}
