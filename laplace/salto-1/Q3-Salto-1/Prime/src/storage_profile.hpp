#pragma once

#include "bios_hard_disk.hpp"
#include "c07_ata.hpp"
#include "qssd_disk.hpp"
#include "seeded_dma.hpp"
#include <ostream>

namespace reverse_windows {
inline void write_qssd_seed_hints(std::ostream& out,QssdDisk::SeedHintStats stats) {
  out << "{\"scope\":\"successfully_committed_writes\""
      << ",\"offered_pages\":" << stats.offered_pages
      << ",\"accepted_pages\":" << stats.accepted_pages
      << ",\"invalid_pages\":" << stats.invalid_pages
      << ",\"mismatch_pages\":" << stats.mismatch_pages
      << ",\"skipped_dedup_hints\":" << stats.skipped_dedup_hints
      << ",\"verified_bytes\":" << stats.verified_bytes
      << ",\"recipe_bytes\":" << stats.recipe_bytes
      << ",\"record_bytes_excluding_commit\":" << stats.record_bytes << '}';
}

inline void write_seed_dma(std::ostream& out,const SeedDmaStats& stats) {
  out << "{\"considered_pages\":" << stats.considered_pages
      << ",\"zero_prefix_skips\":" << stats.zero_prefix_skips
      << ",\"acquired_pages\":" << stats.acquired_pages
      << ",\"unavailable_pages\":" << stats.unavailable_pages
      << ",\"provider_failures\":" << stats.provider_failures << '}';
}

inline void write_qssd_seeded_storage(std::ostream& out,std::optional<std::uint64_t> seed,
                                      QssdDisk::SeedStats stats) {
  out << "{\"write_enabled\":" << (seed?"true":"false") << ",\"seed_hex\":";
  if(seed)out << "\"0x" << cosmic_pc::PcMachine::hex64(*seed) << '"';
  else out << "null";
  out << ",\"records\":" << stats.records << ",\"logical_blocks\":" << stats.blocks
      << ",\"payload_bytes\":" << stats.payload_bytes << '}';
}

inline void write_qssd_parallel_io(std::ostream& out,QssdDisk::ParallelIoStats io) {
  out << "{\"read_runs\":" << io.read_runs << ",\"write_transactions\":" << io.write_transactions
      << ",\"read_bytes\":" << io.read_bytes << ",\"write_bytes\":" << io.write_bytes
      << ",\"peak_workers\":" << io.peak_workers << '}';
}

inline void write_storage_profile(std::ostream& out, const cosmic_pc::PcMachine& pc, const BiosHardDisk* bios,
                                  const AtaC07* ata, const QssdDisk* disk, bool legacy=true) {
  const auto io=disk?disk->io_stats():QssdDisk::IoStats{};
  const auto aggregate=disk?disk->xor_summary():QssdDisk::XorSummary{};
  out << '{';
  if (legacy) {
    const auto b=bios?bios->transfers():BiosHardDisk::Transfers{};
    const auto a=ata?ata->backend():AtaC07::Backend{};
    const auto& media=pc.boot_media_reads();
    out << "\"bios_int13\":{\"reads\":" << b.reads << ",\"writes\":" << b.writes
      << ",\"read_bytes\":" << b.read_bytes << ",\"written_bytes\":" << b.written_bytes
      << ",\"bulk_copies\":" << b.bulk_copies << ",\"guest_ram_ns\":" << b.guest_ram.count()
      << ",\"backend_read_ns\":" << b.backend_read.count()
      << ",\"backend_write_ns\":" << b.backend_write.count()
      << "},\"bios_boot_media\":{\"reads\":" << pc.disk_reads << ",\"read_bytes\":" << media.bytes
      << ",\"bulk_copies\":" << media.bulk_copies << ",\"g2ram_reference_pages\":" << media.reference_pages
      << ",\"boot_image_reference_pages\":" << media.boot_image_reference_pages
      << ",\"backend_read_ns\":" << media.backend.count()
      << ",\"guest_ram_ns\":" << media.guest_ram.count()
      << "},\"ata_backend\":{\"reads\":" << a.reads << ",\"writes\":" << a.writes
      << ",\"flushes\":" << a.flushes << ",\"read_ns\":" << a.read_time.count()
      << ",\"write_ns\":" << a.write_time.count() << ",\"flush_ns\":" << a.flush_time.count()
      << ",\"batched_pio_bytes\":" << (ata?ata->counters().batched_pio_bytes:0) << "},";
  }
  out << "\"qssd_journal\":{\"pread_calls\":" << io.read_calls
      << ",\"pread_bytes\":" << io.read_bytes << ",\"pread_ns\":" << io.read_ns
      << ",\"pwrite_calls\":" << io.write_calls << ",\"pwrite_bytes\":" << io.write_bytes
      << ",\"pwrite_ns\":" << io.write_ns << ",\"fsync_calls\":" << io.sync_calls
      << ",\"fsync_ns\":" << io.sync_ns
      << "},\"qssd_xor64\":{\"revision\":" << aggregate.revision
      << ",\"value\":\"" << cosmic_pc::PcMachine::hex64(aggregate.word) << "\""
      << ",\"bit_parity\":" << aggregate.parity
      << ",\"nonzero_blocks\":" << aggregate.nonzero_blocks << "},\"qssd_parallel_io\":";
  write_qssd_parallel_io(out,disk?disk->parallel_io_stats():QssdDisk::ParallelIoStats{});
  out << ",\"qssd_seed_hints\":";
  write_qssd_seed_hints(out,disk?disk->seed_hint_stats():QssdDisk::SeedHintStats{});
  out << '}';
}
}  // namespace reverse_windows
