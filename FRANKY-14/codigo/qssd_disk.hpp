#pragma once
#include "host_media.hpp"
// C03: persistent QSSD-backed block device for a real x86 guest.
// Uses the pinned qssd::StateBus for immutable committed disk epochs.
// Records carry exact guest bytes as raw data, references, or reconstructible rules.
#include "block_disk.hpp"
#include "qssd_seed_rule.hpp"
#include "qssd_mundo_x.hpp"
#include "qssd_flow.hpp"
#include "qssd_tree_store.hpp"
#include "qssd_forest_store.hpp"
#include <random>
#include "smp_workers.hpp"
#include "qssd/device_clock.hpp"
#include "qssd/state_bus.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <shared_mutex>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <sys/file.h>
#include <filesystem>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/falloc.h>
#endif

#ifndef REVERSE_WINDOWS_QSSD_READ_EXTENTS
#define REVERSE_WINDOWS_QSSD_READ_EXTENTS 1
#endif
#ifndef REVERSE_WINDOWS_QSSD_REPEAT_HASH
#define REVERSE_WINDOWS_QSSD_REPEAT_HASH 0
#endif
#ifndef REVERSE_WINDOWS_QSSD_DIGEST8
#define REVERSE_WINDOWS_QSSD_DIGEST8 1
#endif

namespace reverse_windows {
// A value, not a hint about mutable guest memory. One immutable LE page and
// its exact on-disk metadata can serve several independent DMA consumers.
// One bounded window per VM, never global or shared with background jobs.
// This is only a memo of FNV content digests. A byte comparison of each
// complete captured page (not an address, version or digest match) is the
// authority for reuse. Device-specific record checksums are always computed.
class DmaDigests final {
 public:
  std::uint64_t hits() const noexcept { return hits_; }
  std::uint64_t computed() const noexcept { return computed_; }
 private:
  friend class QssdDisk;
  std::mutex scratch_mutex_;
  static constexpr std::size_t pages=16;
  std::array<std::uint8_t,pages*4096> data_;
  std::array<std::uint64_t,pages> hashes_{};
  std::size_t used_=0;
  unsigned streak_=0;
  bool video_=false;
  std::uint64_t hits_=0,computed_=0;
};

class RepeatingPage final {
 public:
  using Page = std::array<std::uint8_t,qssd_seed::block_bytes>;
  explicit RepeatingPage(std::uint64_t word) noexcept;
  explicit RepeatingPage(const Page& page);
  std::size_t period() const noexcept { return period_; }
  std::uint64_t word() const noexcept { return word_; }
  const std::uint8_t* data() const noexcept { return bytes_.data(); }
 private:
  friend class QssdDisk;
  const std::uint64_t word_;
  const Page bytes_;
  const std::uint64_t hash_;
  const std::size_t period_;
  const std::uint64_t word_xor_;
};

class QssdDisk final : public BlockDisk {
  friend class RepeatingPage;
 public:
  enum class Access { ReadWrite, ReadOnly };
  static constexpr std::uint64_t kSectorSize = 512, kBlockSize = qssd_seed::block_bytes;
  static constexpr std::uint64_t kGiB = 1024ULL * 1024ULL * 1024ULL;
  static constexpr std::uint64_t kMaxLogicalBytes = 8ULL << 50;
  static constexpr std::size_t kMaxTransactionBlocks = 128;
  static constexpr std::size_t kMaxTransactionBytes = kMaxTransactionBlocks * kBlockSize;
  static constexpr std::size_t kMaxBulkTransactionBlocks = 2048;
  static constexpr std::size_t kMaxBulkTransactionBytes = kMaxBulkTransactionBlocks * kBlockSize;
  struct SeedStats {
    std::uint64_t records=0, blocks=0, payload_bytes=0;

    void add(std::uint64_t count,std::size_t bytes) noexcept {
      ++records;
      blocks+=count;
      payload_bytes+=bytes;
    }
  };
  enum class Format : unsigned { Classic=1, MundoX=2, MundoXTree=3, MundoXForest=4 };
  struct DeltaStats {
    std::uint64_t records=0, payload_bytes=0;
    std::uint64_t saved_bytes() const noexcept { return kBlockSize*records-payload_bytes; }
    void add(std::size_t bytes) noexcept { ++records; payload_bytes+=bytes; }
  };
  struct Stats {
    std::uint64_t logical_bytes, physical_bytes, commits, raw_blocks;
    std::uint64_t zero_blocks, pattern_blocks, deduplicated_blocks, qssd_serial;
    SeedStats seeds;
    DeltaStats deltas;
  };
  struct RecoveryStats {
    bool used_checkpoint=false;
    std::uint64_t replayed_records=0, checkpoint_blocks=0;
    std::uint64_t verified_prefix_bytes=0;
  };
  struct CompactResult {
    std::uint64_t before_bytes=0, after_bytes=0, live_blocks=0;
    std::uint64_t old_commits=0, compact_commits=0, generation=0;
    bool replaced=false, checkpoint_saved=false;
  };
  struct CacheStats {
    std::uint64_t hits=0, misses=0, resident_blocks=0, resident_bytes=0;
  };
  struct IoStats {
    std::uint64_t read_calls,read_bytes,write_calls,write_bytes,sync_calls;
    std::uint64_t read_ns,write_ns,sync_ns;
  };
  struct ParallelIoStats {
    std::uint64_t read_runs=0,write_transactions=0,read_bytes=0,write_bytes=0;
    unsigned peak_workers=0;
  };
  // These counters describe successfully committed writes. record_bytes is
  // the actual Seeded record length (header+recipe+footer), excluding the
  // transaction's shared Commit record; it is not a logical byte equivalent.
  struct SeedHintStats {
    std::uint64_t offered_pages=0,accepted_pages=0,invalid_pages=0,mismatch_pages=0;
    std::uint64_t verified_bytes=0,recipe_bytes=0,record_bytes=0;
    std::uint64_t skipped_dedup_hints=0;
  };
  // What describe() said the requested blocks are.
  struct DescribeStats {
    std::uint64_t calls = 0, declined = 0;
    std::uint64_t zero_blocks = 0, pattern_blocks = 0, seeded_blocks = 0, raw_blocks = 0, reference_blocks = 0;
  };
  // The journal as an immutable source of the state domain. A record offset
  // names content that never changes while this volume is open: the journal
  // only appends and compaction replaces files offline.
  class JournalSource final : public mundo_x::state::Source {
   public:
    // Reserve the upper half of the immutable slot for reconstructed pages.
    // Addresses derive from journal offsets, never LBAs or a process-local ID.
    static constexpr std::uint64_t projected=std::uint64_t{1}<<47;
    JournalSource(std::uint64_t authority, const QssdDisk* volume)
        : authority_(authority), volume_(volume), fd_(volume->fd_) {}
    std::uint64_t authority() const noexcept override { return authority_; }
    std::uint64_t bytes() const noexcept override { return std::uint64_t{1} << 48; }
    bool read(std::uint64_t offset, std::uint8_t* output, std::size_t count) const override {
      if (offset>bytes() || count>bytes()-offset || (!output&&count)) return false;
      if (offset>=projected) {
        std::shared_lock<std::shared_mutex> guard(lifetime_);
        if (!volume_) return false;
        try {
          const auto end=volume_->states_.snapshot()->value->end;
          while(count) {
            const auto journal=(offset-projected)/kBlockSize;
            const auto inside=std::size_t(offset%kBlockSize);
            const auto n=std::min(count,kBlockSize-inside);
            if(journal<kHeader || journal>=end)return false;
            const auto page=volume_->cached_decode<true>(journal,end);
            std::memcpy(output,page->data()+inside,n);
            output+=n;offset+=n;count-=n;
          }
          reads_.fetch_add(1,std::memory_order_relaxed);
          return true;
        } catch(const std::exception&) {return false;}
      }
      if(count>projected-offset)return false;
      std::shared_lock<std::shared_mutex> guard(lifetime_);
      const int fd = fd_.load(std::memory_order_acquire);
      if (fd < 0) return false;
      std::size_t done = 0;
      while (done < count) {
        const auto got = ::pread(fd, output + done, count - done, static_cast<off_t>(offset + done));
        if (got < 0) { if (errno == EINTR) continue; return false; }
        if (!got) break;  // past the end of the journal: nothing cites these bytes
        done += static_cast<std::size_t>(got);
      }
      if (done < count) std::memset(output + done, 0, count - done);
      reads_.fetch_add(1, std::memory_order_relaxed);
      return true;
    }
    std::uint64_t reads() const noexcept { return reads_.load(std::memory_order_relaxed); }
    void close() noexcept {
      std::unique_lock<std::shared_mutex> guard(lifetime_);
      volume_=nullptr;
      fd_.store(-1,std::memory_order_release);
    }

   private:
    const std::uint64_t authority_;
    mutable std::shared_mutex lifetime_;
    const QssdDisk* volume_;
    std::atomic<int> fd_;
    mutable std::atomic<std::uint64_t> reads_{0};
  };
  struct XorSummary {
    std::uint64_t revision=0,word=0,nonzero_blocks=0;
    unsigned parity=0;
  };


 private:
  // Immutable 16-way radix nodes allow COW block-index updates in O(log16 blocks).
  // Old qSSD epoch views retain the exact old block map without copying a disk.
  enum Kind : std::uint32_t { Raw=1, Zero=2, Pattern=3, Reference=4, Commit=5, Seeded=6, Delta=7 };
  struct Ref {
    std::uint64_t offset=0,word_xor=0;
    Kind kind=Zero;
  };
  using TreeLinks=std::array<std::uint64_t,16>;
  struct Node {
    std::array<std::shared_ptr<const Node>, 16> children{};
    std::shared_ptr<const TreeLinks> links;
    Ref ref{};
    std::uint64_t word_xor=0,nonzero_blocks=0;
    // Set before a newly created node becomes visible to an epoch.
    mutable std::uint64_t stored_at=0;
  };
  using NodePtr=std::shared_ptr<const Node>;
  struct ForestView {
    std::array<NodePtr,qssd_forest::region_count> roots{};
    std::array<std::uint64_t,qssd_forest::region_count> versions{};
  };
  struct Epoch {
    NodePtr root;
    std::uint64_t commit_id=0;
    std::uint64_t commits=0, raw=0, zeros=0, patterns=0, refs=0, end=kHeader;
    SeedStats seeds;
    DeltaStats deltas;
    std::uint64_t stored_bytes=0;
    std::shared_ptr<const ForestView> forest;
  };
  struct Record {
    Kind kind;
    std::uint64_t block, digest, reference, offset, next;
    std::vector<std::uint8_t> payload;
  };

  // Identify a writer independently of its volume. Two copies of the same
  // image can diverge even at equal lengths and transaction counts.
  static std::uint64_t new_id() {
    std::random_device number;
    const auto hi=std::uint64_t(number())<<32;
    const auto id=hi|number();
    return id?id:1;
  }
  std::uint64_t writer_id_=0;
  static constexpr std::size_t kHeader=64, kRecHeader=40, kRecFooter=16;
  static constexpr std::uint32_t kSeparateRawContent=1;
  static constexpr std::size_t kRawRecordBytes=kRecHeader+kBlockSize+kRecFooter;
  static constexpr std::size_t kLegacyIndexHeader=112, kSeedIndexHeader=128, kIndexEntry=16;
  // RQIX0003: the index carries each live block's complete reference (offset, XOR word, kind)
  // and the dedup window, so opening needs no record read. Every record is still verified,
  // both checksums and its block address, when the guest reads it (read_raw_run, decode).
  static constexpr std::size_t kIndexHeaderV3=160, kIndexEntryV3=32, kDedupEntryV3=16;
  // Save the index again once the journal grew this much past it (Android may kill the app).
  static constexpr std::uint64_t kIndexRefreshBytes=64ULL<<20;
  static constexpr std::uint64_t kFNVStart=14695981039346656037ULL;
  static constexpr std::uint64_t kFNVPrime=1099511628211ULL;
  static constexpr std::size_t kDigestLanes=REVERSE_WINDOWS_QSSD_DIGEST8 ? 8 : 4;
  static constexpr std::size_t kBulkPagesPerWorker=64;

  static constexpr std::size_t kDedupWindow=4096;
  static constexpr std::size_t kReadCacheBlocks=128; // 512 KiB bounded data
  static constexpr std::size_t kReadCacheBytes=kReadCacheBlocks*kBlockSize;
  static constexpr std::size_t kVerifiedRunBlocks=16;
  static_assert(kVerifiedRunBlocks*kRawRecordBytes + kBlockSize <= kReadCacheBytes);
  int fd_=-1;
  const Access access_;
  Format format_=Format::Classic;
  std::filesystem::path path_;
  const std::shared_ptr<SmpWorkers> bulk_workers_;
  const std::optional<std::uint64_t> write_seed_;
  std::uint64_t capacity_=0, committed_end_=kHeader, generation_=0, volume_id_=0;
  bool rollback_pending_=false;
  bool journal_synced_=false;
  qssd_tree::Root tree_root_;
  std::optional<std::uint64_t> rejected_tree_root_;
  std::array<qssd_forest::Head,qssd_forest::region_count> forest_heads_{};
  std::array<std::optional<std::uint64_t>,qssd_forest::region_count> rejected_forest_heads_{};
  std::array<std::mutex,qssd_forest::region_count> forest_regions_;
  std::mutex forest_publication_;
  SmpWorkers forest_workers_{2};
  static constexpr std::size_t kTreeNodeBytes=448, kTreeCacheNodes=1024;
  static constexpr std::uint64_t kTreeZero=1;
  mutable std::mutex tree_cache_mutex_;
  mutable std::unordered_map<std::uint64_t,NodePtr> tree_cache_;
  mutable std::deque<std::uint64_t> tree_fifo_;
  unsigned index_levels_=8;
  RecoveryStats recovery_{};
  qssd_mx::CommitOrder order_;
  std::atomic<std::uint64_t> group_index_nodes_saved_{0};
  // Only disposable lookup hints are shared while preparing. Their lock
  // is never held across publication, fsync, or waiting for a turn.
  std::shared_mutex hints_mutex_;
  // Readers can observe immutable qSSD epochs while the journal appends.
  // Maintenance is offline, so no live-fd replacement is performed.

  qssd::StateBus<Epoch> states_{Epoch{}, 32};
  mutable std::mutex describe_mutex_;
  mutable std::shared_ptr<JournalSource> journal_source_;
  mutable DescribeStats describe_stats_;
  std::deque<std::pair<std::uint64_t,std::uint64_t>> dedup_fifo_;
  std::uint64_t index_end_=0;  // journal end covered by the index on disk (.rqix)
  std::unordered_map<std::uint64_t,std::vector<std::uint64_t>> dedup_;
  struct ContentHint {std::uint64_t hash=0,offset=0;};
  std::array<ContentHint,kDedupWindow> forest_hints_{};
  using BlockData=std::array<std::uint8_t,kBlockSize>;
  // Hints only. Each points at an immutable RAW in this volume. The writer
  // borrows the decoded cache; evicting a page loses an opportunity, never data.
  struct Anchor { std::uint64_t lba=0, offset=0; std::weak_ptr<const BlockData> data; };
  std::array<Anchor,128> anchors_{};
  Anchor last_raw_;
  static_assert(kBlockSize==qssd_mx::Patch::page);
  mutable std::mutex cache_mutex_;
  // One immutable, fully validated RAW shared by successive delta records.
  mutable std::uint64_t verified_basis_offset_=0;
  mutable std::shared_ptr<const BlockData> verified_basis_;
  mutable std::unordered_map<std::uint64_t,std::shared_ptr<const BlockData>> read_cache_;
  mutable std::deque<std::uint64_t> read_fifo_;
  mutable std::vector<std::uint8_t> verified_raw_;
  mutable std::uint64_t verified_offset_=0,verified_block_=0;
  mutable std::atomic<std::uint64_t> cache_hits_{0},cache_misses_{0};
  struct IoCounters {
    std::atomic<std::uint64_t> calls{0},bytes{0},ns{0};
    void add(std::size_t length,std::chrono::steady_clock::time_point started) noexcept {
      calls.fetch_add(1,std::memory_order_relaxed);
      bytes.fetch_add(length,std::memory_order_relaxed);
      ns.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now()-started).count(),std::memory_order_relaxed);
    }
  };
  mutable IoCounters physical_reads_,physical_writes_,physical_syncs_;
  struct ParallelCounters {
    std::atomic<std::uint64_t> operations{0},bytes{0};
  };
  mutable ParallelCounters parallel_reads_,parallel_writes_;
  mutable std::atomic<unsigned> bulk_peak_workers_{0};
  struct SeedHintCounters {
    std::atomic<std::uint64_t> offered{0},accepted{0},invalid{0},mismatch{0};
    std::atomic<std::uint64_t> verified{0},recipe{0},record{0},skipped_dedup{0};
    void add(const SeedHintStats& value) noexcept {
      offered.fetch_add(value.offered_pages,std::memory_order_relaxed);
      accepted.fetch_add(value.accepted_pages,std::memory_order_relaxed);
      invalid.fetch_add(value.invalid_pages,std::memory_order_relaxed);
      mismatch.fetch_add(value.mismatch_pages,std::memory_order_relaxed);
      verified.fetch_add(value.verified_bytes,std::memory_order_relaxed);
      recipe.fetch_add(value.recipe_bytes,std::memory_order_relaxed);
      record.fetch_add(value.record_bytes,std::memory_order_relaxed);
      skipped_dedup.fetch_add(value.skipped_dedup_hints,std::memory_order_relaxed);
    }
  } seed_hints_;

  bool tree_format() const noexcept {return format_==Format::MundoXTree;}
  bool forest_format() const noexcept {return format_==Format::MundoXForest;}
  bool indexed_format() const noexcept {return tree_format()||forest_format();}
  bool has_mundo_x_rules() const noexcept {return format_!=Format::Classic;}
  static constexpr auto kPagesPerTile=qssd_forest::kTileBytes/kBlockSize;
  static std::uint64_t region_block(std::uint64_t block) noexcept {
    return block/(kPagesPerTile*qssd_forest::region_count)*kPagesPerTile+block%kPagesPerTile;
  }


  static std::uint32_t u32(const std::uint8_t* p) {
    std::uint32_t v=0;
    for(unsigned i=0;i<4;++i) v|=std::uint32_t(p[i])<<(i*8);
    return v;
  }
  static std::uint64_t u64(const std::uint8_t* p) {
    std::uint64_t v=0;
    for(unsigned i=0;i<8;++i) v|=std::uint64_t(p[i])<<(i*8);
    return v;
  }
  static void put32(std::uint8_t* p, std::uint32_t v) {
    for(unsigned i=0;i<4;++i)p[i]=std::uint8_t(v>>(i*8));
  }
  static void put64(std::uint8_t* p, std::uint64_t v) {
    for(unsigned i=0;i<8;++i)p[i]=std::uint8_t(v>>(i*8));
  }
  static std::uint64_t digest_update(std::uint64_t h,const std::uint8_t* p,std::size_t n) {
    for(std::size_t i=0;i<n;++i){h^=p[i];h*=kFNVPrime;}
    return h;
  }
  static std::uint64_t digest(const std::uint8_t* p,std::size_t n) {
    return digest_update(kFNVStart,p,n);
  }
  std::uint64_t data_check(const std::uint8_t* p,std::size_t n) const {
    return forest_format()?qssd_forest::checksum(p,n):digest(p,n);
  }
  static std::array<std::uint64_t,kDigestLanes> digest_four(
      const std::array<const std::uint8_t*,kDigestLanes>& data,std::size_t size) noexcept {
    // Independent streams hide multiplication latency. Every stream still
    // uses the identical byte order and on-disk FNV-1a initial value.
    auto a=kFNVStart,b=kFNVStart,c=kFNVStart,d=kFNVStart;
#if REVERSE_WINDOWS_QSSD_DIGEST8
    auto e=kFNVStart,f=kFNVStart,g=kFNVStart,h=kFNVStart;
#endif
    for(std::size_t i=0;i<size;++i){
      a=(a^data[0][i])*kFNVPrime;
      b=(b^data[1][i])*kFNVPrime;
      c=(c^data[2][i])*kFNVPrime;
      d=(d^data[3][i])*kFNVPrime;
#if REVERSE_WINDOWS_QSSD_DIGEST8
      e=(e^data[4][i])*kFNVPrime;
      f=(f^data[5][i])*kFNVPrime;
      g=(g^data[6][i])*kFNVPrime;
      h=(h^data[7][i])*kFNVPrime;
#endif
    }
#if REVERSE_WINDOWS_QSSD_DIGEST8
    return {a,b,c,d,e,f,g,h};
#else
    return {a,b,c,d};
#endif
  }
  static std::array<std::uint64_t,kDigestLanes> digest_batch(
      const std::array<const std::uint8_t*,kDigestLanes>& data,
      std::size_t count,std::size_t size) noexcept {
    if(count==kDigestLanes)return digest_four(data,size);
    std::array<std::uint64_t,kDigestLanes> result{};
    std::size_t lane=0;
#if REVERSE_WINDOWS_QSSD_DIGEST8
    // Keep the four-stream path for a 4..7-record tail. A wider batch never
    // reads a missing record or turns the old four-stream case into scalar IO.
    if(count>=4){
      auto a=kFNVStart,b=kFNVStart,c=kFNVStart,d=kFNVStart;
      for(std::size_t i=0;i<size;++i){
        a=(a^data[0][i])*kFNVPrime;
        b=(b^data[1][i])*kFNVPrime;
        c=(c^data[2][i])*kFNVPrime;
        d=(d^data[3][i])*kFNVPrime;
      }
      result[0]=a;result[1]=b;result[2]=c;result[3]=d;
      lane=4;
    }
#endif
    for(;lane<count;++lane)result[lane]=digest(data[lane],size);
    return result;
  }
  template<class Address,class Store>
  static void digest_range(std::size_t first,std::size_t end,std::size_t size,
                           const Address& address,const Store& store) {
    std::size_t index=first;
    for(;end-index>=kDigestLanes;index+=kDigestLanes){
      std::array<const std::uint8_t*,kDigestLanes> blocks{};
      for(std::size_t lane=0;lane<kDigestLanes;++lane)blocks[lane]=address(index+lane);
      const auto values=digest_four(blocks,size);
      for(std::size_t lane=0;lane<kDigestLanes;++lane)store(index+lane,values[lane]);
    }
    if(index<end){
      std::array<const std::uint8_t*,kDigestLanes> blocks{};
      const auto count=end-index;
      for(std::size_t lane=0;lane<count;++lane)blocks[lane]=address(index+lane);
      const auto values=digest_batch(blocks,count,size);
      for(std::size_t lane=0;lane<count;++lane)store(index+lane,values[lane]);
    }
  }
  template<class Work>
  unsigned run_bulk(std::size_t pages,const Work& work) const {
    const auto wanted=static_cast<unsigned>(pages/kBulkPagesPerWorker);
    if(bulk_workers_&&wanted>=2){
      const auto groups=(pages+kDigestLanes-1)/kDigestLanes;
      const auto lanes=bulk_workers_->try_run(wanted,[&](unsigned lane,unsigned count){
        const auto first=(groups*lane/count)*kDigestLanes;
        const auto end=std::min(pages,(groups*(lane+1)/count)*kDigestLanes);
        work(first,end);
      });
      if(lanes)return lanes;
    }
    work(0,pages);
    return 1;
  }
  void record_parallel(ParallelCounters& counters,unsigned lanes,std::size_t bytes) const noexcept {
    if(lanes<2)return;
    counters.operations.fetch_add(1,std::memory_order_relaxed);
    counters.bytes.fetch_add(bytes,std::memory_order_relaxed);
    auto peak=bulk_peak_workers_.load(std::memory_order_relaxed);
    while(peak<lanes&&!bulk_peak_workers_.compare_exchange_weak(peak,lanes,std::memory_order_relaxed)){}
  }
  static std::uint64_t fd_digest(int fd,std::uint64_t end,IoCounters* measurement=nullptr) {
    std::array<std::uint8_t,65536> page{};
    auto h=kFNVStart;
    for(std::uint64_t pos=0;pos<end;) {
      const auto chunk=std::size_t(std::min<std::uint64_t>(end-pos,page.size()));
      read_all(fd,pos,page.data(),chunk,measurement);
      h=digest_update(h,page.data(),chunk);
      pos+=chunk;
    }
    return h;
  }
  static void fsync_parent(const std::filesystem::path& path) {
    auto parent=path.parent_path();
    if(parent.empty())parent=".";
    int dir=::open(parent.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(dir<0)throw std::system_error(errno,std::generic_category(),"QSSD open parent for sync");
    const bool ok=::fsync(dir)==0;
    const int error=errno;
    ::close(dir);
    if(!ok)throw std::system_error(error,std::generic_category(),"QSSD directory sync");
  }
  static std::filesystem::path temp_name(const std::filesystem::path& path,const char* suffix) {
    static std::atomic<unsigned long long> counter{0};
    return path.string()+suffix+"."+std::to_string(::getpid())+"."+
           std::to_string(counter.fetch_add(1,std::memory_order_relaxed));
  }

  static void check_path(const std::filesystem::path& p) {
    if(p.empty()||p.extension()!=".rqvd")
      throw std::invalid_argument("QSSD disk must be an explicit .rqvd regular file");
  }
  static void read_all(int fd,std::uint64_t off,void* ptr,std::size_t size,
                       IoCounters* measurement=nullptr) {
    auto* out=static_cast<std::uint8_t*>(ptr);
    for(std::size_t done=0;done<size;) {
      const auto started=measurement?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
      const auto n=::pread(fd,out+done,size-done,static_cast<off_t>(off+done));
      const auto error=errno;
      if(measurement)measurement->add(n>0?std::size_t(n):0,started);
      if(n<0&&error==EINTR)continue;
      if(n<=0)throw std::runtime_error("QSSD truncated or unreadable block record");
      done+=static_cast<std::size_t>(n);
    }
  }
  static void write_all(int fd,std::uint64_t off,const void* ptr,std::size_t size,
                        IoCounters* measurement=nullptr) {
    const auto* in=static_cast<const std::uint8_t*>(ptr);
    for(std::size_t done=0;done<size;) {
      const auto started=measurement?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
      const auto n=::pwrite(fd,in+done,size-done,static_cast<off_t>(off+done));
      const auto error=errno;
      if(measurement)measurement->add(n>0?std::size_t(n):0,started);
      if(n<0&&error==EINTR)continue;
      if(n<=0)throw std::system_error(n<0?error:EIO,std::generic_category(),"QSSD write");
      done+=static_cast<std::size_t>(n);
    }
  }
  int sync_volume() noexcept {
    const auto started=std::chrono::steady_clock::now();
    const auto result=::fsync(fd_);
    const auto error=errno;
    journal_synced_=result==0;
    physical_syncs_.add(0,started);
    errno=error;
    return result;
  }
  bool sync_forest() noexcept {
    const auto started=std::chrono::steady_clock::now();
    const auto result=::fdatasync(fd_);
    const auto error=errno;
    physical_syncs_.add(0,started);
    errno=error;
    return result==0;
  }
  using RegionLocks=std::array<std::unique_lock<std::mutex>,qssd_forest::region_count>;
  RegionLocks lock_forest(std::uint64_t mask) {
    RegionLocks held;
    for(unsigned i=0;i<held.size();++i)
      if(mask&(std::uint64_t{1}<<i))held[i]=std::unique_lock<std::mutex>(forest_regions_[i]);
    return held;
  }
  bool discard_forest_head(unsigned owner) noexcept {
    auto& rejected=rejected_forest_heads_[owner];
    if(!rejected)return true;
    try{
      const std::array<std::uint8_t,8> erased{};
      write_all(fd_,qssd_forest::head_slot(owner,*rejected),erased.data(),erased.size(),&physical_writes_);
      if(!sync_forest())return false;
      rejected.reset();
      return true;
    }catch(const std::exception&){return false;}
  }
  class ForestFence {
    std::mutex mutex_;
    std::condition_variable finished_;
    unsigned remaining_;
    bool pending_=false,done_=false,durable_=false;
   public:
    explicit ForestFence(unsigned count):remaining_(count){}
    bool arrive(QssdDisk& disk,bool ready) {
      std::unique_lock<std::mutex> lock(mutex_);
      pending_|=ready;
      if(--remaining_==0){
        const auto needs_sync=pending_;
        lock.unlock();
        const auto ok=!needs_sync||disk.sync_forest();
        lock.lock();
        durable_=ok;
        done_=true;
        finished_.notify_all();
      }else finished_.wait(lock,[&]{return done_;});
      return durable_;
    }
  };
  struct ForestArrival {
    QssdDisk& disk;
    ForestFence* wave;
    bool regions_held=false;
    ~ForestArrival(){if(wave)(void)wave->arrive(disk,false);}
    bool sync() {
      if(!wave)return disk.sync_forest();
      auto* fence=std::exchange(wave,nullptr);
      return fence->arrive(disk,true);
    }
  };
  // Called in the publication turn. A failed recovery must stay pending until the
  // append is discarded durably, before another write or guest flush succeeds.
  bool discard_uncommitted_tail() noexcept {
    if(tree_format()) {
      if(!rejected_tree_root_)return true;
      try {
        const std::array<std::uint8_t,8> invalid{};
        write_all(fd_,qssd_tree::root_slot(*rejected_tree_root_),invalid.data(),invalid.size(),
                  &physical_writes_);
        if(sync_volume()!=0)return false;
        rejected_tree_root_.reset();
        return true;
      }catch(const std::exception&){return false;}
    }
    if(!rollback_pending_)return true;
    if(::ftruncate(fd_,static_cast<off_t>(committed_end_))!=0||sync_volume()!=0)return false;
    rollback_pending_=false;
    return true;
  }
  std::uint64_t file_size() const {
    struct stat info{};
    if(::fstat(fd_,&info)!=0||info.st_size<0)throw std::runtime_error("QSSD stat failed");
    return static_cast<std::uint64_t>(info.st_size);
  }
  std::uint64_t tree_storage_bytes() const noexcept {
    struct stat info{};
    if(::fstat(fd_,&info)==0&&info.st_blocks>=0)return std::uint64_t(info.st_blocks)*kSectorSize;
    return states_.snapshot()->value->stored_bytes+qssd_tree::data_begin;
  }
  static bool stored_kind(std::uint32_t kind) noexcept {
    return kind>=Raw&&kind<=Delta&&kind!=Commit;
  }
  static bool tree_page_address(std::uint64_t page,std::uint32_t kind) noexcept {
    return stored_kind(kind)&&(page>=qssd_tree::data_begin||(kind==Zero&&page==kTreeZero));
  }
  NodePtr load_tree_node(std::uint64_t offset,unsigned level) const {
    {
      std::lock_guard<std::mutex> guard(tree_cache_mutex_);
      const auto found=tree_cache_.find(offset);
      if(found!=tree_cache_.end())return found->second;
    }
    if(offset<qssd_tree::data_begin||offset%64)
      throw std::runtime_error("QSSD invalid tree node address");
    std::array<std::uint8_t,kTreeNodeBytes> bytes{};
    read_all(fd_,offset,bytes.data(),bytes.size(),&physical_reads_);
    if(std::memcmp(bytes.data(),"RQXN0001",8)||u32(bytes.data()+8)!=level||
       u64(bytes.data()+48)!=offset||
       u64(bytes.data()+440)!=digest(bytes.data(),440))
      throw std::runtime_error("QSSD damaged tree node");
    const auto kind=u32(bytes.data()+12);
    auto node=std::make_shared<Node>();
    node->stored_at=offset;
    node->word_xor=u64(bytes.data()+32);
    node->nonzero_blocks=u64(bytes.data()+40);
    if(node->nonzero_blocks>(std::uint64_t{1}<<(level*4)))
      throw std::runtime_error("QSSD invalid tree aggregate");
    if(kind){
      const auto page=u64(bytes.data()+16);
      if(!tree_page_address(page,kind))
        throw std::runtime_error("QSSD invalid uniform tree node");
      node->ref={page,u64(bytes.data()+24),Kind(kind)};
    }else if(level==1){
      for(unsigned i=0;i<16;++i) {
        const auto* item=bytes.data()+56+i*24;
        const auto page=u64(item);
        const auto item_kind=u32(item+16);
        if(!page)continue;
        if(!tree_page_address(page,item_kind))
          throw std::runtime_error("QSSD invalid leaf entry");
        node->children[i]=uniform_node({page,u64(item+8),Kind(item_kind)},1);
      }
    }else if(level>1){
      auto links=std::make_shared<TreeLinks>();
      for(unsigned i=0;i<16;++i)(*links)[i]=u64(bytes.data()+56+i*24);
      node->links=std::move(links);
    }else throw std::runtime_error("QSSD missing tree leaf");
    std::lock_guard<std::mutex> guard(tree_cache_mutex_);
    const auto existing=tree_cache_.find(offset);
    if(existing!=tree_cache_.end())return existing->second;
    if(tree_fifo_.size()>=kTreeCacheNodes){
      tree_cache_.erase(tree_fifo_.front());
      tree_fifo_.pop_front();
    }
    tree_fifo_.push_back(offset);
    try{tree_cache_.emplace(offset,node);}
    catch(...){tree_fifo_.pop_back();throw;}
    return node;
  }
  NodePtr child(const Node* node,unsigned index,unsigned level) const {
    if(node->children[index]||!node->links)return node->children[index];
    const auto offset=(*node->links)[index];
    return offset?load_tree_node(offset,level):NodePtr{};
  }
  template<class Place>
  std::uint64_t persist_tree_node(const NodePtr& node,unsigned level,std::uint64_t prefix,
                                  const Place& place) {
    if(!node)return 0;
    if(node->stored_at)return node->stored_at;
    std::array<std::uint8_t,kTreeNodeBytes> bytes{};
    std::memcpy(bytes.data(),"RQXN0001",8);
    put32(bytes.data()+8,level);
    put64(bytes.data()+32,node->word_xor);
    put64(bytes.data()+40,node->nonzero_blocks);
    if(node->ref.offset){
      put32(bytes.data()+12,node->ref.kind);
      put64(bytes.data()+16,node->ref.offset);
      put64(bytes.data()+24,node->ref.word_xor);
    }else{
      for(unsigned i=0;i<16;++i) {
        auto* item=bytes.data()+56+i*24;
        const auto& next=node->children[i];
        if(level==1){
          if(!next)continue;
          put64(item,next->ref.offset);
          put64(item+8,next->ref.word_xor);
          put32(item+16,next->ref.kind);
        }else{
          const auto next_prefix=prefix|(std::uint64_t(i)<<((level-1)*4));
          const auto offset=next ? persist_tree_node(next,level-1,next_prefix,place) :
                            node->links ? (*node->links)[i] : 0;
          put64(item,offset);
        }
      }
    }
    const auto offset=place(bytes,prefix,level);
    node->stored_at=offset;
    return offset;
  }
  static void seal_tree_node(std::array<std::uint8_t,kTreeNodeBytes>& bytes,std::uint64_t offset) {
    put64(bytes.data()+48,offset);
    put64(bytes.data()+440,digest(bytes.data(),440));
  }
  Ref locate(const NodePtr& root,std::uint64_t block) const {
    auto node=root;
    for(unsigned level=index_levels_;node&&level&&!node->ref.offset;--level){
      node=child(node.get(),(block>>((level-1)*4))&15,level-1);
    }
    return node?node->ref:Ref{};
  }
  Ref locate(const Epoch& epoch,std::uint64_t block) const {
    if(!epoch.forest)return locate(epoch.root,block);
    const auto shard=qssd_forest::region(block*kBlockSize);
    return locate(epoch.forest->roots[shard],region_block(block));
  }
  // Valid only while the caller owns its immutable epoch. Keep the last
  // leaf group for sequential raw runs, and report the exact remaining extent
  // when an absent or uniform subtree proves that several blocks share a ref.
  // No cursor survives this read request or crosses a publication boundary.
  struct ReadCursor {
    const QssdDisk& volume;
    NodePtr root;
    unsigned levels;
    const ForestView* forest=nullptr;
    NodePtr group{};
    std::uint64_t group_index=UINT64_MAX;
    struct Extent { Ref ref; std::uint64_t blocks; };
    Extent locate(std::uint64_t block) {
      const auto tile_room=forest?kPagesPerTile-block%kPagesPerTile:UINT64_MAX;
      const auto logical_group=block>>4;
      auto node=forest?forest->roots[qssd_forest::region(block*kBlockSize)]:root;
      if(forest)block=volume.region_block(block);
      unsigned level=levels;
      if(group&&group_index==logical_group) {
        node=group;
        level=1;
      } else {
        while(node&&level>1&&!node->ref.offset) {
          node=volume.child(node.get(),(block>>((level-1)*4))&15,level-1);
          --level;
        }
        if(node&&level==1&&!node->ref.offset) {
          group=node;
          group_index=logical_group;
        }
      }
      if(!node||node->ref.offset||!level) {
        const auto width=std::uint64_t{1}<<(level*4);
        return {node?node->ref:Ref{},std::min(tile_room,width-(block&(width-1)))};
      }
      const auto slot=unsigned(block&15);
      const auto* leaf=node->children[slot].get();
      const auto ref=leaf?leaf->ref:Ref{};
      unsigned end=slot+1;
      while(end<16) {
        const auto* next=node->children[end].get();
        const auto other=next?next->ref:Ref{};
        if(other.offset!=ref.offset||other.kind!=ref.kind)break;
        ++end;
      }
      return {ref,std::min<std::uint64_t>(tile_room,end-slot)};
    }
  };
  static void copy_repeated_block(std::uint8_t* target,const BlockData& data,
                                  std::size_t start,std::size_t count) noexcept {
    // The first period is a rotated block when the request starts mid-page.
    // Doubling copies only initialized output, with disjoint source/destination
    // ranges on every memcpy and no read beyond the caller's exact count.
    const auto first=std::min<std::size_t>(count,kBlockSize-start);
    std::memcpy(target,data.data()+start,first);
    auto done=first;
    if(done<count&&start) {
      const auto tail=std::min<std::size_t>(start,count-done);
      std::memcpy(target+done,data.data(),tail);
      done+=tail;
    }
    while(done<count) {
      const auto n=std::min(done,count-done);
      std::memcpy(target+done,target,n);
      done+=n;
    }
  }
  template<class Visitor>
  void each_live(NodePtr node,unsigned level,std::uint64_t prefix,Visitor& visit) const {
    if(!node)return;
    if(node->ref.offset) {
      const auto count=std::uint64_t{1}<<(level*4);
      for(std::uint64_t i=0;i<count;++i)visit(prefix+i,node->ref.offset);
      return;
    }
    if(!level)return;
    const auto shift=(level-1U)*4U;
    for(unsigned index=0;index<16;++index)
      each_live(child(node.get(),index,level-1),level-1,prefix|(std::uint64_t(index)<<shift),visit);
  }
  template<class Visitor>
  static void each_live_ref(NodePtr node,unsigned level,std::uint64_t prefix,Visitor& visit) {
    if(!node)return;
    if(node->ref.offset) {
      const auto count=std::uint64_t{1}<<(level*4);
      for(std::uint64_t i=0;i<count;++i)visit(prefix+i,node->ref);
      return;
    }
    if(!level)return;
    const auto shift=(level-1U)*4U;
    for(unsigned index=0;index<16;++index)
      if(node->children[index])
        each_live_ref(node->children[index],level-1,prefix|(std::uint64_t(index)<<shift),visit);
  }
  static NodePtr uniform_node(Ref ref,std::uint64_t blocks) {
    auto node=std::make_shared<Node>();
    node->ref=ref;
    node->word_xor=(blocks&1U)?ref.word_xor:0;
    node->nonzero_blocks=ref.kind==Zero?0:blocks;
    return node;
  }
  NodePtr replace_contiguous(const NodePtr& node,std::uint64_t block,unsigned level,
                             const Ref* refs,std::size_t count) {
    if(!level)return uniform_node(*refs,1);
    const auto width=std::uint64_t{1}<<(level*4);
    if(count==width&&std::all_of(refs+1,refs+count,[&](const Ref& ref){return ref.offset==refs->offset;}))
      return uniform_node(*refs,width);
    auto next=std::make_shared<Node>(node?*node:Node{});
    next->stored_at=0;
    const auto shift=(level-1)*4;
    const auto stride=std::uint64_t{1}<<shift;
    // Reopen only the path touched by an overwrite of a uniform range.
    if(next->ref.offset) {
      next->children.fill(uniform_node(next->ref,stride));
      next->ref={};
    }
    while(count){
      const auto slot=(block>>shift)&15U;
      const auto run=std::min<std::uint64_t>(count,stride-(block&(stride-1)));
      auto previous=child(next.get(),slot,level-1);
      auto& child=next->children[slot];
      if(previous){
        next->word_xor^=previous->word_xor;
        next->nonzero_blocks-=previous->nonzero_blocks;
      }
      child=replace_contiguous(previous,block,level-1,refs,std::size_t(run));
      next->word_xor^=child->word_xor;
      next->nonzero_blocks+=child->nonzero_blocks;
      block+=run;refs+=run;count-=std::size_t(run);
    }
    return next;
  }
  static std::uint64_t xor_words(const std::uint8_t* data) noexcept {
    std::uint64_t aggregate=0;
    for(std::size_t offset=0;offset<kBlockSize;offset+=8){
      std::uint64_t word;
      std::memcpy(&word,data+offset,sizeof(word));
      aggregate^=word;
    }
    return u64(reinterpret_cast<const std::uint8_t*>(&aggregate));
  }
  static std::uint64_t xor_rule(const std::uint8_t* data,std::size_t period) noexcept {
    if(!period)return xor_words(data);
    // Each XOR lane repeats after period bytes even with a non-aligned motif.
    // Pairs of complete repetitions cancel. Only odd repetitions and the tail contribute.
    std::uint8_t lanes[8]{};
    constexpr auto words=kBlockSize/8;
    const auto count=((words/period)&1U?period:0)+words%period;
    for(std::size_t i=0;i<count;++i)
      for(unsigned byte=0;byte<8;++byte)lanes[byte]^=data[(i*8+byte)%period];
    return u64(lanes);
  }

  static std::size_t record_payload_size(const std::uint8_t* header) {
    if(std::memcmp(header,"QBLK",4)!=0)throw std::runtime_error("QSSD record magic corruption");
    const auto kind=u32(header+4), len=u32(header+16);
    if(kind<Raw||kind>Delta||len>kBlockSize)
      throw std::runtime_error("QSSD unknown record type or oversize payload");
    if((kind==Delta&&(len<5||len>qssd_mx::Patch::budget))||
       (kind==Raw&&len!=kBlockSize)||(kind==Zero&&len!=0)||
       (kind==Pattern&&(len<1||len>32))||
       (kind==Seeded&&(len<qssd_seed::min_payload||len>qssd_seed::max_payload))||
       ((kind==Reference||kind==Commit)&&len!=0))
      throw std::runtime_error("QSSD invalid record length");
    return len;
  }
  std::size_t record_seal_bytes(const std::uint8_t* record,std::size_t len) const {
    const auto flag=u32(record+20);
    if(!flag)return kRecHeader+len;
    if(forest_format()&&flag==kSeparateRawContent&&u32(record+4)==Raw)return kRecHeader;
    throw std::runtime_error("QSSD invalid record checksum format");
  }
  void verify_record_footer(const std::uint8_t* record,std::size_t len) const {
    const auto* footer=record+kRecHeader+len;
    if(std::memcmp(footer,"QEND",4)!=0||u32(footer+4)!=kRecHeader+len+kRecFooter||
       u64(footer+8)!=data_check(record,record_seal_bytes(record,len)))
      throw std::runtime_error("QSSD journal checksum corruption");
  }
  // A missing record means incomplete tail. Malformed complete records throw.
  std::optional<Record> parse_record_at(const std::uint8_t* bytes,
                                        std::uint64_t offset,std::size_t available) const {
    if(available<kRecHeader)return std::nullopt;
    const auto len=record_payload_size(bytes);
    const auto total=kRecHeader+len+kRecFooter;
    if(available<total)return std::nullopt;
    verify_record_footer(bytes,len);
    return Record{Kind(u32(bytes+4)),u64(bytes+8),u64(bytes+24),u64(bytes+32),offset,offset+total,
                  {bytes+kRecHeader,bytes+kRecHeader+len}};
  }
  std::optional<Record> record_at(std::uint64_t offset,std::uint64_t limit,Kind known=Commit) const {
    if(offset>limit||limit-offset<kRecHeader)return {};
    if(known==Raw){
      if(limit-offset<kRawRecordBytes)return {};
      std::array<std::uint8_t,kRawRecordBytes> bytes;
      read_all(fd_,offset,bytes.data(),bytes.size(),&physical_reads_);
      auto record=parse_record_at(bytes.data(),offset,bytes.size());
      if(!record||record->kind!=Raw)throw std::runtime_error("QSSD tree RAW kind differs");
      return record;
    }
    std::array<std::uint8_t,kRecHeader> h{};
    read_all(fd_,offset,h.data(),h.size(),&physical_reads_);
    const auto total=kRecHeader+record_payload_size(h.data())+kRecFooter;
    if(total>limit-offset)return {};
    std::array<std::uint8_t,kRawRecordBytes> all;
    std::copy(h.begin(),h.end(),all.data());
    read_all(fd_,offset+kRecHeader,all.data()+kRecHeader,total-kRecHeader,&physical_reads_);
    return parse_record_at(all.data(),offset,total);
  }
  std::array<std::uint8_t,kBlockSize> decode(std::uint64_t offset,std::uint64_t limit) const {
    const auto record=record_at(offset,limit);
    if(!record)throw std::runtime_error("QSSD missing stored data block");
    return decode(*record,limit);
  }
  static void expand_payload(BlockData& data,const std::uint8_t* payload,std::size_t size) {
    std::memcpy(data.data(),payload,size);
    for(auto filled=size;filled<data.size();){
      const auto count=std::min(filled,data.size()-filled);
      std::memcpy(data.data()+filled,data.data(),count);
      filled+=count;
    }
  }
  std::array<std::uint8_t,kBlockSize> decode(const Record& record,std::uint64_t limit) const {
    if(record.kind==Commit)throw std::runtime_error("QSSD missing stored data block");
    std::array<std::uint8_t,kBlockSize> data{};
    if(record.kind==Raw||record.kind==Pattern) {
      expand_payload(data,record.payload.data(),record.payload.size());
    } else if(record.kind==Seeded) {
      if(!qssd_seed::decode(record.payload,data.data()))
        throw std::runtime_error("QSSD invalid seed rule");
    } else if(record.kind==Delta) {
      const auto basis_limit=indexed_format()?limit:record.offset;
      if(!has_mundo_x_rules() || record.reference<kHeader || record.reference>=basis_limit ||
         basis_limit-record.reference<kRawRecordBytes)
        throw std::runtime_error("QSSD invalid delta base");
      // Strictly one hop. Validate both the base and the reconstructed result.
      std::shared_ptr<const BlockData> base;
      {
        std::lock_guard<std::mutex> guard(cache_mutex_);
        if(verified_basis_offset_==record.reference)base=verified_basis_;
      }
      if(!base) {
        const auto raw=record_at(record.reference,basis_limit,indexed_format()?Raw:Commit);
        if(!raw || raw->kind!=Raw || data_check(raw->payload.data(),kBlockSize)!=raw->digest)
          throw std::runtime_error("QSSD delta requires a verified RAW");
        auto bytes=std::make_shared<BlockData>();
        std::memcpy(bytes->data(),raw->payload.data(),kBlockSize);
        std::lock_guard<std::mutex> guard(cache_mutex_);
        verified_basis_offset_=record.reference;
        base=verified_basis_=std::move(bytes);
      }
      data=*base;
      qssd_mx::Patch::visit(record.payload.data(),record.payload.size(),
        [&](std::size_t start,std::size_t at,std::size_t count){
          std::memcpy(data.data()+start,record.payload.data()+at,count);
        });
    } else if(record.kind==Reference) {
      if(record.reference<kHeader||record.reference>=(indexed_format()?limit:record.offset))
        throw std::runtime_error("QSSD forward/dangling content reference");
      auto raw=record_at(record.reference,limit,indexed_format()?Raw:Commit);
      if(!raw||raw->kind!=Raw)throw std::runtime_error("QSSD REF must point directly to RAW");
      std::copy(raw->payload.begin(),raw->payload.end(),data.begin());
    }
    if(data_check(data.data(),data.size())!=record.digest)
      throw std::runtime_error("QSSD decoded block digest differs");
    return data;
  }
  std::uint64_t record_blocks(const Record& record) const {
    // In a seed record reference is the number of identical logical blocks.
    const auto count=record.kind==Seeded?record.reference:1;
    const auto limit=capacity_/kBlockSize;
    if(!count||count>kMaxBulkTransactionBlocks||record.block>=limit||count>limit-record.block)
      throw std::runtime_error("QSSD journal record address/count invalid");
    return count;
  }
  static bool all_zero(const BlockData& data) noexcept {
    return std::all_of(data.begin(),data.end(),[](std::uint8_t byte){return byte==0;});
  }
  static Ref decoded_ref(const Record& record,const BlockData& data) noexcept {
    const auto kind=(record.kind==Seeded&&all_zero(data))?Zero:record.kind;
    const auto word=kind==Zero?0:xor_rule(data.data(),kind==Pattern?record.payload.size():0);
    return {record.offset,word,kind};
  }
  static std::size_t append_record(std::vector<std::uint8_t>& bytes,Kind kind,std::uint64_t block,
                                   std::uint64_t hash,std::uint64_t reference,
                                   const std::uint8_t* payload,std::size_t size) {
    const auto position=bytes.size();
    const auto length=kRecHeader+size+kRecFooter;
    bytes.resize(position+kRecHeader);
    auto* record=bytes.data()+position;
    std::memcpy(record,"QBLK",4);
    put32(record+4,kind);
    put64(record+8,block);
    put32(record+16,static_cast<std::uint32_t>(size));
    put64(record+24,hash);
    put64(record+32,reference);
    if(size)bytes.insert(bytes.end(),payload,payload+size);
    bytes.resize(position+length);
    auto* end=bytes.data()+position+kRecHeader+size;
    std::memcpy(end,"QEND",4);
    put32(end+4,static_cast<std::uint32_t>(length));
    return position;
  }
  static void encode_record(std::vector<std::uint8_t>& bytes,Kind kind,std::uint64_t block,
                            std::uint64_t hash,std::uint64_t reference,
                            const std::uint8_t* payload,std::size_t size,bool forest=false) {
    const auto position=append_record(bytes,kind,block,hash,reference,payload,size);
    const auto length=kRecHeader+size;
    auto* record=bytes.data()+position;
    put64(record+length+8,forest?qssd_forest::checksum(record,length):digest(record,length));
  }
  static std::uint64_t append_to(int fd,std::uint64_t at,Kind kind,std::uint64_t block,
                                 std::uint64_t hash,std::uint64_t reference,
                                 const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> bytes;
    encode_record(bytes,kind,block,hash,reference,payload.data(),payload.size());
    write_all(fd,at,bytes.data(),bytes.size());
    return at+bytes.size();
  }
  static std::size_t rule_period(const std::uint8_t* data) noexcept {
    for(unsigned period=1;period<=32;++period)
      if(data[0]==data[period]&&std::memcmp(data,data+period,kBlockSize-period)==0)return period;
    return 0;
  }
  static std::size_t repeated_blocks(const std::uint8_t* data,std::size_t bytes) noexcept {
    const auto complete=bytes/kBlockSize;
    std::size_t count=1;
    while(count<complete&&std::memcmp(data,data+count*kBlockSize,kBlockSize)==0)++count;
    return count;
  }
  void trim_decoded_cache_locked(std::size_t keep) const {
    while (read_fifo_.size() > keep) {
      read_cache_.erase(read_fifo_.front());
      read_fifo_.pop_front();
    }
  }
  void cache_insert_locked(std::uint64_t off,std::shared_ptr<const BlockData> data) const {
    if(read_cache_.find(off)!=read_cache_.end())return;
    const auto capacity = (kReadCacheBytes - verified_raw_.capacity()) / kBlockSize;
    trim_decoded_cache_locked(capacity - 1);
    read_fifo_.push_back(off);
    try{read_cache_.emplace(off,std::move(data));}
    catch(...){read_fifo_.pop_back();throw;}
  }
  void cache_insert(std::uint64_t off,std::shared_ptr<const BlockData> data) const {
    std::lock_guard<std::mutex> guard(cache_mutex_);
    cache_insert_locked(off,std::move(data));
  }
  bool read_cached_raw_run(std::uint64_t offset,std::size_t count,std::uint8_t* target) const {
    if(count>kReadCacheBlocks)return false;
    std::lock_guard<std::mutex> guard(cache_mutex_);
    std::array<const BlockData*,kReadCacheBlocks> pages;
    for(std::size_t i=0;i<count;++i){
      const auto found=read_cache_.find(offset+i*kRawRecordBytes);
      if(found==read_cache_.end())return false;
      pages[i]=found->second.get();
    }
    for(std::size_t i=0;i<count;++i)
      std::memcpy(target+i*kBlockSize,pages[i]->data(),kBlockSize);
    cache_hits_.fetch_add(count,std::memory_order_relaxed);
    return true;
  }
  void verify_raw_batch(const std::array<const std::uint8_t*,kDigestLanes>& records,
                        std::size_t count) const {
    constexpr auto digested=kRecHeader+kBlockSize;
    std::array<const std::uint8_t*,kDigestLanes> payloads{};
    for(std::size_t lane=0;lane<count;++lane){
      const auto* record=records[lane];
      const auto* tail=record+digested;
      if(std::memcmp(record,"QBLK",4)!=0||u32(record+4)!=Raw||u32(record+16)!=kBlockSize||
         std::memcmp(tail,"QEND",4)!=0||u32(tail+4)!=kRawRecordBytes)
        throw std::runtime_error("QSSD invalid RAW record");
      payloads[lane]=record+kRecHeader;
    }
    if(forest_format()){
      for(std::size_t lane=0;lane<count;++lane)
        if(data_check(records[lane],record_seal_bytes(records[lane],kBlockSize))!=
             u64(records[lane]+digested+8)||
           data_check(payloads[lane],kBlockSize)!=u64(records[lane]+24))
          throw std::runtime_error("QSSD RAW record checksum corruption");
      return;
    }
    const auto encoded=digest_batch(records,count,digested);
    const auto data=digest_batch(payloads,count,kBlockSize);
    for(std::size_t lane=0;lane<count;++lane)
      if(encoded[lane]!=u64(records[lane]+digested+8)||data[lane]!=u64(records[lane]+24))
        throw std::runtime_error("QSSD RAW record checksum corruption");
  }
  void read_raw_run(std::uint64_t offset,std::uint64_t block,std::size_t count,
                    std::uint64_t limit,bool cache_request,std::vector<std::uint8_t>& buffer,
                    std::uint8_t* target,bool use_workers=true) const {
    const auto size=count*kRawRecordBytes;
    if(offset>limit||size>limit-offset)
      throw std::runtime_error("QSSD truncated contiguous RAW records");
    // target == nullptr: check the run exactly as a read would, hand out nothing.
    if (target && access_ == Access::ReadWrite && read_cached_raw_run(offset,count,target)) return;
    buffer.resize(size);
    read_all(fd_,offset,buffer.data(),size,&physical_reads_);

    bool verified = false;
    if (cache_request) {
      std::lock_guard<std::mutex> guard(cache_mutex_);
      // Compare every header, payload and footer just read. A changed byte
      // always goes through the original checksum and block address checks.
      verified = offset == verified_offset_ && block == verified_block_ && buffer == verified_raw_;
    }
    const auto verify=[&](std::size_t first,std::size_t end){
      for(auto i=first;i<end;){
        std::array<const std::uint8_t*,kDigestLanes> records{};
        const auto batch=std::min(kDigestLanes,end-i);
        for(std::size_t lane=0;lane<batch;++lane){
          const auto* record=buffer.data()+(i+lane)*kRawRecordBytes;
          if(u64(record+8)!=block+i+lane)
            throw std::runtime_error("QSSD RAW record block address differs");
          records[lane]=record;
        }
        verify_raw_batch(records,batch);
        i+=batch;
      }
    };
    unsigned lanes=1;
    if(!verified){
      if(use_workers)lanes=run_bulk(count,verify);
      else verify(0,count);
    }
    // Copy only after the raw run has passed both checksum checks.
    if(target)for(std::size_t i=0;i<count;++i)
      std::memcpy(target+i*kBlockSize,buffer.data()+i*kRawRecordBytes+kRecHeader,kBlockSize);
    if (!verified && cache_request && buffer.capacity() <= kVerifiedRunBlocks*kRawRecordBytes) {
      std::lock_guard<std::mutex> guard(cache_mutex_);
      trim_decoded_cache_locked((kReadCacheBytes - buffer.capacity()) / kBlockSize);
      verified_raw_.swap(buffer);
      verified_offset_ = offset;
      verified_block_ = block;
    }
    (verified ? cache_hits_ : cache_misses_).fetch_add(count,std::memory_order_relaxed);
    record_parallel(parallel_reads_,lanes,count*kBlockSize);
  }

  // A projected address names an immutable record but carries no kind.
  // Read at most one RAW-sized window inside this snapshot. parse_record_at
  // consumes only the first record and verifies its own framing and seal.
  std::optional<Record> projected_record_at(std::uint64_t offset,std::uint64_t limit) const {
    if(offset>limit || limit-offset<kRecHeader)return {};
    std::array<std::uint8_t,kRawRecordBytes> bytes;
    const auto n=std::size_t(std::min<std::uint64_t>(limit-offset,bytes.size()));
    read_all(fd_,offset,bytes.data(),n,&physical_reads_);
    return parse_record_at(bytes.data(),offset,n);
  }

  template<bool Projected=false>
  std::shared_ptr<const BlockData> cached_decode(std::uint64_t off,
                                                  std::uint64_t limit,const Record* parsed=nullptr,
                                                  Kind known=Commit) const {
    {
      std::lock_guard<std::mutex> guard(cache_mutex_);
      const auto found=read_cache_.find(off);
      if(found!=read_cache_.end()){
        cache_hits_.fetch_add(1,std::memory_order_relaxed);
        return found->second;
      }
    }
    // The digest of the record is checked on first decode and refs only
    // name immutable append-only offsets. A published offset is never reused.
    const auto record=parsed?std::optional<Record>{}:
        (Projected?projected_record_at(off,limit):record_at(off,limit,known));
    if(!parsed&&!record)throw std::runtime_error("QSSD missing stored data block");
    auto decoded=std::make_shared<const BlockData>(decode(parsed?*parsed:*record,limit));
    cache_misses_.fetch_add(1,std::memory_order_relaxed);
    cache_insert(off,decoded);
    return decoded;
  }

  void remember(std::uint64_t hash,std::uint64_t off) {
    dedup_[hash].push_back(off);
    dedup_fifo_.emplace_back(hash,off);
    if(dedup_fifo_.size()>kDedupWindow) {
      const auto old=dedup_fifo_.front();dedup_fifo_.pop_front();
      auto it=dedup_.find(old.first);
      if(it!=dedup_.end()){
        auto& v=it->second;
        v.erase(std::remove(v.begin(),v.end(),old.second),v.end());
        if(v.empty())dedup_.erase(it);
      }
    }
  }
  std::uint64_t content_hint(std::uint64_t hash) const {
    if(forest_format()){
      const auto& hint=forest_hints_[hash%forest_hints_.size()];
      return hint.hash==hash?hint.offset:0;
    }
    const auto found=dedup_.find(hash);
    return found==dedup_.end()||found->second.empty()?0:found->second.front();
  }
  // A disposable sidecar index. It is never trusted without matching the
  // generation, full committed journal prefix hash, index checksum, and every
  // referenced live block. Corrupt sidecar -> full journal replay.
  std::optional<Epoch> read_checkpoint(std::uint64_t volume_size) {
    const auto path=path_.string()+".rqix";
    const int index=host_media::open_existing(path.c_str(),O_RDONLY);
    if(index<0)return {};
    std::optional<Epoch> loaded;
    try {
      struct stat stat{};
      if(::fstat(index,&stat)!=0||!S_ISREG(stat.st_mode)||
         stat.st_size<static_cast<off_t>(kLegacyIndexHeader))
        throw std::runtime_error("QSSD index unavailable/incomplete");
      std::array<std::uint8_t,kSeedIndexHeader> head{};
      read_all(index,0,head.data(),kLegacyIndexHeader);
      if(std::memcmp(head.data(),format_==Format::MundoX?"RQIX0004":"RQIX0003",8)==0) {
        loaded=read_checkpoint_v3(index,std::uint64_t(stat.st_size),volume_size);
        if(!loaded){dedup_.clear();dedup_fifo_.clear();recovery_.used_checkpoint=false;recovery_.checkpoint_blocks=0;}
        else index_end_=loaded->end;
        ::close(index);
        return loaded;
      }
      if(format_==Format::MundoX)throw std::runtime_error("QSSD index format");
      const auto version=u64(head.data()+8);
      const bool seeded=version==2&&std::memcmp(head.data(),"RQIX0002",8)==0;
      const auto header_bytes=seeded?kSeedIndexHeader:kLegacyIndexHeader;
      if(seeded)read_all(index,kLegacyIndexHeader,head.data()+kLegacyIndexHeader,
                        header_bytes-kLegacyIndexHeader);
      const auto cutoff=u64(head.data()+32);
      const auto count=u64(head.data()+80);
      if((!seeded&&(version!=1||std::memcmp(head.data(),"RQIX0001",8)!=0))||
         u64(head.data()+16)!=capacity_||
         u64(head.data()+24)!=generation_||
         cutoff<kHeader||cutoff>volume_size||
         count>capacity_/kBlockSize||
         std::uint64_t(stat.st_size)!=header_bytes+count*kIndexEntry)
        throw std::runtime_error("QSSD checkpoint does not match the volume");
      if(cutoff>kHeader) {
        if(cutoff<kHeader+kRecHeader+kRecFooter)
          throw std::runtime_error("QSSD checkpoint has no transaction");
        const auto end_record=record_at(cutoff-kRecHeader-kRecFooter,cutoff);
        if(!end_record||end_record->kind!=Commit||
           end_record->next!=cutoff||end_record->block!=u64(head.data()+40))
          throw std::runtime_error("QSSD checkpoint is not anchored at a valid commit");
      }else if(u64(head.data()+40)!=0||count!=0) {
        throw std::runtime_error("QSSD empty checkpoint contains committed state");
      }
      // The streaming digest scans ALL bytes prior to cutoff. Unlike checking
      // only active refs, this rejects overwritten-but-corrupt journal history.
      if(fd_digest(fd_,cutoff,&physical_reads_)!=u64(head.data()+88))
        throw std::runtime_error("QSSD checkpoint prefix journal digest mismatch");
      recovery_.verified_prefix_bytes=cutoff;
      const auto expected_index_hash=u64(head.data()+96);
      put64(head.data()+96,0);
      auto checksum=digest(head.data(),header_bytes);
      Epoch state{};
      state.end=cutoff;
      state.commits=u64(head.data()+40);
      state.raw=u64(head.data()+48);
      state.zeros=u64(head.data()+56);
      state.patterns=u64(head.data()+64);
      state.refs=u64(head.data()+72);
      if(seeded)state.seeds={u64(head.data()+104),u64(head.data()+112),u64(head.data()+120)};
      std::uint64_t previous=0;
      std::optional<Record> rec;
      Ref ref;
      std::uint64_t first=0;
      std::vector<Ref> refs;
      refs.reserve(kMaxBulkTransactionBlocks);
      const auto publish_run=[&](){
        if(refs.empty())return;
        state.root=replace_contiguous(state.root,first,index_levels_,refs.data(),refs.size());
        refs.clear();
      };
      for(std::uint64_t i=0;i<count;++i) {
        std::array<std::uint8_t,kIndexEntry> entry{};
        read_all(index,header_bytes+i*kIndexEntry,entry.data(),entry.size());
        checksum=digest_update(checksum,entry.data(),entry.size());
        const auto block=u64(entry.data()),off=u64(entry.data()+8);
        if(block>=capacity_/kBlockSize||(i&&block<=previous)||
           off<kHeader||off>=cutoff)
          throw std::runtime_error("QSSD checkpoint references invalid guest block");
        if(!rec||rec->offset!=off) {
          rec=record_at(off,cutoff);
          if(!rec||rec->kind==Commit||(!seeded&&rec->kind==Seeded))
            throw std::runtime_error("QSSD checkpoint references non-block record");
          ref=decoded_ref(*rec,decode(*rec,cutoff));
        }
        if(block<rec->block||block-rec->block>=record_blocks(*rec))
          throw std::runtime_error("QSSD checkpoint references non-block record");
        if(i&&(block!=previous+1||refs.size()==kMaxBulkTransactionBlocks))publish_run();
        if(refs.empty())first=block;
        refs.push_back(ref);
        if(rec->kind==Raw)remember(rec->digest,off);
        previous=block;
      }
      publish_run();
      if(checksum!=expected_index_hash)
        throw std::runtime_error("QSSD checkpoint index checksum mismatch");
      recovery_.checkpoint_blocks=count;
      recovery_.used_checkpoint=true;
      loaded=std::move(state);
      index_end_=loaded->end;
    }catch(const std::exception&){
      dedup_.clear();dedup_fifo_.clear();
      recovery_.used_checkpoint=false;
      recovery_.checkpoint_blocks=0;
      recovery_.verified_prefix_bytes=0;
    }
    ::close(index);
    return loaded;
  }
  bool save_checkpoint_locked() {
    // Caller owns the publication turn and has a fully fsynced journal transaction.
    const auto view=states_.snapshot();
    const auto& state=*view->value;
    const auto target=std::filesystem::path(path_.string()+".rqix");
    const auto temp=temp_name(target,".tmp");
    int out=::open(temp.c_str(),O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
    if(out<0)return false;
    bool published=false;
    try {
      // One buffer, one write: header, every live block's reference, the dedup window.
      std::vector<std::uint8_t> bytes(kIndexHeaderV3);
      std::uint64_t count=0;
      const bool mx=format_==Format::MundoX;
      std::uint64_t previous_end=0,previous_off=0;
      auto append_entry=[&](std::uint64_t block,const Ref& ref){
        // RQIX0004 uses reserved bytes 28..31 for additional identical
        // blocks. Only a verified multi-block seed can span several LBAs.
        if(mx && count && block==previous_end && previous_off==ref.offset &&
           (ref.kind==Seeded || ref.kind==Zero)) {
          auto* run=bytes.data()+bytes.size()-kIndexEntryV3+28;
          const auto more=u32(run);
          if(more+1<kMaxBulkTransactionBlocks) {
            put32(run,more+1);
            ++previous_end;
            return;
          }
        }
        previous_end=block+1;
        previous_off=ref.offset;
        if(count>capacity_/kBlockSize)throw std::runtime_error("QSSD checkpoint block count invalid");
        const auto at=bytes.size();
        bytes.resize(at+kIndexEntryV3);
        put64(bytes.data()+at,block);
        put64(bytes.data()+at+8,ref.offset);
        put64(bytes.data()+at+16,ref.word_xor);
        put32(bytes.data()+at+24,std::uint32_t(ref.kind));
        ++count;
      };
      // Reference counters include overwritten history. Avoid reserving
      // memory proportional to all the writes ever made to a small disk.
      const auto live=state.root?state.root->nonzero_blocks:0;
      bytes.reserve(kIndexHeaderV3+std::size_t(std::min<std::uint64_t>(live,65536))*kIndexEntryV3+
                    dedup_fifo_.size()*kDedupEntryV3);
      each_live_ref(state.root,index_levels_,0,append_entry);
      for(const auto& [hash,offset]:dedup_fifo_) {
        const auto at=bytes.size();
        bytes.resize(at+kDedupEntryV3);
        put64(bytes.data()+at,hash);
        put64(bytes.data()+at+8,offset);
      }
      auto* header=bytes.data();
      std::memcpy(header,mx?"RQIX0004":"RQIX0003",8);
      put64(header+8,mx?4:3);
      if(mx) {
        put64(header+128,state.deltas.records);
        put64(header+136,state.deltas.payload_bytes);
        put64(header+144,volume_id_);
        put64(header+152,state.commit_id);
      }
      put64(header+16,capacity_);
      put64(header+24,generation_);
      put64(header+32,state.end);
      put64(header+40,state.commits);
      put64(header+48,state.raw);
      put64(header+56,state.zeros);
      put64(header+64,state.patterns);
      put64(header+72,state.refs);
      put64(header+80,count);
      put64(header+88,dedup_fifo_.size());
      put64(header+104,state.seeds.records);
      put64(header+112,state.seeds.blocks);
      put64(header+120,state.seeds.payload_bytes);
      put64(header+96,0);
      put64(header+96,digest(bytes.data(),bytes.size()));
      write_all(out,0,bytes.data(),bytes.size());
      if(::fsync(out)!=0)
        throw std::system_error(errno,std::generic_category(),"QSSD index fsync");
      ::close(out);out=-1;
      if(::rename(temp.c_str(),target.c_str())!=0)
        throw std::system_error(errno,std::generic_category(),"QSSD index atomic publish");
      published=true;
      fsync_parent(target);
      index_end_=state.end;
      return true;
    }catch(const std::exception&){
      if(out>=0)::close(out);
      if(!published)(void)::unlink(temp.c_str());
      return false; // a failed index is a performance miss, never data loss
    }
  }
  // RQIX0003: the whole index in one read, no journal reads. A mismatch of any kind -> nullopt,
  // and the caller replays the full journal as before.
  std::optional<Epoch> read_checkpoint_v3(int index,std::uint64_t index_bytes,std::uint64_t volume_size) {
    if(index_bytes<kIndexHeaderV3)return {};
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(index_bytes));
    read_all(index,0,bytes.data(),bytes.size());
    auto* header=bytes.data();
    const auto expected=u64(header+96);
    put64(header+96,0);
    if(digest(bytes.data(),bytes.size())!=expected)return {};
    put64(header+96,expected);
    const auto cutoff=u64(header+32),count=u64(header+80),dedups=u64(header+88);
    const bool mx=format_==Format::MundoX;
    if(u64(header+8)!=(mx?4U:3U)||u64(header+16)!=capacity_||u64(header+24)!=generation_||
       cutoff<kHeader||cutoff>volume_size||count>capacity_/kBlockSize||dedups>kDedupWindow||
       index_bytes!=kIndexHeaderV3+count*kIndexEntryV3+dedups*kDedupEntryV3)return {};
    // Anchored at a valid commit of this journal, as the older indexes.
    if(cutoff>kHeader) {
      if(cutoff<kHeader+kRecHeader+kRecFooter)return {};
      const auto end_record=record_at(cutoff-kRecHeader-kRecFooter,cutoff);
      if(!end_record||end_record->kind!=Commit||end_record->next!=cutoff||end_record->block!=u64(header+40)||
         (mx&&end_record->digest!=u64(header+152)))
        return {};
    }else if(u64(header+40)!=0||count!=0)return {};
    Epoch state{};
    state.end=cutoff;
    state.commits=u64(header+40);
    state.raw=u64(header+48);
    state.zeros=u64(header+56);
    state.patterns=u64(header+64);
    state.refs=u64(header+72);
    state.seeds={u64(header+104),u64(header+112),u64(header+120)};
    if(mx) {
      if(u64(header+144)!=volume_id_)return {};
      state.commit_id=u64(header+152);
      state.deltas={u64(header+128),u64(header+136)};
    }
    std::uint64_t live_blocks=0;
    std::vector<Ref> refs;
    refs.reserve(kMaxBulkTransactionBlocks);
    std::uint64_t first=0,previous=0;
    const auto publish_run=[&](){
      if(refs.empty())return;
      state.root=replace_contiguous(state.root,first,index_levels_,refs.data(),refs.size());
      refs.clear();
    };
    for(std::uint64_t i=0;i<count;++i) {
      const auto* entry=bytes.data()+kIndexHeaderV3+i*kIndexEntryV3;
      const auto block=u64(entry),off=u64(entry+8);
      const auto kind=Kind(u32(entry+24));
      const auto run=mx?std::uint64_t(u32(entry+28))+1:1;
      if(block>=capacity_/kBlockSize||(i&&block<=previous)||off<kHeader||off>=cutoff||
         run>kMaxBulkTransactionBlocks || run>capacity_/kBlockSize-block ||
         (run>1&&kind!=Seeded&&kind!=Zero)||
         (kind!=Raw&&kind!=Zero&&kind!=Pattern&&kind!=Reference&&kind!=Seeded&&!(mx&&kind==Delta)))return {};
      if(i&&(block!=previous+1||refs.size()+run>kMaxBulkTransactionBlocks))publish_run();
      if(refs.empty())first=block;
      refs.insert(refs.end(),run,Ref{off,u64(entry+16),kind});
      live_blocks+=run;
      previous=block+run-1;
    }
    publish_run();
    dedup_.clear();dedup_fifo_.clear();
    for(std::uint64_t i=0;i<dedups;++i) {
      const auto* entry=bytes.data()+kIndexHeaderV3+count*kIndexEntryV3+i*kDedupEntryV3;
      if(u64(entry+8)<kHeader||u64(entry+8)>=cutoff)return {};
      remember(u64(entry),u64(entry+8));
    }
    recovery_.checkpoint_blocks=live_blocks;
    recovery_.used_checkpoint=true;
    recovery_.verified_prefix_bytes=0;  // records are verified when read
    return state;
  }

  void open_tree(std::uint64_t size) {
    std::array<std::optional<qssd_tree::Root>,2> candidates;
    for(unsigned slot=0;slot<2;++slot) {
      const auto offset=qssd_tree::root_slot(slot);
      if(offset>size||qssd_tree::root_size>size-offset)continue;
      std::array<std::uint8_t,qssd_tree::root_size> bytes{};
      read_all(fd_,offset,bytes.data(),bytes.size(),&physical_reads_);
      candidates[slot]=qssd_tree::decode(bytes,volume_id_);
      if(candidates[slot]&&(candidates[slot]->revision&1U)!=slot)candidates[slot].reset();
    }
    if(candidates[1]&&(!candidates[0]||candidates[1]->revision>candidates[0]->revision))
      std::swap(candidates[0],candidates[1]);
    for(const auto& candidate:candidates) {
      if(!candidate)continue;
      Epoch next{};
      try {
        const auto& root=*candidate;
        next.end=qssd_tree::high_water(root);
        if(next.end>size || (root.revision&&!root.node) ||
           (root.node&&!qssd_tree::contains(root,root.node,kTreeNodeBytes)))
          throw std::runtime_error("QSSD root exceeds allocated storage");
        if(root.node)next.root=load_tree_node(root.node,index_levels_);
        next.commits=root.revision;
        next.raw=root.raw;
        next.zeros=root.zeros;
        next.patterns=root.patterns;
        next.refs=root.refs;
        next.seeds={root.seed_records,root.seed_blocks,root.seed_payload};
        next.deltas={root.delta_records,root.delta_payload};
        next.stored_bytes=root.stored;
        tree_root_=root;
      }catch(const std::exception&){
        if(access_==Access::ReadWrite)rejected_tree_root_=candidate->revision;
        continue;
      }
      committed_end_=next.end;
      states_.publish(std::move(next),"qssd-tree-root");
      journal_synced_=!rejected_tree_root_;
      return;
    }
    throw std::runtime_error("QSSD no valid tree root");
  }
  void open_forest(std::uint64_t size) {
    if(size<qssd_forest::data_begin)throw std::runtime_error("QSSD incomplete region table");
    std::vector<std::uint8_t> heads(qssd_forest::data_begin-kBlockSize);
    read_all(fd_,kBlockSize,heads.data(),heads.size(),&physical_reads_);
    auto forest=std::make_shared<ForestView>();
    std::array<std::uint64_t,qssd_forest::region_count> offsets{};
    Epoch epoch{};
    epoch.end=qssd_forest::data_begin;
    std::vector<std::uint8_t> capsule;
    for(unsigned owner=0;owner<qssd_forest::region_count;++owner){
      std::array<std::optional<qssd_forest::Head>,2> candidates;
      for(unsigned slot=0;slot<2;++slot){
        qssd_forest::HeadBytes bytes{};
        const auto offset=qssd_forest::head_slot(owner,slot)-kBlockSize;
        std::memcpy(bytes.data(),heads.data()+offset,bytes.size());
        candidates[slot]=qssd_forest::decode(bytes,owner,volume_id_);
        if(candidates[slot]&&(candidates[slot]->revision&1U)!=slot)candidates[slot].reset();
      }
      if(candidates[1]&&(!candidates[0]||candidates[1]->revision>candidates[0]->revision))
        std::swap(candidates[0],candidates[1]);
      bool accepted=false;
      for(const auto& entry:candidates){
        if(!entry)continue;
        const auto& head=*entry;
        if(!head.revision){accepted=true;break;}
        if(head.high_water>size||!qssd_forest::contains(owner,head,head.capsule_offset,head.capsule_bytes)){
          if(writable())rejected_forest_heads_[owner]=head.revision;
          continue;
        }
        capsule.resize(head.capsule_bytes);
        read_all(fd_,head.capsule_offset,capsule.data(),capsule.size(),&physical_reads_);
        if(qssd_forest::checksum(capsule.data(),capsule.size())!=head.capsule_checksum){
          if(writable())rejected_forest_heads_[owner]=head.revision;
          continue;
        }
        forest_heads_[owner]=head;
        epoch.end=std::max(epoch.end,head.high_water);
        epoch.commits+=head.revision;
        epoch.raw+=head.raw;epoch.zeros+=head.zeros;epoch.patterns+=head.patterns;epoch.refs+=head.refs;
        epoch.seeds.records+=head.seed_records;epoch.seeds.blocks+=head.seed_blocks;
        epoch.seeds.payload_bytes+=head.seed_payload;
        epoch.deltas.records+=head.delta_records;epoch.deltas.payload_bytes+=head.delta_payload;
        epoch.stored_bytes+=head.stored;
        for(unsigned i=0;i<offsets.size();++i){
          if(head.shards[i].version>forest->versions[i]){
            offsets[i]=head.shards[i].node;
            forest->versions[i]=head.shards[i].version;
          }
        }
        accepted=true;
        break;
      }
      if(!accepted)throw std::runtime_error("QSSD region has no recoverable head");
    }
    for(unsigned i=0;i<offsets.size();++i)
      if(offsets[i])forest->roots[i]=load_tree_node(offsets[i],index_levels_);
    epoch.forest=std::move(forest);
    states_.publish(std::move(epoch),"qssd-region-heads");
  }
  void replay() {
    const auto sz=file_size();
    if(sz<kHeader)throw std::runtime_error("QSSD truncated volume header");
    std::array<std::uint8_t,kHeader> head{};
    read_all(fd_,0,head.data(),head.size(),&physical_reads_);
    const bool mx=std::memcmp(head.data(),"RQVD0002",8)==0;
    const bool tree=std::memcmp(head.data(),"RQVD0003",8)==0;
    const bool forest=std::memcmp(head.data(),"RQVD0004",8)==0;
    if((!mx && !tree && !forest && std::memcmp(head.data(),"RQVD0001",8)!=0)||
       u64(head.data()+8)!=(forest?4U:tree?3U:mx?2U:1U)||u64(head.data()+24)!=kBlockSize||
       u64(head.data()+32)!=digest(head.data(),32))
      throw std::runtime_error("QSSD invalid volume header");
    format_=forest?Format::MundoXForest:tree?Format::MundoXTree:mx?Format::MundoX:Format::Classic;
    capacity_=u64(head.data()+16);
    generation_=u64(head.data()+40); // old C03 images have zero generation
    volume_id_=has_mundo_x_rules()?u64(head.data()+56):0;
    if((generation_ || has_mundo_x_rules()) && u64(head.data()+48)!=(digest(head.data(),48)^volume_id_))
      throw std::runtime_error("QSSD compacted generation/header checksum mismatch");
    if(capacity_<kGiB||capacity_>kMaxLogicalBytes||capacity_%kBlockSize)
      throw std::runtime_error("QSSD volume logical size invalid");
    // Journal and checkpoint entries already store 64-bit block numbers.
    // Keep the established depth for disks up to 16 TiB and add levels as needed.
    const auto last_block=forest?region_block(capacity_/kBlockSize-1):capacity_/kBlockSize-1;
    if(forest)index_levels_=1;
    for(auto extra=last_block>>(index_levels_*4);extra;extra>>=4)++index_levels_;
    recovery_={};
    dedup_fifo_.clear();dedup_.clear();
    if(forest){
      open_forest(sz);
      return;
    }
    if(tree_format()){
      open_tree(sz);
      return;
    }
    const auto checkpoint=read_checkpoint(sz);
    auto state=checkpoint?*checkpoint:Epoch{};
    std::uint64_t pos=state.end, last_commit=state.end;
    struct ReplayChange { std::uint64_t block,digest; Ref ref; };
    std::vector<ReplayChange> pending;
    pending.reserve(kMaxTransactionBlocks);
    SeedStats pending_seeds;
    DeltaStats pending_deltas;
    std::vector<Ref> refs;
    refs.reserve(kMaxTransactionBlocks);
    constexpr std::size_t chunk_bytes=1024U*1024U;
    std::vector<std::uint8_t> buffer;
    // Private to this recovery. A single-entry base cache thrashes when
    // many LBAs are edited in successive waves. Cache up to 64 verified
    // immutable bases, with no surviving pointers into a torn tail.
    struct ReplayBasis {
      std::uint64_t offset=0;
      std::unique_ptr<BlockData> data;
    };
    std::array<ReplayBasis,64> bases{};
    std::vector<BlockData> expanded;
    std::uint64_t buffer_from=pos, buffer_end=pos;
    while(pos<sz){
      if(buffer_end<sz&&buffer_end-pos<kDigestLanes*kRawRecordBytes){
        const auto bytes=std::size_t(std::min<std::uint64_t>(sz-pos,chunk_bytes));
        buffer.resize(bytes);
        read_all(fd_,pos,buffer.data(),bytes,&physical_reads_);
        buffer_from=pos;buffer_end=pos+bytes;
      }
      if(pending.size()+kDigestLanes<=kMaxBulkTransactionBlocks&&
         kDigestLanes*kRawRecordBytes<=buffer_end-pos){
        std::array<const std::uint8_t*,kDigestLanes> headers{};
        const auto* base=buffer.data()+std::size_t(pos-buffer_from);
        bool raw=true;
        for(std::size_t lane=0;lane<kDigestLanes;++lane){
          const auto* header=base+lane*kRawRecordBytes;
          if(u32(header+4)!=Raw||u32(header+16)!=kBlockSize||
             u64(header+8)>=capacity_/kBlockSize){
            raw=false;
            break;
          }
          headers[lane]=header;
        }
        if(raw){
          verify_raw_batch(headers,kDigestLanes);
          for(const auto* header:headers){
            pending.push_back({u64(header+8),u64(header+24),
                               {pos,xor_words(header+kRecHeader),Raw}});
            pos+=kRawRecordBytes;
          }
          recovery_.replayed_records+=kDigestLanes;
          continue;
        }
      }
      // Check consecutive deltas in independent digest streams, stopping at
      // a commit or any other encoding. Do not carry state across commits.
      if(format_==Format::MundoX && buffer_end-pos>=kRecHeader &&
         u32(buffer.data()+std::size_t(pos-buffer_from)+4)==Delta) {
        if(expanded.empty())expanded.resize(kDigestLanes);
        std::array<const std::uint8_t*,kDigestLanes> data{};
        std::size_t count=0;
        while(count<kDigestLanes && buffer_end-pos>=kRecHeader) {
          const auto* header=buffer.data()+std::size_t(pos-buffer_from);
          if(u32(header+4)!=Delta)break;
          const auto record=parse_record_at(header,pos,std::size_t(buffer_end-pos));
          if(!record)break;
          const auto at=record->reference;
          if(record_blocks(*record)!=1 || pending.size()>=kMaxBulkTransactionBlocks ||
             at<kHeader || at>=pos || pos-at<kRawRecordBytes)
            throw std::runtime_error("QSSD invalid recovery delta");
          auto& base=bases[(at/kRawRecordBytes)%bases.size()];
          if(base.offset!=at) {
            const auto raw=record_at(at,pos);
            if(!raw || raw->kind!=Raw || digest(raw->payload.data(),kBlockSize)!=raw->digest)
              throw std::runtime_error("QSSD recovery requires verified RAW");
            if(!base.data)base.data=std::make_unique<BlockData>();
            std::memcpy(base.data->data(),raw->payload.data(),kBlockSize);
            base.offset=at;
          }
          auto& page=expanded[count];
          page=*base.data;
          qssd_mx::Patch::visit(record->payload.data(),record->payload.size(),
            [&](std::size_t start,std::size_t index,std::size_t size){
              std::memcpy(page.data()+start,record->payload.data()+index,size);
            });
          data[count++]=page.data();
          pending.push_back({record->block,record->digest,decoded_ref(*record,page)});
          pending_deltas.add(record->payload.size());
          pos=record->next;
        }
        if(!count)break; // incomplete tail, left unpublished
        const auto computed=digest_batch(data,count,kBlockSize);
        for(std::size_t j=0;j<count;++j)
          if(computed[j]!=pending[pending.size()-count+j].digest)
            throw std::runtime_error("QSSD recovery delta digest differs");
        recovery_.replayed_records+=count;
        continue;
      }
      auto record=parse_record_at(buffer.data()+std::size_t(pos-buffer_from),pos,
                                  std::size_t(buffer_end-pos));
      if(!record)break; // interrupted tail is never a published transaction
      ++recovery_.replayed_records;
      if(record->kind==Commit) {
        if(pending.empty()||record->block!=state.commits+1||
           record->reference!=pending.size())
          throw std::runtime_error("QSSD transaction commit mismatch");
        for(std::size_t i=0;i<pending.size();){
          refs.clear();
          const auto first=pending[i].block;
          do {
            refs.push_back(pending[i++].ref);
          } while(i<pending.size()&&pending[i].block==first+refs.size());
          state.root=replace_contiguous(state.root,first,index_levels_,refs.data(),refs.size());
        }
        for(const auto& change:pending) {
          switch(change.ref.kind){
            case Raw: ++state.raw;remember(change.digest,change.ref.offset);break;
            case Zero: ++state.zeros;break;
            case Pattern: ++state.patterns;break;
            case Reference: ++state.refs;break;
            default:break;
          }
        }
        state.seeds.records+=pending_seeds.records;
        state.seeds.blocks+=pending_seeds.blocks;
        state.seeds.payload_bytes+=pending_seeds.payload_bytes;
        ++state.commits;
        pending.clear();
        state.deltas.records+=pending_deltas.records;
        state.deltas.payload_bytes+=pending_deltas.payload_bytes;
        pending_deltas={};
        pending_seeds={};
        state.commit_id=record->digest;
        last_commit=record->next;
      } else {
        const auto count=record_blocks(*record);
        if(count>kMaxBulkTransactionBlocks-pending.size())
          throw std::runtime_error("QSSD journal transaction exceeds block limit");
        const auto ref=decoded_ref(*record,decode(*record,sz));
        for(std::uint64_t i=0;i<count;++i)pending.push_back({record->block+i,record->digest,ref});
        if(record->kind==Seeded)pending_seeds.add(count,record->payload.size());
      }
      pos=record->next;
    }
    if(sz!=last_commit && access_==Access::ReadWrite){
      if(::ftruncate(fd_,static_cast<off_t>(last_commit))!=0||sync_volume()!=0)
        throw std::runtime_error("QSSD cannot discard incomplete transaction tail");
    }
    // Replay may have decoded a base in a discarded transaction. Its
    // offset can be reused immediately by the first subsequent append.
    if(verified_basis_offset_>=last_commit) {
      verified_basis_.reset();
      verified_basis_offset_=0;
    }
    committed_end_=last_commit;
    state.end=last_commit;
    if(state.commits)states_.publish(std::move(state),"replay");
  }

 public:
  // Offline maintenance. The original descriptor stays open and locked until
  // the independently verified new .rqvd has been fsynced and atomically
  // renamed on the SAME filesystem. Only live guest blocks are retained.
  // The temporary image has a new generation; stale .rqix indexes cannot
  // claim its address space. Optional fault injection is strictly for tests.
 private:
  CompactResult reclaim_tree(bool inject_abort) {
#if defined(__linux__) && defined(FALLOC_FL_PUNCH_HOLE)
    if(!discard_uncommitted_tail())throw std::runtime_error("QSSD tree rollback is pending");
    const auto current=states_.snapshot();
    CompactResult result{};
    result.before_bytes=tree_storage_bytes();
    result.old_commits=result.compact_commits=current->value->commits;
    result.live_blocks=xor_summary().nonzero_blocks;
    result.generation=generation_;
    const auto data_start=forest_format()?qssd_forest::data_begin:qssd_tree::data_begin;
    std::vector<std::pair<std::uint64_t,std::uint64_t>> live{{0,data_start}};
    std::unordered_set<std::uint64_t> nodes,records;
    const auto mark=[&](std::uint64_t first,std::uint64_t end) {
      live.emplace_back(first&~(kBlockSize-1),(end+kBlockSize-1)&~(kBlockSize-1));
    };
    const auto mark_record=[&](std::uint64_t offset,std::uint64_t limit){
      if(offset==kTreeZero||!records.emplace(offset).second)return;
      const auto object=record_at(offset,limit);
      if(!object||object->kind==Commit)throw std::runtime_error("QSSD reachable record is unavailable");
      mark(offset,object->next);
      if(object->kind==Reference||object->kind==Delta){
        if(!records.emplace(object->reference).second)return;
        const auto base=record_at(object->reference,limit,Raw);
        if(!base)throw std::runtime_error("QSSD reachable base is unavailable");
        mark(base->offset,base->next);
      }
    };
    const auto walk=[&](const auto& self,const NodePtr& node,unsigned level,std::uint64_t limit)->void{
      if(!node)return;
      if(node->stored_at){
        if(!nodes.emplace(node->stored_at).second)return;
        mark(node->stored_at,node->stored_at+kTreeNodeBytes);
      }
      if(node->ref.offset)mark_record(node->ref.offset,limit);
      else if(level)for(unsigned i=0;i<16;++i)
        self(self,child(node.get(),i,level-1),level-1,limit);
    };
    const auto size=file_size();
    if(forest_format()){
      std::vector<std::uint8_t> capsule;
      for(unsigned owner=0;owner<qssd_forest::region_count;++owner)for(unsigned slot=0;slot<2;++slot){
        qssd_forest::HeadBytes bytes{};
        read_all(fd_,qssd_forest::head_slot(owner,slot),bytes.data(),bytes.size());
        const auto root=qssd_forest::decode(bytes,owner,volume_id_);
        if(!root||!root->revision)continue;
        if(root->high_water>size)continue;
        capsule.resize(root->capsule_bytes);
        read_all(fd_,root->capsule_offset,capsule.data(),capsule.size());
        if(qssd_forest::checksum(capsule.data(),capsule.size())!=root->capsule_checksum)continue;
        mark(root->capsule_offset,root->capsule_offset+root->capsule_bytes);
        for(const auto& shard:root->shards)if(shard.node)
          walk(walk,load_tree_node(shard.node,index_levels_),index_levels_,size);
      }
    }else for(unsigned slot=0;slot<2;++slot){
      std::array<std::uint8_t,qssd_tree::root_size> bytes{};
      read_all(fd_,qssd_tree::root_slot(slot),bytes.data(),bytes.size());
      const auto root=qssd_tree::decode(bytes,volume_id_);
      if(!root||!root->node)continue;
      const auto limit=qssd_tree::high_water(*root);
      if(limit>size||!qssd_tree::contains(*root,root->node,kTreeNodeBytes))
        throw std::runtime_error("QSSD cannot reclaim a damaged root");
      walk(walk,load_tree_node(root->node,index_levels_),index_levels_,limit);
    }
    if(inject_abort)throw std::runtime_error("QSSD abort before tree reclamation");
    std::sort(live.begin(),live.end());
    const auto free_range=[&](std::uint64_t begin,std::uint64_t end){
      if(begin>=end)return;
      if(::fallocate(fd_,FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,
                     static_cast<off_t>(begin),static_cast<off_t>(end-begin))!=0)
        throw std::system_error(errno,std::generic_category(),"QSSD reclaim unreachable storage");
    };
    std::uint64_t keep=0;
    for(const auto& extent:live){
      free_range(keep,extent.first);
      keep=std::max(keep,extent.second);
    }
    free_range(keep,size);
    if(sync_volume()!=0)throw std::system_error(errno,std::generic_category(),"QSSD sync reclaimed storage");
    result.after_bytes=tree_storage_bytes();
    result.checkpoint_saved=true;
    return result;
#else
    (void)inject_abort;
    throw std::runtime_error("QSSD sparse reclamation requires host hole punching");
#endif
  }
 public:
  static CompactResult compact(const std::filesystem::path& path,
                               bool inject_abort_before_rename=false) {
    check_path(path);
    CompactResult result{};
    const auto temp=std::filesystem::path(temp_name(path,".c08-staging").string()+".rqvd");
    bool renamed=false;
    try {
      {
        QssdDisk original(path);
        if(original.indexed_format())return original.reclaim_tree(inject_abort_before_rename);
        const auto original_view=original.states_.snapshot();
        const auto root=original_view->value->root;
        const auto old_end=original_view->value->end;
        result.before_bytes=old_end;
        result.old_commits=original_view->value->commits;
        if(original.generation_==UINT64_MAX)
          throw std::runtime_error("QSSD generation exhausted");
        result.generation=original.generation_+1;
        int out=::open(temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
        if(out<0)throw std::system_error(errno,std::generic_category(),"QSSD compact temp create");
        try {
          std::array<std::uint8_t,kHeader> head{};
          read_all(original.fd_,0,head.data(),head.size());
          put64(head.data()+40,result.generation);
          put64(head.data()+48,digest(head.data(),48)^original.volume_id_);
          write_all(out,0,head.data(),head.size());
          std::uint64_t position=kHeader, committed=0;
          const auto batch_limit=original.format_==Format::MundoX?kMaxBulkTransactionBlocks:kMaxTransactionBlocks;
          unsigned staged=0;
          auto finish_batch=[&](){
            if(!staged)return;
            const auto id=original.format_==Format::MundoX?new_id():0;
            position=append_to(out,position,Commit,committed+1,id,staged,{});
            ++committed;staged=0;
          };
          struct SeedRun {
            Record record;
            std::uint64_t first;
            unsigned count=1;
            bool zero=false;
          };
          std::optional<SeedRun> run;
          auto finish_seed_run=[&](){
            if(!run)return;
            if(!run->zero) {
              position=append_to(out,position,Seeded,run->first,run->record.digest,run->count,run->record.payload);
              result.live_blocks+=run->count;
              staged+=run->count;
              if(staged==batch_limit)finish_batch();
            }
            run.reset();
          };
          BlockData base;
          std::uint64_t base_position=0;
          auto transfer=[&](std::uint64_t block,std::uint64_t offset){
            if(run&&run->record.offset==offset&&block==run->first+run->count&&
               staged+run->count<batch_limit) {
              ++run->count;
              return;
            }
            finish_seed_run();
            auto record=original.record_at(offset,old_end);
            if(!record)throw std::runtime_error("QSSD missing block during compact");
            const auto data=original.decode(*record,old_end);
            if(record->kind==Seeded) {
              // A split range keeps its original basis in the payload.
              run=SeedRun{std::move(*record),block,1,all_zero(data)};
              return;
            }
            // An all-zero block is indistinguishable from an absent block and
            // can be safely removed from the compacted sparse map.
            const auto period=rule_period(data.data());
            if(period==1&&!data.front())return;
            const auto kind=period?Pattern:Raw;
            qssd_mx::Patch patch;
            if(kind==Raw && base_position && patch.build(base.data(),data.data())) {
              // Rebase on the new journal. Never copy an old offset across files.
              position=append_to(out,position,Delta,block,record->digest,base_position,
                  std::vector<std::uint8_t>(patch.bytes.data(),patch.bytes.data()+patch.used));
            }else{
              if(kind==Raw && original.format_==Format::MundoX){base_position=position;base=data;}
              const std::vector<std::uint8_t> payload(data.begin(),data.begin()+(period?period:data.size()));
              position=append_to(out,position,kind,block,record->digest,0,payload);
            }
            ++result.live_blocks;
            if(++staged==batch_limit)finish_batch();
          };
          original.each_live(root,original.index_levels_,0,transfer);
          finish_seed_run();
          finish_batch();
          result.compact_commits=committed;
          result.after_bytes=position;
          if(::fsync(out)!=0)
            throw std::system_error(errno,std::generic_category(),"QSSD compact file fsync");
          ::close(out);out=-1;
        }catch(...){
          ::close(out);
          throw;
        }
        // Independently re-open, replay every new commit and compare the
        // complete decoded bytes of every previously live block before rename.
        {
          QssdDisk candidate(temp,Access::ReadOnly);
          if(candidate.capacity_!=original.capacity_ ||
             candidate.generation_!=result.generation ||
             candidate.file_size()!=result.after_bytes)
            throw std::runtime_error("QSSD compact candidate metadata mismatch");
          std::array<std::uint8_t,kBlockSize> actual{};
          auto verify=[&](std::uint64_t block,std::uint64_t offset) {
            const auto expected=original.cached_decode(offset,old_end);
            if(!candidate.read_bytes(block*kBlockSize,actual.data(),actual.size()) ||
               actual!=*expected)
              throw std::runtime_error("QSSD compact candidate differs from guest block state");
          };
          original.each_live(root,original.index_levels_,0,verify);
        }
        if(inject_abort_before_rename)
          throw std::runtime_error("C08 injected crash point: before atomic compact rename");
        if(original.format_==Format::MundoX && result.after_bytes>result.before_bytes) {
          if(::unlink(temp.c_str())!=0)throw std::runtime_error("QSSD compact discard failed");
          result.generation=original.generation_;
          result.after_bytes=result.before_bytes;
          result.compact_commits=result.old_commits;
          return result;
        }
        // Detect unexpected replacement of the original path since open.
        struct stat handle{},name{};
        if(::fstat(original.fd_,&handle)!=0||
           ::lstat(path.c_str(),&name)!=0||
           handle.st_dev!=name.st_dev||handle.st_ino!=name.st_ino)
          throw std::runtime_error("QSSD source image changed during offline compact");
        if(::rename(temp.c_str(),path.c_str())!=0)
          throw std::system_error(errno,std::generic_category(),"QSSD compact rename");
        renamed=true;
        fsync_parent(path); // durable name publication; old/new are each valid
        result.replaced=true;
      }
      // The obsolete checkpoint has a DIFFERENT generation. Generating a new
      // checkpoint is optional: failure cannot invalidate a verified image.
      QssdDisk after(path);
      result.checkpoint_saved=after.checkpoint();
      return result;
    }catch(...){
      if(!renamed)(void)::unlink(temp.c_str());
      throw;
    }
  }

  static void create(const std::filesystem::path& path,std::uint64_t gib) {
    if(gib<1||gib>kMaxLogicalBytes/kGiB)
      throw std::invalid_argument("QSSD supported logical capacity is 1 GiB .. 8 PiB");
    create_bytes(path,gib*kGiB);
  }
  static void create_bytes(const std::filesystem::path& path,std::uint64_t bytes,
                           Format format=Format::Classic) {
    check_path(path);
    if(bytes<kGiB||bytes>kMaxLogicalBytes||bytes%kBlockSize)
      throw std::invalid_argument("QSSD capacity must be block aligned and within 1 GiB .. 8 PiB");
    const auto name=path.string();
    int fd=::open(name.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0) {
      const auto error=errno;
      throw std::system_error(error,std::generic_category(),"QSSD create without overwrite");
    }
    bool complete=false;
    try{
      std::array<std::uint8_t,kHeader> head{};
      const auto tree=format==Format::MundoXTree;
      const auto forest=format==Format::MundoXForest;
      std::memcpy(head.data(),forest?"RQVD0004":tree?"RQVD0003":format==Format::MundoX?"RQVD0002":"RQVD0001",8);
      put64(head.data()+8,static_cast<unsigned>(format));
      put64(head.data()+16,bytes);
      put64(head.data()+24,kBlockSize);
      put64(head.data()+32,digest(head.data(),32));
      std::uint64_t id=0;
      if(format!=Format::Classic) {
        // Bind disposable indexes to their own volume even at equal sizes.
        id=new_id();
        put64(head.data()+56,id);
        put64(head.data()+48,digest(head.data(),48)^id);
      }
      write_all(fd,0,head.data(),head.size());
      if(tree){
        const auto root=qssd_tree::encode(qssd_tree::Root{},id);
        write_all(fd,qssd_tree::root_slot(0),root.data(),root.size());
        if(::ftruncate(fd,static_cast<off_t>(qssd_tree::data_begin))!=0)
          throw std::system_error(errno,std::generic_category(),"QSSD tree create size");
      }
      if(forest){
        // Allocate the fixed root table at creation, so first use of an
        // alternate head does not add filesystem allocation to guest I/O.
        std::vector<std::uint8_t> table(qssd_forest::data_begin-kBlockSize);
        for(unsigned i=0;i<qssd_forest::region_count;++i){
          const auto marker=qssd_forest::encode(qssd_forest::Head{},i,id);
          const auto offset=qssd_forest::head_slot(i,0)-kBlockSize;
          std::memcpy(table.data()+offset,marker.data(),marker.size());
        }
        write_all(fd,kBlockSize,table.data(),table.size());
      }
      if(::fsync(fd)!=0)throw std::system_error(errno,std::generic_category(),"QSSD create sync");
      fsync_parent(path);
      complete=true;
    }catch(...){::close(fd);::unlink(name.c_str());throw;}
    ::close(fd);
    (void)complete;
  }
  explicit QssdDisk(const std::filesystem::path& path,Access access=Access::ReadWrite,
                    std::shared_ptr<SmpWorkers> workers={},
                    std::optional<std::uint64_t> write_seed=std::nullopt)
      : access_(access),path_(path),bulk_workers_(std::move(workers)),write_seed_(write_seed) {
    check_path(path);
    const bool writable=access_==Access::ReadWrite;
    fd_=host_media::open_existing(path.c_str(),writable?O_RDWR:O_RDONLY);
    if(fd_<0) {
      // Preserve ENOENT for lazy creation even if exception allocation changes errno.
      const auto error=errno;
      throw std::system_error(error,std::generic_category(),"QSSD open");
    }
    try{
      if(::flock(fd_,(writable?LOCK_EX:LOCK_SH)|LOCK_NB)!=0)
        throw std::runtime_error("QSSD volume already mounted for writing or maintenance");
      struct stat st{};
      if(::fstat(fd_,&st)!=0||!S_ISREG(st.st_mode))
        throw std::runtime_error("QSSD volume is not a regular file");
      replay();
    }catch(...){::close(fd_);fd_=-1;throw;}
  }
  ~QssdDisk() override {
    // Clean close: the index covers the whole journal, so the next open reads no record.
    if(fd_>=0&&access_==Access::ReadWrite&&!forest_format()) {
      try {
        qssd_mx::CommitOrder::Turn turn(order_);turn.await();
        if(discard_uncommitted_tail()&&(journal_synced_||sync_volume()==0)&&!tree_format()&&
           states_.snapshot()->value->end!=index_end_)(void)save_checkpoint_locked();
      }catch(...){}
    }
    if(journal_source_)journal_source_->close();
    if(fd_>=0)::close(fd_);
  }
  QssdDisk(const QssdDisk&)=delete;
  QssdDisk& operator=(const QssdDisk&)=delete;
  std::uint64_t bytes() const noexcept override {return capacity_;}
  std::uint64_t sectors() const noexcept override {return capacity_/kSectorSize;}
  bool writable() const noexcept override {return access_==Access::ReadWrite;}
  std::uint64_t clock_hz() const noexcept override {return qssd::device_clock_hz;}
  std::optional<std::uint64_t> write_seed() const noexcept {return write_seed_;}
  Format format() const noexcept { return format_; }
  qssd_mx::CommitOrder::Stats flow_stats() const noexcept {return order_.stats();}
  // Repeated ancestor copies avoided by successful groups since open.
  std::uint64_t group_index_nodes_saved() const noexcept {
    return group_index_nodes_saved_.load(std::memory_order_relaxed);
  }
  Stats stats() const {
    const auto v=states_.snapshot();
    const auto stored=indexed_format()?tree_storage_bytes():v->value->end;
    return {capacity_,stored,v->value->commits,v->value->raw,
            v->value->zeros,v->value->patterns,v->value->refs,v->serial,v->value->seeds,v->value->deltas};
  }
  RecoveryStats recovery_stats() const {return recovery_;}
  // Exact XOR of little-endian 64-bit words across the current logical disk.
  // Unwritten blocks are zero. One immutable StateBus lease supplies both
  // the revision and its root result, regardless of concurrent appends.
  XorSummary xor_summary() const noexcept {
    const auto view=states_.snapshot();
    std::uint64_t value=0,blocks=0;
    const auto fold=[&](const NodePtr& root){
      if(root){value^=root->word_xor;blocks+=root->nonzero_blocks;}
    };
    if(view->value->forest)for(const auto& root:view->value->forest->roots)fold(root);
    else fold(view->value->root);
    auto word=value;
    auto parity=0U;
    for(;word;word&=word-1)parity^=1U;
    return {view->serial,value,blocks,parity};
  }
  IoStats io_stats() const noexcept {
    constexpr auto relaxed=std::memory_order_relaxed;
    return {physical_reads_.calls.load(relaxed),physical_reads_.bytes.load(relaxed),
            physical_writes_.calls.load(relaxed),physical_writes_.bytes.load(relaxed),
            physical_syncs_.calls.load(relaxed),physical_reads_.ns.load(relaxed),
            physical_writes_.ns.load(relaxed),physical_syncs_.ns.load(relaxed)};
  }
  std::uint64_t generation() const noexcept {return generation_;}
  CacheStats cache_stats() const {
    std::lock_guard<std::mutex> hold(cache_mutex_);
    const auto blocks=std::uint64_t(read_cache_.size());
    return {cache_hits_.load(std::memory_order_relaxed), cache_misses_.load(std::memory_order_relaxed),
            blocks + verified_raw_.size()/kRawRecordBytes, blocks*kBlockSize + verified_raw_.capacity()};
  }
  bool checkpoint() {
    if(access_==Access::ReadOnly)return false;
    if(forest_format())return flush();
    qssd_mx::CommitOrder::Turn turn(order_);turn.await();
    if(tree_format())return discard_uncommitted_tail()&&(journal_synced_||sync_volume()==0);
    return save_checkpoint_locked();
  }

  // Record offsets name immutable block contents for this open volume.
  // The index is read from one epoch and compaction replaces files offline.
  bool block_versions(std::uint64_t first,std::size_t count,std::uint64_t* versions) const {
    const auto blocks=capacity_/kBlockSize;
    if((!versions&&count)||first>blocks||count>blocks-first)return false;
    const auto view=states_.snapshot();
    for(std::size_t i=0;i<count;++i){
      const auto ref=locate(*view->value,first+i);
      versions[i]=ref.kind==Zero?0:ref.offset;
    }
    return true;
  }
  ParallelIoStats parallel_io_stats() const noexcept {
    return {parallel_reads_.operations.load(std::memory_order_relaxed),
            parallel_writes_.operations.load(std::memory_order_relaxed),
            parallel_reads_.bytes.load(std::memory_order_relaxed),
            parallel_writes_.bytes.load(std::memory_order_relaxed),
            bulk_peak_workers_.load(std::memory_order_relaxed)};
  }
  SeedHintStats seed_hint_stats() const noexcept {
    constexpr auto order=std::memory_order_relaxed;
    return {seed_hints_.offered.load(order),seed_hints_.accepted.load(order),
            seed_hints_.invalid.load(order),seed_hints_.mismatch.load(order),
            seed_hints_.verified.load(order),seed_hints_.recipe.load(order),seed_hints_.record.load(order),
            seed_hints_.skipped_dedup.load(order)};
  }

 private:
  template<class Visit>
  void visit_tree_range(const NodePtr& node,unsigned level,std::uint64_t base,
                        std::uint64_t first,std::uint64_t end,const Visit& visit) const {
    if(!node||node->ref.offset||!level) {
      visit(node?node->ref:Ref{},first,end);
      return;
    }
    const auto stride=kBlockSize<<(4*(level-1));
    const auto start=(first-base)/stride;
    const auto last=(end-1-base)/stride;
    for(auto slot=start;slot<=last;++slot) {
      const auto prefix=base+slot*stride;
      visit_tree_range(child(node.get(),slot,level-1),level-1,prefix,
                       std::max(first,prefix),std::min(end,prefix+stride),visit);
    }
  }
  template<class Visit>
  void visit_epoch_range(const Epoch& view,std::uint64_t first,std::uint64_t end,
                         const Visit& visit) const {
    if(!view.forest){
      visit_tree_range(view.root,index_levels_,0,first,end,visit);
      return;
    }
    while(first<end){
      const auto local=region_block(first/kBlockSize)*kBlockSize+first%kBlockSize;
      const auto count=std::min(end-first,qssd_forest::kTileBytes-first%qssd_forest::kTileBytes);
      const auto& shard=view.forest->roots[qssd_forest::region(first)];
      visit_tree_range(shard,index_levels_,0,local,local+count,
          [&](Ref ref,std::uint64_t a,std::uint64_t b){visit(ref,first+(a-local),first+(b-local));});
      first+=count;
    }
  }
  void read_tree_range(const Epoch& view,std::uint64_t offset,std::uint8_t* target,
                       std::size_t size) const {
    struct Piece {
      Ref ref;
      std::uint64_t first,end;
    };
    std::vector<Piece> pieces;
    const auto full_raw=[](const Piece& piece){
      return piece.ref.kind==Raw&&!(piece.first%kBlockSize)&&!(piece.end%kBlockSize);
    };
    for(std::size_t done=0;done<size;){
      const auto bytes=std::min(size-done,kMaxBulkTransactionBytes);
      const auto first=offset+done;
      pieces.clear();
      visit_epoch_range(view,first,first+bytes,
        [&](Ref ref,std::uint64_t begin,std::uint64_t end){
          if(!ref.offset||ref.kind==Zero){
            std::memset(target+(begin-offset),0,end-begin);
            return;
          }
          const Piece piece{ref,begin,end};
          if(!pieces.empty()&&pieces.back().end==begin){
            auto& prev=pieces.back();
            const auto shared=ref.kind!=Raw&&prev.ref.offset==ref.offset;
            const auto adjacent_raw=full_raw(piece)&&full_raw(prev)&&
                ref.offset==prev.ref.offset+((prev.end-prev.first)/kBlockSize)*kRawRecordBytes;
            if(shared||adjacent_raw){
              prev.end=end;
              return;
            }
          }
          pieces.push_back(piece);
        });
      auto read_pieces=[&](std::size_t begin,std::size_t end,bool use_workers){
        std::vector<std::uint8_t> raw_buffer;
        for(auto i=begin;i<end;++i){
          const auto& piece=pieces[i];
          auto* out=target+(piece.first-offset);
          const auto count=std::size_t(piece.end-piece.first);
          if(full_raw(piece)&&count>kBlockSize){
            read_raw_run(piece.ref.offset,piece.first/kBlockSize,count/kBlockSize,
                         view.end,false,raw_buffer,out,use_workers);
          }else{
            const auto page=cached_decode(piece.ref.offset,view.end,nullptr,piece.ref.kind);
            copy_repeated_block(out,*page,piece.first%kBlockSize,count);
          }
        }
      };
      unsigned lanes=1;
      if(pieces.size()<2*kBulkPagesPerWorker)read_pieces(0,pieces.size(),true);
      else lanes=run_bulk(pieces.size(),
          [&](std::size_t begin,std::size_t end){read_pieces(begin,end,false);});
      record_parallel(parallel_reads_,lanes,bytes);
      done+=bytes;
    }
  }
 public:
  bool read_bytes(std::uint64_t offset,std::uint8_t* target,std::size_t size) override {
    if((!target&&size)||offset>capacity_||size>capacity_-offset)return false;
    try{
      const auto view=states_.snapshot(); // one coherent qSSD version for this request
      if(indexed_format()&&size>kBlockSize){
        read_tree_range(*view->value,offset,target,size);
        return true;
      }
      std::vector<std::uint8_t> raw_buffer;
#if REVERSE_WINDOWS_QSSD_READ_EXTENTS
      ReadCursor cursor{*this,view->value->root,index_levels_,view->value->forest.get()};
#endif
      std::size_t done=0;
      while(done<size){
        const auto block=(offset+done)/kBlockSize;
        const auto start=static_cast<std::size_t>((offset+done)%kBlockSize);
        const auto n=std::min<std::size_t>(size-done,kBlockSize-start);
#if REVERSE_WINDOWS_QSSD_READ_EXTENTS
        const auto extent=cursor.locate(block);
        const auto ref=extent.ref;
        if(extent.blocks>1) {
          const auto bytes=static_cast<std::size_t>(std::min<std::uint64_t>(
              size-done,extent.blocks*kBlockSize-start));
          if(!ref.offset||(indexed_format()&&ref.kind==Zero))std::memset(target+done,0,bytes);
          else copy_repeated_block(target+done,*cached_decode(ref.offset,view->value->end),start,bytes);
          done+=bytes;
          continue;
        }
#else
        const auto ref=locate(*view->value,block);
#endif
        if(start==0&&ref.kind==Raw&&(size-done)/kBlockSize>=4){
          const auto max_blocks=bulk_workers_?kMaxBulkTransactionBlocks:kMaxTransactionBlocks;
          const auto max_count=std::min(max_blocks,(size-done)/kBlockSize);
          std::size_t count=1;
          for(;count<max_count;++count){
#if REVERSE_WINDOWS_QSSD_READ_EXTENTS
            const auto next=cursor.locate(block+count).ref;
#else
            const auto next=locate(view->value->root,block+count);
#endif
            if(next.kind!=Raw||next.offset!=ref.offset+count*kRawRecordBytes)break;
          }
          if(count>=4){
            read_raw_run(ref.offset,block,count,view->value->end,size<=kVerifiedRunBlocks*kBlockSize,
                         raw_buffer,target+done);
            done+=count*kBlockSize;
            continue;
          }
        }
        if(!ref.offset||(indexed_format()&&ref.kind==Zero))std::memset(target+done,0,n);
        else {
          const auto data=cached_decode(ref.offset,view->value->end,nullptr,
                                        indexed_format()?ref.kind:Commit);
          std::memcpy(target+done,data->data()+start,n);
        }
        done+=n;
      }
      return true;
    }catch(const std::exception&){return false;}
  }
  std::shared_ptr<const mundo_x::state::Source> immutable_source() const override {
    std::lock_guard<std::mutex> hold(describe_mutex_);
    if(!journal_source_&&fd_>=0)
      journal_source_=std::make_shared<JournalSource>((std::uint64_t{1}<<62)|states_.stats().authority,this);
    return journal_source_;
  }
  DescribeStats describe_stats() const {
    std::lock_guard<std::mutex> hold(describe_mutex_);
    return describe_stats_;
  }
  // One block per rule piece: zero is a constant, a pattern its period, a
  // seeded record its seed and corrections, raw content a reference to the
  // journal. Each record is validated here as a read validates it, so a
  // failure is reported before anything adopts the rule.
  std::optional<mundo_x::state::Rule> describe(std::uint64_t offset,std::size_t size) override {
    using mundo_x::state::Rule;
    DescribeStats local;
    const auto finish=[&](bool described){
      std::lock_guard<std::mutex> hold(describe_mutex_);
      ++describe_stats_.calls;
      if(!described){++describe_stats_.declined;return;}
      describe_stats_.zero_blocks+=local.zero_blocks;describe_stats_.pattern_blocks+=local.pattern_blocks;
      describe_stats_.seeded_blocks+=local.seeded_blocks;describe_stats_.raw_blocks+=local.raw_blocks;
      describe_stats_.reference_blocks+=local.reference_blocks;
    };
    if(!size||offset%kBlockSize||size%kBlockSize||offset>capacity_||size>capacity_-offset){finish(false);return std::nullopt;}
    try{
      const auto source=immutable_source();
      if(!source){finish(false);return std::nullopt;}
      const auto view=states_.snapshot();
      const auto limit=view->value->end;
      if(limit>JournalSource::projected){finish(false);return std::nullopt;}
      // A media window caches aligned 4 KiB lines. Exposing the partial
      // final line would cache zero padding where a later append will land.
      // Keep full lines direct. Only the trailing page needs a separate slot.
      const auto raw_rule=[&](std::uint64_t pos,const std::uint8_t* validated) {
        const auto data=pos+kRecHeader;
        if(indexed_format()){
          if(pos>=JournalSource::projected/kBlockSize)return Rule::raw(validated,kBlockSize);
          auto exact=std::make_shared<BlockData>();
          std::memcpy(exact->data(),validated,kBlockSize);
          cache_insert(pos,std::move(exact));
          return Rule::ref(source,JournalSource::projected+pos*kBlockSize,kBlockSize);
        }
        if(data+kBlockSize<=limit-limit%kBlockSize)
          return Rule::ref(source,data,kBlockSize);
        if(pos<JournalSource::projected/kBlockSize)
          return Rule::ref(source,JournalSource::projected+pos*kBlockSize,kBlockSize);
        return Rule::raw(validated,kBlockSize);
      };
      ReadCursor cursor{*this,view->value->root,index_levels_,view->value->forest.get()};
      std::vector<std::uint8_t> raw_buffer;
      Rule rule;
      for(std::size_t done=0;done<size;){
        const auto block=(offset+done)/kBlockSize;
        const auto left=(size-done)/kBlockSize;
        const auto extent=cursor.locate(block);
        const auto ref=extent.ref;
        const auto blocks=static_cast<std::size_t>(std::min<std::uint64_t>(extent.blocks,left));
        if(!ref.offset||(indexed_format()&&ref.kind==Zero)){
          rule=Rule::concat(rule,Rule::constant(0,std::uint64_t(blocks)*kBlockSize));
          local.zero_blocks+=blocks;done+=blocks*kBlockSize;continue;
        }
        if(ref.kind==Raw){
          // Consecutive raw records are checked together, as a read does.
          std::size_t count=1;
          for(;count<left&&count<kMaxTransactionBlocks;++count){
            const auto next=cursor.locate(block+count).ref;
            if(next.kind!=Raw||next.offset!=ref.offset+count*kRawRecordBytes)break;
          }
          read_raw_run(ref.offset,block,count,limit,false,raw_buffer,nullptr);
          const auto page_rule=[&](std::size_t i) {
            return raw_rule(ref.offset+i*kRawRecordBytes,
                            raw_buffer.data()+i*kRawRecordBytes+kRecHeader);
          };
          if(rule.empty() && count>=4) {
            // Full RAW records cannot merge: journal headers separate the
            // payloads and projected slots use distinct record offsets.
            // Reproduce the AVL shape of a left fold without creating its
            // discarded intermediate spines. For n>=3 the left subtree is
            // perfect: its width doubles at 7,13,25,... leaves (3*w+1).
            // Keep the original order for the bounded cache. Mixed or
            // subsequent runs still join the existing tree as before.
            const auto tree=[&](auto&& self,std::size_t first,std::size_t n)->Rule {
              if(n==1)return page_rule(first);
              std::size_t width=n==2?1:2;
              while(3*width<n)width*=2; // n <= kMaxTransactionBlocks
              const auto left=self(self,first,width);
              return Rule::concat(left,self(self,first+width,n-width));
            };
            rule=tree(tree,0,count);
          } else {
            for(std::size_t i=0;i<count;++i)rule=Rule::concat(rule,page_rule(i));
          }
          local.raw_blocks+=count;done+=count*kBlockSize;continue;
        }
        // The digest of the decoded block is checked on first decode.
        const auto record=record_at(ref.offset,limit);
        if(!record || (record->kind!=ref.kind && !(ref.kind==Zero && record->kind==Seeded)) ||
           block<record->block ||
           block-record->block+blocks>record_blocks(*record))
          throw std::runtime_error("QSSD missing or misplaced rule");
        // Keep the already parsed record when the decoded cache is cold.
        const auto decoded=cached_decode(ref.offset,limit,&*record);
        Rule one;
        if(ref.kind==Zero){
          // An explicit zero, including a seed range, is a stored record.
          // Only a sparse hole above is allowed to bypass verification.
          if(!all_zero(*decoded))throw std::runtime_error("QSSD zero differs");
          rule=Rule::concat(rule,Rule::constant(0,std::uint64_t(blocks)*kBlockSize));
          local.zero_blocks+=blocks;done+=blocks*kBlockSize;continue;
        }else if(record->kind==Pattern){
          one=Rule::pattern(record->payload.data(),record->payload.size(),kBlockSize);
          local.pattern_blocks+=blocks;
        }else if(record->kind==Seeded){
          one=seeded_rule(record->payload);
          local.seeded_blocks+=blocks;
        }else if(record->kind==Delta){
          // One adoptable Ref for a whole page instead of 1..65 fragments.
          // An oversized journal falls back to the bytes already verified.
          if(record->offset<JournalSource::projected/kBlockSize)
            one=Rule::ref(source,JournalSource::projected+record->offset*kBlockSize,kBlockSize);
          else one=Rule::raw(decoded->data(),decoded->size());
          local.reference_blocks+=blocks;
        }else if(record->kind==Reference){
          one=raw_rule(record->reference,decoded->data());
          local.reference_blocks+=blocks;
        }else throw std::runtime_error("QSSD record kind has no description");
        for(std::size_t i=0;i<blocks;++i)rule=Rule::concat(rule,one);
        done+=blocks*kBlockSize;
      }
      finish(true);
      return rule;
    }catch(const std::exception&){finish(false);return std::nullopt;}
  }
  // The rule a seed recipe stands for. The recipe has already been decoded
  // and its digest checked, so its framing is known to be valid.
  static mundo_x::state::Rule seeded_rule(const std::vector<std::uint8_t>& recipe){
    using mundo_x::state::Rule;
    namespace codec=qssd_seed::detail;
    std::size_t at=0;
    Rule base;
    if(recipe[0]==codec::Periodic){
      const std::size_t period=recipe[1];
      base=Rule::pattern(recipe.data()+2,period,kBlockSize);
      at=2+period;
    }else{
      base=Rule::seed(codec::load_word(recipe.data()+2),codec::load_word(recipe.data()+10)*8,kBlockSize);
      at=18;
    }
    auto mask=Rule::constant(0,kBlockSize);
    while(at<recipe.size()){
      const auto first=codec::load_short(recipe.data()+at)*8;
      const auto bytes=codec::load_short(recipe.data()+at+2)*8;
      at+=4;
      for(std::size_t done=0;done<bytes;){
        const auto n=std::min<std::size_t>(bytes-done,Rule::kSmallRaw);
        mask=mask.with_bytes(first+done,recipe.data()+at+done,n);
        done+=n;
      }
      at+=bytes;
    }
    return base.xored(mask);
  }
  bool read(std::uint64_t lba,std::uint16_t count,std::uint8_t* target) override {
    if(!target||!count||lba>sectors()||count>sectors()-lba)return false;
    return read_bytes(lba*kSectorSize,target,std::size_t(count)*kSectorSize);
  }
  bool flush() override {
    if(access_==Access::ReadOnly)return false;
    if(forest_format()){
      auto held=lock_forest(UINT64_MAX);
      for(unsigned i=0;i<held.size();++i)if(!discard_forest_head(i))return false;
      return true;
    }
    qssd_mx::CommitOrder::Turn turn(order_);turn.await();
    // The first barrier on an existing image may still need to sync it.
    // Successful writes and replay truncations already sync the journal.
    const bool ok=fd_ >= 0 && discard_uncommitted_tail() && (journal_synced_ || sync_volume()==0);
    if(ok&&!tree_format())refresh_index_locked();
    return ok;
  }
  // After a durable flush: save the index again when the journal grew past it. The next open
  // then replays only what was written after this point.
  void refresh_index_locked() noexcept {
    try {
      const auto end=states_.snapshot()->value->end;
      if(end>index_end_&&end-index_end_>=kIndexRefreshBytes)(void)save_checkpoint_locked();
    }catch(...){}
  }

  bool write(std::uint64_t lba,std::uint16_t count,const std::uint8_t* source) override {
    if(!count||count>127||lba>sectors()||count>sectors()-lba)return false;
    return write_bytes(lba*kSectorSize,std::size_t(count)*kSectorSize,source);
  }

  bool write_captured(std::uint64_t first,std::size_t total,const std::uint8_t* source,
                      const SeedHints* hints,DmaDigests* work) override {
    return write_bytes_impl(first,total,source,hints&&!hints->empty()?hints:nullptr,nullptr,work,false);
  }
  bool write_video(std::uint64_t first,std::size_t total,const std::uint8_t* source,DmaDigests* work) {
    return write_bytes_impl(first,total,source,nullptr,nullptr,work,true);
  }
  bool accepts_page_rules() const noexcept override {return writable() && has_mundo_x_rules();}
  bool write_page_rules(std::uint64_t first,std::size_t total,const std::uint8_t* bytes,
                        const PageRules& pages) override {
    if(!accepts_page_rules() || first%kBlockSize || !total || total%kBlockSize ||
       total>kMaxBulkTransactionBytes || pages.size()!=total/kBlockSize)return false;
    std::uint64_t represented=0;
    for(const auto& page:pages) {
      if(page)represented+=kBlockSize;
      else if(!bytes)return false;
    }
    return write_bytes_impl(first,total,bytes,nullptr,nullptr,nullptr,false,&pages,represented);
  }
 private:
  struct ScatterLayout {
    static constexpr std::size_t max_bytes=1u<<20;
    static constexpr std::size_t max_parts=4;
    std::array<WritePart,max_parts> part;
    std::array<std::uint64_t,max_bytes/kBlockSize> lba;
    std::array<std::uint16_t,max_bytes/kBlockSize> run;
    std::size_t count;
  };
  struct IndexRange {
    std::uint64_t block;
    const Ref* refs;
    std::size_t count;
  };
  using IndexRanges=std::array<IndexRange,ScatterLayout::max_parts>;

  // Every range is disjoint, sorted by guest address and clipped to this
  // subtree. A child receives at most one slice of each range. Only the
  // local cursors move; the journal and its references stay in DMA order.
  NodePtr replace_ranges(const NodePtr& node,unsigned level,IndexRanges& ranges,
                         std::size_t count,std::uint64_t& saved) {
    if(count==1) {
      const auto& r=ranges[0];
      return replace_contiguous(node,r.block,level,r.refs,r.count);
    }
    // Disjoint nonempty ranges cannot share a leaf. At a shared branch
    // every individual update would have copied this same node once.
    if(!level)throw std::logic_error("QSSD overlapping index ranges");
    saved+=count-1;
    const auto shift=(level-1)*4;
    const auto stride=std::uint64_t{1}<<shift;
    auto next=node?std::make_shared<Node>(*node):std::make_shared<Node>();
    next->stored_at=0;
    if(next->ref.offset) {
      // Untouched children retain the previous uniform reference, including
      // explicit zero records. The parent's aggregate already includes them.
      next->children.fill(uniform_node(next->ref,stride));
      next->ref={};
    }
    for(std::size_t i=0;i<count;) {
      const auto slot=(ranges[i].block>>shift)&15U;
      IndexRanges slices;
      std::size_t used=0;
      do {
        auto& r=ranges[i];
        const auto room=stride-(r.block&(stride-1));
        const auto n=std::size_t(std::min<std::uint64_t>(r.count,room));
        slices[used++]={r.block,r.refs,n};
        if(n<r.count) {
          r.block+=n;
          r.refs+=n;
          r.count-=n;
          break;
        }
        ++i;
      } while(i<count && ((ranges[i].block>>shift)&15U)==slot);
      auto previous=child(next.get(),slot,level-1);
      auto& child=next->children[slot];
      if(previous) {
        next->word_xor^=previous->word_xor;
        next->nonzero_blocks-=previous->nonzero_blocks;
      }
      child=replace_ranges(previous,level-1,slices,used,saved);
      next->word_xor^=child->word_xor;
      next->nonzero_blocks+=child->nonzero_blocks;
    }
    return next;
  }
 public:
  bool accepts_write_group() const noexcept override {return accepts_page_rules();}
  bool write_group(const WritePart* parts,std::size_t count,const std::uint8_t* bytes,
                   const PageRules& rules) override {
    return write_group_impl(parts,count,bytes,rules);
  }
  bool accepts_independent_write_groups() const noexcept override {return writable()&&forest_format();}
  std::uint64_t independent_write_regions(std::uint64_t offset,std::size_t bytes) const noexcept override {
    return forest_format()?qssd_forest::mask(offset,bytes):UINT64_MAX;
  }
  void write_independent_groups(const WriteGroupView* groups,std::size_t count,bool* durable) override {
    if(!durable)return;
    std::fill_n(durable,count,false);
    if(!accepts_independent_write_groups()||!groups||!count)return;
    const PageRules empty;
    const auto run=[&](std::size_t i,ForestFence* fence,bool regions_held=false) {
      ForestArrival arrival{*this,fence,regions_held};
      const auto& group=groups[i];
      durable[i]=write_group_impl(group.parts,group.count,group.bytes,group.rules?*group.rules:empty,&arrival);
    };
    if(count!=2){
      for(std::size_t i=0;i<count;++i)run(i,nullptr);
      return;
    }
    std::uint64_t masks[2]{};
    std::array<bool,2> valid{true,true};
    for(unsigned i=0;i<2;++i){
      const auto& group=groups[i];
      if(!group.parts||!group.count||group.count>ScatterLayout::max_parts){
        valid[i]=false;
        continue;
      }
      for(std::size_t j=0;j<group.count;++j){
        const auto& part=group.parts[j];
        if(part.offset>capacity_||part.size>capacity_-part.offset){
          valid[i]=false;
          break;
        }
        masks[i]|=qssd_forest::mask(part.offset,part.size);
      }
    }
    if(!valid[0]||!valid[1]||(masks[0]&masks[1])){
      for(std::size_t i=0;i<count;++i)if(valid[i])run(i,nullptr);
      return;
    }
    auto wave_regions=lock_forest(masks[0]|masks[1]);
    ForestFence fence(2);
    if(!forest_workers_.try_run(2,[&](unsigned index,unsigned){run(index,&fence,true);})){
      run(0,nullptr,true);
      run(1,nullptr,true);
    }
  }
 private:
  bool write_group_impl(const WritePart* parts,std::size_t count,const std::uint8_t* bytes,
                        const PageRules& rules,ForestArrival* arrival=nullptr) {
    if(!accepts_write_group() || !parts || count<(forest_format()?1U:2U) ||
       count>ScatterLayout::max_parts)return false;
    ScatterLayout layout;
    layout.count=count;
    std::size_t total=0;
    for(std::size_t i=0;i<count;++i) {
      const auto e=parts[i];
      if(e.offset%kBlockSize || e.offset>capacity_ || !e.size || e.size%kBlockSize ||
         e.size>capacity_-e.offset || e.size>ScatterLayout::max_bytes-total)return false;
      for(std::size_t j=0;j<i;++j) {
        const auto& prior=layout.part[j];
        if(e.offset<prior.offset+prior.size && prior.offset<e.offset+e.size)return false;
      }
      layout.part[i]=e;
      for(std::size_t at=0;at<e.size;at+=kBlockSize) {
        const auto page=(total+at)/kBlockSize;
        layout.lba[page]=(e.offset+at)/kBlockSize;
        // Equal neighbouring packed pages need not be adjacent in the guest.
        layout.run[page]=std::uint16_t((e.size-at)/kBlockSize);
      }
      total+=e.size;
    }
    std::uint64_t represented=0;
    if(!rules.empty()) {
      if(rules.size()!=total/kBlockSize)return false;
      for(const auto& rule:rules)if(rule)represented+=kBlockSize;
    }
    if(!bytes && represented!=total)return false;
    return write_bytes_impl(0,total,bytes,nullptr,nullptr,nullptr,false,
                            represented?&rules:nullptr,represented,&layout,arrival);
  }
 public:
  bool accepts_repeated_page() const noexcept override { return writable(); }
  bool write_repeated(std::uint64_t first,std::size_t total,const RepeatingPage& pattern) override {
    if(!total || first%kBlockSize || total%kBlockSize) return false;
    return write_bytes_impl(first,total,pattern.data(),nullptr,&pattern);
  }
  bool accepts_seed_hints() const noexcept override { return write_seed_.has_value(); }
  bool write_bytes(std::uint64_t first,std::size_t total,const std::uint8_t* source) override {
    return write_bytes_impl(first,total,source,nullptr);
  }
  bool write_bytes_hinted(std::uint64_t first,std::size_t total,const std::uint8_t* source,
                          const SeedHints& hints) override {
    return write_bytes_impl(first,total,source,&hints);
  }

 private:
  bool write_bytes_impl(std::uint64_t first,std::size_t total,const std::uint8_t* source,
                        const SeedHints* hints,const RepeatingPage* pattern=nullptr,
                        DmaDigests* work=nullptr,bool video=false,
                        const PageRules* rules=nullptr,std::uint64_t mixed_bytes=0,
                        const ScatterLayout* scatter=nullptr,ForestArrival* arrival=nullptr) {
    if(access_==Access::ReadOnly||first>capacity_||total>capacity_-first||
       total>kMaxBulkTransactionBytes-first%kBlockSize||(!source&&!rules&&total))return false;
    if(!total)return true;
    std::optional<qssd_mx::CommitOrder::Turn> turn;
    RegionLocks held_regions;
    unsigned forest_owner=0;
    ForestArrival direct{*this,nullptr};
    bool appending=false;
    try{
      if(forest_format()){
        auto mask=scatter?std::uint64_t{0}:qssd_forest::mask(first,total);
        if(scatter)for(std::size_t i=0;i<scatter->count;++i)
          mask|=qssd_forest::mask(scatter->part[i].offset,scatter->part[i].size);
        for(;!(mask&(std::uint64_t{1}<<forest_owner));++forest_owner){}
        if(!arrival||!arrival->regions_held)held_regions=lock_forest(mask);
        if(!discard_forest_head(forest_owner))return false;
      }else turn.emplace(order_);
      // A partial page is read-modify-write. Capture its preceding committed
      // state only after all older tickets finish. Aligned requests instead
      // build an entire relocatable journal against a published snapshot.
      const bool aligned=!(first%kBlockSize) && !(total%kBlockSize);
      if(turn)turn->preparing();
      std::shared_lock<std::shared_mutex> hints_lock(hints_mutex_);
      auto old=states_.snapshot();
      Epoch next{};
      auto original_end=old->value->end;
      std::vector<Anchor> learned;
      const auto page_data=[&](std::size_t at) {
        if(pattern)return source;
        if(rules && (*rules)[at/kBlockSize])return (*rules)[at/kBlockSize]->data();
        return source+at;
      };
      struct RawCandidate {std::uint64_t hash,offset,word_xor;};
      std::vector<RawCandidate> new_raw;
      std::unordered_multimap<std::uint64_t,std::size_t> staged_hashes;
      std::vector<std::size_t> cache_positions;
      // Bounded by the existing decoded-page cache, never used as authority.
      std::vector<std::pair<std::uint64_t,std::shared_ptr<const BlockData>>> pending_cache;
      const auto block_count=(first%kBlockSize+total+kBlockSize-1)/kBlockSize;
      SeedHintStats hint_stats;
      bool valid_hints=hints&&write_seed_&&hints->size()<=block_count;
      if(hints) {
        hint_stats.offered_pages=hints->size();
        std::size_t previous_end=0;
        if(valid_hints)for(const auto& hint:*hints) {
          if(hint.offset<previous_end||hint.offset>total||kBlockSize>total-hint.offset||
              (first+hint.offset)%kBlockSize) {valid_hints=false;break;}
          previous_end=hint.offset+kBlockSize;
        }
        if(!valid_hints)hint_stats.invalid_pages=hints->size();
      }
      std::size_t next_hint=0;
      if(!pattern) {
        new_raw.reserve(block_count);
        staged_hashes.reserve(block_count);
        cache_positions.reserve(block_count);
      }
      std::vector<Ref> replacements;
      replacements.reserve(block_count);
      std::vector<std::size_t> raw_positions;
      if(!pattern)raw_positions.reserve(block_count);
      std::vector<std::uint8_t> journal;
      const auto records=pattern&&write_seed_?std::size_t{1}:block_count;
      const auto payload_limit=pattern?pattern->period_+2:kBlockSize;
      const auto node_reserve=forest_format() ?
          (block_count/kPagesPerTile+1+(scatter?scatter->count*2:0))*
          (index_levels_+4)*kTreeNodeBytes : 0;
      journal.reserve(records*(kRecHeader+payload_limit+kRecFooter)+kRecHeader+kRecFooter+node_reserve);
      const auto head=std::min(total,std::size_t((kBlockSize-first%kBlockSize)%kBlockSize));
      const auto full_pages=(total-head)/kBlockSize;
      struct PageInfo {std::uint64_t hash,word_xor;std::size_t period;std::uint64_t candidate=0,exact=0;};
      std::vector<PageInfo> full_pages_info;
      std::optional<PageInfo> repeated_page_info;
      // write_repeated supplies exactly ONE physical page, for a whole
      // number of aligned logical blocks. No input scan may cross that page.
      if(pattern) repeated_page_info=PageInfo{forest_format()?data_check(pattern->data(),kBlockSize):pattern->hash_,
                                            pattern->word_xor_,pattern->period_};
      unsigned hash_lanes=1;
#if REVERSE_WINDOWS_QSSD_REPEAT_HASH
      // Equality is proved over every complete source page before reusing a
      // content digest. Keep the identical FNV digest, record format and sync
      // barriers; unequal data follows the original batched hashing path.
      if(!pattern&&!rules&&full_pages>=2&&repeated_blocks(source+head,full_pages*kBlockSize)==full_pages) {
        const auto* data=source+head;
        const auto period=rule_period(data);
        repeated_page_info=PageInfo{data_check(data,kBlockSize),xor_rule(data,period),period};
      }
#endif
      std::vector<std::vector<std::uint8_t>> lane_recipes;
      if(rules || (!repeated_page_info &&
          ((bulk_workers_&&full_pages>=2*kBulkPagesPerWorker) || (!aligned&&full_pages)))) {
        const bool parallel=bulk_workers_&&full_pages>=2*kBulkPagesPerWorker;
        const bool verify=parallel && aligned && has_mundo_x_rules() && !dedup_.empty();
        if(has_mundo_x_rules() && write_seed_ && (parallel || !aligned))
          lane_recipes.resize(full_pages);
        full_pages_info.resize(full_pages);
        hash_lanes=run_bulk(full_pages,[&](std::size_t begin,std::size_t end){
          const auto data_at=[&](std::size_t i){return page_data(head+i*kBlockSize);};
          const auto inspect=[&](std::size_t index,std::uint64_t hash){
            const auto* data=data_at(index);
            const auto period=rule_period(data);
            auto& info=full_pages_info[index];
            info={hash,xor_rule(data,period),period};
            if(period)return;
            if(verify)info.candidate=content_hint(hash);
            if(!lane_recipes.empty() && !info.candidate)
              lane_recipes[index]=qssd_seed::encode(data,*write_seed_,scatter?scatter->lba[index]:(first+head)/kBlockSize+index);
          };
          if(forest_format()){
            const RepeatingPage* previous=nullptr;
            std::uint64_t previous_check=0;
            for(auto i=begin;i<end;++i){
              const auto* item=rules?(*rules)[i].get():nullptr;
              const auto check=item&&item==previous?previous_check:data_check(data_at(i),kBlockSize);
              if(item)full_pages_info[i]={check,item->word_xor_,item->period_};
              else inspect(i,check);
              previous=item;previous_check=check;
            }
          }else if(!rules)digest_range(begin,end,kBlockSize,data_at,inspect);
          else {
            // A represented slot may be completely inaccessible. Batch only
            // the dense pages and scatter results back to their logical slots.
            std::array<const std::uint8_t*,kDigestLanes> data{};
            std::array<std::size_t,kDigestLanes> slots{};
            std::size_t count=0;
            const auto finish=[&]{
              const auto hashes=digest_batch(data,count,kBlockSize);
              for(std::size_t j=0;j<count;++j)inspect(slots[j],hashes[j]);
              count=0;
            };
            for(auto i=begin;i<end;++i) {
              if(const auto& item=(*rules)[i])
                full_pages_info[i]={item->hash_,item->word_xor_,item->period_};
              else {
                slots[count]=i;
                data[count++]=data_at(i);
                if(count==kDigestLanes)finish();
              }
            }
            if(count)finish();
          }
          if(!verify)return;
          // Only immutable committed RAW bodies qualify. Each lane checks
          // its own disjoint groups. A digest hit is never a proof of equality.
          std::vector<std::uint8_t> buffer;
          constexpr auto span=kDigestLanes*kRawRecordBytes;
          for(auto i=begin;i+kDigestLanes<=end;) {
            const auto base=full_pages_info[i].candidate;
            if(!base||base>original_end||original_end-base<span){++i;continue;}
            std::size_t n=1;
            while(n<kDigestLanes && full_pages_info[i+n].candidate==base+n*kRawRecordBytes)++n;
            if(n!=kDigestLanes){i+=n;continue;}
            buffer.resize(span);
            std::array<const std::uint8_t*,kDigestLanes> records{};
            try {
              read_all(fd_,base,buffer.data(),span,&physical_reads_);
              for(std::size_t j=0;j<n;++j)records[j]=buffer.data()+j*kRawRecordBytes;
              verify_raw_batch(records,n);
              for(std::size_t j=0;j<n;++j)
                if(!std::memcmp(records[j]+kRecHeader,data_at(i+j),kBlockSize))
                  full_pages_info[i+j].exact=base+j*kRawRecordBytes;
            }catch(const std::runtime_error&){/* retry in the ordinary checked reader */}
            i+=n;
          }
        });
      }
      std::uint64_t verified_bytes=0;
      std::array<std::uint64_t,DmaDigests::pages> answers;
      const bool share=work && !forest_format() && !repeated_page_info && !head && total%kBlockSize==0 &&
                       full_pages<=DmaDigests::pages && full_pages_info.empty();
      bool prepared=false;
      if(share) {
        std::lock_guard<std::mutex> scratch(work->scratch_mutex_);
        static_assert(kBlockSize==4096);
        // A disk-only stream should not pay to keep copying its payload.
        const bool other=work->used_ && work->video_!=video;
        if(other) work->streak_=0;
        if(other || work->streak_<4) {
          if(!other) ++work->streak_;
          std::array<const std::uint8_t*,kDigestLanes> missing{};
          std::array<std::size_t,kDigestLanes> slots{};
          std::size_t pending=0;
          const auto flush_missing=[&] {
            if(!pending) return;
            const auto hashes=digest_batch(missing,pending,kBlockSize);
            for(std::size_t i=0;i<pending;++i) answers[slots[i]]=hashes[i];
            work->computed_+=pending;
            pending=0;
          };
          for(std::size_t i=0;i<full_pages;++i) {
            const auto* p=source+i*kBlockSize;
            auto* saved=work->data_.data()+i*kBlockSize;
            if(other && i<work->used_ && !std::memcmp(p,saved,kBlockSize)) {
              answers[i]=work->hashes_[i];
              ++work->hits_;
            } else {
              std::memcpy(saved,p,kBlockSize);
              slots[pending]=i;
              missing[pending++]=p;
              if(pending==kDigestLanes)flush_missing();
            }
          }
          flush_missing();
          std::copy_n(answers.begin(),full_pages,work->hashes_.begin());
          work->used_=full_pages;
          work->video_=video;
          prepared=true;
        }
      }
      if(!aligned) {
        // Full interior pages can still be analysed in parallel. Obtain
        // fresh edge bytes only after all older writers have published.
        hints_lock.unlock();
        if(turn){turn->prepared(full_pages*kBlockSize);turn->await();}
        hints_lock.lock();
        old=states_.snapshot();
        original_end=old->value->end;
      }
      // A contiguous copy often points back to consecutive RAW records
      // outside the cache. Verify a small batch once, then compare each page
      // byte for byte, still taking the ordinary path on any discontinuity.
      std::vector<std::uint8_t> window;
      std::uint64_t window_start=0;
      const auto matches=[&](std::uint64_t at,std::uint64_t lba,const std::uint8_t* data,std::size_t available) {
        const auto inside=[&](){
          return at>=window_start && at-window_start<window.size() &&
                 (at-window_start)%kRawRecordBytes==0;
        };
        if(!inside() && has_mundo_x_rules() && !pattern &&
           available>=kDigestLanes*kBlockSize && at<=original_end &&
           original_end-at>=kDigestLanes*kRawRecordBytes) {
          window.resize(kDigestLanes*kRawRecordBytes);
          try {
            read_all(fd_,at,window.data(),window.size(),&physical_reads_);
            std::array<const std::uint8_t*,kDigestLanes> records{};
            for(std::size_t i=0;i<kDigestLanes;++i)records[i]=window.data()+i*kRawRecordBytes;
            verify_raw_batch(records,kDigestLanes);
            window_start=at;
          }catch(const std::runtime_error&){
            // An unrelated record, commit boundary or speculative I/O
            // failure must not change the single-page decision.
            window.clear();
          }
        }
        if(inside())return std::memcmp(window.data()+std::size_t(at-window_start)+kRecHeader,data,kBlockSize)==0;
        const auto raw=cached_decode(at,original_end);
        if(std::memcmp(raw->data(),data,kBlockSize)!=0)return false;
        // A copied page can be edited next (e.g. a file copied from the
        // installed system). Learn its already committed RAW directly.
        // This is only a candidate, never an assertion about the live LBA.
        if(has_mundo_x_rules())learned.push_back({lba,at,raw});
        return true;
      };
      std::size_t done=0,digested_lane=0,digested_count=0;
      std::array<std::uint64_t,kDigestLanes> content_digests{};
      while(done<total){
        const auto block=scatter?scatter->lba[done/kBlockSize]:(first+done)/kBlockSize;
        const auto start=static_cast<std::size_t>((first+done)%kBlockSize);
        const auto n=std::min<std::size_t>(total-done,kBlockSize-start);
        BlockData partial;
        const auto* data=page_data(done);
        Anchor partial_anchor{};
        const PageInfo* inspected=nullptr;
        auto hash=std::uint64_t{0};
        if(n==kBlockSize){
          if(repeated_page_info) {
            inspected=&*repeated_page_info;
            hash=inspected->hash;
          }else if(prepared) {
            hash=answers[done/kBlockSize];
          }else if(!full_pages_info.empty()){
            inspected=&full_pages_info[(done-head)/kBlockSize];
            hash=inspected->hash;
          }else if(forest_format()){
            hash=data_check(data,kBlockSize);
          }else{
            if(digested_lane==digested_count&&total-done>=4*kBlockSize){
              std::array<const std::uint8_t*,kDigestLanes> blocks{};
              digested_count=std::min(kDigestLanes,(total-done)/kBlockSize);
              for(std::size_t lane=0;lane<digested_count;++lane)
                blocks[lane]=source+done+lane*kBlockSize;
              content_digests=digest_batch(blocks,digested_count,kBlockSize);
              digested_lane=0;
            }
            hash=digested_lane<digested_count?content_digests[digested_lane++]:data_check(data,n);
          }
        }else{
          const auto ref=locate(*old->value,block);
          if(ref.offset&&!(indexed_format()&&ref.kind==Zero)){
            const auto page=cached_decode(ref.offset,original_end);
            if(has_mundo_x_rules() && ref.kind==Raw)
              partial_anchor={block,ref.offset,page};
            partial=*page;
          }else partial.fill(0);
          std::memcpy(partial.data()+start,data,n);
          data=partial.data();
          hash=data_check(data,kBlockSize);
        }
        if(valid_hints&&next_hint<hints->size()&&(*hints)[next_hint].offset==done) {
          const auto& hint=(*hints)[next_hint++];
          const bool adjacent_same=next_hint<hints->size()&&
              (*hints)[next_hint].offset==done+kBlockSize&&
              qssd_seed::same_snapshot(hint.page,(*hints)[next_hint].page);
          if(!hint.page.valid())++hint_stats.invalid_pages;
          // A non-range hint cannot beat an existing 56-byte Reference record.
          // A hash hit is only a reason to keep the ordinary path: that path
          // still performs its full memcmp and safely handles hash collisions.
          else if(!adjacent_same&&content_hint(hash))++hint_stats.skipped_dedup_hints;
          else {
            auto recipe=qssd_seed::from_snapshot(hint.page);
            BlockData projected;
            if(recipe.empty()||!qssd_seed::decode(recipe,projected.data()))++hint_stats.invalid_pages;
            else {
              hint_stats.verified_bytes+=kBlockSize;
              if(std::memcmp(projected.data(),data,kBlockSize)!=0)++hint_stats.mismatch_pages;
              else {
                std::size_t blocks=1;
                // Only individually proved identical descriptors and complete
                // operands share a record. A stale or malformed next hint is
                // left for the ordinary next iteration and its own counters.
                while(next_hint<hints->size()&&(*hints)[next_hint].offset==done+blocks*kBlockSize&&
                      qssd_seed::same_snapshot(hint.page,(*hints)[next_hint].page)&&
                      std::memcmp(projected.data(),source+(*hints)[next_hint].offset,kBlockSize)==0) {
                  ++blocks;
                  ++next_hint;
                  hint_stats.verified_bytes+=kBlockSize;
                }
                const auto offset=original_end+journal.size();
                const auto before=journal.size();
                encode_record(journal,Seeded,block,hash,blocks,recipe.data(),recipe.size(),forest_format());
                replacements.insert(replacements.end(),blocks,
                    Ref{offset,inspected?inspected->word_xor:xor_words(data),Seeded});
                next.seeds.add(blocks,recipe.size());
                hint_stats.accepted_pages+=blocks;
                hint_stats.recipe_bytes+=recipe.size();
                hint_stats.record_bytes+=journal.size()-before;
                if(blocks>1)digested_lane=digested_count;
                done+=n+(blocks-1)*kBlockSize;
                continue;
              }
            }
          }
        }
        const auto period=inspected?inspected->period:rule_period(data);
        if(period>32)return false; // same motif bound as the journal decoder
        if(indexed_format()&&period==1&&!data[0]){
          replacements.push_back({kTreeZero,0,Zero});
          ++next.zeros;
          done+=n;
          continue;
        }
        if(write_seed_) {
          std::size_t blocks=1;
          std::vector<std::uint8_t> recipe;
          const auto available=scatter?std::size_t(scatter->run[done/kBlockSize])*kBlockSize:
              valid_hints&&next_hint<hints->size()
              ? std::min(total-done,(*hints)[next_hint].offset-done) : total-done;
          const auto equal_source_blocks=[&]() noexcept {
            if(pattern)return available/std::size_t(kBlockSize);
            if(rules) {
              std::size_t run=1;
              for(;run<available/kBlockSize;++run) {
                const auto* other=page_data(done+run*kBlockSize);
                if(data==other)continue;
                const auto next_period=full_pages_info[done/kBlockSize+run].period;
                if(next_period!=period || std::memcmp(data,other,period?period:kBlockSize))break;
              }
              return run;
            }
#if REVERSE_WINDOWS_QSSD_REPEAT_HASH
            // The complete-page equality proof above is also the run proof.
            // Reusing it avoids scanning a seeded range a second time. Clamp
            // to both its proven endpoint and the next independently checked
            // hint; partial head/tail bytes never belong to this proof.
            if(repeated_page_info&&done>=head&&(done-head)%kBlockSize==0) {
              const auto index=(done-head)/kBlockSize;
              if(index<full_pages)
                return std::min(full_pages-index,available/kBlockSize);
            }
#endif
            return repeated_blocks(data,available);
          };
          if(period) {
            if(n==kBlockSize)blocks=equal_source_blocks();
            if(blocks>1)recipe=qssd_seed::periodic(data,period);
          } else if(!has_mundo_x_rules() || !content_hint(hash) ||
                    (n==kBlockSize && available>=2*kBlockSize &&
                     (pattern || !std::memcmp(data,page_data(done+kBlockSize),kBlockSize)))) {
            if(!lane_recipes.empty() && n==kBlockSize && !content_hint(hash))
              recipe=std::move(lane_recipes[(done-head)/kBlockSize]);
            else recipe=qssd_seed::encode(data,*write_seed_,block);
            if(!recipe.empty()&&n==kBlockSize)blocks=equal_source_blocks();
          }
          if(!recipe.empty()) {
            const auto offset=original_end+journal.size();
            encode_record(journal,Seeded,block,hash,blocks,recipe.data(),recipe.size(),forest_format());
            const auto kind=period==1&&!data[0]?Zero:Seeded;
            const auto word_xor=inspected?inspected->word_xor:xor_rule(data,period);
            if(kind==Zero)next.zeros+=blocks;
            replacements.insert(replacements.end(),blocks,Ref{offset,word_xor,kind});
            next.seeds.add(blocks,recipe.size());
            if(blocks>1)digested_lane=digested_count;
            done+=n+(blocks-1)*kBlockSize;
            continue;
          }
        }
        Kind kind=Raw;
        std::uint64_t backref=0;
        std::uint64_t word_xor=0;
        std::size_t payload=kBlockSize;
        if(period){
          kind=period==1&&!data[0]?Zero:Pattern;
          payload=kind==Zero?0:period;
          word_xor=inspected?inspected->word_xor:xor_rule(data,period);
        }else{
          const auto matching=staged_hashes.equal_range(hash);
          for(auto entry=matching.first;entry!=matching.second;++entry){
            const auto& staged=new_raw[entry->second];
            const auto* bytes=journal.data()+std::size_t(staged.offset-original_end)+kRecHeader;
            if(std::memcmp(bytes,data,kBlockSize)!=0||(backref&&staged.offset>=backref))
              continue;
            backref=staged.offset;
            word_xor=staged.word_xor;
          }
          if(!backref){
            word_xor=inspected?inspected->word_xor:xor_words(data);
            if(inspected && inspected->exact) {
              backref=inspected->exact;
              if(hash_lanes>1)verified_bytes+=kBlockSize;
            }
            if(forest_format()){
              const auto candidate=backref?0:content_hint(hash);
              if(candidate&&matches(candidate,block,data,n==kBlockSize?total-done:0))backref=candidate;
            }else {
              const auto it=backref?dedup_.end():dedup_.find(hash);
              if(it!=dedup_.end())for(const auto candidate:it->second){
                if(matches(candidate,block,data,n==kBlockSize?total-done:0)){
                  backref=candidate;
                  break;
                }
              }
            }
          }
          if(backref){kind=Reference;payload=0;}
        }
        // Learn from this LBA or a recent neighbouring page. Never fetch
        // extra storage on the write path just to hunt for a better recipe.
        // A new version is always compared directly to a RAW, not its delta.
        if(kind==Raw && has_mundo_x_rules()) {
          qssd_mx::Patch patch;
          std::uint64_t basis=0;
          const auto consider=[&](const Anchor& a) {
            if(const auto bytes=a.data.lock())
              if(patch.build(bytes->data(),data))basis=a.offset;
          };
          const auto& same=partial_anchor.offset?partial_anchor:anchors_[block%anchors_.size()];
          if(partial_anchor.offset)learned.push_back(partial_anchor);
          if(same.lba==block && same.offset)consider(same);
          if(!basis && !new_raw.empty()) {
            const auto prior=new_raw.back().offset;
            if(patch.build(journal.data()+std::size_t(prior-original_end)+kRecHeader,data))
              basis=prior;
          }
          if(!basis && new_raw.empty() && last_raw_.offset && last_raw_.lba!=block &&
             block>=last_raw_.lba && block-last_raw_.lba<=kMaxBulkTransactionBlocks)
            consider(last_raw_);
          if(basis) {
            const auto pos=journal.size();
            encode_record(journal,Delta,block,hash,basis,patch.bytes.data(),patch.used,forest_format());
            replacements.push_back({original_end+pos,word_xor,Delta});
            next.deltas.add(patch.used);
            if(total-done<=kReadCacheBytes){
              auto exact=std::make_shared<BlockData>();
              std::memcpy(exact->data(),data,kBlockSize);
              pending_cache.emplace_back(original_end+pos,std::move(exact));
            }
            done+=n;
            continue;
          }
        }
        const auto position=journal.size();
        const auto record_offset=original_end+position;
        if(kind==Raw)
          raw_positions.push_back(append_record(journal,kind,block,hash,backref,data,payload));
        else
          encode_record(journal,kind,block,hash,backref,data,payload,forest_format());
        if(kind==Raw){
          staged_hashes.emplace(hash,new_raw.size());
          new_raw.push_back({hash,record_offset,word_xor});
          ++next.raw;
        }else if(kind==Zero)++next.zeros;
        else if(kind==Pattern)++next.patterns;
        else ++next.refs;
        // Offsets are immutable and new. Leave the compact pattern in its
        // journal record until a reader actually asks for decoded bytes.
        if(!pattern&&(kind==Raw||kind==Pattern))cache_positions.push_back(position);
        replacements.push_back({record_offset,word_xor,kind});
        done+=n;
      }
      hints_lock.unlock();
      const auto footer_lanes=run_bulk(raw_positions.size(),[&](std::size_t begin,std::size_t end){
        constexpr auto digested=kRecHeader+kBlockSize;
        const auto record=[&](std::size_t index){return journal.data()+raw_positions[index];};
        if(forest_format()){
          // The captured page already has its own checksum in the header.
          // Seal the address and that checksum, then verify each once on read.
          for(auto i=begin;i<end;++i){
            auto* bytes=record(i);
            put32(bytes+20,kSeparateRawContent);
            put64(bytes+digested+8,data_check(bytes,kRecHeader));
          }
          return;
        }
        digest_range(begin,end,digested,record,[&](std::size_t index,std::uint64_t hash){
          put64(record(index)+digested+8,hash);
        });
      });
      if(turn){
        if(aligned)turn->prepared(total);
        turn->await();
        if(!discard_uncommitted_tail())return false;
      }
      const auto latest=states_.snapshot();
      if(indexed_format()&&journal.empty()){
        bool changes=false;
        const auto& state=*latest->value;
        const auto check_range=[&](std::uint64_t begin,std::uint64_t bytes){
          visit_epoch_range(state,begin,begin+bytes,
            [&](Ref ref,std::uint64_t,std::uint64_t){changes|=ref.kind!=Zero;});
        };
        if(scatter){
          for(std::size_t i=0;i<scatter->count&&!changes;++i)
            check_range(scatter->part[i].offset,scatter->part[i].size);
        }else check_range(first,total);
        if(!changes){
          if(turn)turn->committed(mixed_bytes,verified_bytes);
          return true;
        }
      }
      const auto anchor=scatter?scatter->lba[0]:first/kBlockSize;
      qssd_tree::Root tree;
      qssd_forest::Head descriptor;
      using RegionPlan=std::array<std::vector<IndexRange>,qssd_forest::region_count>;
      RegionPlan plan;
      std::size_t capsule_bound=0;
      auto position=original_end;
      if(forest_format()){
        const auto add=[&](std::uint64_t block,std::size_t count,const Ref* refs){
          while(count){
            const auto run=std::min<std::uint64_t>(count,kPagesPerTile-block%kPagesPerTile);
            plan[qssd_forest::region(block*kBlockSize)].push_back({region_block(block),refs,
                                                                static_cast<std::size_t>(run)});
            capsule_bound+=(index_levels_+4)*kTreeNodeBytes;
            block+=run;count-=run;refs+=run;
          }
        };
        if(scatter){
          const auto* values=replacements.data();
          for(std::size_t i=0;i<scatter->count;++i){
            const auto& part=scatter->part[i];
            add(part.offset/kBlockSize,part.size/kBlockSize,values);
            values+=part.size/kBlockSize;
          }
        }else add(first/kBlockSize,replacements.size(),replacements.data());
        capsule_bound+=(journal.size()+63)&~std::size_t(63);
        descriptor=forest_heads_[forest_owner];
        position=qssd_forest::allocate(descriptor,forest_owner,capsule_bound);
      }else{
        tree=tree_root_;
        position=tree_format()&&!journal.empty() ?
            qssd_tree::allocate(tree,anchor,journal.size()) : committed_end_;
        if(latest!=old && (!aligned || committed_end_<original_end))return false;
      }
      if(position!=original_end) {
        // Another request finished during preparation. Earlier immutable
        // bases keep their offsets. Only references inside the prepared
        // object move when it is placed in its backing region.
        const auto relocate=[&](std::uint64_t at){return position+(at-original_end);};
        for(auto& ref:replacements) {
          if(indexed_format()&&ref.offset==kTreeZero)continue;
          if(ref.kind==Reference || ref.kind==Delta) {
            auto* record=journal.data()+std::size_t(ref.offset-original_end);
            const auto basis=u64(record+32);
            if(basis>=original_end) {
              put64(record+32,relocate(basis));
              const auto length=kRecHeader+u32(record+16);
              put64(record+length+8,data_check(record,length));
            }
          }
          ref.offset=relocate(ref.offset);
        }
        for(auto& raw:new_raw)raw.offset=relocate(raw.offset);
        for(auto& cached:pending_cache)cached.first=relocate(cached.first);
        original_end=position;
      }
      const auto& prior=*latest->value;
      std::uint64_t saved_nodes=0;
      if(forest_format()){
        auto changes=std::make_shared<ForestView>(*prior.forest);
        journal.resize((journal.size()+63)&~std::size_t(63));
        const auto place=[&](auto& bytes,std::uint64_t,unsigned){
          if(journal.size()>capsule_bound-bytes.size())
            throw std::logic_error("QSSD region capsule exceeded reservation");
          const auto offset=position+journal.size();
          seal_tree_node(bytes,offset);
          journal.insert(journal.end(),bytes.begin(),bytes.end());
          return offset;
        };
        for(unsigned i=0;i<plan.size();++i){
          if(plan[i].empty())continue;
          auto& root=changes->roots[i];
          for(const auto& range:plan[i])
            root=replace_contiguous(root,range.block,index_levels_,range.refs,range.count);
          const auto offset=persist_tree_node(root,index_levels_,0,place);
          changes->versions[i]++;
          descriptor.shards[i]={changes->versions[i],offset};
          if(plan[i].size()>1)saved_nodes+=plan[i].size()-1;
        }
        const auto previous_high_water=forest_heads_[forest_owner].high_water;
        descriptor.cursor-=capsule_bound-journal.size();
        descriptor.high_water=std::max(previous_high_water,position+journal.size());
        descriptor.capsule_offset=position;
        descriptor.capsule_bytes=journal.size();
        descriptor.capsule_checksum=qssd_forest::checksum(journal.data(),journal.size());
        ++descriptor.revision;
        descriptor.raw+=next.raw;descriptor.zeros+=next.zeros;descriptor.patterns+=next.patterns;descriptor.refs+=next.refs;
        descriptor.seed_records+=next.seeds.records;descriptor.seed_blocks+=next.seeds.blocks;
        descriptor.seed_payload+=next.seeds.payload_bytes;
        descriptor.delta_records+=next.deltas.records;descriptor.delta_payload+=next.deltas.payload_bytes;
        descriptor.stored+=journal.size();
        const auto marker=qssd_forest::encode(descriptor,forest_owner,volume_id_);
        write_all(fd_,position,journal.data(),journal.size(),&physical_writes_);
        rejected_forest_heads_[forest_owner]=descriptor.revision;
        write_all(fd_,qssd_forest::head_slot(forest_owner,descriptor.revision),marker.data(),marker.size(),
                  &physical_writes_);
        if(!(arrival?*arrival:direct).sync())
          throw std::system_error(errno?errno:EIO,std::generic_category(),"QSSD region sync");
        {
          std::lock_guard<std::mutex> guard(forest_publication_);
          const auto current=states_.snapshot();
          auto committed=*current->value;
          auto merged=std::make_shared<ForestView>(*committed.forest);
          for(unsigned i=0;i<plan.size();++i)if(!plan[i].empty()){
            merged->roots[i]=changes->roots[i];
            merged->versions[i]=changes->versions[i];
          }
          committed.forest=std::move(merged);
          ++committed.commits;
          committed.raw+=next.raw;committed.zeros+=next.zeros;
          committed.patterns+=next.patterns;committed.refs+=next.refs;
          committed.seeds.records+=next.seeds.records;committed.seeds.blocks+=next.seeds.blocks;
          committed.seeds.payload_bytes+=next.seeds.payload_bytes;
          committed.deltas.records+=next.deltas.records;committed.deltas.payload_bytes+=next.deltas.payload_bytes;
          committed.end=std::max(committed.end,descriptor.high_water);
          committed.stored_bytes+=journal.size();
          states_.publish(std::move(committed),"qssd-independent-region",current);
        }
        forest_heads_[forest_owner]=descriptor;
        rejected_forest_heads_[forest_owner].reset();
      }else {
        if(scatter) {
          IndexRanges ranges;
          const auto* cursor=replacements.data();
          for(std::size_t i=0;i<scatter->count;++i) {
            const auto& extent=scatter->part[i];
            const IndexRange range{extent.offset/kBlockSize,cursor,extent.size/kBlockSize};
            cursor+=range.count;
            auto j=i;
            while(j && ranges[j-1].block>range.block) {
              ranges[j]=ranges[j-1];
              --j;
            }
            ranges[j]=range;
          }
          next.root=replace_ranges(prior.root,index_levels_,ranges,scatter->count,saved_nodes);
        }else {
          next.root=replace_contiguous(prior.root,first/kBlockSize,index_levels_,
                                       replacements.data(),replacements.size());
        }
        next.raw+=prior.raw;next.zeros+=prior.zeros;next.patterns+=prior.patterns;next.refs+=prior.refs;
        next.seeds.records+=prior.seeds.records;next.seeds.blocks+=prior.seeds.blocks;
        next.seeds.payload_bytes+=prior.seeds.payload_bytes;
        next.deltas.records+=prior.deltas.records;next.deltas.payload_bytes+=prior.deltas.payload_bytes;
        next.commits=prior.commits+1;
        if(tree_format()){
          if(!journal.empty())write_all(fd_,position,journal.data(),journal.size(),&physical_writes_);
          tree.stored+=journal.size();
          tree.revision=next.commits;
          tree.node=persist_tree_node(next.root,index_levels_,0,[&](auto& bytes,std::uint64_t prefix,unsigned level){
            const auto at=qssd_tree::allocate(tree,prefix^(std::uint64_t(level)<<52),bytes.size());
            seal_tree_node(bytes,at);
            write_all(fd_,at,bytes.data(),bytes.size(),&physical_writes_);
            tree.stored+=bytes.size();
            return at;
          });
          tree.raw=next.raw;tree.zeros=next.zeros;tree.patterns=next.patterns;tree.refs=next.refs;
          tree.seed_records=next.seeds.records;tree.seed_blocks=next.seeds.blocks;
          tree.seed_payload=next.seeds.payload_bytes;
          tree.delta_records=next.deltas.records;tree.delta_payload=next.deltas.payload_bytes;
          next.end=qssd_tree::high_water(tree);
          next.stored_bytes=tree.stored;
          if(sync_volume()!=0)throw std::system_error(errno,std::generic_category(),"QSSD sync tree objects");
          const auto root=qssd_tree::encode(tree,volume_id_);
          rejected_tree_root_=tree.revision;
          write_all(fd_,qssd_tree::root_slot(tree.revision),root.data(),root.size(),&physical_writes_);
          if(sync_volume()!=0)throw std::system_error(errno,std::generic_category(),"QSSD sync tree root");
        }else{
          if(has_mundo_x_rules()) {
            if(!writer_id_)writer_id_=new_id();
            next.commit_id=writer_id_+next.commits;
          }
          encode_record(journal,Commit,next.commits,next.commit_id,block_count,nullptr,0);
          next.end=original_end+journal.size();
          appending=true;
          write_all(fd_,original_end,journal.data(),journal.size(),&physical_writes_);
          if(sync_volume()!=0)throw std::system_error(errno,std::generic_category(),"QSSD transaction fsync");
        }
        const auto end=next.end;
        states_.publish(std::move(next),"guest-sector-commit",latest);
        if(tree_format()){
          rejected_tree_root_.reset();
          tree_root_=tree;
        }
        committed_end_=end;
        turn->committed(mixed_bytes,verified_bytes);
      }
      if(saved_nodes)group_index_nodes_saved_.fetch_add(saved_nodes,std::memory_order_relaxed);
      seed_hints_.add(hint_stats);
      record_parallel(parallel_writes_,std::max(hash_lanes,footer_lanes),total);
      // Dedup index is a disposable optimization; its allocation must never
      // turn a committed guest write into an acknowledged failure or rollback.
      try {
        std::unique_lock<std::shared_mutex> update(hints_mutex_);
        if(forest_format()){
          for(const auto& entry:new_raw)
            forest_hints_[entry.hash%forest_hints_.size()]={entry.hash,entry.offset};
        }else try { for(const auto& entry:new_raw)remember(entry.hash,entry.offset); }
        catch(const std::exception&) {dedup_.clear();dedup_fifo_.clear();}
        for(const auto& entry:learned)anchors_[entry.lba%anchors_.size()]=entry;
        // Discardable cache mutations cannot invalidate a published write.
        std::lock_guard<std::mutex> guard(cache_mutex_);
        // A new committed write gets the full decoded-block cache budget.
        if (!verified_raw_.empty()) std::vector<std::uint8_t>().swap(verified_raw_);
        for(auto& entry:pending_cache)cache_insert_locked(entry.first,std::move(entry.second));
        const auto keep=std::min(cache_positions.size(),forest_format()?std::size_t(8):kReadCacheBlocks);
        for(auto i=cache_positions.size()-keep;i<cache_positions.size();++i){
          const auto position=cache_positions[i];
          const auto* record=journal.data()+position;
          auto block=std::make_shared<BlockData>();
          expand_payload(*block,record+kRecHeader,u32(record+16));
          cache_insert_locked(original_end+position,block);
          if(has_mundo_x_rules() && u32(record+4)==Raw) {
            const auto lba=u64(record+8);
            last_raw_={lba,original_end+position,block};
            anchors_[lba%anchors_.size()]=last_raw_;
          }
        }
      }
      catch(const std::exception&){}
      return true;
    }catch(const std::exception&){
      // Discard any uncommitted append. A failed write is never acknowledged.
      if(appending){
        rollback_pending_=true;
        (void)discard_uncommitted_tail();
      }
      if(tree_format()&&rejected_tree_root_)(void)discard_uncommitted_tail();
      if(forest_format()&&(held_regions[forest_owner].owns_lock()||(arrival&&arrival->regions_held)))
        (void)discard_forest_head(forest_owner);
      return false;
    }
  }
};

// The canonical journal encoder must see the same shortest period and
// digest it would have computed on the ordinary captured DMA bytes.
inline RepeatingPage::RepeatingPage(const Page& page)
    : word_(qssd_seed::detail::load_word(page.data())), bytes_(page),
      hash_(QssdDisk::digest(data(),bytes_.size())),
      period_(QssdDisk::rule_period(data())),
      word_xor_(QssdDisk::xor_rule(data(),period_)) {
  if(!period_)throw std::invalid_argument("QSSD page is not periodic");
}

inline RepeatingPage::RepeatingPage(std::uint64_t word) noexcept
    : word_(word), bytes_([word] {
        static_assert(QssdDisk::kBlockSize==4096);
        Page page;
        QssdDisk::put64(page.data(),word);
        for(std::size_t n=8;n<page.size();n*=2)
          std::memcpy(page.data()+n,page.data(),n);
        return page;
      }()),
      hash_(QssdDisk::digest(data(),bytes_.size())),
      period_(QssdDisk::rule_period(data())),
      word_xor_(QssdDisk::xor_rule(data(),period_)) {}
} // namespace reverse_windows
