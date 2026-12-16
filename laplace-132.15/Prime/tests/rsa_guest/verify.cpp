// Freestanding x86-64 workload for the Android diagnostic. Only public-key
// operations are performed. The entry point gets ordinary guest RAM pointers.
#include "x86_sha256_compress.hpp"

namespace {
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
constexpr unsigned limbs = 64, bytes = 4 * limbs;
using Integer = std::array<u32, limbs>;
extern "C" u64 subtract_row(u32* value, const u32* modulus, u32 quotient);

Integer import_be(const u8* data) {
    Integer value;
    for (unsigned i = 0; i < limbs; ++i) {
        const auto* p = data + bytes - (i + 1) * 4;
        value[i] = u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3];
    }
    return value;
}

// Schoolbook multiplication followed by base-2^32 long division. A normalized
// divisor makes the leading two dividend limbs an upper estimate of each digit.
Integer multiply_mod(const Integer& a, const Integer& b, const Integer& modulus) {
    std::array<u32, 2 * limbs + 1> product{};
    for (unsigned i = 0; i < limbs; ++i) {
        u64 carry = 0;
        for (unsigned j = 0; j < limbs; ++j) {
            u64 sum = u64(a[i]) * b[j] + product[i + j] + carry;
            product[i + j] = u32(sum);
            carry = sum >> 32;
        }
        product[i + limbs] = u32(carry);
    }
    for (int i = limbs; i >= 0; --i) {
        u32* window = product.data() + i;
        u64 leading = (u64(window[limbs]) << 32) | window[limbs - 1];
        u64 estimate = leading / modulus.back();
        if (!estimate) continue;
        u32 quotient = estimate > UINT32_MAX ? UINT32_MAX : u32(estimate);
        auto high = std::int64_t(window[limbs]) - std::int64_t(subtract_row(window, modulus.data(), quotient));
        while (high < 0) {
            u64 carry = 0;
            for (unsigned j = 0; j < limbs; ++j) {
                u64 sum = u64(window[j]) + modulus[j] + carry;
                window[j] = u32(sum);
                carry = sum >> 32;
            }
            high += std::int64_t(carry);
        }
        window[limbs] = u32(high);
    }
    Integer remainder;
    for (unsigned i = 0; i < limbs; ++i) remainder[i] = product[i];
    return remainder;
}

void hash_message(const u8* data, unsigned size, u8* output) {
    using namespace cosmic_pc::sha256_loop;
    State state{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    auto consume = [&](const u8* block) {
        Schedule schedule;
        auto transformed = compress_scalar(state, block, sha256_constants, schedule);
        for (unsigned i = 0; i < state.size(); ++i) state[i] += transformed[i];
    };
    const u64 bits = u64(size) * 8;
    while (size >= 64) {
        consume(data);
        data += 64;
        size -= 64;
    }
    u8 tail[128]{};
    for (unsigned i = 0; i < size; ++i) tail[i] = data[i];
    tail[size] = 0x80;
    unsigned end = size >= 56 ? 128 : 64;
    for (unsigned i = 0; i < 8; ++i) tail[end - 1 - i] = u8(bits >> (8*i));
    consume(tail);
    if (end == 128) consume(tail + 64);
    for (unsigned i = 0; i < 32; ++i) output[i] = u8(state[i / 4] >> (24 - (i % 4) * 8));
}
}

// Fixed RSASSA-PKCS1-v1_5 profile, RSA-2048, e=65537 and SHA-256.
extern "C" int verify(const u8* message, unsigned length, const u8* signature,
                      unsigned sig_length, const u8* modulus_be) {
    if (sig_length != bytes || !(modulus_be[0] & 0x80) || !(modulus_be[bytes-1] & 1)) return 0;
    unsigned i = 0;
    while (i < bytes && signature[i] == modulus_be[i]) ++i;
    if (i == bytes || signature[i] > modulus_be[i]) return 0;
    auto modulus = import_be(modulus_be);
    auto signature_int = import_be(signature);
    auto power = signature_int;
    for (unsigned bit = 0; bit < 16; ++bit) power = multiply_mod(power, power, modulus);
    power = multiply_mod(power, signature_int, modulus);
    constexpr u8 prefix[]{0x30,0x31,0x30,0x0d,0x06,0x09,0x60,0x86,0x48,0x01,
                          0x65,0x03,0x04,0x02,0x01,0x05,0x00,0x04,0x20};
    u8 expected[bytes]{};
    expected[1] = 1;
    constexpr unsigned separator = bytes - 32 - sizeof(prefix) - 1;
    for (unsigned j = 2; j < separator; ++j) expected[j] = 0xff;
    for (unsigned j = 0; j < sizeof(prefix); ++j) expected[separator + 1 + j] = prefix[j];
    hash_message(message, length, expected + bytes - 32);
    const auto encoded = import_be(expected);
    for (unsigned j = 0; j < limbs; ++j) {
        if (encoded[j] != power[j]) return 0;
    }
    return 1;
}
