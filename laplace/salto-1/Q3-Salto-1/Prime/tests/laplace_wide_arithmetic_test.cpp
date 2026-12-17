#include "laplace_crypto_probe.hpp"
#include "mundo_x/laplace/product.hpp"
#include "mundo_x/laplace/word_carry.hpp"

#include <iostream>
#include <random>

using namespace reverse_windows::laplace_probe;

int main() {
    std::mt19937_64 random(0x4c61706c616365ULL);
    constexpr std::uint64_t edge[]{0,1,2,0xffffffffULL,0x100000000ULL,
                                   0x7fffffffffffffffULL,0x8000000000000000ULL,UINT64_MAX};
    for (unsigned i = 0; i < 100064; ++i) {
        const auto x = i < 64 ? edge[i % 8] : random();
        const auto y = i < 64 ? edge[i / 8] : random();
        const auto wide = mundo_x::laplace::resolve_product(x, y);
        // Shift-and-add oracle uses only 64-bit additions and shifts.
        std::uint64_t high = 0, low = 0;
        for (unsigned bit = 0; bit < 64; ++bit) {
            if (((y >> bit) & 1) == 0) continue;
            const auto add = x << bit;
            low += add;
            high += (bit ? x >> (64 - bit) : 0) + (low < add);
        }
        require(wide.low == low && wide.high == high, "Laplace full product");
        for (unsigned bits : {8,16,32,64}) {
            const auto mask = mundo_x::laplace::low_mask(bits);
            for (bool carry : {false,true}) {
                const auto a = x & mask, b = y & mask;
                const auto plus = mundo_x::laplace::resolve_word_carry<false>(x,y,carry,bits);
                const auto minus = mundo_x::laplace::resolve_word_carry<true>(x,y,carry,bits);
                require(plus.value == ((a+b+carry)&mask) &&
                        plus.carry == (a > mask-b || (carry && a == mask-b)), "add with carry");
                require(minus.value == ((a-b-carry)&mask) &&
                        minus.carry == (a < b || (carry && a == b)), "subtract with borrow");
            }
        }
    }

    // Check each result word and both final scratch registers against an
    // independent base-2^32 recurrence, including maximal carries/borrows.
    for (unsigned trial = 0; trial < 1024; ++trial) {
        const unsigned length = 1 + random() % 256;
        std::vector<std::uint32_t> a(length), mod(length);
        const std::uint32_t q = trial % 4 ? std::uint32_t(random()) : UINT32_MAX;
        const std::uint32_t carry = trial % 4 ? std::uint32_t(random()) : UINT32_MAX;
        const std::uint32_t borrow = trial & 1;
        for (unsigned i = 0; i < length; ++i) {
            a[i] = trial % 4 ? std::uint32_t(random()) : 0;
            mod[i] = trial % 4 ? std::uint32_t(random()) : UINT32_MAX;
        }
        auto expected = a;
        std::uint64_t next_carry = carry, next_borrow = borrow, low = 0, difference = 0;
        for (unsigned i = 0; i < length; ++i) {
            const std::uint64_t product = std::uint64_t(q) * mod[i] + next_carry;
            next_carry = product >> 32;
            low = std::uint32_t(product);
            const auto debit = low + next_borrow;
            next_borrow = expected[i] < debit;
            difference = std::uint64_t(expected[i]) - debit;
            expected[i] = std::uint32_t(difference);
        }
        const auto row = mundo_x::laplace::resolve_mulsub32(a.data(), mod.data(), length, q, {carry, borrow});
        require(a == expected && row.chains.carry == next_carry && row.chains.borrow == next_borrow &&
                row.low == low && row.difference == difference, "Laplace row differs from base-2^32 oracle");
    }

    auto native = guest(), composed = guest();
    native->cpu.set_law_composer(false);
    auto& l = composed->cpu;
    auto& n = native->cpu;
    for (unsigned i = 0; i < 1024; ++i) {
        l.set_law_composer(i % 2 == 0);
        l.set_laplace_rsa_only(i % 2 != 0);
        for (unsigned r = 0; r < 16; ++r) l.regs[r] = n.regs[r] = random();
        l.eflags = n.eflags = 2 | (random() & 0x8d5);
        auto compare = [&](std::initializer_list<std::uint8_t> bytes) {
            instruction(l,bytes);
            instruction(n,bytes);
            require(l.regs == n.regs && l.eflags == n.eflags && l.eip == n.eip &&
                    l.instructions == n.instructions && l.cr2 == n.cr2 && !l.fault && !n.fault,
                    "architectural difference");
        };
        compare({0x48,0xf7,0xe3}); // MUL RBX.
        compare({0x48,0x11,0xda}); // ADC RDX,RBX.
        compare({0x48,0x19,0xc3}); // SBB RBX,RAX.
        compare({0x48,0x0f,0xaf,0xc1}); // IMUL RAX,RCX.
        compare({0xc4,0xe2,0xfb,0xf6,0xd9}); // MULX RBX,RAX,RCX.
        compare({0x66,0x48,0x0f,0x38,0xf6,0xc1}); // ADCX RAX,RCX.
        compare({0xf3,0x48,0x0f,0x38,0xf6,0xd9}); // ADOX RBX,RCX.
    }
    require(l.laplace_products() == 3072 && l.laplace_carry_words() == 4096 &&
            !n.laplace_products() && !n.laplace_carry_words(), "execution accounting");
    std::cout << "LAPLACE_WIDE_ARITHMETIC_PASS products=100064 carry_cases=1601024 cpu_steps=7168 mulsub_rows=1024\n";
}
