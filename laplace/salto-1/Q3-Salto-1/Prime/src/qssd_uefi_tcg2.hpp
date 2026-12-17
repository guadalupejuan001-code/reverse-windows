#pragma once

#include "pc_machine.hpp"
#include "qssd_uefi_pe_measurement.hpp"
#include "tpm/tpm_backend.hpp"

#include <string_view>

namespace reverse_windows {

class QssdUefiTcg2 {
public:
    static constexpr std::size_t log_capacity = 64U << 10;
    static constexpr std::uint64_t extend_only = 1, pe_coff_image = 0x10;
    static constexpr std::uint32_t sha256_bank = 2, log_format = 2;
    static constexpr std::uint32_t efi_action = 0x80000007;
    static constexpr std::array<std::uint8_t,16> guid{
        0x6c,0x76,0x7f,0x60,0x55,0x74,0xbe,0x42,0x93,0x0b,0xe4,0xd7,0x6d,0xb2,0x72,0x0f};
    static constexpr std::array<std::uint8_t,16> final_events_guid{
        0x96,0xd0,0x2e,0x1e,0xe2,0x30,0x54,0x42,0xbd,0x89,0x86,0x3b,0xbe,0xf8,0x23,0x25};
    enum class Result { Complete, DeviceError, Full };

    QssdUefiTcg2(cosmic_pc::Cpu& cpu,PrimeTpm* backend) : cpu_(cpu),backend_(backend) {}
    bool requested() const { return backend_ && backend_->ready() && backend_->sha256_only(); }
    bool ready() const { return beginning_ && requested(); }
    std::uint64_t log_address() const { return ready() ? beginning_ : 0; }
    std::uint64_t last_entry() const { return beginning_ + last_; }
    std::uint64_t final_address() const { return beginning_ + log_capacity; }
    bool truncated() const { return truncated_; }
    std::uint32_t manufacturer() const { return backend_->manufacturer(); }
    void retrieved() { after_get_ = true; }
    void reset() {
        beginning_ = 0;
        after_get_ = truncated_ = false;
        last_ = used_ = count_final_ = 0;
        final_used_ = 16;
    }

    void begin(std::uint64_t address) {
        reset();
        beginning_ = address;
        // The first log record is a legacy-format EV_NO_ACTION descriptor.
        // Subsequent records use the crypto-agile layout and one real SHA-256 bank.
        std::array<std::uint8_t,65> descriptor{};
        put(descriptor.data() + 4,3,4); // EV_NO_ACTION.
        put(descriptor.data() + 28,33,4);
        constexpr std::string_view signature = "Spec ID Event03";
        std::copy(signature.begin(),signature.end(),descriptor.begin() + 32);
        descriptor[53] = 2;
        descriptor[55] = 2; // Native UINTN size encoded as sizeof(UINTN)/4.
        put(descriptor.data() + 56,1,4);
        put(descriptor.data() + 60,0x000b,2); // TPM_ALG_SHA256.
        put(descriptor.data() + 62,32,2);
        cpu_.memory.write_block(beginning_,descriptor.data(),descriptor.size());
        used_ = descriptor.size();
        std::array<std::uint8_t,16> final_header{};
        put(final_header.data(),1,8);
        cpu_.memory.write_block(final_address(),final_header.data(),final_header.size());
    }

    Result extend(std::uint32_t pcr,std::uint32_t type,const QssdUefiDigest& digest,
                  const std::uint8_t* event,std::size_t size,bool skip_log = false) {
        if (!ready() || !backend_->pcr_extend(pcr,digest)) return Result::DeviceError;
        if (skip_log) return truncated_ ? Result::Full : Result::Complete;
        constexpr std::size_t header_bytes = 50;
        auto& used = after_get_ ? final_used_ : used_;
        if (truncated_ || size > log_capacity - used || header_bytes > log_capacity - used - size) {
            truncated_ = true;
            return Result::Full;
        }
        std::array<std::uint8_t,header_bytes> header{};
        put(header.data(),pcr,4);
        put(header.data() + 4,type,4);
        put(header.data() + 8,1,4);
        put(header.data() + 12,0x000b,2);
        std::copy(digest.begin(),digest.end(),header.begin() + 14);
        put(header.data() + 46,size,4);
        const auto address = (after_get_ ? final_address() : beginning_) + used;
        cpu_.memory.write_block(address,header.data(),header.size());
        if (size) cpu_.memory.write_block(address + header.size(),event,size);
        if (!after_get_) last_ = used;
        used += header_bytes + size;
        if (after_get_) {
            std::array<std::uint8_t,8> count{};
            put(count.data(),++count_final_,8);
            cpu_.memory.write_block(final_address() + 8,count.data(),count.size());
        }
        return Result::Complete;
    }

    bool firmware_stage(std::uint64_t address,const std::vector<std::uint8_t>& reset_program) {
        constexpr std::string_view description = "Prime guest reset program";
        std::array<std::uint8_t,1 + description.size() + 16> event{};
        event[0] = description.size();
        std::copy(description.begin(),description.end(),event.begin() + 1);
        put(event.data() + 1 + description.size(),address,8);
        put(event.data() + 9 + description.size(),reset_program.size(),8);
        const auto digest = backend_->sha256(reset_program.data(),reset_program.size());
        return digest && extend(0,7,*digest,event.data(),event.size()) == Result::Complete;
    }

    bool boot_variable(const std::array<std::uint8_t,16>& vendor,std::u16string_view name,
                       const std::vector<std::uint8_t>& bytes) {
        std::vector<std::uint8_t> event(32 + name.size() * 2 + bytes.size());
        std::copy(vendor.begin(),vendor.end(),event.begin());
        put(event.data() + 16,name.size(),8);
        put(event.data() + 24,bytes.size(),8);
        for (std::size_t i = 0; i < name.size(); ++i) put(event.data() + 32 + i * 2,name[i],2);
        std::copy(bytes.begin(),bytes.end(),event.begin() + 32 + name.size() * 2);
        const auto digest = backend_->sha256(event.data(),event.size());
        return digest && extend(7,0x80000001,*digest,event.data(),event.size()) == Result::Complete;
    }

    bool image(const QssdUefiDigest& digest,std::uint64_t base,std::uint64_t size,
               std::uint64_t link_address,const std::vector<std::uint8_t>& path) {
        std::vector<std::uint8_t> event(32 + path.size());
        put(event.data(),base,8);
        put(event.data() + 8,size,8);
        put(event.data() + 16,link_address,8);
        put(event.data() + 24,path.size(),8);
        std::copy(path.begin(),path.end(),event.begin() + 32);
        return extend(4,0x80000003,digest,event.data(),event.size()) != Result::DeviceError;
    }

    void action(std::string_view event) {
        if (!ready()) return;
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(event.data());
        if (const auto digest = backend_->sha256(bytes,event.size()))
            (void)extend(5,efi_action,*digest,bytes,event.size());
    }

    bool submit(const std::uint8_t* command,std::size_t size,std::vector<std::uint8_t>& response) {
        // Firmware consumes retry statuses before handing the response back.
        constexpr unsigned allowed_retries = 8;
        for (unsigned n = 0; n < allowed_retries; ++n) {
            if (!backend_->submit(command,size,response) || response.size() < 10) return false;
            if (response[6] || response[7] || response[8] != 9 || response[9] != 0x22) return true;
        }
        return false;
    }

private:
    cosmic_pc::Cpu& cpu_;
    PrimeTpm* backend_;
    std::uint64_t beginning_ = 0, count_final_ = 0;
    std::size_t last_ = 0, used_ = 0, final_used_ = 16;
    bool after_get_ = false, truncated_ = false;

    static void put(std::uint8_t* bytes,std::uint64_t number,unsigned size) {
        for (unsigned i = 0; i < size; ++i) bytes[i] = std::uint8_t(number >> (8 * i));
    }
};

} // namespace reverse_windows
