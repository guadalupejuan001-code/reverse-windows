#include "sha256_lab.h"
uint64_t bench(uint64_t n) { return lab_sha256_prefix((const uint8_t*)0x800000, n); }
