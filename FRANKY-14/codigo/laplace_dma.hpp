#pragma once
// One RAM witness for two independent PCIe devices. Call only on the bus
// owner after the requesting controller has validated its complete span.
// No command, interrupt, journal, or device write is merged or suppressed.
#include "memory_fabric.hpp"
#include "ram_bus.hpp"
#include "qssd_seed_rule.hpp"
#include "qssd_disk.hpp"
#include <memory>
#include <array>
#include <optional>
#include <cstring>
#include <new>
namespace reverse_windows {
class LaplaceDma {
 public:
  using U=std::uint64_t;
  enum class From { Video, Disk };
  static constexpr std::size_t page=mundo_x::EtherSeedPageV1::page_bytes;
  struct Stats { U probes=0, hits=0, from_video=0, from_disk=0, misses=0, stale=0, bypass=0, suppressed=0;
    U rule_probes=0, rule_fallbacks=0, patterns=0, reused=0, shared=0;
    U dense_trials=0, dense_learned=0, dense_reused=0;
    U gpu_bytes=0, disk_bytes=0, returned_bytes=0, pinned_bytes=0, digest_hits=0, digest_computed=0;
  };
  explicit LaplaceDma(cosmic_pc::MemoryFabric& ram):ram_(ram){}
  Stats stats() const noexcept {
    auto s=stats_;
    if(work_){ s.digest_hits=work_->hits(); s.digest_computed=work_->computed(); }
    return s;
  }
  DmaDigests* digests(std::size_t n) noexcept {
    if(cosmic_pc::tls_ram_lane || !n || n%page || n>16*page) return nullptr;
    if(!work_) work_.reset(new(std::nothrow) DmaDigests);
    return work_.get();
  }
  // An x86 store/copy can leave many complete QRAM pages as one
  // periodic value. Check the live form of EVERY page on the owner, even
  // on a cache hit. Neither an address nor a hash proves content equality.
  // Only the immutable value (including its derived journal metadata) is
  // shared. Each controller must still publish its own durable transaction.
  std::shared_ptr<const RepeatingPage> operand(From caller,U addr,std::size_t n) {
    if(cosmic_pc::tls_ram_lane || !n || n>QssdDisk::kMaxBulkTransactionBytes ||
       addr%page || n%page || addr>ram_.size() || n>ram_.size()-addr) return {};
    ++stats_.rule_probes;
    const auto word=ram_.repeating_page_word(addr);
    if(!word) {
      auto value=dense_operand(caller,addr,n);
      if(!value) ++stats_.rule_fallbacks;
      return value;
    }
    for(std::size_t at=page;at<n;at+=page)
      if(ram_.repeating_page_word(addr+at)!=word) { ++stats_.rule_fallbacks; return {}; }
    auto value=word_operand(caller,n,*word);
    if(!value) ++stats_.rule_fallbacks;
    return value;
  }
  // A validated, non-uniform span. Visit each live page on the owner, with
  // one range check and no vector allocation on an entirely dense stream.
  // Empty means the DMA reader must supply the entire span.
  BlockDisk::PageRules page_operands(From caller,U addr,std::size_t n) {
    if(cosmic_pc::tls_ram_lane || !n || n>QssdDisk::kMaxBulkTransactionBytes ||
       addr%page || n%page || addr>ram_.size() || n>ram_.size()-addr) return {};
    ++stats_.rule_probes;
    BlockDisk::PageRules result;
    for(std::size_t at=0;at<n;at+=page) {
      const auto word=ram_.repeating_page_word(addr+at);
      auto value=word ? word_operand(caller,page,*word) : dense_operand(caller,addr+at,page);
      if(!value)continue;
      if(result.empty())result.resize(n/page);
      result[at/page]=std::move(value);
    }
    if(result.empty())++stats_.rule_fallbacks;
    return result;
  }
  void record_return(std::size_t n,bool pinned) noexcept {
    stats_.returned_bytes+=n;
    if(pinned) stats_.pinned_bytes+=n;
  }

  void read(From caller,U addr,std::uint8_t* out,std::size_t n) {
    // Short descriptor reads and long scatter/gather spans keep their usual
    // transactional behaviour. A worker never touches the shared witness.
    if (cosmic_pc::tls_ram_lane || n!=page || addr%page || !out) {
      ram_.read_block(addr,out,n);return;
    }
    // A snapshot and second copy cannot amortize themselves on disjoint
    // streams. Probe a bounded window and stop after fewer than 1 in 6
    // cross-device hits. Repeated addresses only re-arm the proof, never
    // authorize reuse. Drop the old witness whenever sampling stops.
    if (samples_==64) {
      if (benefit_*6<samples_) {quiet_=2048;version_=0;}
      samples_=benefit_=0;
    }
    if (quiet_) {
      if ((quiet_&15u)==0) nearby_=0;
      if (last_==addr && last_from_!=caller) ++nearby_;
      last_=addr;last_from_=caller;
      --quiet_;
      if (nearby_>=3) quiet_=0;
      ++stats_.suppressed;
      ram_.read_block(addr,out,n);return;
    }
    ++samples_;
    ++stats_.probes;
    std::optional<mundo_x::EtherSeedPageV1> live;
    try{live=ram_.seed_page_snapshot(addr);}
    catch(const std::bad_alloc&){ /* optional witness */ }
    if(!live){
      if(address_==addr) version_=0;
      ++stats_.bypass;ram_.read_block(addr,out,n);return;
    }
    if(version_ && address_==addr && source_!=caller){
      if(version_==ram_.code_page_version(addr) && saved_ &&
         qssd_seed::same_snapshot(*live,*saved_)){
        std::memcpy(out,bytes_.data(),page);
        ++stats_.hits;++benefit_;
        if(source_==From::Video)++stats_.from_video;else ++stats_.from_disk;
        return;
      }
      ++stats_.stale;
    }
    // Never install a witness until a full ordinary-RAM read has succeeded.
    ++stats_.misses;
    ram_.read_block(addr,out,n);
    const auto stamp=ram_.watch_code_page(addr);
    if(!stamp){version_=0;return;}
    version_=0;
    std::memcpy(bytes_.data(),out,page);
    saved_=std::move(live);
    source_=caller;address_=addr;version_=stamp;
  }
 private:
  struct Entry { std::shared_ptr<const RepeatingPage> value; unsigned users=0; };
  std::shared_ptr<const RepeatingPage> word_operand(From caller,std::size_t n,U word) {
    Entry* match=nullptr;
    for(auto& entry:entries_) {
      if(entry.value && entry.value->word()==word && 8%entry.value->period()==0) {
        match=&entry; break;
      }
    }
    return acquire(caller,n,match,word,false);
  }
  template<class Operand>
  std::shared_ptr<const RepeatingPage> acquire(From caller,std::size_t n,Entry* match,
                                               const Operand& input,bool dense) {
    const unsigned bit=caller==From::Disk?1u:2u;
    if(match) {
      ++stats_.reused;
      if(dense) ++stats_.dense_reused;
      if(match->users & (bit^3u)) ++stats_.shared;
      match->users|=bit;
    } else {
      std::shared_ptr<const RepeatingPage> value;
      try { value=std::make_shared<const RepeatingPage>(input); }
      catch(const std::bad_alloc&) { return {}; }
      match=&entries_[next_++%entries_.size()];
      *match={std::move(value),bit};
      ++stats_.patterns;
      if(dense) ++stats_.dense_learned;
    }
    (caller==From::Disk?stats_.disk_bytes:stats_.gpu_bytes)+=n;
    return match->value;
  }
  // The owner keeps mappings stable until the proof is finished. QRAM
  // may compact a dense REP MOVS result into an Ether connector at retirement.
  // Resolve only already-present bytes; never pull a device or backing page
  // into RAM for speculation. Ordinary seeds keep the prior hint path.
  bool local_page(U addr,std::uint8_t* out) const {
    if(!ram_.connector_pages())return false;
    cosmic_pc::MemoryFabric::ResidentReadView view;
    std::uint8_t first;
    if(ram_.try_read_view_or_value(addr,&first,1,view)==
       cosmic_pc::MemoryFabric::ReadResolution::InlineValue)return false;
    try { return ram_.try_read_present_ram_block(addr,out,page); }
    catch(const std::exception&) { return false; }
  }
  std::shared_ptr<const RepeatingPage> dense_operand(From caller,U addr,std::size_t n) {
    const auto first=ram_.resident_read_view(addr,page,false);
    RepeatingPage::Page decoded;
    const auto decode=[&](std::size_t off,std::size_t count) {
      if(first.xor_base)
        cosmic_pc::ram_bus::transfer_with_basis(decoded.data()+off,first.bytes+off,first.xor_base+off,count);
      else std::memcpy(decoded.data()+off,first.bytes+off,count);
    };
    // The 64-byte prefix can only reject or propose a period. A match
    // must also satisfy the identity over the entire logical page.
    constexpr std::size_t limit=32, probe=2*limit;
    if(first.bytes)decode(0,probe);
    else if(!local_page(addr,decoded.data()))return {};
    ++stats_.dense_trials;
    if(!std::memchr(decoded.data()+1,decoded[0],limit))return {};
    std::size_t p=1;
    for(;p<=limit;++p)
      if(decoded[p]==decoded[0] && !std::memcmp(decoded.data(),decoded.data()+p,probe-p))break;
    if(p>limit)return {};
    if(first.bytes)decode(probe,page-probe);
    if(std::memcmp(decoded.data()+probe-p,decoded.data()+probe,page-probe))return {};
    // Equal storage representations suffice only with the same basis.
    // This enforces a fresh phase at each 4 KiB boundary, as in QSSD.
    for(std::size_t at=page;at<n;at+=page) {
      const auto other=ram_.resident_read_view(addr+at,page,false);
      if(first.bytes && other.bytes && other.xor_base==first.xor_base) {
        if(std::memcmp(first.bytes,other.bytes,page))return {};
      } else {
        RepeatingPage::Page next;
        if(!local_page(addr+at,next.data()) || std::memcmp(decoded.data(),next.data(),page))return {};
      }
    }
    Entry* match=nullptr;
    for(auto& entry:entries_) {
      if(entry.value && entry.value->period()==p &&
         !std::memcmp(entry.value->data(),decoded.data(),p)) { match=&entry;break; }
    }
    return acquire(caller,n,match,decoded,true);
  }
  // At most 128 KiB of cached page payload, allocated on demand. Small
  // alternating sets share the full page and its derived disk metadata.
  std::array<Entry,32> entries_{};
  unsigned next_=0;
  cosmic_pc::MemoryFabric& ram_;
  std::array<std::uint8_t,page> bytes_{};
  std::optional<mundo_x::EtherSeedPageV1> saved_;
  U version_=0,address_=0;
  U last_=~U{0};
  From last_from_=From::Video;
  unsigned samples_=0,benefit_=0,quiet_=0,nearby_=0;
  From source_=From::Video;
  Stats stats_{};
  std::unique_ptr<DmaDigests> work_;
};
}
