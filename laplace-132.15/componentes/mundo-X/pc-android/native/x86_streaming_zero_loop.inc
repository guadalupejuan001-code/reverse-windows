inline unsigned Cpu::try_long_mode_fill_loop(unsigned step_budget, unsigned max_pages) {
  const auto& streaming_pattern = streaming_fill_signature_;
  const auto& fill_pattern = aligned_fill_signature_;
  constexpr unsigned steps_per_iteration = 11;
  constexpr auto page_bytes = MemoryFabric::kPageSize;
  const bool aligned_fill = aligned_fill_loop_candidate();
  const auto* sig = aligned_fill ? fill_pattern.data() : streaming_pattern.data();
  const auto sig_bytes = aligned_fill ? fill_pattern.size() : streaming_pattern.size();
  const auto countdown = aligned_fill ? R9 : EDX;
  const auto destination = regs[ECX];
  const auto remaining = regs[countdown];
  if (!can_cache_translations() || !(cr0 & 0x80000000U) || (dr7_ & 0xffU) || destination % 16)
    return 0;
  const auto granted = std::uint64_t(step_budget / steps_per_iteration);
  auto rounds = std::min({remaining, granted,
      (page_bytes - destination % page_bytes) / kStreamingFillIterationBytes});
  auto bytes = std::uint64_t(rounds) * kStreamingFillIterationBytes;
  if (rounds < 2 || destination > UINT64_MAX - bytes || !canonical(cursor_)) return 0;
  last_zero_fill_pages_ = 1;

  bool zero_stream = false;
  try {
    require_sse_state();
    const auto code = counted_loop_ram_address(CS, eip, sig_bytes, Access::Execute);
    if (!code || memory.intersects_quantum_bytes(*code, sig_bytes)) return 0;
    std::array<std::uint8_t, std::max(streaming_pattern.size(), fill_pattern.size())> current;
    memory.read_block(*code, current.data(), sig_bytes);
    std::array<unsigned, 8> sources{};
    bool uniform_source = true;
    if (!std::equal(sig, sig + sig_bytes, current.data())) {
      if (aligned_fill) return 0;
      constexpr std::array<unsigned, 8> operands{3, 7, 12, 17, 25, 30, 38, 43};
      for (unsigned i = 0; i < operands.size(); ++i) {
        auto& modrm = current[operands[i]];
        sources[i] = (modrm >> 3) & 7U;
        modrm &= 0xc7U;
        uniform_source &= sources[i] == sources.front();
      }
      if (!std::equal(sig, sig + sig_bytes, current.data())) return 0;
    }

    const auto target = counted_loop_ram_address(DS, destination, bytes, Access::Write);
    if (!target || memory.may_touch_page_tables(*target, bytes) ||
        (*target < *code + sig_bytes && *code < *target + bytes) ||
        memory.intersects_quantum_bytes(*target, bytes))
      return 0;
    const auto& operand = xmm[sources.front()];
    if (uniform_source && std::equal(operand.begin(), operand.begin() + 8, operand.begin() + 8)) {
      const auto word = little_endian_word(operand.data(), 8);
      zero_stream = !aligned_fill && !word;
      mundo_x::ether_next::repeat_ram_value(memory, *target, word, word ? 8U : 1U, bytes);
    } else {
      std::array<std::uint8_t, page_bytes> buffer;
      const auto vectors = uniform_source ? 1U : unsigned(sources.size());
      for (unsigned i = 0; i < vectors; ++i) {
        const auto& source = xmm[sources[i]];
        std::copy(source.begin(), source.end(), buffer.begin() + i * source.size());
      }
      mundo_x::ether_next::repeat_byte_prefix(buffer.data(), vectors * operand.size(), bytes);
      memory.write_block(*target, buffer.data(), bytes);
    }
    if (bytes < page_bytes && *target % page_bytes + bytes == page_bytes)
      memory.compact_exact_repeating_page(*target);

    // Zeroing by region (Laplace 10, the second chain). The pages that follow
    // obey the law just established: the same loop, whose bytes were read and
    // compared above, storing the same zero. Each further page still gets its
    // own translation and its own guards against page tables, the loop's own
    // code and coherent cells, in the order the loop reaches them, and the
    // region ends before the first page that fails one. What is not repeated
    // per page is recognising the loop again. The memory receives each
    // physically contiguous run as one rule, not as pages of bytes.
    if (zero_stream && max_pages > 1 && (destination + bytes) % page_bytes == 0) {
      constexpr std::uint64_t page_rounds = page_bytes / kStreamingFillIterationBytes;
      // Pages of the current run are counted only once the memory holds them.
      std::uint64_t run = 0, run_pages = 0;
      const auto publish = [&] {
        if (!run_pages) return;
        const auto pages = std::exchange(run_pages, 0);
        memory.fill(run, 0, pages * page_bytes);
        rounds += pages * page_rounds;
        bytes += pages * page_bytes;
        last_zero_fill_pages_ += unsigned(pages);
      };
      // A large page maps many pages by one entry. Within it the next page
      // follows the previous one in physical memory, under the same
      // permissions and the same accessed and dirty bits, so the page walk
      // is made once for the mapping and not once per page.
      unsigned mapping_left = 0;   // bytes the current mapping still covers after the latest page
      std::uint64_t latest = 0;    // physical address of the latest page
      const auto reach = [&](std::uint64_t offset) -> std::optional<std::uint64_t> {
        std::uint64_t physical;
        if (mapping_left >= page_bytes) {
          physical = latest + page_bytes;
          mapping_left -= page_bytes;
        } else {
          const auto linear = segment_linear(DS, offset, page_bytes, Access::Write);
          unsigned left = 0;
          physical = translate(linear, Access::Write, nullptr, true, &left);
          if (physical == UINT64_MAX || left < page_bytes) return std::nullopt;
          mapping_left = left - page_bytes;
        }
        if (!bulk_memory_range(physical, page_bytes)) return std::nullopt;
        latest = physical;
        return physical;
      };
      try {
        while (last_zero_fill_pages_ + run_pages < max_pages) {
          const auto ahead = run_pages * page_rounds;
          const auto next = destination + bytes + run_pages * page_bytes;
          if (remaining - rounds - ahead < page_rounds || granted - rounds - ahead < page_rounds ||
              next > UINT64_MAX - page_bytes) break;
          const auto page = reach(next);
          if (!page || memory.may_touch_page_tables(*page, page_bytes) ||
              (*page < *code + sig_bytes && *code < *page + page_bytes) ||
              memory.intersects_quantum_bytes(*page, page_bytes))
            break;
          if (run_pages && *page != run + run_pages * page_bytes) publish();
          if (!run_pages) run = *page;
          ++run_pages;
        }
        publish();
      } catch (const std::exception&) {
        // A run the memory did not take was not counted: the region ends before it.
      }
    }
  } catch (const std::exception&) {
    return 0;
  }

  regs[ECX] = destination + bytes;
  regs[countdown] = alu(5, remaining - rounds + 1, 1, 8);
  set_flag(CF, false); // The bounded ADD to RCX cannot carry, and DEC preserves CF.
  ip_written_ = remaining != rounds;
  if (!ip_written_) eip = cursor_;
  const auto steps = unsigned(rounds) * steps_per_iteration;
  retire_guest_work(steps);
  batch_families_.note(RetireFamily::Simd, 8 * rounds);
  batch_families_.note(RetireFamily::Arithmetic, 2 * rounds);
  batch_families_.note(RetireFamily::Control, rounds);
  if (aligned_fill) aligned_fill_loop_steps_ += steps;
  else if (zero_stream) streaming_zero_loop_steps_ += steps;
  else streaming_pattern_fill_bytes_ += bytes;
  return steps;
}
