#include "laplace_crypto_probe.hpp"
#include "mundo_x/laplace/product.hpp"
#include "x86_wide_integer.hpp"
#include <array>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>

using namespace reverse_windows::laplace_probe;
using U64 = std::uint64_t;
using Clock = std::chrono::steady_clock;
struct Input { U64 x, y; };
struct Result { U64 high{}, low{}; };
constexpr unsigned count = 512, repeats = 1024, unroll = 256;
using Inputs = std::array<Input, count>;

template<bool joint>
__attribute__((noinline)) Result products(const Inputs& inputs, mundo_x::InfiniteCryptoRegister& reg, U64 salt) {
    Result sum;
    for (unsigned r = 0; r < repeats; ++r) {
        for (const auto& p : inputs) {
            const auto x = p.x + salt + r;
            if constexpr (joint) {
                const auto v = mundo_x::laplace::resolve_product(reg, x, p.y);
                sum.high += v.high;
                sum.low ^= v.low;
            } else {
                const auto v = cosmic_pc::wide_integer::multiply(x, p.y);
                sum.high += v.high;
                sum.low ^= v.low;
            }
        }
    }
    return sum;
}

Result guest_products(Cpu& c, const Inputs& inputs, U64 salt) {
    Result sum;
    const auto start = c.instructions;
    for (const auto& p : inputs) {
        c.eip = entry;
        c.regs[Cpu::EDX] = p.x + salt;
        c.regs[Cpu::ECX] = p.y | 1;
        for (unsigned i = 0; i < unroll; ++i) {
            if (c.step() != StepResult::Executed) throw std::runtime_error("MULX failed");
        }
        require(c.eip == entry + 5 * unroll, "instruction pointer");
        sum.high += c.regs[Cpu::EBX];
        sum.low ^= c.regs[Cpu::EDX];
    }
    require(c.instructions - start == count * unroll && !c.fault, "retired MULX");
    return sum;
}

template<class Func>
double time_call(Func&& func, Result& result, unsigned operations) {
    const auto begin = Clock::now();
    result = func();
    const auto end = Clock::now();
    return std::chrono::duration<double, std::nano>(end - begin).count() / operations;
}

int main() {
    Inputs inputs{};
    std::mt19937_64 random(0x4c61706c616365ULL);
    for (auto& v : inputs) v = {random(), random()};
    auto reg = mundo_x::make_crypto_register(mundo_x::InfiniteCore::Limits{});
    for (const auto& p : inputs) {
        auto a = mundo_x::laplace::resolve_product(reg, p.x, p.y);
        auto b = cosmic_pc::wide_integer::multiply(p.x, p.y);
        require(a.high == b.high && a.low == b.low, "product");
    }
    auto direct = guest(), joint = guest();
    direct->cpu.set_law_composer(false);
    const std::array<std::uint8_t,5> mulx{0xc4,0xe2,0xeb,0xf6,0xd9}; // MULX RBX,RDX,RCX
    for (auto* m : {direct.get(),joint.get()})
        for (unsigned i = 0; i < unroll; ++i)
            m->cpu.memory.write_block(entry + i * mulx.size(), mulx.data(), mulx.size());

    std::cout << "sample,scope,products,normal_ns_per_product,infinitecore_ns_per_product,normal_counter,infinitecore_counter,check_high,check_low\n";
    for (int sample = -2; sample < 21; ++sample) {
        const auto salt = random();
        for (bool guest_run : {false, true}) {
            const auto operations = count * (guest_run ? unroll : repeats);
            Result result[2];
            double times[2]{};
            U64 counters[2]{};
            for (unsigned turn = 0; turn < 2; ++turn) {
                const unsigned route = (unsigned(sample) + turn) & 1;
                auto& cpu = (route ? joint : direct)->cpu;
                const auto before = cpu.laplace_products();
                times[route] = time_call([&] {
                    if (guest_run) return guest_products(cpu, inputs, salt);
                    return route ? products<true>(inputs, reg, salt) : products<false>(inputs, reg, salt);
                }, result[route], operations);
                counters[route] = cpu.laplace_products() - before;
            }
            require(result[0].high == result[1].high && result[0].low == result[1].low, "paired result");
            if (guest_run) require(!counters[0] && counters[1] == operations, "product routing");
            if (sample >= 0) std::cout << sample << ',' << (guest_run ? "guest_MULX" : "operator") << ',' << operations
                << ',' << std::fixed << std::setprecision(6) << times[0] << ',' << times[1]
                << ',' << counters[0] << ',' << counters[1] << ',' << result[0].high << ',' << result[0].low << '\n';
        }
    }
}
