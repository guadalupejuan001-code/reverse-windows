// The guest's LZMS decoder for the Laplace test: Laplace's own decoder
// compiled for the guest (ring 3, Windows x64 ABI, no C library). A bump heap
// that starts over at every call stands in for malloc.
#include <cstddef>
#include <cstdint>
#include <new>
static unsigned char* heap_next;
static constexpr std::uintptr_t kHeap = 0x600000, kHeapEnd = 0xe00000;
void* operator new(std::size_t n) { auto* p = heap_next; heap_next += (n + 15) & ~std::size_t(15); if ((std::uintptr_t)heap_next > kHeapEnd) for (;;) {} return p; }
void* operator new[](std::size_t n) { return operator new(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { return operator new(n); }
void operator delete(void*) noexcept {}
void operator delete(void*, std::size_t) noexcept {}
void operator delete[](void*) noexcept {}
void operator delete[](void*, std::size_t) noexcept {}
namespace std {
void __throw_length_error(const char*) { for (;;) {} }
void __throw_bad_alloc() { for (;;) {} }
void __throw_bad_array_new_length() { for (;;) {} }
}
#include "laplace_codecs.hpp"
extern "C" __attribute__((ms_abi, noinline, used)) long long lzms_decode(const unsigned char* in, unsigned long long in_size,
                                                                        unsigned char* out, unsigned long long out_size) {
  heap_next = (unsigned char*)kHeap;
  return laplace_codecs::lzms_decode(in, in_size, out, out_size) ? (long long)out_size : 0;
}
