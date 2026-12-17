#pragma once
#include "host_media.hpp"
// C03: persistent QSSD-backed block device for a real x86 guest.
// Uses the pinned qssd::StateBus for immutable committed disk epochs.
// Records carry exact guest bytes as raw data, references, or reconstructible rules.
#include "block_disk.hpp"
#include "qssd_seed_rule.hpp"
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
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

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
  struct Stats {
    std::uint64_t logical_bytes, physical_bytes, commits, raw_blocks;
    std::uint64_t zero_blocks, pattern_blocks, deduplicated_blocks, qssd_serial;
    SeedStats seeds;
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
    JournalSource(std::uint64_t authority, int fd) : authority_(authority), fd_(fd) {}
    std::uint64_t authority() const noexcept override { return authority_; }
    std::uint64_t bytes() const noexcept override { return std::uint64_t{1} << 48; }
    bool read(std::uint64_t offset, std::uint8_t* output, std::size_t count) const override {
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
    void close() noexcept { fd_.store(-1, std::memory_order_release); }

   private:
    const std::uint64_t authority_;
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
  enum Kind : std::uint32_t { Raw=1, Zero=2, Pattern=3, Reference=4, Commit=5, Seeded=6 };
  struct Ref {
    std::uint64_t offset=0,word_xor=0;
    Kind kind=Zero;
  };
  struct Node {
    std::array<std::shared_ptr<const Node>, 16> children{};
    Ref ref{};
    std::uint64_t word_xor=0,nonzero_blocks=0;
  };
  using NodePtr=std::shared_ptr<const Node>;
  struct Epoch {
    NodePtr root;
    std::uint64_t commits=0, raw=0, zeros=0, patterns=0, refs=0, end=kHeader;
    SeedStats seeds;
  };
  struct Record {
    Kind kind;
    std::uint64_t block, digest, reference, offset, next;
    std::vector<std::uint8_t> payload;
  };

  static constexpr std::size_t kHeader=64, kRecHeader=40, kRecFooter=16;
  static constexpr std::size_t kRawRecordBytes=kRecHeader+kBlockSize+kRecFooter;
  static constexpr std::size_t kLegacyIndexHeader=112, kSeedIndexHeader=128, kIndexEntry=16;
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
  std::filesystem::path path_;
  const std::shared_ptr<SmpWorkers> bulk_workers_;
  const std::optional<std::uint64_t> write_seed_;
  std::uint64_t capacity_=0, committed_end_=kHeader, generation_=0;
  bool rollback_pending_=false;
  bool journal_synced_=false;
  unsigned index_levels_=8;
  RecoveryStats recovery_{};
  std::mutex writer_;
  // Readers can observe immutable qSSD epochs while the journal appends.
  // Maintenance is offline, so no live-fd replacement is performed.

  qssd::StateBus<Epoch> states_{Epoch{}, 32};
  mutable std::mutex describe_mutex_;
  mutable std::shared_ptr<JournalSource> journal_source_;
  mutable DescribeStats describe_stats_;
  std::deque<std::pair<std::uint64_t,std::uint64_t>> dedup_fifo_;
  std::unordered_map<std::uint64_t,std::vector<std::uint64_t>> dedup_;
  using BlockData=std::array<std::uint8_t,kBlockSize>;
  mutable std::mutex cache_mutex_;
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
                           const Address& address,const Store& store) noexcept {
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
  // Called with writer_ held. A failed recovery must stay pending until the
  // append is discarded durably, before another write or guest flush succeeds.
  bool discard_uncommitted_tail() noexcept {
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
  Ref locate(const NodePtr& root,std::uint64_t block) const {
    // The epoch retains the entire immutable tree for the duration of a lookup.
    const auto* node=root.get();
    for(unsigned level=index_levels_;node&&level&&!node->ref.offset;--level){
      node=node->children[(block>>((level-1)*4))&15].get();
    }
    return node?node->ref:Ref{};
  }
  // Valid only while the caller owns its immutable epoch. Keep the last
  // leaf group for sequential raw runs, and report the exact remaining extent
  // when an absent or uniform subtree proves that several blocks share a ref.
  // No cursor survives this read request or crosses a publication boundary.
  struct ReadCursor {
    const Node* root;
    unsigned levels;
    const Node* group=nullptr;
    std::uint64_t group_index=UINT64_MAX;
    struct Extent { Ref ref; std::uint64_t blocks; };
    Extent locate(std::uint64_t block) noexcept {
      const Node* node=root;
      unsigned level=levels;
      if(group&&group_index==(block>>4)) {
        node=group;
        level=1;
      } else {
        while(node&&level>1&&!node->ref.offset) {
          node=node->children[(block>>((level-1)*4))&15].get();
          --level;
        }
        if(node&&level==1&&!node->ref.offset) {
          group=node;
          group_index=block>>4;
        }
      }
      if(!node||node->ref.offset||!level) {
        const auto width=std::uint64_t{1}<<(level*4);
        return {node?node->ref:Ref{},width-(block&(width-1))};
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
      return {ref,end-slot};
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
  static void each_live(NodePtr node,unsigned level,std::uint64_t prefix,Visitor& visit) {
    if(!node)return;
    if(node->ref.offset) {
      const auto count=std::uint64_t{1}<<(level*4);
      for(std::uint64_t i=0;i<count;++i)visit(prefix+i,node->ref.offset);
      return;
    }
    if(!level)return;
    const auto shift=(level-1U)*4U;
    for(unsigned index=0;index<16;++index) {
      if(node->children[index])
        each_live(node->children[index],level-1,
                  prefix|(std::uint64_t(index)<<shift),visit);
    }
  }
  static NodePtr uniform_node(Ref ref,std::uint64_t blocks) {
    auto node=std::make_shared<Node>();
    node->ref=ref;
    node->word_xor=(blocks&1U)?ref.word_xor:0;
    node->nonzero_blocks=ref.kind==Zero?0:blocks;
    return node;
  }
  static NodePtr replace_contiguous(const NodePtr& node,std::uint64_t block,unsigned level,
                                    const Ref* refs,std::size_t count) {
    if(!level)return uniform_node(*refs,1);
    const auto width=std::uint64_t{1}<<(level*4);
    if(count==width&&std::all_of(refs+1,refs+count,[&](const Ref& ref){return ref.offset==refs->offset;}))
      return uniform_node(*refs,width);
    auto next=std::make_shared<Node>(node?*node:Node{});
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
      auto& child=next->children[slot];
      if(child){
        next->word_xor^=child->word_xor;
        next->nonzero_blocks-=child->nonzero_blocks;
      }
      child=replace_contiguous(child,block,level-1,refs,std::size_t(run));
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
    if(kind<Raw||kind>Seeded||len>kBlockSize)
      throw std::runtime_error("QSSD unknown record type or oversize payload");
    if((kind==Raw&&len!=kBlockSize)||(kind==Zero&&len!=0)||
       (kind==Pattern&&(len<1||len>32))||
       (kind==Seeded&&(len<qssd_seed::min_payload||len>qssd_seed::max_payload))||
       ((kind==Reference||kind==Commit)&&len!=0))
      throw std::runtime_error("QSSD invalid record length");
    return len;
  }
  static void verify_record_footer(const std::uint8_t* record,std::size_t len) {
    const auto* footer=record+kRecHeader+len;
    if(std::memcmp(footer,"QEND",4)!=0||u32(footer+4)!=kRecHeader+len+kRecFooter||
       u64(footer+8)!=digest(record,kRecHeader+len))
      throw std::runtime_error("QSSD journal checksum corruption");
  }
  // A missing record means incomplete tail. Malformed complete records throw.
  static std::optional<Record> parse_record_at(const std::uint8_t* bytes,
                                               std::uint64_t offset,std::size_t available) {
    if(available<kRecHeader)return std::nullopt;
    const auto len=record_payload_size(bytes);
    const auto total=kRecHeader+len+kRecFooter;
    if(available<total)return std::nullopt;
    verify_record_footer(bytes,len);
    return Record{Kind(u32(bytes+4)),u64(bytes+8),u64(bytes+24),u64(bytes+32),offset,offset+total,
                  {bytes+kRecHeader,bytes+kRecHeader+len}};
  }
  std::optional<Record> record_at(std::uint64_t offset,std::uint64_t limit) const {
    if(offset>limit||limit-offset<kRecHeader)return {};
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
    } else if(record.kind==Reference) {
      if(record.reference<kHeader||record.reference>=record.offset)
        throw std::runtime_error("QSSD forward/dangling content reference");
      auto raw=record_at(record.reference,limit);
      if(!raw||raw->kind!=Raw)throw std::runtime_error("QSSD REF must point directly to RAW");
      std::copy(raw->payload.begin(),raw->payload.end(),data.begin());
    }
    if(digest(data.data(),data.size())!=record.digest)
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
                            const std::uint8_t* payload,std::size_t size) {
    const auto position=append_record(bytes,kind,block,hash,reference,payload,size);
    const auto length=kRecHeader+size;
    auto* record=bytes.data()+position;
    put64(record+length+8,digest(record,length));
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
  static void verify_raw_batch(const std::array<const std::uint8_t*,kDigestLanes>& records,
                               std::size_t count) {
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
    const auto encoded=digest_batch(records,count,digested);
    const auto data=digest_batch(payloads,count,kBlockSize);
    for(std::size_t lane=0;lane<count;++lane)
      if(encoded[lane]!=u64(records[lane]+digested+8)||data[lane]!=u64(records[lane]+24))
        throw std::runtime_error("QSSD RAW record checksum corruption");
  }
  void read_raw_run(std::uint64_t offset,std::uint64_t block,std::size_t count,
                    std::uint64_t limit,bool cache_request,std::vector<std::uint8_t>& buffer,
                    std::uint8_t* target) const {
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
    const auto lanes=verified ? 1U : run_bulk(count,[&](std::size_t first,std::size_t end){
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
    });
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

  std::shared_ptr<const BlockData> cached_decode(std::uint64_t off,
                                                  std::uint64_t limit) const {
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
    auto decoded=std::make_shared<const BlockData>(decode(off,limit));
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
    // Caller owns writer_ and has a fully fsynced journal transaction.
    const auto view=states_.snapshot();
    const auto& state=*view->value;
    const auto target=std::filesystem::path(path_.string()+".rqix");
    const auto temp=temp_name(target,".tmp");
    int out=::open(temp.c_str(),O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
    if(out<0)return false;
    bool published=false;
    try {
      const bool seeded=state.seeds.records!=0;
      const auto header_bytes=seeded?kSeedIndexHeader:kLegacyIndexHeader;
      std::array<std::uint8_t,kSeedIndexHeader> header{};
      std::memcpy(header.data(),seeded?"RQIX0002":"RQIX0001",8);
      put64(header.data()+8,seeded?2:1);
      put64(header.data()+16,capacity_);
      put64(header.data()+24,generation_);
      put64(header.data()+32,state.end);
      put64(header.data()+40,state.commits);
      put64(header.data()+48,state.raw);
      put64(header.data()+56,state.zeros);
      put64(header.data()+64,state.patterns);
      put64(header.data()+72,state.refs);
      put64(header.data()+88,fd_digest(fd_,state.end,&physical_reads_));
      if(seeded) {
        put64(header.data()+104,state.seeds.records);
        put64(header.data()+112,state.seeds.blocks);
        put64(header.data()+120,state.seeds.payload_bytes);
      }
      write_all(out,0,header.data(),header_bytes);
      std::uint64_t count=0;
      auto append_entry=[&](std::uint64_t block,std::uint64_t offset){
        if(count>capacity_/kBlockSize)
          throw std::runtime_error("QSSD checkpoint block count invalid");
        std::array<std::uint8_t,kIndexEntry> entry{};
        put64(entry.data(),block);
        put64(entry.data()+8,offset);
        write_all(out,header_bytes+count*kIndexEntry,entry.data(),entry.size());
        ++count;
      };
      each_live(state.root,index_levels_,0,append_entry);
      put64(header.data()+80,count);
      // checksum over header with index_hash=0 and all ordered entries
      write_all(out,0,header.data(),header_bytes);
      const auto hash=fd_digest(out,header_bytes+count*kIndexEntry);
      put64(header.data()+96,hash);
      write_all(out,0,header.data(),header_bytes);
      if(::fsync(out)!=0)
        throw std::system_error(errno,std::generic_category(),"QSSD index fsync");
      ::close(out);out=-1;
      if(::rename(temp.c_str(),target.c_str())!=0)
        throw std::system_error(errno,std::generic_category(),"QSSD index atomic publish");
      published=true;
      fsync_parent(target);
      return true;
    }catch(const std::exception&){
      if(out>=0)::close(out);
      if(!published)(void)::unlink(temp.c_str());
      return false; // a failed index is a performance miss, never data loss
    }
  }

  void replay() {
    const auto sz=file_size();
    if(sz<kHeader)throw std::runtime_error("QSSD truncated volume header");
    std::array<std::uint8_t,kHeader> head{};
    read_all(fd_,0,head.data(),head.size(),&physical_reads_);
    if(std::memcmp(head.data(),"RQVD0001",8)!=0||
       u64(head.data()+8)!=1||u64(head.data()+24)!=kBlockSize||
       u64(head.data()+32)!=digest(head.data(),32))
      throw std::runtime_error("QSSD invalid volume header");
    capacity_=u64(head.data()+16);
    generation_=u64(head.data()+40); // old C03 images have zero generation
    if(generation_ && u64(head.data()+48)!=digest(head.data(),48))
      throw std::runtime_error("QSSD compacted generation/header checksum mismatch");
    if(capacity_<kGiB||capacity_>kMaxLogicalBytes||capacity_%kBlockSize)
      throw std::runtime_error("QSSD volume logical size invalid");
    // Journal and checkpoint entries already store 64-bit block numbers.
    // Keep the established depth for disks up to 16 TiB and add levels as needed.
    const auto last_block=capacity_/kBlockSize-1;
    for(auto extra=last_block>>(index_levels_*4);extra;extra>>=4)++index_levels_;
    recovery_={};
    dedup_fifo_.clear();dedup_.clear();
    const auto checkpoint=read_checkpoint(sz);
    auto state=checkpoint?*checkpoint:Epoch{};
    std::uint64_t pos=state.end, last_commit=state.end;
    struct ReplayChange { std::uint64_t block,digest; Ref ref; };
    std::vector<ReplayChange> pending;
    pending.reserve(kMaxTransactionBlocks);
    SeedStats pending_seeds;
    std::vector<Ref> refs;
    refs.reserve(kMaxTransactionBlocks);
    constexpr std::size_t chunk_bytes=1024U*1024U;
    std::vector<std::uint8_t> buffer;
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
        pending_seeds={};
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
  static CompactResult compact(const std::filesystem::path& path,
                               bool inject_abort_before_rename=false) {
    check_path(path);
    CompactResult result{};
    const auto temp=std::filesystem::path(temp_name(path,".c08-staging").string()+".rqvd");
    bool renamed=false;
    try {
      {
        QssdDisk original(path);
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
          put64(head.data()+48,digest(head.data(),48));
          write_all(out,0,head.data(),head.size());
          std::uint64_t position=kHeader, committed=0;
          unsigned staged=0;
          auto finish_batch=[&](){
            if(!staged)return;
            position=append_to(out,position,Commit,committed+1,0,staged,{});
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
              if(staged==kMaxTransactionBlocks)finish_batch();
            }
            run.reset();
          };
          auto transfer=[&](std::uint64_t block,std::uint64_t offset){
            if(run&&run->record.offset==offset&&block==run->first+run->count&&
               staged+run->count<kMaxTransactionBlocks) {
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
            const std::vector<std::uint8_t> payload(data.begin(),
                data.begin()+(period?period:data.size()));
            position=append_to(out,position,kind,block,digest(data.data(),data.size()),0,payload);
            ++result.live_blocks;
            if(++staged==kMaxTransactionBlocks)finish_batch();
          };
          each_live(root,original.index_levels_,0,transfer);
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
          QssdDisk candidate(temp);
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
          each_live(root,original.index_levels_,0,verify);
        }
        if(inject_abort_before_rename)
          throw std::runtime_error("C08 injected crash point: before atomic compact rename");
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
  static void create_bytes(const std::filesystem::path& path,std::uint64_t bytes) {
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
      std::memcpy(head.data(),"RQVD0001",8);
      put64(head.data()+8,1);
      put64(head.data()+16,bytes);
      put64(head.data()+24,kBlockSize);
      put64(head.data()+32,digest(head.data(),32));
      write_all(fd,0,head.data(),head.size());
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
  ~QssdDisk() override {if(journal_source_)journal_source_->close();if(fd_>=0)::close(fd_);}
  QssdDisk(const QssdDisk&)=delete;
  QssdDisk& operator=(const QssdDisk&)=delete;
  std::uint64_t bytes() const noexcept override {return capacity_;}
  std::uint64_t sectors() const noexcept override {return capacity_/kSectorSize;}
  bool writable() const noexcept override {return access_==Access::ReadWrite;}
  std::uint64_t clock_hz() const noexcept override {return qssd::device_clock_hz;}
  std::optional<std::uint64_t> write_seed() const noexcept {return write_seed_;}
  Stats stats() const {
    const auto v=states_.snapshot();
    return {capacity_,v->value->end,v->value->commits,v->value->raw,
            v->value->zeros,v->value->patterns,v->value->refs,v->serial,v->value->seeds};
  }
  RecoveryStats recovery_stats() const {return recovery_;}
  // Exact XOR of little-endian 64-bit words across the current logical disk.
  // Unwritten blocks are zero. One immutable StateBus lease supplies both
  // the revision and its root result, regardless of concurrent appends.
  XorSummary xor_summary() const noexcept {
    const auto view=states_.snapshot();
    const auto& root=view->value->root;
    if(!root)return {view->serial,0,0,0};
    auto word=root->word_xor;
    auto parity=0U;
    for(;word;word&=word-1)parity^=1U;
    return {view->serial,root->word_xor,root->nonzero_blocks,parity};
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
    std::lock_guard<std::mutex> hold(writer_);
    return save_checkpoint_locked();
  }

  // Record offsets name immutable block contents for this open volume.
  // The index is read from one epoch and compaction replaces files offline.
  bool block_versions(std::uint64_t first,std::size_t count,std::uint64_t* versions) const {
    const auto blocks=capacity_/kBlockSize;
    if((!versions&&count)||first>blocks||count>blocks-first)return false;
    const auto view=states_.snapshot();
    for(std::size_t i=0;i<count;++i){
      const auto ref=locate(view->value->root,first+i);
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

  bool read_bytes(std::uint64_t offset,std::uint8_t* target,std::size_t size) override {
    if((!target&&size)||offset>capacity_||size>capacity_-offset)return false;
    try{
      const auto view=states_.snapshot(); // one coherent qSSD version for this request
      std::vector<std::uint8_t> raw_buffer;
#if REVERSE_WINDOWS_QSSD_READ_EXTENTS
      ReadCursor cursor{view->value->root.get(),index_levels_};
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
          if(!ref.offset)std::memset(target+done,0,bytes);
          else copy_repeated_block(target+done,*cached_decode(ref.offset,view->value->end),start,bytes);
          done+=bytes;
          continue;
        }
#else
        const auto ref=locate(view->value->root,block);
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
        if(!ref.offset)std::memset(target+done,0,n);
        else {
          const auto data=cached_decode(ref.offset,view->value->end);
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
      journal_source_=std::make_shared<JournalSource>((std::uint64_t{1}<<62)|states_.stats().authority,fd_);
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
      ReadCursor cursor{view->value->root.get(),index_levels_};
      std::vector<std::uint8_t> raw_buffer;
      Rule rule;
      for(std::size_t done=0;done<size;){
        const auto block=(offset+done)/kBlockSize;
        const auto left=(size-done)/kBlockSize;
        const auto extent=cursor.locate(block);
        const auto ref=extent.ref;
        const auto blocks=static_cast<std::size_t>(std::min<std::uint64_t>(extent.blocks,left));
        if(!ref.offset||ref.kind==Zero){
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
          for(std::size_t i=0;i<count;++i)
            rule=Rule::concat(rule,Rule::ref(source,ref.offset+i*kRawRecordBytes+kRecHeader,kBlockSize));
          local.raw_blocks+=count;done+=count*kBlockSize;continue;
        }
        // The digest of the decoded block is checked on first decode.
        (void)cached_decode(ref.offset,limit);
        const auto record=record_at(ref.offset,limit);
        if(!record)throw std::runtime_error("QSSD missing stored data block");
        Rule one;
        if(record->kind==Pattern){
          one=Rule::pattern(record->payload.data(),record->payload.size(),kBlockSize);
          local.pattern_blocks+=blocks;
        }else if(record->kind==Seeded){
          one=seeded_rule(record->payload);
          local.seeded_blocks+=blocks;
        }else if(record->kind==Reference){
          one=Rule::ref(source,record->reference+kRecHeader,kBlockSize);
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
    std::lock_guard<std::mutex> hold(writer_);
    // The first barrier on an existing image may still need to sync it.
    // Successful writes and replay truncations already sync the journal.
    return fd_ >= 0 && discard_uncommitted_tail() && (journal_synced_ || sync_volume()==0);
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
                        DmaDigests* work=nullptr,bool video=false) {
    if(access_==Access::ReadOnly||first>capacity_||total>capacity_-first||
       total>kMaxBulkTransactionBytes-first%kBlockSize||(!source&&total))return false;
    if(!total)return true;
    std::lock_guard<std::mutex> hold(writer_);
    if(!discard_uncommitted_tail())return false;
    bool appending=false;
    try{
      const auto old=states_.snapshot();
      Epoch next=*old->value;
      const auto original_end=committed_end_;
      struct RawCandidate {std::uint64_t hash,offset,word_xor;};
      std::vector<RawCandidate> new_raw;
      std::unordered_multimap<std::uint64_t,std::size_t> staged_hashes;
      std::vector<std::size_t> cache_positions;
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
      journal.reserve(records*(kRecHeader+payload_limit+kRecFooter)+kRecHeader+kRecFooter);
      const auto head=std::min(total,std::size_t((kBlockSize-first%kBlockSize)%kBlockSize));
      const auto full_pages=(total-head)/kBlockSize;
      struct PageInfo {std::uint64_t hash,word_xor;std::size_t period;};
      std::vector<PageInfo> full_pages_info;
      std::optional<PageInfo> repeated_page_info;
      // write_repeated supplies exactly ONE physical page, for a whole
      // number of aligned logical blocks. No input scan may cross that page.
      if(pattern) repeated_page_info=PageInfo{pattern->hash_,pattern->word_xor_,pattern->period_};
      unsigned hash_lanes=1;
#if REVERSE_WINDOWS_QSSD_REPEAT_HASH
      // Equality is proved over every complete source page before reusing a
      // content digest. Keep the identical FNV digest, record format and sync
      // barriers; unequal data follows the original batched hashing path.
      if(!pattern&&full_pages>=2&&repeated_blocks(source+head,full_pages*kBlockSize)==full_pages) {
        const auto* data=source+head;
        const auto period=rule_period(data);
        repeated_page_info=PageInfo{digest(data,kBlockSize),xor_rule(data,period),period};
      }
#endif
      if(!repeated_page_info&&bulk_workers_&&full_pages>=2*kBulkPagesPerWorker){
        full_pages_info.resize(full_pages);
        hash_lanes=run_bulk(full_pages,[&](std::size_t begin,std::size_t end){
          const auto data_at=[&](std::size_t index){
            return source+head+index*kBlockSize;
          };
          digest_range(begin,end,kBlockSize,data_at,[&](std::size_t index,std::uint64_t hash){
            const auto* data=data_at(index);
            const auto period=rule_period(data);
            full_pages_info[index]={hash,xor_rule(data,period),period};
          });
        });
      }
      std::array<std::uint64_t,DmaDigests::pages> answers;
      const bool share=work && !repeated_page_info && !head && total%kBlockSize==0 &&
                       full_pages<=DmaDigests::pages && full_pages_info.empty();
      bool prepared=false;
      if(share) {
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
      std::size_t done=0,digested_lane=0,digested_count=0;
      std::array<std::uint64_t,kDigestLanes> content_digests{};
      while(done<total){
        const auto block=(first+done)/kBlockSize;
        const auto start=static_cast<std::size_t>((first+done)%kBlockSize);
        const auto n=std::min<std::size_t>(total-done,kBlockSize-start);
        BlockData partial;
        const auto* data=pattern?source:source+done;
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
          }else{
            if(digested_lane==digested_count&&total-done>=4*kBlockSize){
              std::array<const std::uint8_t*,kDigestLanes> blocks{};
              digested_count=std::min(kDigestLanes,(total-done)/kBlockSize);
              for(std::size_t lane=0;lane<digested_count;++lane)
                blocks[lane]=source+done+lane*kBlockSize;
              content_digests=digest_batch(blocks,digested_count,kBlockSize);
              digested_lane=0;
            }
            hash=digested_lane<digested_count?content_digests[digested_lane++]:digest(data,n);
          }
        }else{
          const auto ref=locate(old->value->root,block);
          if(ref.offset)partial=*cached_decode(ref.offset,original_end);
          else partial.fill(0);
          std::memcpy(partial.data()+start,data,n);
          data=partial.data();
          hash=digest(data,kBlockSize);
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
          else if(!adjacent_same&&dedup_.find(hash)!=dedup_.end())++hint_stats.skipped_dedup_hints;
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
                encode_record(journal,Seeded,block,hash,blocks,recipe.data(),recipe.size());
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
        if(write_seed_) {
          std::size_t blocks=1;
          std::vector<std::uint8_t> recipe;
          const auto available=valid_hints&&next_hint<hints->size()
              ? std::min(total-done,(*hints)[next_hint].offset-done) : total-done;
          const auto equal_source_blocks=[&]() noexcept {
            if(pattern)return available/std::size_t(kBlockSize);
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
          } else {
            recipe=qssd_seed::encode(data,*write_seed_,block);
            if(!recipe.empty()&&n==kBlockSize)blocks=equal_source_blocks();
          }
          if(!recipe.empty()) {
            const auto offset=original_end+journal.size();
            encode_record(journal,Seeded,block,hash,blocks,recipe.data(),recipe.size());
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
            const auto it=dedup_.find(hash);
            if(it!=dedup_.end())for(const auto candidate:it->second){
              if(std::memcmp(cached_decode(candidate,original_end)->data(),data,kBlockSize)==0){
                backref=candidate;
                break;
              }
            }
          }
          if(backref){kind=Reference;payload=0;}
        }
        const auto position=journal.size();
        const auto record_offset=original_end+position;
        if(kind==Raw)
          raw_positions.push_back(append_record(journal,kind,block,hash,backref,data,payload));
        else
          encode_record(journal,kind,block,hash,backref,data,payload);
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
      const auto footer_lanes=run_bulk(raw_positions.size(),[&](std::size_t begin,std::size_t end){
        constexpr auto digested=kRecHeader+kBlockSize;
        const auto record=[&](std::size_t index){return journal.data()+raw_positions[index];};
        digest_range(begin,end,digested,record,[&](std::size_t index,std::uint64_t hash){
          put64(record(index)+digested+8,hash);
        });
      });
      next.root=replace_contiguous(next.root,first/kBlockSize,index_levels_,
                                   replacements.data(),replacements.size());
      ++next.commits;
      encode_record(journal,Commit,next.commits,0,block_count,nullptr,0);
      const auto end=original_end+journal.size();
      next.end=end;
      appending=true;
      write_all(fd_,original_end,journal.data(),journal.size(),&physical_writes_);
      if(sync_volume()!=0)throw std::system_error(errno,std::generic_category(),"QSSD transaction fsync");
      states_.publish(std::move(next),"guest-sector-commit",old);
      committed_end_=end;
      seed_hints_.add(hint_stats);
      record_parallel(parallel_writes_,std::max(hash_lanes,footer_lanes),total);
      // Dedup index is a disposable optimization; its allocation must never
      // turn a committed guest write into an acknowledged failure or rollback.
      try { for(const auto& entry:new_raw)remember(entry.hash,entry.offset); }
      catch(const std::exception&) {dedup_.clear();dedup_fifo_.clear();}
      // Discardable cache mutations cannot invalidate an already fsynced
      // and published guest transaction.
      try {
        std::lock_guard<std::mutex> guard(cache_mutex_);
        // A new committed write gets the full decoded-block cache budget.
        if (!verified_raw_.empty()) std::vector<std::uint8_t>().swap(verified_raw_);
        const auto keep=std::min(cache_positions.size(),kReadCacheBlocks);
        for(auto i=cache_positions.size()-keep;i<cache_positions.size();++i){
          const auto position=cache_positions[i];
          const auto* record=journal.data()+position;
          auto block=std::make_shared<BlockData>();
          expand_payload(*block,record+kRecHeader,u32(record+16));
          cache_insert_locked(original_end+position,std::move(block));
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
