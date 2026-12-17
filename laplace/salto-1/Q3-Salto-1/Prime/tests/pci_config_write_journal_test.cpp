#include "pci_config_write_journal.hpp"

#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sys/resource.h>
#include <sys/wait.h>

using reverse_windows::PciConfigWriteJournal;
using reverse_windows::PciWriteAttempts;
using reverse_windows::PciWriteTarget;

int main() {
  char path[] = "/tmp/reverse-windows-pci-XXXXXX";
  const auto fd = mkstemp(path);
  if (fd < 0) return 1;
  close(fd);
  const auto read = [&] {
    PciConfigWriteJournal::Record record{};
    std::ifstream file(path, std::ios::binary);
    if (!file.read(reinterpret_cast<char*>(&record), sizeof(record))) record = {};
    return record;
  };
  PciConfigWriteJournal prior, current;
  if (!prior.attach(path, 100)) return 2;
  prior.record(PciWriteTarget::Gpu);
  if (!current.attach(path, 200)) return 3;
  current.record(PciWriteTarget::Nvme);
  prior.record(PciWriteTarget::Xhci);
  const auto active = read();
  if (active.magic != PciConfigWriteJournal::kMagic || active.session_started_ms != 200 ||
      active.attempts != PciWriteAttempts{0, 1, 0, 0}) return 4;

  const auto child = fork();
  if (child < 0) return 5;
  if (!child) {
    const rlimit no_core{0, 0};
    if (setrlimit(RLIMIT_CORE, &no_core) != 0) _exit(6);
    PciConfigWriteJournal journal;
    if (!journal.attach(path, 300)) _exit(7);
    journal.record(PciWriteTarget::Gpu);
    journal.record(PciWriteTarget::Xhci);
    journal.record(PciWriteTarget::Nvme);
    journal.record(PciWriteTarget::Nvme);
    std::abort();
  }
  int status;
  if (waitpid(child, &status, 0) != child || !WIFSIGNALED(status) || WTERMSIG(status) != SIGABRT) return 8;
  const auto recovered = read();
  unlink(path);
  if (recovered.magic != PciConfigWriteJournal::kMagic || recovered.session_started_ms != 300 ||
      recovered.pid != static_cast<std::uint64_t>(child) || recovered.attempts != PciWriteAttempts{1, 2, 1, 0})
    return 9;
  std::cout << "PCI_WRITE_JOURNAL_PASS rotation=1 sigabrt=1 gpu=1 nvme=2 xhci=1\n";
}
