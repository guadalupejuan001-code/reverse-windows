#include "ether_jit_cache_metadata_host.hpp"
#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace { bool fail_next_allocation = false; }
void* operator new(std::size_t bytes) {
    if (std::exchange(fail_next_allocation, false)) throw std::bad_alloc();
    if (auto* allocation = std::malloc(bytes ? bytes : 1)) return allocation;
    throw std::bad_alloc();
}
void operator delete(void* allocation) noexcept { std::free(allocation); }
void operator delete(void* allocation, std::size_t) noexcept { std::free(allocation); }

namespace {
using namespace cosmic_pc::ether_arm64;
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void family_closure_archiving() {
    namespace rt = cosmic_pc::retirement;
    using Scope = rt::NativeLawScope;
    const unsigned logic = unsigned(rt::Family::Logic);
    const unsigned registers = unsigned(rt::Family::Registers);
    constexpr std::uint64_t entry = 0x10000;
    namespace et = cosmic_pc::ether_arm64;
    et::Cache cache(1ull << 30);
    et::Cache::Entry slot;
    slot.rip = entry;
    const std::uint8_t plain[] = {0x31,0xc3, 0x89,0xd8, 0x90};
    const auto straight = et::decode_jit(plain, sizeof(plain), entry);
    const std::uint8_t body[] = {0x8b,0x06, 0x31,0xc3, 0x75,0xfa};
    const auto ram = et::decode_jit(body, sizeof(body), entry);
    require(ram.count == 3 && !ram.register_only && ram.target == entry, "memory closure fixture decode");
    cache.set_compose_laws(false);
    cache.remember_decoded(slot, straight);
    slot.decoded->committed_rounds = 2;
    cache.set_compose_laws(true);
    cache.remember_decoded(slot, straight);
    slot.decoded->committed_rounds = 3;
    cache.remember_decoded(slot, ram);
    slot.decoded->committed_rounds = 5;
    const std::uint8_t rejected_plan[] = {0x89,0xd8, 0x31,0xdb, 0x75,0xfa};
    cache.remember_decoded(slot, et::decode_jit(rejected_plan, sizeof(rejected_plan), entry));
    require(slot.decoded && !slot.decoded->plan && slot.decoded->law_scope == Scope::NoExit,
            "non-affine branch lost its actual plan rejection");
    slot.decoded->committed_rounds = 6;
    const std::uint8_t countdown[] = {0x31,0xc3, 0x89,0xd8, 0xff,0xc9, 0x75,0xf8};
    cache.remember_decoded(slot, et::decode_jit(countdown, sizeof(countdown), entry));
    require(slot.decoded && slot.decoded->plan && slot.decoded->law_scope == Scope::ResolvablePlan,
            "resolvable plan was recorded as statically rejected");
    slot.decoded->committed_rounds = 7;
    slot.decoded->closed_rounds = 2;
    slot.decoded.reset();
    const auto totals = cache.family_totals();
    const auto& rows = totals.native_law.unprojected;
    require(rows[0][unsigned(Scope::ComposerDisabled)] == 2 && rows[1][unsigned(Scope::ComposerDisabled)] == 4 &&
            rows[0][unsigned(Scope::NoSelfBackedge)] == 3 && rows[1][unsigned(Scope::NoSelfBackedge)] == 6 &&
            rows[0][unsigned(Scope::UsesMemory)] == 5 && rows[1][unsigned(Scope::UsesMemory)] == 5 &&
            rows[0][unsigned(Scope::NoExit)] == 6 && rows[1][unsigned(Scope::NoExit)] == 6 &&
            rows[0][unsigned(Scope::ResolvablePlan)] == 5 && rows[1][unsigned(Scope::ResolvablePlan)] == 5 &&
            totals.closed[logic] == 2 && totals.closed[registers] == 2 &&
            cache.family_totals().native_law.unprojected == rows,
            "closure reasons mixed projections, stale generation or static block shape");
}
void contracts() {
    static_assert(Cache::kWays == 4);
    Cache cache(Cache::kLogicalBytes);
    Frame frame;
    std::array<std::uint64_t, 16> registers{};
    frame.guest_regs = registers.data();
    Cache::Entry empty;
    require(empty.run_state_vector(frame, 32) == 0, "empty entry attempted a state-vector projection");
    std::array<std::uint8_t, Block::kMaxBytes> input{};
    input[0] = 0x8b; input[1] = 0xc1; input[2] = 0x8b; input[3] = 0xd0; input[4] = 0xf4;
    const auto positive = decode_jit(input.data(), input.size(), 0xa940, true, true);
    input[0] = 0x0f; input[1] = 0xa2;
    const auto negative64 = decode_jit(input.data(), input.size(), 0xa940, true, true);
    const auto negative32 = decode_jit(input.data(), input.size(), 0xa940, false, true);
    require(positive.can_translate() && !negative64.can_translate() && !negative32.can_translate(),
            "decoder fixture changed");
    auto found = cache.lookup(0xa940);
    require(found && found->pending && cache.allocated_sets() == 1 && cache.decoded_payloads() == 0,
            "a lookup eagerly materialized a decoded block");
    auto& entry = found->entry;
    auto* const stable_entry = &entry;
    const auto headers = cache.header_bytes();
    for (const auto& block : {negative64, negative32, negative64}) {
        entry.invalidate(0xa940);
        cache.remember_decoded(entry, block);
        entry.checked_bytes = Block::kMaxBytes;
        require(!entry.has_block() && !entry.code && entry.long_mode == block.long_mode &&
                cache.metadata_bytes() == headers && !cache.decoded_payloads(),
                "negative result owns a payload or lost its mode");
        require(entry.run_state_vector(frame, 32) == 0, "negative entry attempted a state-vector projection");
    }
    entry.invalidate(0xa940);
    fail_next_allocation = true;
    bool rejected = false;
    try { cache.remember_decoded(entry, positive); }
    catch (const std::bad_alloc&) { rejected = true; }
    fail_next_allocation = false;
    require(rejected && !entry.checked_bytes && !entry.has_block() && !entry.code &&
            cache.decoded_payloads() == 0 && cache.metadata_bytes() == headers,
            "failed allocation published validation or leaked its payload");
    cache.remember_decoded(entry, positive);
    require(entry.has_block() && cache.decoded_payloads() == 1 &&
            cache.metadata_bytes() == headers + sizeof(Cache::DecodedBlock), "positive payload accounting");
    const auto* const reusable = &entry.block();
    entry.invalidate(0xa940);
    fail_next_allocation = true;
    cache.remember_decoded(entry, positive);
    require(fail_next_allocation, "positive revalidation allocated another payload");
    fail_next_allocation = false;
    require(&entry == stable_entry && &entry.block() == reusable && cache.decoded_payloads() == 1,
            "entry or decoded storage moved during revalidation");

    constexpr std::array<std::uint32_t, 3> return_one{{0xd50324df, 0x52800020, 0xd65f03c0}};
    require(entry.code.build(cache.code_arena(), return_one.data(), return_one.size(), true),
            "code publication failed");
    auto* slot = cache.admission_slot(*found);
    require(slot && slot != stable_entry, "first admission failed");
    cache.admit(entry, *slot);
    require(cache.find_compiled(0xa940) == slot && slot->has_block() &&
            &slot->block() == reusable && !entry.has_block() && !entry.occupied && cache.decoded_payloads() == 1,
            "admission copied, leaked or lost its owned payload");
    slot->invalidate(0xa940);
    cache.remember_decoded(*slot, negative32);
    require(!slot->code && !slot->has_block() && !slot->long_mode && cache.decoded_payloads() == 0,
            "positive-to-negative invalidation retained executable or decoded state");
    cache.remember_decoded(*slot, positive);
    require(cache.decoded_payloads() == 1, "negative-to-positive revalidation failed");
    cache.clear();
    require(cache.allocated_sets() == 0 && cache.decoded_payloads() == 0 &&
            cache.metadata_bytes() == sizeof(Cache), "clear leaked payload accounting");
    for (unsigned i = 0; i < Cache::kSets; ++i) {
        const auto lookup = cache.lookup(0x100000 + i);
        require(bool(lookup), "negative population failed");
        cache.remember_decoded(lookup->entry, negative64);
    }
    require(cache.allocated_sets() == Cache::kSets && !cache.decoded_payloads() &&
            cache.metadata_bytes() < 16U * 1024 * 1024, "negative-only metadata exceeded its compact bound");
    cache.clear();
    require(!cache.decoded_payloads(), "negative reset changed payload counter");
    std::cout << "JIT_CACHE_LAZY_PASS host=" << jit_cache_test::host
              << " metadata_only=1 negative_modes=2 allocation_rollback=1 positive_reuse=1 stable_entries=1"
                 " move_admission=1 positive_to_negative=1 full_negative_sets=8192\n";
}
} // namespace
int main() {
    try { family_closure_archiving(); contracts(); }
    catch (const std::exception& error) { std::cerr << "JIT_CACHE_LAZY_FAIL " << error.what() << '\n'; return 1; }
}
