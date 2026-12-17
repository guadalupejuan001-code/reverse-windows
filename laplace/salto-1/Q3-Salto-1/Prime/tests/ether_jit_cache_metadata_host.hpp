#pragma once
// The allocator and decoder contain no host ARM instructions. Expose those
// declarations on Linux x86_64 for metadata tests only; never execute generated
// NativeCode on that host. Native execution is covered on actual AArch64.
#include <sys/mman.h>
#include <unistd.h>
#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>
#if !defined(__aarch64__)
#define MUNDO_X_ETHER_ARM64_BLOCKS 1
#endif
#include "x86_ether_arm64.hpp"

namespace jit_cache_test {
#if defined(__aarch64__)
inline constexpr const char* host = "aarch64";
#else
inline constexpr const char* host = "x86_64";
#endif
template<class Cache, class = void> struct Lazy : std::false_type {};
template<class Cache> struct Lazy<Cache, std::void_t<decltype(std::declval<const Cache&>().metadata_bytes())>>
    : std::true_type {};

template<class Cache> std::size_t metadata_bytes(const Cache& cache) {
    if constexpr (Lazy<Cache>::value) return cache.metadata_bytes();
    else return sizeof(Cache) + cache.allocated_sets() * sizeof(typename Cache::Set);
}
template<class Cache> std::size_t header_bytes(const Cache& cache) {
    if constexpr (Lazy<Cache>::value) return cache.header_bytes();
    else return metadata_bytes(cache);
}
template<class Cache> std::size_t payload_bytes(const Cache& cache) {
    if constexpr (Lazy<Cache>::value) return cache.decoded_payload_bytes();
    else return 0;
}
template<class Cache> std::size_t payload_count(const Cache& cache) {
    if constexpr (Lazy<Cache>::value) return cache.decoded_payloads();
    else return 0;
}
template<class Cache> void remember(Cache& cache, typename Cache::Entry& entry,
                                    const cosmic_pc::ether_arm64::Block& block) {
    if constexpr (Lazy<Cache>::value) cache.remember_decoded(entry, block);
    else {
        entry.block = block;
        entry.state_vector = cosmic_pc::ether_arm64::RegisterStateVector::build(block);
    }
}
} // namespace jit_cache_test
