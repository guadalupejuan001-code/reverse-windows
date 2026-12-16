#pragma once
#include "host_media.hpp"

#include "qssd_disk.hpp"
#include "qssd_uefi_auth.hpp"
#include "qssd_uefi_secure_boot.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace reverse_windows {

class QssdUefiVariables final {
 public:
    using Guid = std::array<std::uint8_t,16>;
    struct Key {
        Guid vendor{};
        std::u16string name;
        bool operator<(const Key& rhs) const {
            if (vendor != rhs.vendor) return vendor < rhs.vendor;
            return name < rhs.name;
        }
    };
    struct Value {
        std::uint32_t attributes;
        std::vector<std::uint8_t> data;
        struct Auth {
            std::uint64_t timestamp;
            QssdUefiAuth2::Principal principal;
        };
        std::optional<Auth> auth;
    };
    struct Capacity { std::uint64_t maximum, remaining, variable; };
    static constexpr std::size_t max_name = 1023, max_data = 32U << 10;
    static constexpr std::uint32_t nonvolatile=1, boot=2, runtime=4, append=0x40;
    static constexpr Guid global_guid{0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
                                      0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};
    static constexpr Guid image_security_guid{0xcb,0xb2,0x19,0xd7,0x3a,0x3d,0x96,0x45,
                                              0xa3,0xbc,0xda,0xd0,0x0e,0x67,0x65,0x6f};
    static constexpr std::uint64_t error_bit=1ULL << 63;
    enum Status : std::uint64_t {
        success=0, invalid=error_bit|2, unsupported=error_bit|3, buffer_too_small=error_bit|5, device_error=error_bit|7,
        protected_variable=error_bit|8, no_memory=error_bit|9, missing=error_bit|14,
        access_denied=error_bit|15, security_violation=error_bit|26
    };

    explicit QssdUefiVariables(std::filesystem::path backing = {}) : path_(std::move(backing)) {}
    ~QssdUefiVariables() { forget_mor_key(); }

    // Read the same backing before selecting an image without performing a
    // second firmware reset or consuming the memory-overwrite request.
    void restore_once() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!loaded_) { loaded_ = true; restore(); }
    }

    // QssdUefiServices calls this after boot_firmware has reset guest RAM and backing.
    void begin_boot(const QssdUefiSecureBoot* secure_boot=nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!loaded_) {
            loaded_ = true;
            restore();
        }
        volatile_.clear();
        platform_.clear();
        platform_.emplace(Key{global_guid,u"SecureBoot"},Value{boot | runtime,{std::uint8_t(secure_boot != nullptr)}});
        platform_.emplace(Key{global_guid,u"SetupMode"},Value{boot | runtime,{std::uint8_t(secure_boot == nullptr)}});
        // Intel Address Range Partial Memory Mirroring, OS interface v1.
        // Prime has no mirrored ranges: below 4 GiB=false, above=0 basis points,
        // status=MIRROR_INCAPABLE. The OS reads these five wire bytes.
        platform_.emplace(Key{mirroring_guid,u"MirrorCurrent"},Value{basic_attributes,{1,0,0,0,1}});
        if (secure_boot) {
            const auto& databases = secure_boot->databases();
            const std::array<Key,4> keys{{{global_guid,u"PK"},{global_guid,u"KEK"},
                {image_security_guid,u"db"},{image_security_guid,u"dbx"}}};
            for (std::size_t i = 0; i < keys.size(); ++i)
                platform_.emplace(keys[i],Value{basic_attributes | time_authenticated,databases[i]});
        }
        begin_mor_boot();
    }

    // One QSSD transaction stores the firmware-owned UUID outside the guest
    // variable bank. Neither SetVariable nor guest disk I/O addresses this bank.
    Guid system_uuid() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (path_.empty()) {
            // UUIDv5(URL, "urn:reverse-windows:prime:diskless-reference").
            return {0xab,0xda,0x73,0x43,0x52,0xd5,0x48,0x58,0xbc,0x0b,0xb2,0x4b,0x82,0x6d,0x13,0x58};
        }
        if (!healthy_) return {};
        constexpr std::array<std::uint8_t,8> tag{'R','W','U','U','I','D','0','1'};
        constexpr auto address = file_header + quota;
        std::array<std::uint8_t,24> record{};
        Guid id{};
        try {
            open_store();
            if (!disk_->read_bytes(address,record.data(),record.size())) return {};
            if (std::equal(tag.begin(),tag.end(),record.begin())) {
                std::copy_n(record.begin()+tag.size(),id.size(),id.begin());
                if ((id[7]>>4)!=4 || (id[8]&0xc0)!=0x80) return {};
                return id;
            }
            if (std::any_of(record.begin(),record.end(),[](auto b){ return b!=0; })) return {};
                if (!host_media::os_random(id.data(),id.size())) return {};
            id[7]=(id[7]&15)|0x40;
            id[8]=(id[8]&63)|0x80;
            std::copy(tag.begin(),tag.end(),record.begin());
            std::copy(id.begin(),id.end(),record.begin()+tag.size());
            if (!disk_->write_bytes(address,record.size(),record.data())) return {};
            return id;
        } catch (const std::exception&) {
            // SMBIOS specifies all zeroes when the system UUID is unavailable.
            return {};
        }
    }

    Status read(const Key& key,bool at_runtime,Value& out) const {
        std::uint64_t size = UINT64_MAX;
        return read(key,at_runtime,out,size);
    }

    // GetVariable receives the buffer capacity and returns the required size.
    Status read(const Key& key,bool at_runtime,Value& out,std::uint64_t& size) const {
        if (!valid_key(key)) return invalid;
        std::lock_guard<std::mutex> lock(mutex_);
        const auto* value = find(key);
        if (!visible(value,at_runtime)) return value || healthy_ ? missing : device_error;
        const auto capacity = size;
        size = value->data.size();
        if (size > capacity) {
            out = Value{value->attributes,{},{}};
            return buffer_too_small;
        }
        out = *value;
        return success;
    }

    Status next(const Key& prior,bool at_runtime,Key& out) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!healthy_) return device_error;
        if (!prior.name.empty() && !visible(find(prior),at_runtime)) return invalid;
        const Key* candidate = nullptr;
        for (const auto* table : {&platform_,&volatile_,&persistent_}) {
            auto entry = prior.name.empty() ? table->begin() : table->upper_bound(prior);
            while (entry != table->end() && !visible(&entry->second,at_runtime)) ++entry;
            if (entry != table->end() && (!candidate || entry->first < *candidate)) candidate = &entry->first;
        }
        if (!candidate) return missing;
        out = *candidate;
        return success;
    }

    Status set(const Key& key,std::uint32_t attributes,std::vector<std::uint8_t> data,bool at_runtime) {
        if (!valid_key(key) || data.size() > max_data) return invalid;
        if (is_mor_control(key) || is_mor_lock(key)) {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto status = set_mor(key,attributes,data);
            if (is_mor_lock(key)) clear_secret(data.data(),data.size());
            return status;
        }
        const bool extend = attributes & append;
        attributes &= ~append;
        if ((attributes & ~known_attributes) || ((attributes & runtime) && !(attributes & boot)) ||
            ((attributes & time_authenticated) && (attributes & enhanced_authenticated))) return invalid;
        if (attributes & enhanced_authenticated) return security_violation;
        if (attributes & (hardware_error | monotonic_authenticated)) return unsupported;
        if (firmware_reserved(key)) return protected_variable;
        std::optional<Value::Auth> auth;
        if (attributes & time_authenticated) {
            if ((attributes & (nonvolatile | boot)) != (nonvolatile | boot) || extend ||
                key.vendor == global_guid) return invalid;
            const auto update = QssdUefiAuth2::verify(key.name,key.vendor,attributes,data);
            if (!update) return security_violation;
            auth = Value::Auth{update->timestamp,update->principal};
            data.erase(data.begin(),data.begin()+update->value_offset);
        }
        const bool erase = !extend && (data.empty() || !(attributes & boot));
        if (!erase && !(attributes & boot)) return invalid;
        if (!erase && key.vendor == global_guid) {
            if (attributes != basic_attributes) return invalid;
            if ((key.name == u"BootNext" && data.size() != 2) ||
                (key.name == u"BootOrder" && (data.size() % 2)) ||
                (key.name.size() == 8 && key.name != u"BootNext" && data.size() < 8)) return invalid;
            if (extend && key.name == u"BootNext") return invalid;
        }

        std::lock_guard<std::mutex> lock(mutex_);
        const auto* old = find(key);
        if ((erase && !old) || (at_runtime && old && !(old->attributes & runtime)))
            return healthy_ ? missing : device_error;
        if (old && old->auth &&
            (!auth || auth->principal != old->auth->principal || auth->timestamp <= old->auth->timestamp))
            return security_violation;
        // A delete may omit access attributes. If supplied they must still
        // match the existing variable, including when the payload is empty.
        if (old && (attributes & boot) && old->attributes != attributes) return invalid;
        const auto effective = erase && old ? old->attributes : attributes;
        if (at_runtime && !(effective & runtime)) return invalid;
        if (at_runtime && !(effective & nonvolatile)) return protected_variable;
        const bool durable = effective & nonvolatile;
        if (durable && path_.empty()) return unsupported;
        if (durable && !healthy_) return device_error;
        if (extend && data.empty()) return success;

        auto& table = durable ? persistent_ : volatile_;
        if (extend && old) {
            if (old->data.size() > max_data - data.size()) return invalid;
            auto combined = old->data;
            combined.insert(combined.end(),data.begin(),data.end());
            data = std::move(combined);
        }
        if (!auth && !erase && old && old->data == data) return success;
        const auto before = used(table) - (old ? record_size(key,*old) : 0);
        Value next{attributes,std::move(data),std::move(auth)};
        if (!erase && record_size(key,next) > quota - before) return no_memory;
        if (!durable) {
            change(table,key,std::move(next),erase);
            return success;
        }

        // Publish an NV update only after the QSSD journal has committed it.
        auto replacement = table;
        change(replacement,key,std::move(next),erase);
        if (!persist(replacement)) return device_error;
        table.swap(replacement);
        return success;
    }

    Status capacity(std::uint32_t attributes,bool at_runtime,Capacity& out) const {
        attributes &= ~append;
        if ((attributes & ~known_attributes) || !(attributes & boot) ||
            (at_runtime && !(attributes & runtime)) ||
            ((attributes & time_authenticated) && (attributes & enhanced_authenticated))) return invalid;
        constexpr std::uint32_t supported_attributes =
            basic_attributes | (QssdUefiAuth2::supported ? time_authenticated : 0);
        if (attributes & ~supported_attributes) return unsupported;
        if ((attributes & time_authenticated) && !(attributes & nonvolatile)) return invalid;
        std::lock_guard<std::mutex> lock(mutex_);
        if (attributes & nonvolatile) {
            if (path_.empty()) return unsupported;
            if (!healthy_) return device_error;
        }
        const auto available = quota - used(attributes & nonvolatile ? persistent_ : volatile_);
        out = {quota,available,max_data};
        return success;
    }

 private:
    static constexpr std::uint32_t hardware_error=8, monotonic_authenticated=0x10,
        time_authenticated=0x20, enhanced_authenticated=0x80;
    static constexpr std::uint32_t basic_attributes=boot | runtime | nonvolatile;
    static constexpr std::uint32_t known_attributes=basic_attributes | hardware_error |
        monotonic_authenticated | time_authenticated | enhanced_authenticated;
    static constexpr std::size_t file_header=16, record_header=28, auth_record=40, quota=(64U << 10)-file_header;
    static constexpr std::array<std::uint8_t,8> magic{'R','W','E','F','I','V','0','1'};
    static constexpr std::array<std::uint8_t,8> magic_auth{'R','W','E','F','I','V','0','2'};
    static constexpr Guid mirroring_guid{0xe0,0xe2,0x9b,0x7b,0x8a,0xe2,0x97,0x41,
                                        0xad,0x3e,0x32,0xf0,0x62,0xf9,0x46,0x2c};
    static constexpr Guid mor_control_guid{0xbe,0x39,0x09,0xe2,0xd4,0x32,0xbe,0x41,
                                           0xa1,0x50,0x89,0x7f,0x85,0xd4,0x98,0x29};
    static constexpr Guid mor_lock_guid{0xcf,0x3c,0x98,0xbb,0x1d,0x15,0xe1,0x40,
                                        0xa0,0x7b,0x4a,0x17,0xbe,0x16,0x82,0x92};
    inline static const Key mor_control{mor_control_guid,u"MemoryOverwriteRequestControl"};
    inline static const Key mor_lock{mor_lock_guid,u"MemoryOverwriteRequestControlLock"};
    static constexpr std::uint8_t mor_clear=0x01, mor_disable_autodetect=0x10;
    enum MorLock : std::uint8_t { unlocked, locked_without_key, locked_with_key };
    using Table = std::map<Key,Value>;
    std::filesystem::path path_;
    std::unique_ptr<QssdDisk> disk_;
    Table platform_, volatile_, persistent_;
    mutable std::mutex mutex_;
    bool loaded_ = false, healthy_ = true;
    std::array<std::uint8_t,8> mor_key_{};

    static bool valid_key(const Key& key) {
        return !key.name.empty() && key.name.size() <= max_name &&
               key.name.find(u'\0') == std::u16string::npos;
    }
    static bool is_mor_control(const Key& key) {
        return key.vendor == mor_control.vendor && key.name == mor_control.name;
    }
    static bool is_mor_lock(const Key& key) {
        return key.vendor == mor_lock.vendor && key.name == mor_lock.name;
    }
    static void clear_secret(std::uint8_t* bytes,std::size_t size) noexcept {
        volatile std::uint8_t* target = bytes;
        for (std::size_t i = 0; i < size; ++i) target[i] = 0;
    }
    void forget_mor_key() noexcept { clear_secret(mor_key_.data(),mor_key_.size()); }

    void begin_mor_boot() {
        forget_mor_key();
        // Older Prime versions treated these GUIDs as ordinary guest variables.
        persistent_.erase(mor_lock);
        if (path_.empty() || !healthy_) return;
        const auto old = persistent_.find(mor_control);
        const bool valid = old != persistent_.end() && old->second.attributes == basic_attributes &&
                           old->second.data.size() == 1 && !old->second.auth;
        const auto value = std::uint8_t(valid ? old->second.data[0] & mor_disable_autodetect : 0);
        Value reset{basic_attributes,{value}};
        if (old == persistent_.end()) {
            if (record_size(mor_control,reset) > quota - used(persistent_)) return;
            persistent_.emplace(mor_control,std::move(reset));
        } else if (!valid || old->second.data[0] != value) {
            // Complete a pending overwrite request only after the reset has cleared guest RAM.
            auto replacement = persistent_;
            replacement.insert_or_assign(mor_control,std::move(reset));
            if (!persist(replacement)) {
                persistent_.erase(old);
                healthy_ = false;
                return;
            }
            persistent_.swap(replacement);
        }
        volatile_.emplace(mor_lock,Value{basic_attributes,{unlocked}});
    }

    Status set_mor(const Key& key,std::uint32_t attributes,const std::vector<std::uint8_t>& data) {
        const auto lock = volatile_.find(mor_lock);
        if (lock == volatile_.end()) return healthy_ ? unsupported : device_error;
        auto& state = lock->second.data.front();
        if (is_mor_lock(key)) {
            if (!attributes || data.empty()) return protected_variable;
            if (attributes != basic_attributes || (data.size() != 1 && data.size() != mor_key_.size()))
                return invalid;
            if (data.size() == 1) {
                if (data[0] > locked_without_key) return invalid;
                if (state != unlocked) return access_denied;
                state = data[0];
                return success;
            }
            if (state == locked_without_key) return access_denied;
            if (state == unlocked) {
                std::copy(data.begin(),data.end(),mor_key_.begin());
                state = locked_with_key;
                return success;
            }
            volatile std::uint8_t mismatch = 0;
            for (std::size_t i = 0; i < mor_key_.size(); ++i)
                mismatch = std::uint8_t(mismatch | (mor_key_[i] ^ data[i]));
            forget_mor_key();
            state = mismatch ? locked_without_key : unlocked;
            return mismatch ? access_denied : success;
        }

        if (!attributes || data.empty())
            return state == unlocked ? protected_variable : access_denied;
        if (attributes != basic_attributes || data.size() != 1) return invalid;
        if (state != unlocked) return access_denied;
        const auto value = std::uint8_t(data[0] & (mor_clear | mor_disable_autodetect));
        const auto control = persistent_.find(mor_control);
        if (control->second.data.front() == value) return success;
        auto replacement = persistent_;
        replacement.at(mor_control).data.front() = value;
        if (!persist(replacement)) return device_error;
        persistent_.swap(replacement);
        return success;
    }

    static bool firmware_reserved(const Key& key) {
        if (key.vendor == image_security_guid || (key.vendor == mirroring_guid && key.name == u"MirrorCurrent"))
            return true;
        if (key.vendor != global_guid) return false;
        if (key.name == u"BootOrder" || key.name == u"BootNext") return false;
        const bool load_option = key.name.size() == 8 && key.name.compare(0,4,u"Boot") == 0 &&
            std::all_of(key.name.begin()+4,key.name.end(),[](char16_t c) {
                return (c >= u'0' && c <= u'9') || (c >= u'A' && c <= u'F');
            });
        return !load_option;
    }
    static bool visible(const Value* value,bool at_runtime) {
        return value && (!at_runtime || (value->attributes & runtime));
    }
    const Value* find(const Key& key) const {
        const auto platform = platform_.find(key);
        if (platform != platform_.end()) return &platform->second;
        const auto ephemeral = volatile_.find(key);
        if (ephemeral != volatile_.end()) return &ephemeral->second;
        const auto durable = persistent_.find(key);
        return durable == persistent_.end() ? nullptr : &durable->second;
    }
    static std::size_t record_size(const Key& key,const Value& value) {
        return record_header + key.name.size() * 2 + value.data.size() + (value.auth ? auth_record : 0);
    }
    static std::size_t used(const Table& table) {
        std::size_t total = 0;
        for (const auto& [key,value] : table) total += record_size(key,value);
        return total;
    }
    static void change(Table& table,const Key& key,Value value,bool erase) {
        if (erase) table.erase(key);
        else table.insert_or_assign(key,std::move(value));
    }
    static void put(std::uint8_t* bytes,std::uint64_t value,unsigned width) {
        for (unsigned i = 0; i < width; ++i) bytes[i] = std::uint8_t(value >> (8 * i));
    }
    static std::uint64_t get(const std::uint8_t* bytes,unsigned width) {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < width; ++i) value |= std::uint64_t(bytes[i]) << (8 * i);
        return value;
    }
    static bool decode(const std::vector<std::uint8_t>& bytes,std::uint32_t count,bool authenticated,Table& out) {
        std::size_t cursor = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (bytes.size() - cursor < record_header) return false;
            const auto* record = bytes.data() + cursor;
            const auto attributes = static_cast<std::uint32_t>(get(record + 16,4));
            const auto name_size = get(record + 20,4);
            const auto data_size = get(record + 24,4);
            const bool has_auth = attributes & time_authenticated;
            const auto allowed = basic_attributes | (authenticated ? time_authenticated : 0);
            if ((attributes & ~allowed) || (attributes & (nonvolatile | boot)) != (nonvolatile | boot) ||
                !name_size || name_size > max_name || !data_size || data_size > max_data ||
                record_header + 2 * name_size + data_size + (has_auth ? auth_record : 0) >
                    bytes.size() - cursor) return false;
            Key key{};
            std::copy_n(record,key.vendor.size(),key.vendor.begin());
            for (std::size_t k = 0; k < name_size; ++k)
                key.name.push_back(static_cast<char16_t>(get(record + record_header + k * 2,2)));
            if (!valid_key(key) || (has_auth && key.vendor == global_guid)) return false;
            if (firmware_reserved(key) && key.vendor != image_security_guid) return false;
            const auto* payload = record + record_header + 2 * name_size;
            Value value{attributes,{payload,payload + data_size},{}};
            if (has_auth) {
                Value::Auth metadata{get(payload+data_size,8),{}};
                if (!metadata.timestamp) return false;
                std::copy_n(payload+data_size+8,metadata.principal.size(),metadata.principal.begin());
                value.auth=metadata;
            }
            cursor += record_size(key,value);
            // Older firmware used the wrong GUID when excluding these variables
            // from the guest journal. Only the configured profile can supply them.
            if (key.vendor == image_security_guid) continue;
            if (!out.emplace(std::move(key),std::move(value)).second) return false;
        }
        return cursor == bytes.size();
    }
    void restore() {
        if (path_.empty()) return;
        try {
            if (!std::filesystem::exists(path_)) return;
            disk_ = std::make_unique<QssdDisk>(path_);
            std::array<std::uint8_t,file_header> header{};
            if (!disk_->read_bytes(0,header.data(),header.size())) {
                healthy_ = false;
                return;
            }
            if (std::all_of(header.begin(),header.end(),[](auto byte) { return byte == 0; })) return;
            const auto count = get(header.data() + 8,4), size = get(header.data() + 12,4);
            const bool authenticated = std::equal(magic_auth.begin(),magic_auth.end(),header.begin());
            if ((!authenticated && !std::equal(magic.begin(),magic.end(),header.begin())) || size > quota ||
                count > size / record_header) {
                healthy_ = false;
                return;
            }
            std::vector<std::uint8_t> bytes(size);
            Table restored;
            healthy_ = disk_->read_bytes(file_header,bytes.data(),size) &&
                       decode(bytes,static_cast<std::uint32_t>(count),authenticated,restored);
            if (healthy_) persistent_.swap(restored);
        } catch (const std::exception&) {
            healthy_ = false;
        }
    }
    void open_store() {
        if (!disk_) {
            QssdDisk::create(path_,1);
            disk_ = std::make_unique<QssdDisk>(path_);
        }
    }

    bool persist(const Table& table) {
        try {
            open_store();
            const auto total = used(table);
            std::vector<std::uint8_t> bytes(file_header + total);
            const auto& version = std::any_of(table.begin(),table.end(),[](const auto& entry) {
                return entry.second.auth.has_value();
            }) ? magic_auth : magic;
            std::copy(version.begin(),version.end(),bytes.begin());
            put(bytes.data() + 8,static_cast<std::uint32_t>(table.size()),4);
            put(bytes.data() + 12,static_cast<std::uint32_t>(total),4);
            auto* record = bytes.data() + file_header;
            for (const auto& [key,value] : table) {
                std::copy(key.vendor.begin(),key.vendor.end(),record);
                put(record + 16,value.attributes,4);
                put(record + 20,static_cast<std::uint32_t>(key.name.size()),4);
                put(record + 24,static_cast<std::uint32_t>(value.data.size()),4);
                for (std::size_t i = 0; i < key.name.size(); ++i)
                    put(record + record_header + i * 2,key.name[i],2);
                auto* payload = record + record_header + 2 * key.name.size();
                auto* end = std::copy(value.data.begin(),value.data.end(),payload);
                if (value.auth) {
                    put(end,value.auth->timestamp,8);
                    std::copy(value.auth->principal.begin(),value.auth->principal.end(),end+8);
                }
                record += record_size(key,value);
            }
            return disk_->write_bytes(0,bytes.size(),bytes.data());
        } catch (const std::exception&) {
            return false;
        }
    }
};

} // namespace reverse_windows
