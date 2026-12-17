// Shared memory between the probe (parent) and the native oracle (child).
// One guest instruction: the parent fills a request, the child runs the
// instruction on this host's processor at the same addresses and answers.
#pragma once
#include <stdint.h>

#define ORACLE_SHARED_ADDRESS 0x6ffe00000000ULL
#define ORACLE_MAX_PAGES 16
#define ORACLE_REQ_FD 4
#define ORACLE_RESP_FD 5
#define ORACLE_SHM_FD 3

enum oracle_kind {
  ORACLE_DONE = 0,        // single-step trap after one instruction
  ORACLE_NEED_PAGE = 1,   // SIGSEGV on an unmapped page: si_addr
  ORACLE_SIGNAL = 2,      // another signal (fault of the instruction)
  ORACLE_CONFLICT = 3,    // a guest page collides with the oracle's own memory
  ORACLE_READY = 4,       // the child is waiting for its first request
};

struct oracle_shared {
  // request
  uint64_t gpr[16];       // rax rcx rdx rbx rsp rbp rsi rdi r8..r15
  uint64_t rip, rflags, fs_base, gs_base;
  uint8_t fx[512] __attribute__((aligned(64)));
  uint32_t npages, pad0;
  uint64_t page_addr[ORACLE_MAX_PAGES];
  uint8_t page_in[ORACLE_MAX_PAGES][4096] __attribute__((aligned(4096)));
  // response
  int32_t kind, signo, sicode, pad1;
  uint64_t fault_addr, trapno, err;
  uint64_t out_gpr[16], out_rip, out_rflags;
  uint8_t out_fx[512] __attribute__((aligned(64)));
  uint8_t page_out[ORACLE_MAX_PAGES][4096] __attribute__((aligned(4096)));
};
