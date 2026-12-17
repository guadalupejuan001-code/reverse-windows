// Laplace 11: a composed law that reads and stores memory, made effective as regions.
//
// The plan states, in guest addresses, what the rounds it resolves leave in
// memory: regions filled with a pattern, regions copied, bytes read. Here the
// processor answers for its own memory. It admits only rounds whose every
// access is in ordinary RAM this processor may touch right now exactly as the
// instruction would, with no page fault, no accessed or dirty bit still to
// set, no device, no page table, no coherent cell and none of the loop's own
// bytes. It then gives each region to the memory through the calls the
// string operators and the zero regions already use, so a page that is whole
// goes as a rule or a shared page and not as bytes.
//
// Two guest addresses can be one physical byte. The plan keeps its regions
// apart in guest addresses; before anything is written they are kept apart
// again in physical addresses.

// One piece of guest memory inside a page, as a physical address, or nothing.
inline std::optional<std::uint64_t> Cpu::law_memory_piece(std::uint64_t address, unsigned bytes, bool store,
                                                          std::uint64_t code, unsigned code_bytes,
                                                          LawWalk* walk) noexcept {
  try {
    const auto access = store ? Access::Write : Access::Read;
    std::uint64_t physical;
    if (walk && walk->linear == address && walk->left >= bytes) {
      // Still inside the mapping the last piece was translated through: the
      // same entry, the same permissions, the same accessed and dirty bits.
      physical = walk->physical;
    } else {
      const auto linear = segment_linear(DS, address, bytes, access);
      unsigned left = 0;
      physical = translate(linear, access, nullptr, true, &left);
      if (physical == UINT64_MAX || left < bytes) return std::nullopt;
      if (walk) walk->left = left;
    }
    if (walk) {
      walk->left -= bytes;
      walk->linear = address + bytes;
      walk->physical = physical + bytes;
    }
    if (!bulk_memory_range(physical, bytes)) return std::nullopt;
    const auto bus = bus_address(physical);
    if (memory.intersects_quantum_bytes(bus, bytes)) return std::nullopt;
    if (store && (memory.may_touch_page_tables(bus, bytes) || (bus < code + code_bytes && code < bus + bytes)))
      return std::nullopt;
    return bus;
  } catch (const std::exception&) {
    return std::nullopt;  // not present, not permitted, not canonical: the instruction itself will say so
  }
}

inline bool Cpu::law_memory_load(std::uint64_t address, unsigned bits, std::uint64_t& value) noexcept {
  const unsigned bytes = bits / 8;
  if (!bytes || bytes > 8 || bytes > MemoryFabric::kPageSize - address % MemoryFabric::kPageSize) return false;
  const auto bus = law_memory_piece(address, bytes, false, 0, 0, nullptr);
  if (!bus) return false;
  try {
    std::array<std::uint8_t, 8> data{};
    memory.read_block(*bus, data.data(), bytes);
    value = little_endian_word(data.data(), bytes);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

// The order of the little-endian words does not change their modular sum. Each
// page contributes at the original byte positions, even when a word straddles
// two unrelated physical frames or QRAM rules.
inline bool Cpu::law_memory_sum_words(const mundo_x::laplace::Plan::Region& region,
                                       unsigned word_bytes, std::uint64_t& sum, bool& closed) noexcept {
  constexpr auto page = MemoryFabric::kPageSize;
  constexpr unsigned alignment_check = 1U << 18;  // CR0.AM and RFLAGS.AC
  if ((word_bytes != 4 && word_bytes != 8) || region.bytes % word_bytes ||
      (region.address % word_bytes && cpl() == 3 && (cr0 & alignment_check) && (eflags & alignment_check)))
    return false;
  std::array<std::uint8_t, page> data;
  std::uint64_t result = 0;
  closed = true;
  const auto end = region.address + region.bytes;
  try {
    for (auto at = region.address; at < end;) {
      const auto bytes = unsigned(std::min<std::uint64_t>(end - at, page - at % page));
      const auto bus = law_memory_piece(at, bytes, false, 0, 0, nullptr);
      if (!bus) return false;
      const auto pattern = memory.repeating_page_word(*bus - *bus % page);
      if (!pattern) {
        closed = false;
        memory.read_block(*bus, data.data(), bytes);
      }
      const auto phase = unsigned((at - region.address) % word_bytes);
      const auto first = phase ? std::min(bytes, word_bytes - phase) : 0;
      const auto words = (bytes - first) / word_bytes;
      const auto last = first + words * word_bytes;
      const auto byte_at = [&](unsigned i) {
        return pattern ? std::uint8_t(*pattern >> (8 * ((*bus + i) % 8))) : data[i];
      };
      for (unsigned i = 0; i < first; ++i)
        result += std::uint64_t(byte_at(i)) << (8 * (phase + i));
      for (unsigned i = last; i < bytes; ++i)
        result += std::uint64_t(byte_at(i)) << (8 * (i - last));
      if (pattern) {
        const auto shift = unsigned((*bus + first) % 8) * 8;
        const auto rotated = (*pattern >> shift) | (*pattern << ((64 - shift) % 64));
        if (word_bytes == 8) {
          result += rotated * words;
        } else {
          const auto low = std::uint32_t(rotated), high = std::uint32_t(rotated >> 32);
          result += (std::uint64_t(low) + high) * (words / 2) + (words % 2 ? low : 0);
        }
      } else {
        for (unsigned i = first; i < last; i += word_bytes)
          result += little_endian_word(data.data() + i, word_bytes);
      }
      at += bytes;
    }
  } catch (const std::exception&) {
    return false;
  }
  sum = result;
  return true;
}

// Find the first word for which the composed backedge stops. Query one guarded
// RAM page at a time. A page rule needs at most one period in the guest's order.
inline mundo_x::laplace::Plan::SearchResult Cpu::LawMemory::find_word(
    const mundo_x::laplace::Plan::Span& span, std::uint64_t key, bool stop_on_equal, unsigned limit) {
  using mundo_x::laplace::low_mask;
  constexpr unsigned page = MemoryFabric::kPageSize;
  const unsigned width = span.bytes;
  if (width != 1 && width != 2 && width != 4 && width != 8) return {};
  constexpr unsigned alignment_check = 1U << 18;
  if (span.first % width && cpu.cpl() == 3 && (cpu.cr0 & alignment_check) && (cpu.eflags & alignment_check))
    return {};
  const bool forward = span.step > 0;
  key &= low_mask(width * 8);
  std::array<std::uint8_t, page> data;
  auto address = span.first;
  unsigned total = 0;
  search_closed = true;
  const auto pattern_word = [](std::uint64_t pattern, std::uint64_t bus, unsigned bytes) {
    const auto shift = unsigned(bus % 8) * 8;
    return ((pattern >> shift) | (pattern << ((64 - shift) % 64))) & low_mask(bytes * 8);
  };
  try {
    for (unsigned i = 0; i < kLawMemoryPages && total < limit; ++i) {
      const auto offset = unsigned(address % page);
      // A misaligned guest word can join parts of two differently mapped pages.
      // Prove both translations before reading it or crediting the round.
      if (width > page - offset) {
        const unsigned left = page - offset;
        if (address > UINT64_MAX - (width - 1)) break;
        const auto first = cpu.law_memory_piece(address, left, false, 0, 0, nullptr);
        const auto second = cpu.law_memory_piece(address + left, width - left, false, 0, 0, nullptr);
        if (!first || !second) break;
        const auto read_piece = [&](std::uint64_t bus, unsigned bytes) {
          if (const auto pattern = cpu.memory.repeating_page_word(bus - bus % page))
            return pattern_word(*pattern, bus, bytes);
          search_closed = false;
          cpu.memory.read_block(bus, data.data(), bytes);
          return little_endian_word(data.data(), bytes);
        };
        const auto low = read_piece(*first, left);
        const auto high = read_piece(*second, width - left);
        ++total;
        if (((low | (high << (left * 8))) == key) == stop_on_equal) return {total, true};
        if (forward ? address > UINT64_MAX - width : address < width) break;
        address = forward ? address + width : address - width;
        continue;
      }
      const auto words = std::min(limit - total, forward ? (page - offset) / width : 1 + offset / width);
      const auto low = forward ? address : address - (words - 1) * width;
      const auto bus = cpu.law_memory_piece(low, words * width, false, 0, 0, nullptr);
      if (!bus) break;
      const auto pattern = cpu.memory.repeating_page_word(*bus - *bus % page);
      if (!pattern) {
        search_closed = false;
        cpu.memory.read_block(*bus, data.data(), words * width);
      }
      const unsigned probes = pattern ? std::min(words, 8U / width) : words;
      if (!pattern && forward && width == 1 && stop_on_equal) {
        const auto* hit = static_cast<const std::uint8_t*>(std::memchr(data.data(), int(key), words));
        if (hit) return {total + unsigned(hit - data.data()) + 1, true};
      } else {
        for (unsigned j = 0; j < probes; ++j) {
          const auto at = (forward ? j : words - 1 - j) * width;
          const auto word = pattern ? pattern_word(*pattern, *bus + at, width)
                                    : little_endian_word(data.data() + at, width);
          if ((word == key) == stop_on_equal) return {total + j + 1, true};
        }
      }
      total += words;
      const auto distance = words * width;
      if (forward ? address > UINT64_MAX - distance : address < distance) break;
      address = forward ? address + distance : address - distance;
    }
  } catch (const std::exception&) {
    // The prior pages are known; let the guest decide any fault in the next one.
  }
  return {total, false};
}

// How many of the first `rounds` rounds touch only memory that passes every
// guard. Each stream is walked page by page in the order its rounds reach
// them and ends before the first page that fails.
inline unsigned Cpu::law_memory_admit(const mundo_x::laplace::Plan::Span* spans, unsigned count, unsigned rounds,
                                      std::uint64_t code, unsigned code_bytes) noexcept {
  constexpr std::uint64_t page = MemoryFabric::kPageSize;
  for (unsigned i = 0; i < count && rounds; ++i) {
    const auto& span = spans[i];
    const std::uint64_t stride = span.step < 0 ? 0 - std::uint64_t(span.step) : std::uint64_t(span.step);
    if (stride > page || !span.bytes || span.first > UINT64_MAX - span.bytes) return 0;
    const std::uint64_t travel = std::uint64_t(rounds - 1) * stride;  // both below 2^32 and 2^13
    unsigned pieces = 0;
    if (span.step >= 0) {
      if (travel > UINT64_MAX - span.bytes - span.first) return 0;
      const auto end = span.first + travel + span.bytes;
      LawWalk walk;
      for (auto at = span.first; at < end;) {
        const auto bytes = unsigned(std::min<std::uint64_t>(end - at, page - at % page));
        if (pieces++ == kLawMemoryPages || !law_memory_piece(at, bytes, span.store, code, code_bytes, &walk)) {
          // Rounds whose access ends at or before this piece.
          rounds = !stride || at < span.first + span.bytes ? 0 : unsigned((at - span.first - span.bytes) / stride + 1);
          break;
        }
        at += bytes;
      }
    } else {
      if (travel > span.first) return 0;
      const auto low = span.first - travel;
      for (auto top = span.first + span.bytes; top > low;) {
        const auto start = std::max(low, (top - 1) / page * page);
        if (pieces++ == kLawMemoryPages ||
            !law_memory_piece(start, unsigned(top - start), span.store, code, code_bytes, nullptr)) {
          // Rounds whose access begins at or after the end of this piece.
          rounds = span.first < top ? 0 : unsigned((span.first - top) / stride + 1);
          break;
        }
        top = start;
      }
    }
  }
  return rounds;
}

inline bool Cpu::law_memory_collapse(const mundo_x::laplace::Plan::Region* regions, unsigned count,
                                     std::uint64_t code, unsigned code_bytes, bool& layout_conflict) noexcept {
  using Region = mundo_x::laplace::Plan::Region;
  constexpr std::uint64_t page = MemoryFabric::kPageSize;
  if (count == 1 && regions[0].folded_word) {
    // A declined commit must leave the original word for the canonical
    // fallback. Reuse the ordered resolver's guarded, journaled write.
    const auto& word = regions[0];
    try {
      OrderedLawMemory memory{*this, code, code_bytes, {}, {}};
      if (!memory.store(word.address, word.period, little_endian_word(word.pattern.data(), word.period)) ||
          !memory.commit(1)) return false;
      ++evolution_stats_.memory_regions;
      return true;
    } catch (const std::exception&) {
      return false;
    }
  }
  // Other region fills and copies need the bus. LawMemory handles single lane fills.
  if (ram_lane_) return false;
  auto& runs = law_runs_;
  auto& order = law_run_order_;
  try {
    runs.clear();
    // Each region as runs of contiguous physical memory, in address order.
    const auto walk_range = [&](std::uint64_t address, std::uint64_t bytes, bool store, unsigned region, bool source) {
      LawWalk walk;
      for (std::uint64_t done = 0; done < bytes;) {
        const auto at = address + done;
        const auto piece = unsigned(std::min<std::uint64_t>(bytes - done, page - at % page));
        const auto bus = law_memory_piece(at, piece, store, code, code_bytes, &walk);
        if (!bus) return false;
        if (!runs.empty() && runs.back().region == region && runs.back().source == source &&
            runs.back().bus + runs.back().bytes == *bus)
          runs.back().bytes += piece;
        else
          runs.push_back({*bus, piece, done, std::uint16_t(region), store, source});
        done += piece;
      }
      return true;
    };
    for (unsigned i = 0; i < count; ++i) {
      const auto& region = regions[i];
      if (!walk_range(region.address, region.bytes, region.kind != Region::Read, i, false)) return false;
      if (region.kind == Region::Copy && !walk_range(region.from, region.bytes, false, i, true)) return false;
    }
    // No byte a store writes may be a byte anything else of the law reads or writes.
    order.resize(runs.size());
    for (std::uint32_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) { return runs[a].bus < runs[b].bus; });
    std::uint64_t written_until = 0, read_until = 0;
    for (const auto index : order) {
      const auto& run = runs[index];
      if (run.bus < written_until || (run.store && run.bus < read_until)) {
        layout_conflict = true;
        return false;
      }
      auto& until = run.store ? written_until : read_until;
      until = std::max(until, run.bus + run.bytes);
    }

    // From here the regions are made effective.
    std::array<std::uint8_t, page> block;
    std::size_t at = 0;
    for (unsigned i = 0; i < count; ++i) {
      const auto& region = regions[i];
      const auto first = at;
      while (at < runs.size() && runs[at].region == i && !runs[at].source) ++at;
      const auto first_source = at;
      while (at < runs.size() && runs[at].region == i) ++at;
      if (region.kind == Region::Fill) {
        const unsigned period = region.period;
        const bool uniform = std::all_of(region.pattern.begin(), region.pattern.begin() + period,
                                         [&](std::uint8_t byte) { return byte == region.pattern[0]; });
        for (auto r = first; r < first_source; ++r) {
          const auto& run = runs[r];
          if (uniform) {
            // One rule for the whole run, however many pages it is.
            memory.fill(run.bus, region.pattern[0], run.bytes);
            evolution_stats_.memory_whole_pages += run.bytes / page;
            continue;
          }
          for (std::uint64_t done = 0; done < run.bytes;) {
            const auto bus = run.bus + done;
            const auto piece = std::size_t(std::min<std::uint64_t>(run.bytes - done, page - bus % page));
            const auto phase = unsigned((run.offset + done) % period);
            if (piece == page && period <= 8 && !(period & (period - 1))) {
              std::uint64_t word = 0;
              for (unsigned k = 0; k < 8; ++k) word |= std::uint64_t(region.pattern[(phase + k) % period]) << (8 * k);
              if (memory.try_fill_repeating_page(bus, word)) {
                ++evolution_stats_.memory_whole_pages;
                done += piece;
                continue;
              }
            }
            const auto ready = std::min<std::size_t>(period, piece);
            for (unsigned k = 0; k < ready; ++k) block[k] = region.pattern[(phase + k) % period];
            mundo_x::ether_next::repeat_byte_prefix(block.data(), ready, piece);
            memory.write_block(bus, block.data(), piece);
            done += piece;
          }
        }
        evolution_stats_.memory_fill_bytes += region.bytes;
        ++evolution_stats_.memory_regions;
      } else if (region.kind == Region::Copy) {
        // Source and destination share no byte, so the order of the pieces is free.
        auto from = first_source;
        std::uint64_t from_done = 0;
        for (auto r = first; r < first_source; ++r) {
          const auto& to = runs[r];
          for (std::uint64_t done = 0; done < to.bytes;) {
            if (from_done == runs[from].bytes) ++from, from_done = 0;
            const auto source = runs[from].bus + from_done, target = to.bus + done;
            const auto piece = std::size_t(std::min({to.bytes - done, runs[from].bytes - from_done,
                                                     page - source % page, page - target % page}));
            mundo_x::ether_next::copy_ram_block(memory, source, target, piece);
            evolution_stats_.memory_whole_pages += piece == page;
            done += piece;
            from_done += piece;
          }
        }
        evolution_stats_.memory_copy_bytes += region.bytes;
        ++evolution_stats_.memory_regions;
      }
    }
    return true;
  } catch (const std::exception&) {
    // The memory refused a piece. Whatever it took before is what the rounds
    // themselves write, from sources no store of the law reaches: running
    // them one by one from here writes the same bytes again.
    return false;
  }
}

// Words are admitted against the actual address space; the overlay is keyed
// by bus address so two virtual aliases see the same preceding stores.
inline bool Cpu::OrderedLawMemory::load(std::uint64_t address, unsigned bytes, std::uint64_t& value) {
  if (address % bytes) return false;
  // One load followed by one store per iteration. The first pair has
  // to pass *both* permission checks. Until commit all stores are staged
  // and the bus stays exclusive. If the linear word ever changes, use
  // the complete physical overlay (including aliases) for the remainder.
  if(feedback && !stores.empty()) {
    if(address==feedback_linear && bytes==feedback_bytes) {
      value=stores.back().value & mundo_x::laplace::low_mask(bytes*8);
      if(direct_copy && !first_overlap) last_source=feedback_bus;
      return true;
    }
    feedback=false;
  }
  const auto bus = cpu.law_memory_piece(address, bytes, false, code, code_bytes, nullptr);
  if (!bus) return false;
  if(reads) reads->note(address,*bus,bytes);
  if(feedback) {
    feedback_linear=address;
    feedback_bus=*bus;
    feedback_bytes=bytes;
  }
  const unsigned shift = unsigned(*bus & 7) * 8;
  const auto mask = mundo_x::laplace::low_mask(bytes * 8);
  const auto modified = overlay.find(*bus & ~std::uint64_t{7});
  const auto changed = modified == overlay.end() ? 0 : (modified->second.mask >> shift) & mask;
  if (changed != mask) {
    std::array<std::uint8_t, 8> data;
    cpu.memory.read_block(*bus, data.data(), bytes);
    value = cpu.little_endian_word(data.data(), bytes) & ~changed;
  } else {
    value = 0;
  }
  if (changed) value |= (modified->second.value >> shift) & changed;
  if (direct_copy && !first_overlap) last_source = *bus;
  return true;
}

inline bool Cpu::OrderedLawMemory::store(std::uint64_t address, unsigned bytes, std::uint64_t value) {
  if (address % bytes) return false;
  if(address!=feedback_linear || bytes!=feedback_bytes) feedback=false;
  const auto bus = feedback && !stores.empty()
      ? std::optional<std::uint64_t>{feedback_bus}
      : cpu.law_memory_piece(address, bytes, true, code, code_bytes, nullptr);
  if (!bus) return false;
  if(*bus!=feedback_bus) feedback=false;
  stores.push_back({*bus, value, bytes});
  const unsigned shift = unsigned(*bus & 7) * 8;
  const auto mask = mundo_x::laplace::low_mask(bytes * 8) << shift;
  auto& modified = overlay[*bus & ~std::uint64_t{7}];
  modified.value = (modified.value & ~mask) | ((value << shift) & mask);
  modified.mask |= mask;
  if (single_store) note_single_store(address, *bus, bytes);
  return true;
}

inline void Cpu::OrderedLawMemory::note_single_store(std::uint64_t address, std::uint64_t bus,
                                                   unsigned bytes) noexcept {
  const auto count = stores.size();
  if (count == 1) first_linear = address;
  recent_linear[count % recent_linear.size()] = address;
  if (!direct_copy || first_overlap) return;
  // Physical addresses include guest virtual synonyms. Restart at a gap:
  // a bounding box around disjoint reads could claim unwitnessed bytes.
  sources.include(last_source, bytes);
  destinations.include(bus, bytes);
  if (sources.low < destinations.end && destinations.low < sources.end) first_overlap = count;
}

inline void Cpu::OrderedLawMemory::count_committed_layout(unsigned rounds, unsigned body_steps) const noexcept {
  // The ordered plan leaves the final validated round to step(). On a fault
  // a partially staged round may also follow it. Only the committed prefix
  // can witness a shape; neither lookahead is a guest retirement.
  if (!single_store || rounds < 2) return;
  const auto committed = std::size_t(rounds - 1);
  if (committed > stores.size() || stores.size() - committed >= recent_linear.size()) return;
  const auto last = recent_linear[committed % recent_linear.size()];
  const auto separation = std::max(first_linear, last) - std::min(first_linear, last);
  // Equal-width words cannot bridge this distance with the committed count.
  // A sparse physical page allocation cannot create a guest-linear hole.
  const bool holes = separation > (committed - 1) * stores.front().bytes;
  const bool overlap = first_overlap && first_overlap <= committed;
  const auto steps = std::uint64_t(committed) * body_steps;
  if (holes) cpu.evolution_stats_.ordered_gapped_store_steps += steps;
  if (overlap) cpu.evolution_stats_.ordered_overlap_copy_steps += steps;
  if (holes || overlap) cpu.evolution_stats_.ordered_layout_witnessed_steps += steps;
}

inline bool Cpu::OrderedLawMemory::commit(std::size_t count) {
  if (!count) return true;
  const auto before = cpu.snapshot(false);
  cpu.clear_write_journal();
  cpu.transaction_ = true;
  try {
    // All accesses have already passed law_memory_piece and the
    // physical overlay has supplied every intermediate read. During
    // this exclusive transaction, adjacent, identical physical spans
    // in the COMMITTED prefix leave just the value of the last store.
    // A partial overlap or a different span is a publication boundary.
    std::size_t merged=0;
    for (std::size_t i=0;i<count;++i) {
      if(cpu.laplace_circuit_) {
        while(i+1<count && stores[i].bus==stores[i+1].bus && stores[i].bytes==stores[i+1].bytes) {
          ++i;
          ++merged;
        }
      }
      const auto& store=stores[i];
      cpu.write_ram_word(store.bus,store.bytes,store.value);
    }
    cpu.folded_stores_+=merged;
    if(feedback) cpu.feedback_loads_+=count-1;
    cpu.transaction_ = false;
    cpu.clear_write_journal();
    return true;
  } catch (const std::exception&) {
    cpu.rollback(before);
    return false;
  }
}

inline unsigned Cpu::try_convergence(const mundo_x::laplace::Plan& plan,unsigned limit,
                                    std::array<std::uint64_t,16>& tail) {
  using Proof=mundo_x::laplace::Convergence;
  if(!a20_enabled || tls_ram_lane || on_ram_lane() || limit<16 || !plan.law().stores.empty() ||
     plan.law().loads.size()!=1)return 0;
  Proof q;
  if(!q.infer(plan))return 0;
  ++evolution_stats_.convergence_trials;
  const auto address=regs[q.ptr];
  if(address%q.bytes)return 0;
  unsigned rounds=std::min({limit,256u,unsigned((4096-(address&4095))/q.bytes)});
  if(regs[q.counter] && regs[q.counter]<rounds)rounds=unsigned(regs[q.counter]);
  if(rounds<16)return 0;
  const auto base=law_memory_piece(address,rounds*q.bytes,false,0,0,nullptr);
  if(!base)return 0;
  std::array<std::uint8_t,8*Proof::suffix> data;
  std::array<std::uint64_t,Proof::suffix> words;
  const auto n=rounds-1;
  try {
    memory.read_block(*base+(n-Proof::suffix)*q.bytes,data.data(),Proof::suffix*q.bytes);
    for(unsigned i=0;i<Proof::suffix;i++)words[i]=little_endian_word(data.data()+i*q.bytes,q.bytes);
    if(q.project(plan,tail,n,words.data()))return rounds;
  } catch(const std::exception&) {return 0;}
  return 0;
}

inline unsigned Cpu::try_column(const mundo_x::laplace::Plan& plan,unsigned limit,
                               std::uint64_t code,unsigned length,bool& identity,std::array<std::uint64_t,16>& tail) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  if(!a20_enabled || tls_ram_lane || on_ram_lane() || limit<8 || plan.law().stores.size()!=1 ||
     plan.law().stores[0].bits!=32 || plan.law().loads.empty())return 0;
  ++evolution_stats_.column_trials;
  mundo_x::laplace::Column q;
  if(!q.infer(plan,regs))return 0;
  const auto room=[](std::uint64_t p){return (p&3)?0u:unsigned((4096-(p&4095))/4);};
  auto rounds=std::min({limit,256u,room(q.to),room(q.from[0]),q.inputs==2?room(q.from[1]):256u});
  if(regs[q.counter] && regs[q.counter]<rounds)rounds=unsigned(regs[q.counter]);
  if(rounds<8)return 0;
  const auto incoming=regs[q.carry]&0xffffffff;
  const bool exact=q.identity(incoming);
  const auto pairs=(rounds-1)/2, bytes=exact?(rounds-1)*4:pairs*8;
  const auto dst=law_memory_piece(q.to,bytes+4,true,code,length,nullptr);
  if(!dst)return 0;
  std::array<std::uint64_t,128> a,b,y;
  try {
    for(unsigned i=0;i<q.inputs;i++) {
      auto src=law_memory_piece(q.from[i],bytes+4,false,code,length,nullptr);
      if(!src || (!exact && *src<*dst && *dst-*src<bytes+4))return 0;
      if(!exact)memory.read_block(*src,reinterpret_cast<std::uint8_t*>(i?b.data():a.data()),bytes);
    }
    if(memory.may_touch_page_tables(*dst,bytes))return 0;
    if(exact) {
      memory.observe_identity_store(*dst,bytes);
      tail[q.ptr]+=bytes;
      tail[q.counter]-=rounds-1;
      tail[q.carry]=0;
      identity=true;
      return rounds;
    }
    const auto carry=q.combine(a.data(),b.data(),y.data(),pairs,incoming);
    const auto before=snapshot(false);
    clear_write_journal();
    transaction_=true;
    try {
      if(!try_write_ram_block(*dst,reinterpret_cast<const std::uint8_t*>(y.data()),bytes)) {
        rollback(before);
        return 0;
      }
      transaction_=false;
      clear_write_journal();
    } catch(const std::exception&) {rollback(before);return 0;}
    tail[q.ptr]+=bytes;
    tail[q.counter]-=2*pairs;
    tail[q.carry]=carry;
    evolution_stats_.column_pairs+=pairs;
    return 2*pairs+1;
  } catch(const std::exception&) {return 0;}
#else
  return 0;
#endif
}

// A synchronous per-page prefix under the CPU's ordinary memory bus.
// Nothing is exposed until the code, both spans (including the last round)
// and the deadline are admitted. Never cross a mapping or an MMIO boundary.
inline unsigned Cpu::try_byte_window(const std::uint8_t* code,unsigned length,
                                     std::uint64_t code_bus,unsigned budget,
                                     EtherLoopWork::Clock::time_point deadline) {
  using Clock=EtherLoopWork::Clock;
  using U=std::uint64_t;
  constexpr unsigned page=MemoryFabric::kPageSize;
  quantum_x86::ByteWindow w;
  if(budget<32 || !laplace_connected() || !a20_enabled || wim_stop_ || codec_armed_ || stack_segment_shadow_ ||
     on_ram_lane() || tls_ram_lane || boot_scalar_timing_ ||
     !w.decode(code,length) || !quantum_x86::Cone::get().valid)return 0;
  const auto i=regs[w.index],end=regs[w.bound];
  if(i>=end || regs[w.dst]>UINT64_MAX-i || (w.copy && regs[w.src]>UINT64_MAX-i))return 0;
  const U dst=regs[w.dst]+i,src=w.copy?regs[w.src]+i:0;
  const unsigned rounds=unsigned(std::min<U>({end-i,budget/w.cost(),page-dst%page,page-src%page}));
  if(rounds<8 || dst>UINT64_MAX-rounds || src>UINT64_MAX-rounds)return 0;

  std::optional<U> source;
  if(w.copy) {
    source=law_memory_piece(src,rounds,false,code_bus,length,nullptr);
    if(!source)return 0;
  }
  const auto target=law_memory_piece(dst,rounds,true,code_bus,length,nullptr);
  if(!target || (source && *source<*target+rounds && *target<*source+rounds))return 0;
  const unsigned done=rounds-1,projected=done*w.cost();
  // The last x86 iteration overwrites the temporary and all arithmetic
  // flags. Both its source and its destination were checked above.
  bool assigned=false;
  try {
    quantum_x86::Rule signs;
    if(memory.seeded_field() && done>=64) {
      if(!source)signs=quantum_x86::Rule::constant(w.value,done);
      else if(auto pattern=memory.repeating_page_word(*source-*source%page)) {
        std::uint8_t bytes[8];
        for(unsigned k=0;k<8;++k)bytes[k]=std::uint8_t(*pattern>>(8*((*source+k)%8)));
        signs=quantum_x86::Rule::pattern(bytes,8,done);
      }
    }
    if(!signs.empty()) {
      quantum_x86::Field field(quantum_x86::Rule::constant(0,done));
      field.z(signs);
      if(deadline!=Clock::time_point::max() && Clock::now()>=deadline)return 0;
      assigned=memory.assign_ram(*target,field.decoded());
    } else if(deadline!=Clock::time_point::max() && Clock::now()>=deadline)return 0;
    if(!assigned) {
      if(source)mundo_x::ether_next::copy_ram_block(memory,*source,*target,done);
      else memory.fill(*target,w.value,done);
    }
  } catch(const std::exception&) {
    // A single ordinary RAM page. The scalar path can replay its bytes.
    return 0;
  }
  if(assigned) {
    ++quantum_stats_.qrams;
    quantum_stats_.peak_rule_qubits=std::max<U>(quantum_stats_.peak_rule_qubits,U(done)*8);
  }
  const auto before=instructions;
  regs[w.index]=i+done;
  retire_guest_work(projected);
  using F=retirement::Family;
  batch_families_.note(F::Registers,done*(w.copy?2:1));
  batch_families_.note(F::Arithmetic,2*done);
  batch_families_.note(F::Control,done);
  ++quantum_stats_.window_batches;
  quantum_stats_.window_steps+=projected;
  (w.copy?quantum_stats_.window_copy_bytes:quantum_stats_.window_fill_bytes)+=done;
  ++evolution_stats_.memory_batches;
  ++evolution_stats_.memory_regions;
  evolution_stats_.memory_steps+=projected;
  (w.copy?evolution_stats_.memory_copy_bytes:evolution_stats_.memory_fill_bytes)+=done;
  dispatch_.stats.projected_law_steps+=projected;
  auto& site=memory_law_site_for(eip);
  site.wait=site.backoff=0;
  for(unsigned j=0;j<w.cost();++j)
    if(step_observed(Fallback::CanonicalLawTail)!=StepResult::Executed)break;
  return unsigned(instructions-before);
}

inline unsigned Cpu::try_memory_law_batch(unsigned budget, std::unique_lock<BusMutex>* bus,
                                              EtherLoopWork::Clock::time_point deadline) {
  using Clock=EtherLoopWork::Clock;
  const auto expired=[&] {return deadline!=Clock::time_point::max() && Clock::now()>=deadline;};
  if (expired() || oracle_before_step || oracle_after_step || probe_user_retirement_ ||
      (eflags&0x10000U) || laplace_codec_stop(eip)) return 0;
  using Plan = mundo_x::laplace::Plan;
  constexpr unsigned minimum_rounds = 4;
  constexpr std::uint64_t page = MemoryFabric::kPageSize;
  if (budget < 2 || fault || halted || transaction_ || interrupt_shadow_ || (eflags & (TF | 0x20000U)) ||
      (cpl() != 0 && cpl() != 3) || step_trace_hook || irq_trace_hook || !is_long_mode() ||
      !(cr0 & 0x80000000U) || !can_cache_translations() || (dr7_ & 0xffU))
    return 0;
  // Not a loop this mechanism resolves: look again after many passes, in case its bytes change.
  const auto not_here = [&] {
    auto& site = memory_law_site_for(eip);
    site.wait = 4095;
    site.backoff = 0;
    return 0U;
  };
  if (!memory_law_site(eip)) memory_law_examined_ = instructions;
  const auto length = unsigned(cursor_ - eip);
  std::array<std::uint8_t, ether_arm64::Block::kMaxBytes> code;
  std::uint64_t code_bus = 0;
  try {
    // The bytes as they are now, including edits made since the backedge.
    const auto linear = segment_linear(CS, eip, length, Access::Execute);
    if (linear % page > page - length) return not_here();
    const auto physical = translate(linear, Access::Execute, nullptr, true);
    if (physical == UINT64_MAX || !bulk_ram_range(physical, length)) return 0;
    code_bus = bus_address(physical);
    memory.read_block(code_bus, code.data(), length);
  } catch (const std::exception&) {
    return 0;
  }
  if(quantum_x86_enabled_ && (opcode_==0x72 || opcode_==0x0f82) && length>=13 && length<=24 &&
     !memory.intersects_quantum_bytes(code_bus,length)) {
    if(const auto done=try_byte_window(code.data(),length,code_bus,budget,deadline))return done;
    if(expired())return 0;
  }
  // The law of the whole loop, composed once and kept while its bytes stay.
  // A single block on registers alone belongs to the older path, which asks
  // every earlier law first.
  const auto& composed = composed_loop(code.data(), length);
  const auto& plan = *composed.plan;
  const auto count = composed.count;
  const auto plan_group = stage1_plan_group(plan.reject());
  if (composed.memory_family_mask || plan_group)
    observe_loop_retirements(code.data(), length, composed.memory_family_mask, false, true, 0, plan_group);
  if (!count || (!plan.resolvable() && !plan.can_run_ordered()) ||
      (composed.single_register_block && plan.resolvable() && ether_arm64_block_candidate())) return not_here();
  auto& site = memory_law_site_for(eip);

  if (composed.guard.stride && !directing()) return 0;
  const unsigned round_limit = composed.guard.limit(regs.data(), budget / count);
  // Re-evaluate the live bounds at the next entry. A short remainder here
  // must not suppress a long run with different inputs at the same site.
  if (composed.guard.stride && round_limit < minimum_rounds) return 0;
  auto cause = Plan::Decline::None;
  auto tail = regs;
  LawMemory law_memory{*this, code_bus, length};
  // Against translated code where it runs, whose memory accesses cost more
  // than its register work; against the interpreter elsewhere.
  const unsigned canonical_cost = ether_arm64_block_candidate() ? 2 : 24;
  const bool with_memory = !plan.law().loads.empty() || !plan.law().stores.empty();
  unsigned short_exit = 0;
  // RAM lanes admit transactional words and single-page fills only.
  // A diagonal Boolean recurrence needs no dense GF(2) matrix. Ask
  // before the matrix cost check, including paths classified NotWorth.
  unsigned rounds=0;
  // The director can put the general composer before the portable block
  // path. Share the same rule in either order. A load/store is never moved.
  if(quantum_x86_enabled_ && !with_memory && composed.single_register_block &&
     laplace_connected() && round_limit>=8 && !wim_stop_ && !codec_armed_ &&
     !on_ram_lane() && !tls_ram_lane && a20_enabled) {
    const auto block=ether_arm64::decode(code.data(),length,eip,true);
    ether_arm64::ReversibleLoop circuit;
    if(block.count==count && block.size==length && block.target==eip && circuit.compile(block)) {
      quantum_x86::Stats staged;
      rounds=circuit.project(regs.data(),round_limit,tail,&staged);
      if(expired())return 0;
      if(rounds)quantum_stats_.add(staged);
    }
  }
  const bool quantum=rounds!=0;
  if(!rounds && !with_memory && plan.resolvable() && plan.bit_places() && laplace_circuit_ && round_limit>=16) {
    ++evolution_stats_.bit_fast_trials;
    rounds=mundo_x::laplace::BitInduction::resolve(plan,tail,round_limit);
  }
  const bool fast_bits=rounds!=0 && !quantum;
  Deduced::Work learned;
  if(!rounds && !with_memory && !plan.resolvable() && laplace_connected() && round_limit>=32)
    rounds=deduce_single(plan,tail,round_limit,learned);
  const bool deduced=rounds!=0 && !fast_bits && !quantum;
  if(!rounds)rounds = plan.resolvable()
      ? ether_laws::resolve_registers_and_memory(plan, regs.data(), tail, law_memory, round_limit,
                                                minimum_rounds, &cause, canonical_cost, &short_exit)
      : 0U;
  bool ordered = false;
  const bool needs_order = !plan.resolvable() || cause == Plan::Decline::Layout || law_memory.layout_conflict ||
      (plan.searches_memory() && cause != Plan::Decline::FewRounds) ||
      cause == Plan::Decline::NotFixedStep || cause == Plan::Decline::MovingBound;
  unsigned suffix=0;
  if(!rounds && needs_order && with_memory && laplace_circuit_ && plan.has_circuit()) {
    rounds=try_convergence(plan,round_limit,tail);
    if(rounds)suffix=mundo_x::laplace::Convergence::suffix*count;
  }
  bool column=false,identity=false;
  if(!rounds && needs_order && with_memory && laplace_circuit_ && plan.has_circuit()) {
    rounds=try_column(plan,round_limit,code_bus,length,identity,tail);
    column=rounds!=0;
  }
  bool replay=false;
  ReadProof* proof=nullptr;
  if(!rounds && needs_order && round_limit>=12 && laplace_circuit_ && plan.has_circuit() &&
     with_memory && plan.law().stores.empty() && !tls_ram_lane && !on_ram_lane() && a20_enabled) {
    if(!composed.proof) composed.proof.reset(new (std::nothrow) ReadProof(plan.law()));
    proof=composed.proof.get();
    if(proof) {
      ++evolution_stats_.proof_trials;
      rounds=proof->replay(*this,tail,round_limit);
      replay=rounds!=0;
    }
  }
  bool shifted=false;
  if(!rounds && !with_memory && laplace_circuit_ && plan.has_circuit() && needs_order && round_limit>=8) {
    rounds=mundo_x::laplace::ShiftHorizon::resolve(plan,tail,round_limit);
    shifted=rounds!=0;
  }
  bool induced=fast_bits,bit_induced=fast_bits;
  unsigned degree=0;
  if(!rounds && !with_memory && laplace_circuit_ && plan.has_circuit() && needs_order && round_limit>=16) {
    ++evolution_stats_.induction_trials;
    using Induction=mundo_x::laplace::Induction;
    Induction::Reason reason{};
    rounds=Induction::resolve(plan,tail,round_limit,degree,&reason);
    if(!rounds) {
      rounds=mundo_x::laplace::BitInduction::resolve(plan,tail,round_limit);
      bit_induced=rounds!=0;
      if(!rounds)++evolution_stats_.induction_rejections[unsigned(reason)];
    }
    induced=rounds!=0;
  }
  if (!rounds && plan.can_run_ordered() && needs_order) {
    const auto run_ordered=[&](auto& memory) {
      return laplace_circuit_ && plan.has_circuit()
          ? plan.execute_circuit(tail,memory,round_limit,minimum_rounds,cause,&short_exit)
          : plan.resolve_ordered(tail,memory,round_limit,minimum_rounds,cause,&short_exit);
    };
    // One worker exclusively owns this CPU and its cached const plan. Let
    // independent ordered arithmetic run on a register snapshot. No CPU or
    // RAM callbacks are reachable through the private memory adapter.
    const bool eligible=private_laws_ && bus && bus->owns_lock() && !with_memory &&
        !probe_user_retirement_ && a20_enabled && round_limit>=minimum_rounds;
    const auto epoch=eligible ? memory.page_table_epoch() : 0;
    const auto version=epoch ? memory.watch_code_page(code_bus) : 0;
    if (version) {
      struct RegistersOnly {
        bool touched=false;
        std::size_t size() const noexcept { return 0; }
        bool load(std::uint64_t,unsigned,std::uint64_t&) noexcept { touched=true; return false; }
        bool store(std::uint64_t,unsigned,std::uint64_t) noexcept { touched=true; return false; }
        bool commit(std::size_t n) const noexcept { return !touched && !n; }
      } local;
      const auto root=cr3, origin=eip;
      bus->unlock();
      try {
        rounds=run_ordered(local);
      } catch (...) {
        bus->lock();
        throw;
      }
      bus->lock();
      // The result is unpublished. Re-enter through a normal fetch on
      // invalidation. The normal scalar tail remains on the shared bus.
      if (local.touched || !a20_enabled || cr3!=root || eip!=origin ||
          memory.page_table_epoch()!=epoch || memory.code_page_version(code_bus)!=version) {
        ++private_law_conflicts_;
        return 0;
      }
      ordered=rounds!=0;
      if (ordered) private_law_steps_+=std::uint64_t(rounds-1)*count;
    } else {
      try {
        OrderedLawMemory memory{*this, code_bus, length, {}, {}};
        const auto& law = plan.law();
        memory.single_store = law.stores.size() == 1;
        memory.feedback = laplace_circuit_ && plan.has_circuit() && memory.single_store &&
            law.loads.size()==1 && law.graph[law.loads.front()].imm==0;
        memory.direct_copy = memory.single_store && law.loads.size() == 1 &&
            law.stores.front().value == law.loads.front() && law.stores.front().bits == law.graph[law.loads.front()].bits;
        ReadProof::Region reads{};
        if(proof)memory.reads=&reads;
        rounds = run_ordered(memory);
        if(proof && proof->save(*this,reads,rounds,tail)) ++evolution_stats_.proof_recorded;
        ordered = rounds != 0;
        if (ordered) memory.count_committed_layout(rounds, count);
      } catch (const std::exception&) {
        cause = Plan::Decline::Guard;
      }
    }
  }
  if (!rounds) {
    ++(with_memory ? evolution_stats_.memory_declined : evolution_stats_.composer_declined)[std::size_t(cause)];
    if (cause == Plan::Decline::FewRounds) {
      evolution_stats_.short_loops[with_memory].record(short_exit, budget / count, count);
      mark_few_rounds_loop(code.data(), length, with_memory);
    }
    // A short remainder in a grant says nothing about the next grant.
    if(laplace_circuit_ && cause==Plan::Decline::FewRounds && budget/count<minimum_rounds &&
       last_circuit_width_==count && last_circuit_entry_==eip) return 0;
    // What made it decline (few rounds left, a page not yet touched) usually holds for a while.
    site.backoff = std::uint8_t(std::min<unsigned>(site.backoff + 1U, 10U));
    site.wait = (1U << site.backoff) - 1U;
    return 0;
  }
  site.backoff = 0;
  site.wait = 0;
  const auto before = instructions;
  const auto projected = (rounds - 1) * count;
  if(deduced) {
    note_deduction(learned);
    evolution_stats_.deduced_steps+=projected;
  }
  if (ordered && laplace_circuit_ && plan.has_circuit()) {
    last_circuit_entry_=eip;
    last_circuit_boundary_=instructions+projected+count;
    last_circuit_width_=count;
    ++circuit_batches_;
    circuit_steps_[with_memory]+=projected;
  }
  regs = tail;
  retire_guest_work(projected);
  dispatch_.stats.projected_law_steps += projected;
  if (composed.guard.stride) dispatch_.stats.dual_limit_steps += projected;
  // Every projected round completed the whole body. A data-dependent exit
  // belongs to the scalar tail and is counted only by its successful step().
  for (unsigned i = 0; i < composed.family_mix.size(); ++i)
    batch_families_.retired[i] += std::uint64_t(rounds - 1) * composed.family_mix[i];
  if (composed.memory_family_mask) {
    add_memory_family_steps(evolution_stats_.memory_family_retired, composed.memory_family_mask, projected);
    add_memory_family_steps(evolution_stats_.memory_family_projected, composed.memory_family_mask, projected);
    if(suffix)add_memory_family_steps(evolution_stats_.memory_family_closed,composed.memory_family_mask,projected-suffix);
    else if (identity || (!ordered && !column && (replay || plan.folds_fixed_word() || (plan.scans_memory() && law_memory.sum_closed) || (plan.searches_memory() && law_memory.search_closed))))
      add_memory_family_steps(evolution_stats_.memory_family_closed, composed.memory_family_mask, projected);
    // This projection has already been credited. The canonical tail still
    // runs under the same semantic tags, after any earlier decline ended.
    if (observed_loop_.few_rounds) {
      --evolution_stats_.few_rounds_pending[observed_loop_.memory_decline];
      ++evolution_stats_.few_rounds_interrupted[observed_loop_.memory_decline];
      observed_loop_.few_rounds = false;
    }
    observed_loop_.next_retirement = instructions;
  } else if (plan_group && !observed_loop_.few_rounds) {
    // Preserve the existing short-loop episode. Its outstanding marker owns
    // the next canonical step, even if this makes our observed tail partial.
    observed_loop_.next_retirement = instructions;
  }
  if(shifted)evolution_stats_.shift_steps+=projected;
  if(induced) {
    evolution_stats_.induction_steps+=projected;
    if(fast_bits)++evolution_stats_.bit_fast_answers;
    else ++evolution_stats_.induction_answers;
    if(bit_induced) {
      evolution_stats_.induction_boolean_steps+=projected;
      for(unsigned i=0;i<retirement::size;++i)
        evolution_stats_.bit_induction_by_family[i]+=std::uint64_t(rounds-1)*composed.family_mix[i];
    }
    evolution_stats_.induction_degree=std::max(evolution_stats_.induction_degree,degree);
    if(degree>1) evolution_stats_.induction_nonlinear+=projected;
  }
  if (plan_group && ordered) (evolution_stats_.*plan_group).ordered += projected;
  // The last round runs as written: it sets the flags, the temporaries and the branch.
  for (unsigned i = 0; i < count; ++i)
    if (step_observed(Fallback::CanonicalLawTail) != StepResult::Executed) break;
  // A loop of several blocks on registers alone is a composed law like the others; with memory it is counted apart.
  ++(with_memory ? evolution_stats_.memory_batches : evolution_stats_.composed_batches);
  (with_memory ? evolution_stats_.memory_steps : evolution_stats_.composed_steps) += projected;
  if (ordered) {
    (with_memory ? evolution_stats_.ordered_memory_steps : evolution_stats_.ordered_register_steps) += projected;
  } else if(suffix) {
    evolution_stats_.convergence_steps+=projected-suffix;
    evolution_stats_.convergence_suffix+=suffix;
  } else if(identity) {
    evolution_stats_.column_identity+=projected;
  } else if(column) {
    evolution_stats_.column_steps+=projected;
  } else if(replay) {
    evolution_stats_.proof_steps+=projected;
  } else if (plan.searches_memory()) {
    (law_memory.search_closed ? evolution_stats_.data_search_rule_steps : evolution_stats_.data_search_steps) += projected;
  } else if (plan.folds_fixed_word()) {
    evolution_stats_.fixed_word_rmw_steps += projected;
  } else if (plan.scans_memory()) {
    if (plan.sums_multiple_registers()) evolution_stats_.memory_multi_sum_steps += projected;
    (law_memory.sum_closed ? evolution_stats_.memory_rule_sum_steps : evolution_stats_.memory_scan_steps) += projected;
  }
  if (quantum) quantum_stats_.loop_steps+=projected;
  else if (plan.uses_binary_doubling()) evolution_stats_.binary_doubling_steps += projected;
  return unsigned(instructions - before);
}
