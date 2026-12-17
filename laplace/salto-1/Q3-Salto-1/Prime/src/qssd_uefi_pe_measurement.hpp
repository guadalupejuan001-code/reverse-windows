#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#if defined(PRIME_HAVE_OPENSSL) && PRIME_HAVE_OPENSSL
#include <memory>
#include <openssl/evp.h>
#endif

namespace reverse_windows {

using QssdUefiDigest = std::array<std::uint8_t,32>;

class QssdUefiMeasurementHash {
public:
    bool add(const std::uint8_t* bytes,std::size_t size) {
#if defined(PRIME_HAVE_OPENSSL) && PRIME_HAVE_OPENSSL
        return initialized_ && (!size || EVP_DigestUpdate(context_.get(),bytes,size) == 1);
#else
        (void)bytes; (void)size;
        return false;
#endif
    }
    std::optional<QssdUefiDigest> finish() {
#if defined(PRIME_HAVE_OPENSSL) && PRIME_HAVE_OPENSSL
        QssdUefiDigest digest{};
        unsigned length = 0;
        if (!initialized_ || EVP_DigestFinal_ex(context_.get(),digest.data(),&length) != 1 ||
            length != digest.size()) return std::nullopt;
        initialized_ = false;
        return digest;
#else
        return std::nullopt;
#endif
    }
private:
#if defined(PRIME_HAVE_OPENSSL) && PRIME_HAVE_OPENSSL
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> context_{EVP_MD_CTX_new(),EVP_MD_CTX_free};
    bool initialized_ = context_ && EVP_DigestInit_ex(context_.get(),EVP_sha256(),nullptr) == 1;
#endif
};

// Authenticode measurement, over the disk image before relocating any PE section.
// Accept contiguous, non-overlapping raw sections and an optional trailing
// certificate table. An ambiguous layout is rejected rather than mismeasured.
struct QssdUefiPeCertificateTable {
    std::size_t offset = 0;
    std::size_t byte_count = 0;
};

inline std::optional<QssdUefiDigest> qssd_uefi_measure_pe(const std::vector<std::uint8_t>& file,
    QssdUefiPeCertificateTable* certificate_table = nullptr) {
    const auto field = [&](std::size_t at,unsigned width) -> std::size_t {
        std::size_t result = 0;
        for (unsigned i = 0; i < width; ++i) result |= std::size_t(file[at + i]) << (8 * i);
        return result;
    };
    if (file.size() < 0x40 || field(0,2) != 0x5a4d) return std::nullopt;
    const auto pe = field(0x3c,4);
    if (pe > file.size() - 24 || field(pe,4) != 0x4550) return std::nullopt;
    const auto opt = pe + 24, opt_bytes = field(pe + 20,2), sections = field(pe + 6,2);
    if (sections > 96 || opt_bytes < 96 || opt_bytes > file.size() - opt) return std::nullopt;
    const auto magic = field(opt,2);
    if (magic != 0x10b && magic != 0x20b) return std::nullopt;
    const auto dirs = opt + (magic == 0x20b ? 112 : 96), first_section = opt + opt_bytes;
    if (dirs > first_section) return std::nullopt;
    const auto header_bytes = field(opt + 60,4), checksum = opt + 64, cert = dirs + 4 * 8;
    if (header_bytes > file.size() || first_section > header_bytes ||
        sections > (header_bytes - first_section) / 40) return std::nullopt;
    const bool has_cert_entry = field(dirs - 4,4) > 4;
    if (has_cert_entry && (cert > first_section || first_section - cert < 8)) return std::nullopt;
    const auto cert_size = has_cert_entry ? field(cert + 4,4) : 0;
    const auto cert_at = has_cert_entry ? field(cert,4) : 0;
    if (cert_size > file.size() || (cert_size && (cert_at != file.size() - cert_size || cert_at % 8)) ||
        (!cert_size && cert_at)) return std::nullopt;
    const auto end = file.size() - cert_size;
    if (end < header_bytes) return std::nullopt;

    std::vector<std::pair<std::size_t,std::size_t>> ranges;
    ranges.reserve(sections);
    for (std::size_t i = 0; i < sections; ++i) {
        const auto at = first_section + i * 40;
        const auto size = field(at + 16,4), start = field(at + 20,4);
        if (!size) continue;
        if (start < header_bytes || start > end || size > end - start) return std::nullopt;
        ranges.emplace_back(start,size);
    }
    std::sort(ranges.begin(),ranges.end());
    auto next = header_bytes;
    for (const auto& [start,size] : ranges) {
        if (start != next) return std::nullopt;
        next += size;
    }

    QssdUefiMeasurementHash hash;
    const auto add = [&](std::size_t begin,std::size_t limit) {
        return hash.add(file.data() + begin,limit - begin);
    };
    if (!add(0,checksum)) return std::nullopt;
    if (has_cert_entry && !add(checksum + 4,cert)) return std::nullopt;
    if (!add(has_cert_entry ? cert + 8 : checksum + 4,end)) return std::nullopt;
    const auto digest = hash.finish();
    if (digest && certificate_table) *certificate_table = {cert_at,cert_size};
    return digest;
}

} // namespace reverse_windows
