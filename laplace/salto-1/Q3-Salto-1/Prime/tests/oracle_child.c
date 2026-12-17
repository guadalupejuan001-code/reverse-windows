// Native oracle: runs one x86-64 user instruction at the guest's own addresses
// on this host's processor, single-stepped (TF), and reports the state after.
// No libc: nothing of its own may sit where guest pages go. Linked at
// 0x6fff00000000; every other mapping (stack, vdso) is removed at start.
#define _GNU_SOURCE
#include <stddef.h>
#include <stdint.h>
#include <signal.h>
#include <ucontext.h>
#include <asm/prctl.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include "oracle_shared.h"

static long sys(long n, long a, long b, long c, long d, long e, long f) {
  long r;
  register long r10 __asm__("r10") = d;
  register long r8 __asm__("r8") = e;
  register long r9 __asm__("r9") = f;
  __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
  return r;
}
static void copy(void* d, const void* s, unsigned long n) {
  unsigned char* dd = d; const unsigned char* ss = s;
  while (n--) *dd++ = *ss++;
}

static struct oracle_shared* sh;
static uint64_t mapped[ORACLE_MAX_PAGES];
static unsigned nmapped;
static int running;
static unsigned char altstack[65536] __attribute__((aligned(16)));

// Kernel sigaction for rt_sigaction (no libc).
struct ksigaction { void (*handler)(int, siginfo_t*, void*); unsigned long flags; void (*restorer)(void); uint64_t mask; };
extern void oracle_restorer(void);
__asm__(".text\n.globl oracle_restorer\noracle_restorer:\n mov $15, %eax\n syscall\n");

static void unmap_all(void) {
  for (unsigned i = 0; i < nmapped; ++i) sys(SYS_munmap, (long)mapped[i], 4096, 0, 0, 0, 0);
  nmapped = 0;
}

static void wait_request(void) {
  char b;
  for (;;) {
    const long r = sys(SYS_read, ORACLE_REQ_FD, (long)&b, 1, 0, 0, 0);
    if (r == 1) return;
    if (r != -4) sys(SYS_exit_group, 0, 0, 0, 0, 0, 0);  // the probe is gone (EOF or error, not EINTR)
  }
}
static void answer(void) {
  char b = 1;
  sys(SYS_write, ORACLE_RESP_FD, (long)&b, 1, 0, 0, 0);
}

static const int order[16] = {REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI,
                              REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15};

static void handler(int sig, siginfo_t* info, void* raw) {
  ucontext_t* uc = raw;
  greg_t* gr = uc->uc_mcontext.gregs;
  unsigned char* fp = (unsigned char*)uc->uc_mcontext.fpregs;
  if (running) {
    running = 0;
    sh->signo = sig; sh->sicode = info->si_code; sh->fault_addr = (uint64_t)info->si_addr;
    sh->trapno = (uint64_t)gr[REG_TRAPNO]; sh->err = (uint64_t)gr[REG_ERR];
    for (int i = 0; i < 16; ++i) sh->out_gpr[i] = (uint64_t)gr[order[i]];
    sh->out_rip = (uint64_t)gr[REG_RIP];
    sh->out_rflags = (uint64_t)gr[REG_EFL];
    copy(sh->out_fx, fp, 512);
    if (sig == SIGTRAP && info->si_code == TRAP_TRACE) sh->kind = ORACLE_DONE;
    else if (sig == SIGSEGV && info->si_code == SEGV_MAPERR) sh->kind = ORACLE_NEED_PAGE;
    else sh->kind = ORACLE_SIGNAL;
    for (unsigned i = 0; i < nmapped; ++i) copy(sh->page_out[i], (void*)mapped[i], 4096);
    answer();
  }
  for (;;) {
    wait_request();
    unmap_all();
    int ok = 1;
    for (unsigned i = 0; i < sh->npages && i < ORACLE_MAX_PAGES; ++i) {
      long r = sys(SYS_mmap, (long)sh->page_addr[i], 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
      if (r != (long)sh->page_addr[i]) {
        if (r > 0 && r != (long)sh->page_addr[i]) sys(SYS_munmap, r, 4096, 0, 0, 0, 0);
        ok = 0; break;
      }
      mapped[nmapped++] = sh->page_addr[i];
      copy((void*)sh->page_addr[i], sh->page_in[i], 4096);
    }
    if (!ok) { unmap_all(); sh->kind = ORACLE_CONFLICT; answer(); continue; }
    sys(SYS_arch_prctl, ARCH_SET_FS, (long)sh->fs_base, 0, 0, 0, 0);
    sys(SYS_arch_prctl, ARCH_SET_GS, (long)sh->gs_base, 0, 0, 0, 0);
    for (int i = 0; i < 16; ++i) gr[order[i]] = (greg_t)sh->gpr[i];
    gr[REG_RIP] = (greg_t)sh->rip;
    gr[REG_EFL] = (greg_t)((sh->rflags & 0xcd5ULL) | 0x202ULL | 0x100ULL);  // arithmetic, DF; IF; TF
    copy(fp, sh->fx, 512);
    // XSAVE frame: the header's XSTATE_BV must name x87 and SSE to load them.
    uint64_t* xstate_bv = (uint64_t*)(fp + 512);
    *xstate_bv |= 3;
    running = 1;
    return;  // sigreturn loads the guest state; TF traps after one instruction
  }
}

static void drop_foreign_mappings(void) {
  // /proc/self/maps: remove everything outside 0x6ff000000000..0x700000000000.
  static char buf[16384];
  long fd = sys(SYS_open, (long)"/proc/self/maps", 0, 0, 0, 0, 0);
  long n = 0, r;
  while (fd >= 0 && (r = sys(SYS_read, fd, (long)buf + n, (long)sizeof(buf) - 1 - n, 0, 0, 0)) > 0) n += r;
  if (fd >= 0) sys(SYS_close, fd, 0, 0, 0, 0, 0);
  buf[n] = 0;
  char* p = buf;
  while (*p) {
    uint64_t lo = 0, hi = 0;
    while (*p && *p != '-') { lo = lo * 16 + (uint64_t)(*p <= '9' ? *p - '0' : (*p | 32) - 'a' + 10); ++p; }
    if (*p) ++p;
    while (*p && *p != ' ') { hi = hi * 16 + (uint64_t)(*p <= '9' ? *p - '0' : (*p | 32) - 'a' + 10); ++p; }
    while (*p && *p != '\n') ++p;
    if (*p) ++p;
    if (hi <= 0x800000000000ULL && (lo < 0x6ff000000000ULL || lo >= 0x700000000000ULL))
      sys(SYS_munmap, (long)lo, (long)(hi - lo), 0, 0, 0, 0);
  }
}

void oracle_main(void) {
  sh = (struct oracle_shared*)sys(SYS_mmap, (long)ORACLE_SHARED_ADDRESS, (long)sizeof(struct oracle_shared),
                                  PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, ORACLE_SHM_FD, 0);
  if ((uint64_t)sh != ORACLE_SHARED_ADDRESS) sys(SYS_exit_group, 3, 0, 0, 0, 0, 0);
  stack_t ss = {.ss_sp = altstack, .ss_size = sizeof altstack, .ss_flags = 0};
  sys(SYS_sigaltstack, (long)&ss, 0, 0, 0, 0, 0);
  struct ksigaction sa = {handler, SA_SIGINFO | SA_ONSTACK | SA_NODEFER | 0x04000000 /*SA_RESTORER*/, oracle_restorer, 0};
  for (int s = 1; s < 32; ++s)
    if (s != SIGKILL && s != SIGSTOP) sys(SYS_rt_sigaction, s, (long)&sa, 0, 8, 0, 0);
  sh->kind = ORACLE_READY;
  answer();
  // From here on only the alternate stack is used: the first trap enters the loop.
  drop_foreign_mappings();
  __asm__ volatile("int3");
  for (;;) {}
}

__asm__(".text\n.globl _start\n_start:\n lea altstack+65536(%rip), %rsp\n call oracle_main\n");
