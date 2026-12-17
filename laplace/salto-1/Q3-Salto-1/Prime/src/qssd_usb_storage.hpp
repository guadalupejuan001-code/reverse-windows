#pragma once

#include "block_disk.hpp"
#include "ether_coordinate_field.hpp"
#include "prime_boot_trace.hpp"
#include "qssd_storage_security.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace reverse_windows {

// USB SuperSpeed Mass Storage, SCSI transparent command set, Bulk-Only Transport.
class QssdUsbStorage final {
public:
    static constexpr unsigned speed = 4; // xHCI SuperSpeed port speed ID.
    static constexpr unsigned max_packet = 1024;
    static constexpr unsigned sector_bytes = 512;

    struct Evidence {
        std::uint64_t reads = 0, errors = 0;
        bool configured = false;
    };
    struct Transfer {
        std::size_t bytes = 0;
        bool stall = false;
        std::optional<std::uint64_t> disk_offset{};
    };
    explicit QssdUsbStorage(BlockDisk& disk) : disk_(disk) {
        if (!disk.sectors() || disk.bytes() % sector_bytes || disk.bytes() / sector_bytes != disk.sectors())
            throw std::invalid_argument("El instalador USB necesita sectores de 512 bytes.");
    }

    Evidence evidence() const noexcept { return evidence_; }
    void set_storage_trace(PrimeStorageTrace trace) { storage_trace_ = std::move(trace); }
    void finish_storage_trace() noexcept { finish_command_trace("scsi-unfinished",{},false); }
    void disconnect() noexcept {
        evidence_.configured = false;
        link_power_features_ = 0;
        reset_transport();
        set_sense(0,0);
    }
    void reset() noexcept { disconnect(); evidence_ = {}; }

    Transfer control(const std::array<std::uint8_t,8>& setup,std::uint8_t* buffer,std::size_t count) {
        const auto result = control_request(setup,buffer,count);
        if (storage_trace_) {
            PrimeStorageTraceEvent event{"usb3",result.stall ? "control-stall" : "control",0,
                UINT32_MAX,setup[1],{},result.stall,setup[0]};
            event.usb_control = PrimeStorageTraceEvent::UsbControlRequest{
                std::uint16_t(le(setup.data() + 2,2)),std::uint16_t(le(setup.data() + 4,2)),
                std::uint16_t(le(setup.data() + 6,2))};
            emit_prime_storage_trace(storage_trace_,event);
        }
        return result;
    }

private:
    Transfer control_request(const std::array<std::uint8_t,8>& setup,std::uint8_t* buffer,std::size_t count) {
        const auto request = setup[1];
        const auto value = le(setup.data() + 2,2);
        const auto index = le(setup.data() + 4,2);
        const auto length = le(setup.data() + 6,2);
        count = std::min<std::size_t>(count,length);
        const auto reply = [&](const auto& data) {
            const auto bytes = std::min(count,data.size());
            if (bytes) std::copy_n(data.data(),bytes,buffer);
            return Transfer{bytes};
        };
        switch (setup[0]) {
        case 0x80: // Device IN.
            if (request == 6) {
                switch (value >> 8) {
                case 1: if (!(value & 255) && !index) return reply(device_descriptor); break;
                case 2: if (!(value & 255) && !index) return reply(config_descriptor); break;
                case 3:
                    if (!(value & 255) && !index)
                        return reply(std::array<std::uint8_t,4>{4,3,9,4});
                    if (index == 0x0409 && (value & 255) < strings.size()) {
                        const auto name = strings[value & 255];
                        std::array<std::uint8_t,64> descriptor{};
                        descriptor[0] = (name.size() + 1) * 2;
                        descriptor[1] = 3;
                        for (std::size_t i = 0; i < name.size(); ++i) descriptor[2 + i * 2] = name[i];
                        const auto bytes = std::min<std::size_t>(count,descriptor[0]);
                        if (bytes) std::copy_n(descriptor.data(),bytes,buffer);
                        return {bytes};
                    }
                    break;
                case 15: if (!(value & 255) && !index) return reply(bos_descriptor); break;
                }
            }
            if (!value && !index && request == 8)
                return reply(std::array<std::uint8_t,1>{std::uint8_t(evidence_.configured)});
            if (!value && !index && request == 0)
                return reply(std::array<std::uint8_t,2>{std::uint8_t(1 | link_power_features_),0});
            break;
        case 0: // Device OUT.
            if (!index && !length && request == 9 && value <= 1) {
                evidence_.configured = value != 0;
                if (!evidence_.configured) link_power_features_ = 0;
                reset_transport();
                return {};
            }
            if (!index && !length && evidence_.configured && (request == 1 || request == 3) &&
                (value == 48 || value == 49)) {
                // U1_ENABLE and U2_ENABLE grant permission to initiate a link transition.
                const auto status_bit = std::uint8_t(value == 48 ? 1U << 2 : 1U << 3);
                if (request == 3) link_power_features_ |= status_bit;
                else link_power_features_ &= ~status_bit;
                return {};
            }
            if (!value && !index && length == 6 && count == 6 && request == 0x30) return {}; // SET_SEL.
            if (!length && request == 0x31) return {}; // SET_ISOCH_DELAY.
            break;
        case 0x81: // Interface IN.
            if (!value && !index && request == 10) return reply(std::array<std::uint8_t,1>{0});
            if (!value && !index && request == 0) return reply(std::array<std::uint8_t,2>{0,0});
            break;
        case 0x01:
            if (!value && !index && !length && request == 11) return {};
            break;
        case 0x82: case 0x02: // Endpoint status / clear ENDPOINT_HALT.
            if (!value && (index == 0 || index == 0x80 || index == 0x81 || index == 1)) {
                if (setup[0] == 0x82 && request == 0)
                    return reply(std::array<std::uint8_t,2>{std::uint8_t(phase_ == Phase::Reset && (index & 15)),0});
                if (setup[0] == 0x02 && request == 1 && !length) return {};
            }
            break;
        case 0xa1: // Get Max LUN, one logical unit.
            if (evidence_.configured && request == 0xfe && !index && !value && length == 1)
                return reply(std::array<std::uint8_t,1>{0});
            break;
        case 0x21: // Bulk-Only Mass Storage Reset.
            if (evidence_.configured && request == 0xff && !index && !value && !length) {
                reset_transport();
                return {};
            }
            break;
        }
        return {0,true};
    }

public:
    Transfer bulk_out(const std::uint8_t* data,std::size_t bytes) {
        if (!evidence_.configured || phase_ == Phase::Reset) return {0,true};
        if (phase_ == Phase::DataOut) {
            if (bytes > out_left_) return invalid_wrapper();
            out_left_ -= bytes;
            if (!out_left_) phase_ = Phase::Status;
            return {bytes};
        }
        if (phase_ != Phase::Command || bytes != 31 || le(data,4) != 0x43425355 ||
            (data[12] & 127) || data[13] || !data[14] || data[14] > 16)
            return invalid_wrapper();
        tag_ = le(data + 4,4);
        transfer_bytes_ = le(data + 8,4);
        residue_ = transfer_bytes_;
        in_ = (data[12] & 0x80) != 0;
        stage_ = Stage::None;
        status_ = 0;
        if (storage_trace_) trace_opcode_ = data[15];
        prepare(data + 15,data[14]);
        if (!transfer_bytes_) phase_ = Phase::Status;
        else if (in_) phase_ = Phase::DataIn;
        else {
            out_left_ = transfer_bytes_;
            phase_ = Phase::DataOut;
        }
        if (status_) ++evidence_.errors;
        return {bytes};
    }

    Transfer bulk_in(std::uint8_t* out,std::size_t bytes) {
        if (!evidence_.configured) return {0,true};
        if (phase_ == Phase::Status) {
            if (bytes < 13) return invalid_wrapper();
            put_le(out,0x53425355,4);
            put_le(out + 4,tag_,4);
            put_le(out + 8,residue_,4);
            out[12] = status_;
            phase_ = status_ == 2 ? Phase::Reset : Phase::Command;
            finish_command_trace("scsi",status_,status_ != 0);
            return {13};
        }
        if (phase_ != Phase::DataIn) return {0,true};
        const auto count = std::min(bytes,data_left_);
        std::optional<std::uint64_t> source;
        if (count && stage_ == Stage::Disk) {
            if (!disk_.read_bytes(cursor_,out,count)) {
                set_sense(3,0x11); // Unrecovered read error.
                status_ = 1;
                ++evidence_.errors;
                phase_ = Phase::Status;
                return {};
            }
            source = cursor_;
            ++evidence_.reads;
        } else if (count) {
            std::copy_n(reply_.data() + cursor_,count,out);
        }
        cursor_ += count;
        data_left_ -= count;
        residue_ -= count;
        // If the response ends at a packet boundary, only emit a terminating
        // short packet when the host asked the controller for more data.
        if (!data_left_ && (!residue_ || count < bytes || count % max_packet)) phase_ = Phase::Status;
        return {count,false,source};
    }

private:
    static constexpr std::array<std::uint8_t,18> device_descriptor{
        18,1,0,3,0,0,0,9,0x57,0x52,3,0,0,1,1,2,3,1
    };
    static constexpr std::array<std::uint8_t,44> config_descriptor{
        9,2,44,0,1,1,0,0xc0,0,             // one self-powered configuration
        9,4,0,0,2,8,6,0x50,0,            // storage, SCSI, BOT
        7,5,1,2,0,4,0,6,0x30,0,0,0,0,   // bulk OUT and SS companion
        7,5,0x81,2,0,4,0,6,0x30,0,0,0,0 // bulk IN and SS companion
    };
    static constexpr std::array<std::uint8_t,22> bos_descriptor{
        5,15,22,0,2,
        7,16,2,0,0,0,0,                   // USB 2.0 extension capability
        10,16,3,0,8,0,3,0,0,0             // SuperSpeed capability
    };
    static constexpr std::array<std::string_view,4> strings{
        "", "REVERSE Windows", "Prime USB Installer", "PRIME-USB-0001"
    };
    enum class Phase { Command, DataIn, DataOut, Status, Reset };
    enum class Stage { None, Reply, Disk };
    BlockDisk& disk_;
    Evidence evidence_{};
    PrimeStorageTrace storage_trace_;
    std::optional<std::uint32_t> trace_opcode_;
    std::optional<PrimeStorageTraceEvent::ScsiReadRequest> trace_read_;
    std::uint8_t link_power_features_ = 0;
    Phase phase_ = Phase::Command;
    Stage stage_ = Stage::None;
    std::array<std::uint8_t,64> reply_{};
    std::uint64_t cursor_ = 0;
    std::size_t data_left_ = 0, out_left_ = 0;
    std::uint32_t tag_ = 0, transfer_bytes_ = 0, residue_ = 0;
    std::uint8_t sense_ = 0, asc_ = 0, status_ = 0;
    bool in_ = false;

    static std::uint32_t le(const std::uint8_t* bytes,unsigned length) noexcept {
        std::uint32_t result = 0;
        for (unsigned i = 0; i < length; ++i) result |= std::uint32_t(bytes[i]) << (i * 8);
        return result;
    }
    static std::uint64_t be(const std::uint8_t* bytes,unsigned length) noexcept {
        std::uint64_t result = 0;
        for (unsigned i = 0; i < length; ++i) result = (result << 8) | bytes[i];
        return result;
    }
    static void put_le(std::uint8_t* bytes,std::uint32_t value,unsigned length) noexcept {
        for (unsigned i = 0; i < length; ++i) bytes[i] = value >> (i * 8);
    }
    static void put_be(std::uint8_t* bytes,std::uint64_t value,unsigned length) noexcept {
        for (unsigned i = 0; i < length; ++i) bytes[length - 1 - i] = value >> (i * 8);
    }
    void set_sense(std::uint8_t sense,std::uint8_t asc) noexcept { sense_ = sense; asc_ = asc; }
    void fail(std::uint8_t sense,std::uint8_t asc) noexcept { set_sense(sense,asc); status_ = 1; }
    void finish_command_trace(const char* phase,std::optional<std::uint32_t> status,bool rejected) noexcept {
        if (!trace_opcode_) return;
        const auto asc = status == 1 ? std::optional<std::uint32_t>{asc_} : std::nullopt;
        PrimeStorageTraceEvent event{"usb3",phase,0,tag_,trace_opcode_,status,rejected,asc};
        event.scsi_read = trace_read_;
        emit_prime_storage_trace(storage_trace_,event);
        trace_opcode_.reset();
        trace_read_.reset();
    }
    void reset_transport() noexcept {
        finish_command_trace("scsi-reset",{},false);
        phase_ = Phase::Command;
        stage_ = Stage::None;
        data_left_ = out_left_ = 0;
    }
    Transfer invalid_wrapper() noexcept {
        phase_ = Phase::Reset;
        ++evidence_.errors;
        if (trace_opcode_) finish_command_trace("scsi-transport-stall",{},true);
        else emit_prime_storage_trace(storage_trace_,{"usb3","bot-wrapper-stall",0,UINT32_MAX,{}, {},true});
        return {0,true};
    }
    void data_in(Stage kind,std::uint64_t offset,std::size_t length) noexcept {
        if (length && (!transfer_bytes_ || !in_)) {
            status_ = 2;
            return;
        }
        if (length > transfer_bytes_) status_ = 2;
        stage_ = kind;
        cursor_ = offset;
        data_left_ = std::min<std::size_t>(transfer_bytes_,length);
    }
    void disk_read(std::uint64_t lba,std::uint64_t blocks) noexcept {
        if (trace_opcode_) trace_read_ = PrimeStorageTraceEvent::ScsiReadRequest{lba,blocks};
        if (!blocks) return;
        if (lba >= disk_.sectors() || blocks > disk_.sectors() - lba) {
            fail(5,0x21); // Logical block address out of range.
            return;
        }
        const auto bytes = blocks * sector_bytes;
        if (bytes > UINT32_MAX) {
            fail(5,0x24);
            return;
        }
        data_in(Stage::Disk,lba * sector_bytes,static_cast<std::size_t>(bytes));
    }
    void inquiry(const std::uint8_t* cdb) {
        std::size_t size = 0;
        switch ((cdb[1] & 1) ? cdb[2] : 0x100) {
        case 0x100: {
            if (cdb[2]) break;
            reply_[1] = 0x80; // Removable direct-access disk.
            reply_[2] = 6; reply_[3] = 2; reply_[4] = 31;
            constexpr std::string_view name = "REVERSE Prime Instalador 1.00";
            // Fixed-width vendor, product and revision fields.
            std::fill_n(reply_.data() + 8,28,' ');
            std::copy_n(name.data(),8,reply_.data() + 8);
            std::copy_n(name.data() + 8,16,reply_.data() + 16);
            std::copy_n(name.data() + name.size() - 4,4,reply_.data() + 32);
            size = 36;
            break;
        }
        case 0:
            reply_[3] = 3; reply_[5] = 0x80; reply_[6] = 0x83;
            size = 7;
            break;
        case 0x80:
            reply_[1] = 0x80;
            reply_[3] = strings[3].size();
            std::copy(strings[3].begin(),strings[3].end(),reply_.begin() + 4);
            size = 4 + strings[3].size();
            break;
        case 0x83:
            reply_[1] = 0x83; reply_[3] = 28;
            reply_[4] = 2; reply_[5] = 1; reply_[7] = 24;
            constexpr std::string_view id = "REVERSE PRIME-USB-0001  ";
            std::copy(id.begin(),id.end(),reply_.begin() + 8);
            size = 32;
            break;
        }
        if (size) data_in(Stage::Reply,0,std::min<std::size_t>(size,be(cdb + 3,2)));
        else fail(5,0x24);
    }
    void prepare(const std::uint8_t* cdb,unsigned length) {
        data_left_ = 0;
        const auto op = cdb[0];
        const auto group = op >> 5;
        const unsigned required = group == 0 ? 6 : group == 4 ? 16 : group == 5 ? 12 : 10;
        if (length < required) {
            fail(5,0x24);
            return;
        }
        reply_.fill(0);
        switch (op) {
        case 0: case 0x1b: case 0x1e: case 0x2f: case 0x35: case 0x91:
            // Test Unit Ready, Start/Stop, Prevent/Allow, Verify, Synchronize Cache.
            if (transfer_bytes_) status_ = 2;
            break;
        case 3: // Request Sense.
            reply_[0] = 0x70; reply_[2] = sense_; reply_[7] = 10; reply_[12] = asc_;
            data_in(Stage::Reply,0,std::min<unsigned>(18,cdb[4]));
            set_sense(0,0);
            break;
        case 0x12: inquiry(cdb); break;
        case 0x1a: // Mode Sense (6), write-protected with no mode pages.
            reply_[0] = 3; reply_[2] = 0x80;
            data_in(Stage::Reply,0,std::min<unsigned>(4,cdb[4]));
            break;
        case 0x5a:
            reply_[1] = 6; reply_[3] = 0x80;
            data_in(Stage::Reply,0,std::min<std::uint64_t>(8,be(cdb + 7,2)));
            break;
        case 0x23: // Read Format Capacities, current formatted capacity only.
            reply_[3] = 8;
            put_be(reply_.data() + 4,std::min<std::uint64_t>(disk_.sectors(),UINT32_MAX),4);
            reply_[8] = 2;
            put_be(reply_.data() + 9,sector_bytes,3);
            data_in(Stage::Reply,0,std::min<std::uint64_t>(12,be(cdb + 7,2)));
            break;
        case 0x25: // Read Capacity (10).
            put_be(reply_.data(),std::min<std::uint64_t>(disk_.sectors() - 1,UINT32_MAX),4);
            put_be(reply_.data() + 4,sector_bytes,4);
            data_in(Stage::Reply,0,8);
            break;
        case 0x9e: // Read Capacity (16).
            if ((cdb[1] & 0x1f) != 0x10) { fail(5,0x24); break; }
            put_be(reply_.data(),disk_.sectors() - 1,8);
            put_be(reply_.data() + 8,sector_bytes,4);
            data_in(Stage::Reply,0,std::min<std::uint64_t>(32,be(cdb + 10,4)));
            break;
        case 0xa0: // Report LUNs.
            reply_[3] = 8;
            data_in(Stage::Reply,0,std::min<std::uint64_t>(16,be(cdb + 6,4)));
            break;
        case 0xa2: { // Security Protocol In.
            const auto response = qssd_storage_security::receive(cdb[1],be(cdb + 2,2));
            if (!response || (cdb[4] & 0x7f) || cdb[5] || cdb[10]) {
                fail(5,0x24);
                break;
            }
            const auto allocation = be(cdb + 6,4) * ((cdb[4] & 0x80) ? sector_bytes : 1);
            const auto bytes = std::min<std::uint64_t>(response->bytes,allocation);
            response->project(reply_.data(),bytes);
            data_in(Stage::Reply,0,bytes);
            break;
        }
        case 0xb5: // Security Protocol Out. This medium accepts discovery reads only.
            fail(5,0x24);
            break;
        case 8: disk_read(be(cdb + 1,3) & 0x1fffff,cdb[4] ? cdb[4] : 256); break;
        case 0x28: disk_read(be(cdb + 2,4),be(cdb + 7,2)); break;
        case 0xa8: disk_read(be(cdb + 2,4),be(cdb + 6,4)); break;
        case 0x88: disk_read(be(cdb + 2,8),be(cdb + 10,4)); break;
        case 0x0a: case 0x2a: case 0x8a: case 0xaa: case 0x15: case 0x55:
            fail(7,0x27); // Data Protect, Write Protected.
            break;
        default: fail(5,0x20); break;
        }
    }
};

} // namespace reverse_windows
