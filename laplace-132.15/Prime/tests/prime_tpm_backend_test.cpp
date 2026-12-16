#include "tpm/tpm_backend.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>

#include <stdlib.h>

namespace {

using Bytes = std::vector<std::uint8_t>;
using reverse_windows::PrimeTpm;

void check(bool condition, const char* message) {
  if (!condition)
    throw std::runtime_error(message);
}

Bytes command(PrimeTpm& tpm, const Bytes& request) {
  Bytes response;
  check(tpm.submit(request.data(), request.size(), response), "transport rejected valid TPM2 request");
  check(response.size() >= 10, "truncated TPM2 response");
  check(std::all_of(response.begin() + 6, response.begin() + 10, [](auto byte) { return byte == 0; }),
        "TPM2 command failed");
  return response;
}

PrimeTpm::Digest read_pcr0(PrimeTpm& tpm) {
  // TPM2_PCR_Read, SHA-256 selection containing only PCR 0.
  const auto answer = command(tpm, {
    0x80, 1, 0, 0, 0, 20, 0, 0, 1, 0x7e,
    0, 0, 0, 1, 0, 0x0b, 3, 1, 0, 0
  });
  check(answer.size() == 62 && answer[28] == 0 && answer[29] == 32, "invalid PCR digest response");
  PrimeTpm::Digest result{};
  std::copy_n(answer.begin() + 30, result.size(), result.begin());
  return result;
}

void create_nv(PrimeTpm& tpm) {
  // TPM2_NV_DefineSpace, owner authority, empty in-test password, four bytes of data.
  command(tpm, {
    0x80, 2, 0, 0, 0, 45, 0, 0, 1, 0x2a,
    0x40, 0, 0, 1, 0, 0, 0, 9, 0x40, 0, 0, 9, 0, 0, 0, 0, 0,
    0, 0, 0, 14, 1, 1, 0, 5, 0, 0x0b, 2, 2, 0, 2, 0, 0, 0, 4
  });
  // TPM2_NV_Write, owner authority, four test bytes at offset zero.
  command(tpm, {
    0x80, 2, 0, 0, 0, 39, 0, 0, 1, 0x37,
    0x40, 0, 0, 1, 1, 1, 0, 5, 0, 0, 0, 9, 0x40, 0, 0, 9, 0, 0, 0, 0, 0,
    0, 4, 0x54, 0x50, 0x4d, 0x32, 0, 0
  });
}

void check_nv(PrimeTpm& tpm) {
  // TPM2_NV_Read, owner authority, four test bytes from offset zero.
  const auto answer = command(tpm, {
    0x80, 2, 0, 0, 0, 35, 0, 0, 1, 0x4e,
    0x40, 0, 0, 1, 1, 1, 0, 5, 0, 0, 0, 9, 0x40, 0, 0, 9, 0, 0, 0, 0, 0,
    0, 4, 0, 0
  });
  check(answer.size() >= 20 &&
        Bytes(answer.begin() + 14, answer.begin() + 20) == Bytes({0, 4, 0x54, 0x50, 0x4d, 0x32}),
        "TPM2 NV data changed across restart");
}

} // namespace

int main() {
  auto template_path = (std::filesystem::temp_directory_path() / "prime-tpm-test.XXXXXX").native();
  if (!mkdtemp(template_path.data()))
    return 1;
  const std::filesystem::path directory(template_path);
  const auto state = directory / "nv.bin";
  try {
    {
      PrimeTpm tpm(state);
      check(tpm.available() && tpm.sha256_only() && tpm.manufacturer() != 0, "TPM2 initialization");
      PrimeTpm duplicate(directory / "another.bin");
      check(!duplicate.available(), "single-instance libtpms state was shared across guests");

      const PrimeTpm::Digest empty_pcr{};
      check(read_pcr0(tpm) == empty_pcr, "initial PCR 0");
      constexpr std::array<std::uint8_t, 5> measured{0x50, 0x72, 0x69, 0x6d, 0x65};
      const auto digest = PrimeTpm::sha256(measured.data(), measured.size());
      check(digest.has_value() && tpm.pcr_extend(0, *digest), "TPM2 PCR_Extend");
      std::array<std::uint8_t, 64> transcript{};
      std::copy(digest->begin(), digest->end(), transcript.begin() + empty_pcr.size());
      const auto expected = PrimeTpm::sha256(transcript.data(), transcript.size());
      check(expected.has_value() && read_pcr0(tpm) == *expected, "PCR digest is not H(oldPCR || event)");

      const auto reply = command(tpm, {0x80, 1, 0, 0, 0, 12, 0, 0, 1, 0x7b, 0, 32});
      check(reply.size() == 44 && reply[10] == 0 && reply[11] == 32, "TPM2 GetRandom response");
      create_nv(tpm);
      check(tpm.power_cycle(), "TPM2 power cycle");
      check(read_pcr0(tpm) == empty_pcr, "power cycle must reset static PCR 0");
      check_nv(tpm);
    }
    {
      PrimeTpm reopened(state);
      check(reopened.available() && reopened.sha256_only(), "reload persistent TPM2");
      check_nv(reopened);
    }
    std::filesystem::remove_all(directory);
    std::cout << "PRIME_TPM2_BACKEND_PASS real_pcr=1 real_random=1 nv_reopen=1\n";
    return 0;
  } catch (const std::exception& ex) {
    std::filesystem::remove_all(directory);
    std::cerr << ex.what() << '\n';
    return 1;
  }
}
