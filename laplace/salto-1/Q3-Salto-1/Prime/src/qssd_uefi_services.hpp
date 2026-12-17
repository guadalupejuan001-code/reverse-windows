#pragma once
#include "host_media.hpp"

#include "qssd_uefi_smbios.hpp"

#include "c06_acpi.hpp"
#include "prime_boot_trace.hpp"
#include "qssd_efi_volume.hpp"
#include "qssd_ahci.hpp"
#include "qssd_nvme_installer.hpp"
#include "qssd_storage_security.hpp"
#include "qssd_usb3_installer.hpp"
#include "qssd_uefi_gop.hpp"
#include "qssd_uefi_hsti.hpp"
#include "qssd_uefi_image.hpp"
#include "qssd_uefi_memory.hpp"
#include "qssd_uefi_variables.hpp"
#include "qssd_uefi_text.hpp"
#include "qssd_uefi_tcg2.hpp"

#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <limits>
#include <numeric>
#include <string>
#include <thread>
#include <utility>

namespace reverse_windows {

// EFI ABI thunks call local firmware services through the motherboard's
// virtual I/O path. All buffers are ranges of the current guest's memory.
class QssdUefiServices final {
 public:
    static constexpr std::uint64_t system_table = QssdUefiMemory::runtime_data;
    static constexpr std::uint64_t boot_services = 0x80200, runtime_services = 0x80500;
    static constexpr std::uint64_t vendor_address = 0x80600, config_table = 0x800b0;
    static constexpr std::uint64_t console_input = 0x80080, console_output = 0x80100;
    static constexpr std::uint64_t image_handle = 1, console_handle = QssdUefiGop::handle;
    static constexpr std::uint64_t volume_handle = 3, target_handle = 4;
    static constexpr std::uint64_t installer_disk_handle = 5;
    static constexpr std::uint64_t target_esp_handle = 9;
    static constexpr std::uint16_t port = 0xed10;
    static constexpr unsigned boot_service_count = 44;
    static constexpr std::uint64_t system_signature = 0x5453595320494249ULL;
    static constexpr unsigned ReturnBootImage = 103;
    static constexpr std::uint32_t revision = 0x0002001f;

    struct Evidence {
        std::uint64_t calls = 0, unsupported = 0, allocations = 0, file_bytes = 0;
        struct {
            std::uint64_t get_variable = 0, set_variable = 0, locate_handle = 0;
            std::uint64_t locate_handle_buffer = 0, locate_protocol = 0;
        } not_found;
        std::uint64_t block_reads = 0, block_bytes = 0;
        std::uint64_t target_reads = 0, target_bytes = 0, target_writes = 0;
        std::uint64_t esp_lba = 0, esp_sectors = 0;
        std::uint32_t esp_partition = 0;
        bool esp_filesystem = false;
        std::uint64_t keyboard_resets = 0, keyboard_reads = 0;
        unsigned runtime_descriptors = 0;
        std::uint64_t last_status = 0, boot_return_status = 0, loader_bytes = 0;
        std::uint32_t last_unsupported = 0, last_call = 0;
        bool exited = false, returned = false, runtime_virtual = false;
    };

    auto select_disk(BlockDisk& disk) { return QssdSystemEsp::select(disk,variables_); }

    explicit QssdUefiServices(cosmic_pc::PcMachine& pc,std::filesystem::path variable_backing={},
                               PrimeTpm* tpm=nullptr,std::optional<QssdUefiSecureBoot> secure_boot=std::nullopt)
        : pc_(pc),previous_firmware_out_(pc.cpu.firmware_out_hook),gop_(pc),text_(pc),variables_(std::move(variable_backing)),
          secure_boot_(std::move(secure_boot)),tcg2_(pc.cpu,tpm) {
        pc_.cpu.firmware_out_hook = [this](auto& caller,auto address,auto width,auto value) {
            if (address != port || width != 4 || !caller.is_long_mode() || caller.cpl() != 0)
                return previous_firmware_out_ && previous_firmware_out_(caller,address,width,value);
            // The motherboard serializes scalar port I/O across processors.
            struct RestoreCaller {
                cosmic_pc::Cpu*& current;
                cosmic_pc::Cpu* previous;
                ~RestoreCaller() { current = previous; }
            } restore{calling_cpu_,std::exchange(calling_cpu_,&caller)};
            std::optional<PrimeUefiTraceEvent> event;
            if (trace_) {
                event.emplace();
                event->service = value;
                event->rip = caller.eip;
                event->apic_id = caller.apic_id();
                event->runtime = stats_.exited;
                event->secure_boot = secure_boot_.has_value();
            }
            const auto status = call(value,event ? &*event : nullptr);
            if (status == missing) {
                switch (value) {
                case GetVariable: ++stats_.not_found.get_variable; break;
                case SetVariable: ++stats_.not_found.set_variable; break;
                case LocateHandle: ++stats_.not_found.locate_handle; break;
                case LocateHandleBuffer: ++stats_.not_found.locate_handle_buffer; break;
                case LocateProtocol: ++stats_.not_found.locate_protocol; break;
                default: break;
                }
            }
            stats_.last_call = value;
            stats_.last_status = status;
            caller.regs[0] = status;
            if (event) {
                event->status = status;
                emit_prime_uefi_trace(trace_,*event);
            }
            return true;
        };
    }
    ~QssdUefiServices() { pc_.cpu.firmware_out_hook = std::move(previous_firmware_out_); }
    QssdUefiServices(const QssdUefiServices&) = delete;
    QssdUefiServices& operator=(const QssdUefiServices&) = delete;

    const Evidence& evidence() const noexcept { return stats_; }
    const QssdUefiGop& graphics() const noexcept { return gop_; }
    const QssdUefiSecureBoot* secure_boot_policy() const noexcept { return secure_boot_ ? &*secure_boot_ : nullptr; }
    void set_trace(PrimeUefiTrace trace) { trace_ = std::move(trace); }

    bool has_console_input() const noexcept { return active_ && !stats_.exited && !stats_.returned; }

    void key(unsigned ascii,unsigned scan,bool pressed=true) {
        if (!has_console_input()) return;
        const auto state_changed = update_key_state(scan,pressed);
        const auto code = pressed ? input_key(ascii,scan) : 0;
        if ((code || (state_changed && (toggle_state_ & expose_key_state))) && keys_.size() < 64)
            keys_.push_back({code,shift_state_,toggle_state_});
        if (key_wait_ && (ready(key_wait_->normal,key_event) || ready(key_wait_->extended,key_event_extended))) {
            const auto index = input_available(key_event) ?
                std::min(key_wait_->normal,key_wait_->extended) : key_wait_->extended;
            pc_.cpu.regs[cosmic_pc::Cpu::EAX] = put_number(key_wait_->address,index) ? success : invalid;
            key_wait_.reset();
            pc_.waiting_key = false;
        }
    }

    void initialize(QssdEfiVolume volume,std::uint64_t image,std::uint64_t bytes,std::uint64_t tables_end,
                    BlockDisk* target,QssdEfiVolume::Transport target_transport) {
        volume_ = volume;
        installer_disk_ = {};
        if (volume.source_media && volume.disk && volume.partition) {
            installer_disk_.disk = volume.disk;
            installer_disk_.sectors = volume.disk->sectors();
            installer_disk_.transport = volume.transport;
            installer_disk_.source_media = volume.source_media;
        }
        target_ = {};
        if (target) {
            target_.disk = target;
            target_.sectors = target->sectors();
            target_.transport = target_transport;
            target_.writable = target->writable();
        }
        target_esp_mount_ = target && volume.disk != target ? QssdSystemEsp::discover(*target) : nullptr;
        target_esp_ = target_esp_mount_ ? target_esp_mount_->volume() : QssdEfiVolume{};
        target_esp_.transport = target_transport;
        memory_.reset(pc_,image,QssdUefiMemory::up(image + bytes),tables_end);
        variables_.begin_boot(secure_boot_policy());
        tcg2_.reset();
        stats_ = {};
        stats_.loader_bytes = bytes;
        const auto& esp = volume_.is_system_partition() ? volume_ : target_esp_;
        stats_.esp_lba = esp.lba;
        stats_.esp_sectors = esp.sectors;
        stats_.esp_partition = esp.partition;
        stats_.esp_filesystem = esp.files != nullptr;
        handles_ = {};
        images_ = {};
        keys_.clear();
        key_wait_.reset();
        shift_state_ = shift_state_valid;
        toggle_state_ = toggle_state_valid;
        toggle_pressed_ = 0;
        std::uint8_t rng_probe{};
        rng_available_ = host_media::os_random(&rng_probe,sizeof rng_probe);
        frames_.clear();
        tpl_ = 4;
        config_table_address_ = config_table;
        active_ = true;
        device_path_bytes_ = target_path_bytes_ = installer_disk_path_bytes_ = target_esp_path_bytes_ = 0;
        build_service_tables();
        text_.reset();
        gop_.initialize(thunk);
        build_handles(image,bytes);
        std::array<std::uint8_t,24> config{};
        std::copy(acpi20.begin(),acpi20.end(),config.begin());
        put(config.data() + 16,AcpiC06::rsdp_address,8);
        install(config_table,config);
        QssdUefiSmbios{}.install(pc_,memory_,variables_.system_uuid());
        std::copy(QssdUefiSmbios::guid.begin(),QssdUefiSmbios::guid.end(),config.begin());
        put(config.data()+16,QssdUefiSmbios::entry,8);
        install(config_table+24,config);
    }

    bool tpm_requested() const { return tcg2_.requested(); }
    std::uint64_t tpm_event_log_address() const noexcept { return tcg2_.log_address(); }
    unsigned configuration_table_count() const { return tcg2_.ready() ? 3 : 2; }

    void begin_tpm(std::uint64_t reset_address,const std::vector<std::uint8_t>& reset_program,
                   const QssdEfiImage& loader) {
        if (!tpm_requested()) return;
        const auto bytes = 2 * QssdUefiTcg2::log_capacity;
        // Preserve low extended RAM for fixed-address OS loader allocations.
        const auto log = memory_.allocate(1,QssdUefiMemory::AcpiNvs,bytes / QssdUefiMemory::page,UINT32_MAX,
                                          QssdUefiMemory::Owned::Fixed);
        if (!log || !loader.digest) throw std::runtime_error("No se pudo preparar el registro medido TPM 2.0.");
        tcg2_.begin(*log);
        const std::array<QssdUefiVariables::Key,5> measured{{
            {QssdUefiVariables::global_guid,u"SecureBoot"},
            {QssdUefiVariables::global_guid,u"PK"},{QssdUefiVariables::global_guid,u"KEK"},
            {QssdUefiVariables::image_security_guid,u"db"},{QssdUefiVariables::image_security_guid,u"dbx"}
        }};
        bool measured_ok = tcg2_.firmware_stage(reset_address,reset_program);
        for (const auto& key : measured) {
            QssdUefiVariables::Value value{};
            const auto result = variables_.read(key,false,value);
            measured_ok = measured_ok && (result == success || result == missing) &&
                tcg2_.boot_variable(key.vendor,key.name,value.data);
        }
        const auto path = volume_.loader.empty() ? std::u16string_view(u"\\EFI\\BOOT\\BOOTX64.EFI") : volume_.loader;
        if (!measured_ok || !tcg2_.image(*loader.digest,loader.base,loader.memory.size(),
                                        loader.link_address,measurement_path(path)))
            throw std::runtime_error("El TPM 2.0 no pudo medir el firmware o el cargador EFI.");

        std::array<std::uint8_t,56> interface{};
        for (unsigned i = 0; i < 7; ++i) put(interface.data() + i * 8,thunk(Tcg2Capability + i),8);
        install(tcg2_interface,interface);
        std::array<std::uint8_t,24> final_events{};
        std::copy(QssdUefiTcg2::final_events_guid.begin(),QssdUefiTcg2::final_events_guid.end(),final_events.begin());
        put(final_events.data() + 16,tcg2_.final_address(),8);
        install(config_table + 48,final_events);
    }

    static void put(std::uint8_t* out,std::uint64_t value,unsigned bytes) {
        for (unsigned i = 0; i < bytes; ++i) out[i] = std::uint8_t(value >> (8 * i));
    }
    template<std::size_t N> static void header(std::array<std::uint8_t,N>& table,std::uint64_t signature) {
        put(table.data(),signature,8);
        put(table.data() + 8,revision,4);
        put(table.data() + 12,N,4);
        put(table.data() + 16,0,4);
        put(table.data() + 16,crc32(0,table.data(),N),4);
    }

 private:
    enum Service : unsigned {
        RaiseTpl=0, RestoreTpl=1, AllocatePages=2, FreePages=3, GetMemoryMap=4,
        AllocatePool=5, FreePool=6, WaitForEvent=9, CheckEvent=12, HandleProtocol=16, LocateHandle=19,
        LocateDevicePath=20, InstallConfigurationTable=21, LoadImage=22, StartImage=23, ExitImage=24, UnloadImage=25,
        ExitBootServices=26, Monotonic=27, Stall=28,
        SetWatchdogTimer=29, OpenProtocol=32, CloseProtocol=33, LocateHandleBuffer=36,
        LocateProtocol=37, CalculateCrc32=40, CopyMem=41, SetMem=42,
        HstiGetInformation=48, HstiSetInformation, HstiGetSupportedTypes,
        Tcg2Capability=54, Tcg2EventLog, Tcg2Measure, Tcg2Submit, Tcg2GetBanks, Tcg2SetBanks, Tcg2BankResult,
        GetTime=64, SetVirtualAddressMap=68, ConvertPointer=69, GetVariable=70, GetNextVariableName=71,
        SetVariable=72, ResetSystem=74, QueryVariableInfo=77, InputReset=78, InputRead=79,
        OpenVolume=80, FileOpen, FileClose, FileDelete, FileRead,
        FileWrite, FileGetPosition, FileSetPosition, FileGetInfo, FileSetInfo, FileFlush,
        BlockReset, BlockRead, BlockWrite, BlockFlush, DiskRead, DiskWrite, ImageReturn,
        StorageSecurityReceive=106, StorageSecuritySend,
        ExReset=108, ExRead, ExSetState, ExRegisterNotify, ExUnregisterNotify,
        TextReset, TextWrite, TextTest, TextQuery, TextSetMode, TextAttribute, TextClear, TextCursor, TextShowCursor,
        RngInfo, RngGet, BootModeSet, BootModeGet
    };
    using Guid = std::array<std::uint8_t,16>;
    static constexpr Guid
        loaded_guid{0xa1,0x31,0x1b,0x5b,0x62,0x95,0xd2,0x11,0x8e,0x3f,0x00,0xa0,0xc9,0x69,0x72,0x3b},
        text_input_guid{0xc1,0x77,0x74,0x38,0xc7,0x69,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b},
        text_input_extended_guid{0x34,0x75,0x9e,0xdd,0x62,0x77,0x98,0x46,0x8c,0x14,0xf5,0x85,0x17,0xa6,0x25,0xaa},
        text_output_guid{0xc2,0x77,0x74,0x38,0xc7,0x69,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b},
        rng_guid{0xa5,0xbc,0x52,0x31,0xde,0xea,0x3d,0x43,0x86,0x2e,0xc0,0x1c,0xdc,0x29,0x1f,0x44},
        host_rng_algorithm{0x04,0xd6,0x11,0xe6,0x02,0x8c,0xe2,0x4a,0x81,0x69,0xae,0x17,0x09,0xf2,0x33,0x42},
        boot_mode_guid{0x46,0x49,0x46,0xbe,0x87,0x97,0xeb,0x4f,0xbd,0x71,0x14,0xc1,0xc5,0x2d,0x69,0xd1},
        fs_guid{0x22,0x5b,0x4e,0x96,0x59,0x64,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b},
        path_guid{0x91,0x6e,0x57,0x09,0x3f,0x6d,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b},
        block_guid{0x21,0x5b,0x4e,0x96,0x59,0x64,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b},
        disk_guid{0x71,0x51,0x34,0xce,0x0b,0xba,0xd2,0x11,0x8e,0x4f,0x00,0xa0,0xc9,0x69,0x72,0x3b},
        partition_info_guid{0x2c,0xf6,0xf2,0x8c,0x9b,0xbc,0x21,0x48,0x80,0x8d,0xec,0x9e,0xc4,0x21,0xa1,0xa0},
        storage_security_guid{0x6d,0x0b,0x8b,0xc8,0xfc,0x0d,0xa7,0x49,0x9c,0xb4,0x49,0x07,0x4b,0x4c,0x3a,0x78},
        file_info_guid{0x92,0x6e,0x57,0x09,0x3f,0x6d,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b},
        fs_info_guid{0x93,0x6e,0x57,0x09,0x3f,0x6d,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b},
        acpi20{0x71,0xe8,0x68,0x88,0xf1,0xe4,0xd3,0x11,0xbc,0x22,0x00,0x80,0xc7,0x3c,0x88,0x81};
    static constexpr std::uint64_t high_bit=1ULL << 63;
    static constexpr std::uint64_t success=0, warn_buffer_too_small=4, invalid=high_bit|2, unsupported=high_bit|3,
        bad_size=high_bit|4, small=high_bit|5, not_ready=high_bit|6, device_error=high_bit|7, protected_media=high_bit|8,
        no_memory=high_bit|9, no_media=high_bit|12, media_changed=high_bit|13, missing=high_bit|14,
        no_mapping=high_bit|17, security_violation=high_bit|26, load_error=high_bit|1;
    static constexpr std::uint64_t key_event = console_input + 24;
    static constexpr std::uint64_t console_input_extended = 0x81480;
    static constexpr std::uint64_t key_event_extended = console_input_extended + 48, rng_interface = 0x814c0;
    static constexpr std::uint64_t rng_handle = 6, boot_mode_handle = 7, boot_mode_interface = 0x814d0;
    static constexpr std::uint64_t hsti_handle = 8, hsti_interface = 0x814f0;
    // load_options: the UCS-2 command line of the first image (free space
    // between its EFI_LOADED_IMAGE record and the file system interface).
    static constexpr std::uint64_t load_options=0x81060;
    static constexpr std::uint64_t thunks=0x80800, loaded=0x81000, simple_file=0x81100,
        device_path=0x81120, image_path=0x81200, block_media=0x81300, block_io=0x81380,
        disk_io=0x81400, file_handles=0x82000,
        target_path=0x81800,target_media=0x81880,target_block=0x81900,target_disk=0x81940,target_disk_security=0x81960,
        installer_disk_path=0x81a00,installer_disk_media=0x81a80,installer_disk_block=0x81b00,installer_disk_io=0x81b40,
        installer_disk_security=0x81b60;
    static constexpr std::uint64_t tcg2_interface=0x81f00, tcg2_handle=10;
    static constexpr std::uint64_t target_esp_path=0x81c00, target_esp_media=0x81c50,
        target_esp_block=0x81c80, target_esp_disk=0x81cb0, target_esp_fs=0x81cc8,
        target_esp_info=0x81ce0, volume_partition_info=0x81d80;
    static constexpr unsigned handle_size=96, descriptor_size=40, media_id=1;
    static constexpr std::size_t handle_count=128;
    static constexpr std::uint64_t child_load_record=0x85000, child_stride=1024, first_child=0x100;
    static constexpr unsigned child_count=16, maximum_pe_file=32U << 20;
    struct FileHandle {
        const QssdEfiVolume* volume = nullptr;
        QssdFileTree::Index index = 0;
        std::uint64_t offset = 0;
    };
    struct ImageHandle {
        std::uint64_t base=0, pages=0, entry=0, device=0;
        bool started = false;
    };
    struct ImagePath { std::u16string name; std::uint64_t device; };
    struct ImageFrame { std::uint64_t handle, sp, ip, exit_size, exit_data; };
    struct Arguments {
        std::uint64_t a,b,c,d,sp;
    };
    struct RuntimeRange { std::uint64_t physical, virtual_base, bytes; };
    static constexpr std::uint32_t shift_state_valid = 0x80000000;
    static constexpr std::uint8_t toggle_state_valid = 0x80, expose_key_state = 0x40;
    static constexpr std::uint64_t no_event = UINT64_MAX;
    struct KeyData { std::uint32_t key,shift; std::uint8_t toggle; };
    struct KeyWait { std::uint64_t address,normal,extended; };

    cosmic_pc::PcMachine& pc_;
    QssdEfiVolume volume_{};
    QssdEfiVolume target_{};
    QssdEfiVolume installer_disk_{};
    std::unique_ptr<QssdSystemEsp> target_esp_mount_;
    QssdEfiVolume target_esp_{};
    decltype(cosmic_pc::Cpu::firmware_out_hook) previous_firmware_out_;
    cosmic_pc::Cpu* calling_cpu_ = nullptr;
    QssdUefiMemory memory_;
    QssdUefiGop gop_;
    QssdUefiText text_;
    QssdUefiVariables variables_;
    const std::optional<QssdUefiSecureBoot> secure_boot_;
    QssdUefiTcg2 tcg2_;
    Evidence stats_;
    PrimeUefiTrace trace_;
    bool active_ = false;
    bool rng_available_ = false;
    std::array<FileHandle,handle_count> handles_{};
    std::array<ImageHandle,child_count> images_{};
    std::vector<ImageFrame> frames_;
    std::deque<KeyData> keys_;
    std::optional<KeyWait> key_wait_;
    std::uint32_t shift_state_ = shift_state_valid;
    std::uint8_t toggle_state_ = toggle_state_valid, toggle_pressed_ = 0;
    std::array<std::uint8_t,65536> buffer_{};
    // Where the configuration table lives: the fixed firmware slots until a loader installs
    // another entry, then a RuntimeServicesData page owned by the firmware.
    std::uint64_t config_table_address_ = config_table;
    unsigned tpl_=4, device_path_bytes_=0, target_path_bytes_=0, installer_disk_path_bytes_=0, target_esp_path_bytes_=0;
    std::uint64_t monotonic_ = 0;

    static std::uint64_t get(const std::uint8_t* p,unsigned width) {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < width; ++i) value |= std::uint64_t(p[i]) << (8 * i);
        return value;
    }
    template<std::size_t N> void install(std::uint64_t address,const std::array<std::uint8_t,N>& array) {
        pc_.cpu.memory.write_block(address,array.data(),array.size());
    }
    cosmic_pc::Cpu& service_cpu() noexcept { return calling_cpu_ ? *calling_cpu_ : pc_.cpu; }
    template<typename Visit> bool visit_virtual_ram(std::uint64_t address,std::size_t bytes,bool write,Visit&& visit) {
        if (bytes && (!address || bytes - 1 > UINT64_MAX - address)) return false;
        for (std::size_t done = 0; done < bytes;) {
            const auto linear = address + done;
            const auto chunk = std::min<std::size_t>(bytes - done,QssdUefiMemory::page - (linear & 0xfffU));
            const auto physical = service_cpu().firmware_ram_page(linear,static_cast<unsigned>(chunk),write);
            if (!physical || !memory_.can_access(*physical,chunk)) return false;
            visit(*physical,done,chunk);
            done += chunk;
        }
        return true;
    }
    bool can_store(std::uint64_t address,std::size_t bytes) {
        return stats_.runtime_virtual ? visit_virtual_ram(address,bytes,true,[](auto,auto,auto) {})
                                      : memory_.can_access(address,bytes);
    }
    bool load(std::uint64_t address,std::uint8_t* out,std::size_t bytes) {
        if (stats_.runtime_virtual) return visit_virtual_ram(address,bytes,false,[&](auto phys,auto offset,auto size) {
            pc_.cpu.memory.read_block(phys,out + offset,size);
        });
        if (!memory_.can_access(address,bytes)) return false;
        if (bytes) pc_.cpu.memory.read_block(address,out,bytes);
        return true;
    }
    bool store(std::uint64_t address,const std::uint8_t* source,std::size_t bytes) {
        if (!can_store(address,bytes)) return false;
        if (stats_.runtime_virtual) return visit_virtual_ram(address,bytes,true,[&](auto phys,auto offset,auto size) {
            pc_.cpu.memory.write_block(phys,source + offset,size);
        });
        if (bytes) pc_.cpu.memory.write_block(address,source,bytes);
        return true;
    }
    std::optional<std::uint64_t> number(std::uint64_t address,unsigned width=8) {
        std::array<std::uint8_t,8> data{};
        if (!load(address,data.data(),width)) return std::nullopt;
        return get(data.data(),width);
    }
    bool put_number(std::uint64_t address,std::uint64_t value,unsigned width=8) {
        std::array<std::uint8_t,8> bytes{};
        put(bytes.data(),value,width);
        return store(address,bytes.data(),width);
    }
    std::optional<std::uint64_t> stack(const Arguments& args,unsigned index=0) {
        const auto offset = 40 + index * 8U;
        if (args.sp > UINT64_MAX - offset) return std::nullopt;
        return number(args.sp + offset);
    }
    std::optional<std::u16string> string(std::uint64_t address,unsigned limit=1024) {
        std::u16string result;
        for (unsigned i = 0; i < limit; ++i) {
            const auto code = number(address,2);
            if (!code) return std::nullopt;
            if (*code == 0) return result;
            result.push_back(char16_t(*code));
            address += 2;
        }
        return std::nullopt;
    }
    static std::uint64_t thunk(unsigned id) { return thunks + id * 16; }
    void build_service_tables() {
        static_assert(thunks + (BootModeGet + 1) * 16 <= loaded);
        for (unsigned id = 0; id <= BootModeGet; ++id) {
            // R10 preserves the second EFI x64 argument while DX selects the port.
            std::array<std::uint8_t,16> code{0x49,0x89,0xd2,0xb8,0,0,0,0,
                                              0x66,0xba,0,0,0xef,0xc3,0x90,0x90};
            if (id == ImageReturn || id == ReturnBootImage) code[2] = 0xc2; // Preserve EFI_STATUS.
            put(code.data() + 4,id,4);
            put(code.data() + 10,port,2);
            install(id >= GetTime && id < InputReset ? runtime_thunk(id - GetTime) : thunk(id),code);
        }
        std::array<std::uint8_t,376> bs{};
        for (unsigned i = 0; i < boot_service_count; ++i)
            if (i != 17) put(bs.data() + 24 + i * 8,thunk(i),8);
        header(bs,0x56524553544f4f42ULL);
        install(boot_services,bs);
        std::array<std::uint8_t,136> rt{};
        for (unsigned i = 0; i < 14; ++i) put(rt.data() + 24 + i * 8,runtime_thunk(i),8);
        header(rt,0x56524553544e5552ULL);
        install(runtime_services,rt);
        std::array<std::uint8_t,24> input{};
        put(input.data(),thunk(InputReset),8);
        put(input.data() + 8,thunk(InputRead),8);
        put(input.data() + 16,key_event,8);
        install(console_input,input);
        const std::array<std::uint64_t,6> input_ex{
            thunk(ExReset),thunk(ExRead),key_event_extended,thunk(ExSetState),thunk(ExRegisterNotify),thunk(ExUnregisterNotify)};
        std::array<std::uint8_t,48> protocol_ex{};
        for (unsigned i = 0; i < input_ex.size(); ++i) put(protocol_ex.data() + i * 8,input_ex[i],8);
        install(console_input_extended,protocol_ex);
        std::array<std::uint8_t,80> output{};
        for (unsigned i = 0; i < 9; ++i) put(output.data() + i * 8,thunk(TextReset + i),8);
        put(output.data() + 72,QssdUefiText::mode_address,8);
        install(console_output,output);
        if (rng_available_) {
            std::array<std::uint8_t,16> rng{};
            put(rng.data(),thunk(RngInfo),8);
            put(rng.data() + 8,thunk(RngGet),8);
            install(rng_interface,rng);
        }
        std::array<std::uint8_t,24> boot_mode{};
        put(boot_mode.data(),0x10000,4);
        put(boot_mode.data() + 8,thunk(BootModeSet),8);
        put(boot_mode.data() + 16,thunk(BootModeGet),8);
        install(boot_mode_interface,boot_mode);
        std::array<std::uint8_t,24> adapter_information{};
        put(adapter_information.data(),thunk(HstiGetInformation),8);
        put(adapter_information.data() + 8,thunk(HstiSetInformation),8);
        put(adapter_information.data() + 16,thunk(HstiGetSupportedTypes),8);
        install(hsti_interface,adapter_information);
    }
    static constexpr std::uint64_t runtime_thunk(unsigned slot) noexcept {
        return QssdUefiMemory::runtime_code + 16 * slot;
    }
public:
    // LoadOptions of the image the firmware starts (EFI_LOADED_IMAGE at
    // offsets 48 and 56). A Linux EFI stub reads its command line from here.
    // Set before the image runs; at most 79 characters.
    bool set_load_options(std::u16string_view options) {
        const auto bytes = (options.size() + 1) * 2;
        if (bytes > simple_file - load_options) return false;
        std::vector<std::uint8_t> text(bytes,0);
        for (std::size_t i = 0; i < options.size(); ++i) put(text.data() + 2 * i,options[i],2);
        pc_.cpu.memory.write_block(load_options,text.data(),text.size());
        std::array<std::uint8_t,16> fields{};
        put(fields.data(),options.empty() ? 0 : bytes,4);
        put(fields.data() + 8,options.empty() ? 0 : load_options,8);
        pc_.cpu.memory.write_block(loaded + 48,fields.data(),fields.size());
        return true;
    }
private:
    void build_handles(std::uint64_t image,std::uint64_t bytes) {
        std::array<std::uint8_t,96> li{};
        put(li.data(),0x1000,4); put(li.data() + 16,system_table,8);
        put(li.data() + 24,volume_.files ? volume_handle : 0,8);
        put(li.data() + 32,image_path,8); put(li.data() + 64,image,8); put(li.data() + 72,bytes,8);
        put(li.data() + 80,QssdUefiMemory::LoaderCode,4); put(li.data() + 84,QssdUefiMemory::LoaderData,4);
        install(loaded,li);
        const auto path = volume_.loader.empty() ? std::u16string_view(u"\\EFI\\BOOT\\BOOTX64.EFI") : volume_.loader;
        if (path.size()>(block_media-image_path-10)/2) throw std::runtime_error("Ruta EFI demasiado larga.");
        std::vector<std::uint8_t> image_device_path(8 + (path.size() + 1) * 2);
        image_device_path[0] = 4; image_device_path[1] = 4;
        const auto end = image_device_path.size() - 4;
        put(image_device_path.data() + 2,end,2);
        for (unsigned i = 0; i < path.size(); ++i) put(image_device_path.data() + 4 + i * 2,path[i],2);
        image_device_path[end] = 0x7f; image_device_path[end + 1] = 0xff; image_device_path[end + 2] = 4;
        pc_.cpu.memory.write_block(image_path,image_device_path.data(),image_device_path.size());
        if (target_.disk)
            target_path_bytes_ = install_disk_protocols(target_,target_path,target_media,target_block,target_disk);
        if (installer_disk_.disk)
            installer_disk_path_bytes_ = install_disk_protocols(installer_disk_,installer_disk_path,installer_disk_media,
                                                               installer_disk_block,installer_disk_io);
        std::array<std::uint8_t,16> security{};
        put(security.data(),thunk(StorageSecurityReceive),8);
        put(security.data() + 8,thunk(StorageSecuritySend),8);
        if (installer_storage_security()) install(installer_disk_security,security);
        if (target_storage_security()) install(target_disk_security,security);
        if (target_esp_.disk) {
            target_esp_path_bytes_ = install_disk_protocols(target_esp_,target_esp_path,target_esp_media,
                                                          target_esp_block,target_esp_disk);
            install_partition_info(target_esp_info,target_esp_);
            if (target_esp_.files) install_filesystem(target_esp_fs);
        }
        if (!volume_.files) return;
        install_filesystem(simple_file);
        device_path_bytes_ = install_disk_protocols(volume_,device_path,block_media,block_io,disk_io);
        if (volume_.partition) install_partition_info(volume_partition_info,volume_);
    }
    void install_filesystem(std::uint64_t address) {
        std::array<std::uint8_t,16> fs{};
        put(fs.data(),0x10000,8); put(fs.data() + 8,thunk(OpenVolume),8);
        install(address,fs);
    }
    void install_partition_info(std::uint64_t address,const QssdEfiVolume& volume) {
        std::array<std::uint8_t,144> info{};
        put(info.data(),0x1000,4);
        put(info.data() + 4,2,4); // PARTITION_TYPE_GPT
        info[8] = volume.is_system_partition();
        std::copy(volume.gpt_entry.begin(),volume.gpt_entry.end(),info.begin() + 16);
        install(address,info);
    }
    unsigned install_disk_protocols(const QssdEfiVolume& volume,std::uint64_t path_address,
                                    std::uint64_t media_address,std::uint64_t blocks,std::uint64_t disk) {
        std::array<std::uint8_t,80> path_data{
            2,1,12,0,0xd0,0x41,0x03,0x0a,0,0,0,0, // ACPI PCI root
            1,1,6,0,0,0                          // PCI function
        };
        const auto transport = volume.transport;
        const bool usb3 = transport == QssdEfiVolume::Transport::Usb3;
        switch (transport) {
        case QssdEfiVolume::Transport::Usb3: path_data[17] = QssdUsb3Installer::pci_device; break;
        case QssdEfiVolume::Transport::Nvme: path_data[17] = QssdNvme::pci_device; break;
        case QssdEfiVolume::Transport::Sata: path_data[17] = QssdAhci::pci_device; break;
        case QssdEfiVolume::Transport::Disk: path_data[17] = 2; break;
        }
        auto* hd = path_data.data() + 18;
        if (usb3) {
            hd[0] = 3; hd[1] = 5; hd[2] = 6; // USB port 0, interface 0.
            hd += 6;
        } else if (transport == QssdEfiVolume::Transport::Nvme) {
            constexpr unsigned nsid = 1;
            hd[0] = 3; hd[1] = 23; hd[2] = 16;
            put(hd + 4,nsid,4);
            const auto eui64 = QssdNvme::namespace_eui64(nsid);
            std::copy(eui64.begin(),eui64.end(),hd + 8);
            hd += 16;
        } else if (transport == QssdEfiVolume::Transport::Sata) {
            hd[0] = 3; hd[1] = 18; hd[2] = 10;
            put(hd + 6,0xffff,2); // Port 0, direct attachment, LUN 0.
            hd += 10;
        }
        if (volume.partition) {
            hd[0] = 4; hd[1] = 1; hd[2] = 42;
            put(hd + 4,volume.partition,4);
            put(hd + 8,volume.lba,8);
            put(hd + 16,volume.sectors,8);
            std::copy(volume.identifier.begin(),volume.identifier.end(),hd + 24);
            hd[40] = 2; hd[41] = 2;
            hd += 42;
        }
        hd[0] = 0x7f; hd[1] = 0xff; hd[2] = 4;
        install(path_address,path_data);
        std::array<std::uint8_t,48> media{};
        put(media.data(),media_id,4);
        media[5] = 1;
        media[6] = volume.partition != 0;
        media[7] = !volume.writable;
        media[4] = usb3;
        put(media.data() + 12,512,4); put(media.data() + 16,1,4);
        put(media.data() + 24,volume.sectors - 1,8);
        install(media_address,media);
        std::array<std::uint8_t,48> blk{};
        put(blk.data(),0x10000,8); put(blk.data() + 8,media_address,8);
        for (unsigned i = 0; i < 4; ++i) put(blk.data() + 16 + i * 8,thunk(BlockReset + i),8);
        install(blocks,blk);
        std::array<std::uint8_t,24> dio{};
        put(dio.data(),0x10000,8); put(dio.data() + 8,thunk(DiskRead),8); put(dio.data() + 16,thunk(DiskWrite),8);
        install(disk,dio);
        return hd - path_data.data();
    }

    std::uint64_t open_file(const QssdEfiVolume& volume,QssdFileTree::Index index,std::uint64_t output) {
        if (!memory_.can_access(output,8)) return invalid;
        for (std::size_t i = 0; i < handles_.size(); ++i) {
            if (handles_[i].volume) continue;
            const auto address = file_handles + i * handle_size;
            std::array<std::uint8_t,handle_size> file{};
            put(file.data(),0x10000,8);
            for (unsigned n = 0; n <= FileFlush - FileOpen; ++n)
                put(file.data() + 8 + n * 8,thunk(FileOpen + n),8);
            install(address,file);
            if (!put_number(output,address)) return invalid;
            handles_[i] = {&volume,index,0};
            return success;
        }
        return no_memory;
    }
    FileHandle* file(std::uint64_t address) {
        if (address < file_handles) return nullptr;
        const auto delta = address - file_handles;
        if (delta % handle_size || delta / handle_size >= handles_.size()) return nullptr;
        auto& result = handles_[delta / handle_size];
        return result.volume ? &result : nullptr;
    }
    std::uint64_t status_unsupported(std::uint32_t operation) noexcept {
        ++stats_.unsupported;
        stats_.last_unsupported = operation;
        return unsupported;
    }
    static void describe_variable(PrimeUefiTraceEvent* event,
                                  const std::optional<QssdUefiVariables::Key>& key) noexcept {
        if (!event || !key) return;
        event->guid = key->vendor;
        try { event->variable = key->name; } catch (...) {}
    }
    static void describe_file(PrimeUefiTraceEvent* event,std::u16string_view path,std::uint64_t device) noexcept {
        if (!event) return;
        event->device_handle = device;
        try { event->file_path = path; } catch (...) {}
    }
    void describe_command(std::uint32_t operation,const Arguments& args,PrimeUefiTraceEvent& event) {
        std::uint64_t address = 0;
        switch (operation) {
        case HandleProtocol:
        case OpenProtocol:
        case CloseProtocol:
            address = args.b;
            event.handle = args.a;
            break;
        case LocateHandle:
        case LocateHandleBuffer:
            if (args.a == 2) address = args.b;
            break;
        case LocateProtocol: address = args.a; break;
        case InstallConfigurationTable: address = args.a; break;
        case LoadImage:
            event.handle = args.b;
            event.size_requested = stack(args);
            break;
        case StartImage:
        case ExitImage:
        case UnloadImage:
            event.handle = args.a;
            break;
        }
        Guid guid{};
        if (address && load(address,guid.data(),guid.size())) event.guid = guid;
    }
    std::uint64_t finish_boot_image(std::uint64_t status,PrimeUefiTraceEvent* event) {
        stats_.returned = true;
        stats_.boot_return_status = status;
        if (event) event->handle = image_handle;
        if (status == missing) pc_.host_error = "El cargador EFI terminó con EFI_NOT_FOUND (0x800000000000000e).";
        else if (status == security_violation) pc_.host_error = "El cargador EFI terminó con EFI_SECURITY_VIOLATION (0x800000000000001a).";
        else if (status & high_bit) pc_.host_error = "El cargador EFI terminó con estado " + std::to_string(status);
        return status;
    }
    std::uint64_t call(std::uint32_t operation,PrimeUefiTraceEvent* event) {
        ++stats_.calls;
        if (operation == ReturnBootImage) return finish_boot_image(service_cpu().regs[10],event);
        if (!active_ || (stats_.exited && (operation < GetTime || operation >= InputReset) && operation != ImageReturn))
            return status_unsupported(operation);
        const auto& regs = service_cpu().regs;
        const Arguments args{regs[1],regs[10],regs[8],regs[9],regs[4]};
        if (event) describe_command(operation,args,*event);
        if (operation >= FileOpen && operation <= FileFlush) return file_call(operation,args,event);
        if (operation >= BlockReset && operation <= DiskWrite) return block_call(operation,args);
        if (operation >= TextReset && operation <= TextShowCursor) return text_call(operation,args);
        if (operation >= QssdUefiGop::Query && operation <= QssdUefiGop::Blt) {
            if (!gop_.available() || args.a != QssdUefiGop::interface) return invalid;
            if (operation == QssdUefiGop::Query) return gop_.query(memory_,args.b,args.c,args.d);
            if (operation == QssdUefiGop::Set) return gop_.set_mode(args.b);
            std::array<std::uint64_t,7> terms{args.d};
            for (unsigned i = 1; i < terms.size(); ++i) {
                const auto term = stack(args,i - 1);
                if (!term) return invalid;
                terms[i] = *term;
            }
            return gop_.blit(memory_,args.b,args.c,terms);
        }
        switch (operation) {
        case RaiseTpl: {
            const auto old = tpl_;
            if (args.a >= old && args.a <= 31) tpl_ = static_cast<unsigned>(args.a);
            return old;
        }
        case RestoreTpl:
            if (args.a <= tpl_) tpl_ = static_cast<unsigned>(args.a);
            return success;
        case AllocatePages: return alloc_pages(args,event);
        case FreePages:
            return memory_.free(args.a,args.b,QssdUefiMemory::Owned::Pages) ? success : invalid;
        case GetMemoryMap: return get_memory_map(args);
        case AllocatePool: return alloc_pool(args.a,args.b,args.c);
        case FreePool:
            return memory_.free(args.a,0,QssdUefiMemory::Owned::Pool) ? success : invalid;
        case CheckEvent:
            return args.a != key_event && args.a != key_event_extended ? invalid :
                input_available(args.a) ? success : not_ready;
        case WaitForEvent: return wait_for_input(args);
        case InputReset: case ExReset:
            if (args.a != (operation == InputReset ? console_input : console_input_extended)) return invalid;
            keys_.clear();
            ++stats_.keyboard_resets;
            return success;
        case InputRead: case ExRead: return read_input(operation == ExRead,args);
        case ExSetState: return set_input_state(args);
        case ExRegisterNotify: case ExUnregisterNotify: return status_unsupported(operation);
        case RngInfo: case RngGet: return rng_call(operation,args);
        case BootModeSet: case BootModeGet: return boot_mode_call(operation,args);
        case Tcg2Capability: case Tcg2EventLog: case Tcg2Measure: case Tcg2Submit:
        case Tcg2GetBanks: case Tcg2SetBanks: case Tcg2BankResult:
            return tcg2_call(operation,args);
        case HstiGetInformation: case HstiSetInformation: case HstiGetSupportedTypes:
            return hsti_call(operation,args);
        case HandleProtocol: case OpenProtocol:
            return handle_protocol(operation,args);
        case StorageSecurityReceive: case StorageSecuritySend:
            return storage_security_call(operation,args,event);
        case CloseProtocol: {
            Guid guid{};
            if (!load(args.b,guid.data(),guid.size())) return invalid;
            return protocol(args.a,guid) ? success : missing;
        }
        case LocateProtocol: return locate_protocol(args);
        case InstallConfigurationTable: return install_configuration_table(args.a,args.b);
        case LocateHandle: case LocateHandleBuffer: return locate_handles(operation,args);
        case LocateDevicePath: return locate_path(args);
        case LoadImage: return load_image(args,event);
        case StartImage: return start_image(args);
        case ExitImage:
            if (args.c && !memory_.can_access(args.d,args.c)) return invalid;
            if (frames_.empty() && args.a == image_handle) {
                auto& cpu = service_cpu();
                cpu.set_flag(cosmic_pc::Cpu::IF,false);
                cpu.halted = true;
                return finish_boot_image(args.b,event);
            }
            if (frames_.empty() || frames_.back().handle != args.a) return invalid;
            return return_from_child(args.b,args.c,args.d);
        case UnloadImage: return unload_image(args.a);
        case ImageReturn: return return_from_child(args.b);
        case ExitBootServices: {
            tcg2_.action("Exit Boot Services Invocation");
            if (!is_image(args.a) || args.b != memory_.key()) {
                tcg2_.action("Exit Boot Services Returned with Failure");
                return invalid;
            }
            std::array<std::uint8_t,120> st{};
            pc_.cpu.memory.read_block(system_table,st.data(),st.size());
            std::fill(st.begin() + 40,st.begin() + 88,0); // Console and standard-error handles and interfaces.
            put(st.data() + 96,0,8); // BootServices; RuntimeServices remains valid.
            header(st,system_signature);
            install(system_table,st);
            handles_ = {};
            stats_.exited = true;
            tcg2_.action("Exit Boot Services Returned with Success");
            return success;
        }
        case OpenVolume:
            if (args.a == simple_file && volume_.files) return open_file(volume_,0,args.b);
            if (args.a == target_esp_fs && target_esp_.files) return open_file(target_esp_,0,args.b);
            return invalid;
        case Monotonic: return put_number(args.a,++monotonic_) ? success : invalid;
        case Stall:
            if (args.a > 1000000) return invalid;
            std::this_thread::sleep_for(std::chrono::microseconds(args.a));
            return success;
        case SetWatchdogTimer: return args.a ? status_unsupported(operation) : success;
        case CalculateCrc32: return crc_call(args);
        case CopyMem: return copy_call(args);
        case SetMem: return fill_call(args);
        case GetTime: return get_time(args);
        case SetVirtualAddressMap: return set_virtual_address_map(args);
        case GetVariable: return get_variable(args,event);
        case GetNextVariableName: return get_next_variable(args);
        case SetVariable: return set_variable(args,event);
        case ResetSystem: return reset_system(args.a);
        case QueryVariableInfo: return query_variable(args);
        default: return status_unsupported(operation);
        }
    }
    std::uint64_t reset_system(std::uint64_t type) {
        // C06 supports a full reset and ACPI S5. Warm and platform-specific
        // requests fall back to the full platform reset.
        const auto& output = service_cpu().out_hook;
        if (type > 3) return invalid;
        if (type == 2)
            return output(AcpiC06::pm_control_port,2,(5U << 10) | (1U << 13)) ? success : device_error;
        return output(0x92,1,3) ? success : device_error;
    }
    std::uint64_t alloc_pages(const Arguments& args,PrimeUefiTraceEvent* event) {
        const auto input = number(args.d);
        if (event) {
            event->page_allocation.emplace(PrimeUefiTraceEvent::PageAllocation{
                args.a,args.b,args.c,args.a ? input : std::nullopt,std::nullopt});
        }
        if (!input || args.a > 2 || !QssdUefiMemory::loader_allocatable(args.b) || !args.c) return invalid;
        const auto result = memory_.allocate(args.a,args.b,args.c,*input,QssdUefiMemory::Owned::Pages);
        if (!result) return no_memory;
        ++stats_.allocations;
        if (!put_number(args.d,*result)) return invalid;
        if (event) event->page_allocation->allocated_address = result;
        return success;
    }
    std::uint64_t alloc_pool(std::uint64_t type,std::uint64_t size,std::uint64_t out) {
        if (!QssdUefiMemory::loader_allocatable(type) || !memory_.can_access(out,8) || size > UINT64_MAX - QssdUefiMemory::page)
            return invalid;
        const auto bytes = QssdUefiMemory::up(std::max<std::uint64_t>(size,1));
        const auto result = memory_.allocate(0,type,bytes / QssdUefiMemory::page,0,QssdUefiMemory::Owned::Pool);
        if (!result) return no_memory;
        ++stats_.allocations;
        return put_number(out,*result) ? success : invalid;
    }
    std::uint64_t get_memory_map(const Arguments& args) {
        const auto limit = number(args.a), version = stack(args);
        if (!limit || (args.d && !memory_.can_access(args.d,8)) ||
            !version || (*version && !memory_.can_access(*version,4))) return invalid;
        const auto bytes = memory_.ranges().size() * descriptor_size;
        if (!put_number(args.a,bytes) || (args.d && !put_number(args.d,descriptor_size)) ||
            (*version && !put_number(*version,1,4))) return invalid;
        if (*limit < bytes) return small;
        if (!memory_.can_access(args.b,bytes) || !put_number(args.c,memory_.key())) return invalid;
        auto address = args.b;
        for (const auto& range : memory_.ranges()) {
            std::array<std::uint8_t,descriptor_size> entry{};
            put(entry.data(),range.type,4); put(entry.data() + 8,range.first,8);
            put(entry.data() + 24,(range.end - range.first) / QssdUefiMemory::page,8);
            put(entry.data() + 32,QssdUefiMemory::attributes(range.type),8);
            install(address,entry);
            address += entry.size();
        }
        return success;
    }
    std::uint64_t set_virtual_address_map(const Arguments& args) {
        using Memory = QssdUefiMemory;
        if (!stats_.exited || stats_.runtime_virtual) return status_unsupported(SetVirtualAddressMap);
        if (args.c != 1 || args.b < descriptor_size || args.a % args.b || args.a / args.b > memory_.ranges().size() ||
            args.d > UINT64_MAX - args.a) return invalid;
        std::vector<RuntimeRange> translations;
        for (std::uint64_t offset = 0; offset < args.a; offset += args.b) {
            std::array<std::uint8_t,descriptor_size> desc{};
            if (!visit_virtual_ram(args.d + offset,desc.size(),false,[&](auto phys,auto at,auto size) {
                pc_.cpu.memory.read_block(phys,desc.data() + at,size);
            })) return invalid;
            const auto attribute = get(desc.data() + 32,8);
            if (!(attribute & Memory::runtime_attribute)) continue;
            const auto type = get(desc.data(),4), physical = get(desc.data() + 8,8);
            const auto virt = get(desc.data() + 16,8), pages = get(desc.data() + 24,8);
            const auto range = std::find_if(memory_.ranges().begin(),memory_.ranges().end(),[&](const auto& entry) {
                return entry.type == type && entry.first == physical && (entry.end - entry.first) / Memory::page == pages;
            });
            if (range == memory_.ranges().end() || !Memory::is_runtime(range->type)) return missing;
            const auto bytes = range->end - range->first;
            const auto canonical = [](std::uint64_t value) {
                return (value >> 47) == 0 || (value >> 47) == 0x1ffff;
            };
            if (!virt || virt % Memory::page || virt > UINT64_MAX - bytes || !canonical(virt) ||
                !canonical(virt + bytes - 1) || (attribute & 0x1f) != (Memory::attributes(range->type) & 0x1f)) return invalid;
            for (const auto& mapped : translations)
                if (mapped.physical == physical || (virt < mapped.virtual_base + mapped.bytes && mapped.virtual_base < virt + bytes))
                    return invalid;
            translations.push_back({physical,virt,bytes});
        }
        const auto required = std::count_if(memory_.ranges().begin(),memory_.ranges().end(),[](const auto& range) {
            return QssdUefiMemory::is_runtime(range.type);
        });
        if (translations.size() != static_cast<std::size_t>(required)) return no_mapping;
        const auto mapped_pointer = [&](std::uint64_t phys) {
            for (const auto& range : translations)
                if (phys >= range.physical && phys - range.physical < range.bytes)
                    return range.virtual_base + (phys - range.physical);
            return std::uint64_t(0);
        };
        std::array<std::uint8_t,136> rt{};
        pc_.cpu.memory.read_block(runtime_services,rt.data(),rt.size());
        for (unsigned slot = 0; slot < 14; ++slot) {
            const auto operation = slot + GetTime;
            if (operation == SetVirtualAddressMap || operation == ConvertPointer) continue;
            put(rt.data() + 24 + 8 * slot,mapped_pointer(runtime_thunk(slot)),8);
        }
        header(rt,0x56524553544e5552ULL);
        install(runtime_services,rt);
        std::array<std::uint8_t,120> st{};
        pc_.cpu.memory.read_block(system_table,st.data(),st.size());
        put(st.data() + 24,mapped_pointer(vendor_address),8);
        put(st.data() + 88,mapped_pointer(runtime_services),8);
        put(st.data() + 112,mapped_pointer(config_table_address_),8);
        header(st,system_signature);
        install(system_table,st);
        stats_.runtime_descriptors = static_cast<unsigned>(translations.size());
        stats_.runtime_virtual = true;
        return success;
    }
    std::uint64_t text_call(unsigned operation,const Arguments& args) {
        if (args.a != console_output) return invalid;
        switch (operation) {
        case TextReset: text_.reset(); return success;
        case TextWrite: case TextTest: {
            const auto data = string(args.b);
            if (!data) return invalid;
            if (operation == TextTest)
                return std::all_of(data->begin(),data->end(),QssdUefiText::supports) ? success : unsupported;
            return text_.write(*data) ? success : 1; // EFI_WARN_UNKNOWN_GLYPH.
        }
        case TextQuery:
            if (args.b) return unsupported;
            if (!can_store(args.c,8) || !can_store(args.d,8)) return invalid;
            put_number(args.c,QssdUefiText::columns);
            put_number(args.d,QssdUefiText::rows);
            return success;
        case TextSetMode:
            if (args.b) return unsupported;
            text_.clear(); return success;
        case TextAttribute: return text_.set_attribute(args.b) ? success : unsupported;
        case TextClear: text_.clear(); return success;
        case TextCursor: return text_.set_cursor(args.b,args.c) ? success : unsupported;
        case TextShowCursor: text_.show_cursor(args.b != 0); return success;
        default: return unsupported;
        }
    }
    std::uint64_t rng_call(unsigned operation,const Arguments& args) {
        if (!rng_available_ || args.a != rng_interface) return invalid;
        if (operation == RngInfo) {
            const auto capacity = number(args.b);
            if (!capacity || !put_number(args.b,host_rng_algorithm.size())) return invalid;
            if (*capacity < host_rng_algorithm.size()) return small;
            return store(args.c,host_rng_algorithm.data(),host_rng_algorithm.size()) ? success : invalid;
        }
        if (!args.c || !can_store(args.d,args.c)) return invalid;
        if (args.b) {
            Guid requested{};
            if (!load(args.b,requested.data(),requested.size())) return invalid;
            // The host CSPRNG has its own algorithm identifier.
            if (requested != host_rng_algorithm) return unsupported;
        }
        for (std::uint64_t done = 0; done < args.c;) {
            const auto size = std::min<std::uint64_t>(buffer_.size(),args.c - done);
            if (!host_media::os_random(buffer_.data(),size)) return device_error;
            if (!store(args.d + done,buffer_.data(),size)) return invalid;
            done += size;
        }
        return success;
    }
    std::uint64_t hsti_call(unsigned operation,const Arguments& args) {
        if (args.a != hsti_interface) return invalid;
        const auto return_information = [&](const auto& data,std::uint64_t pointer,std::uint64_t count,std::uint64_t size) {
            if (!can_store(pointer,8) || !can_store(count,8) ||
                std::max(pointer,count) - std::min(pointer,count) < 8) return invalid;
            const auto result = alloc_pool(QssdUefiMemory::BootData,data.size(),pointer);
            if (result != success) return result;
            const auto address = number(pointer);
            if (!address || !store(*address,data.data(),data.size()) || !put_number(count,size)) return invalid;
            return success;
        };
        if (operation == HstiGetSupportedTypes)
            return return_information(QssdUefiHsti::security_guid,args.b,args.c,1);
        Guid type{};
        if (!load(args.b,type.data(),type.size())) return invalid;
        if (type != QssdUefiHsti::security_guid) return unsupported;
        if (operation == HstiSetInformation) return args.c ? protected_media : invalid;
        const auto report = QssdUefiHsti::report(variables_);
        return return_information(report,args.c,args.d,report.size());
    }
    std::uint64_t boot_mode_call(unsigned operation,const Arguments& args) {
        if (args.a != boot_mode_interface) return invalid;
        constexpr std::uint32_t full_os = 0, empty_profile_elements = 1;
        if (operation == BootModeSet) {
            if (number(args.b,4) != full_os) return invalid;
            if (!args.c && !args.d) return success;
            if (!args.c || !args.d) return invalid;
            const auto size = number(args.c,4);
            if (!size) return invalid;
            if (*size > empty_profile_elements) return bad_size;
            return *size && number(args.d,2) == 0 ? success : invalid;
        }
        const auto capacity = number(args.c,4);
        if (!capacity || !can_store(args.b,4)) return invalid;
        if (*capacity < empty_profile_elements)
            return put_number(args.c,empty_profile_elements,4) ? small : invalid;
        if (!can_store(args.d,2)) return invalid;
        put_number(args.b,full_os,4);
        put_number(args.c,empty_profile_elements,4);
        put_number(args.d,0,2);
        return success;
    }
    std::uint64_t tcg2_call(unsigned operation,const Arguments& args) {
        if (args.a != tcg2_interface || !tcg2_.ready()) return invalid;
        switch (operation) {
        case Tcg2Capability: {
            const auto length = number(args.b,1);
            if (!length) return invalid;
            constexpr unsigned minimum = 28, full = 36;
            if (*length < minimum) return put_number(args.b,minimum,1) ? small : invalid;
            const auto written = *length >= full ? full : *length >= 32 ? 32 : minimum;
            std::array<std::uint8_t,full> capability{static_cast<std::uint8_t>(written),1,1,1,1};
            put(capability.data() + 8,QssdUefiTcg2::sha256_bank,4);
            put(capability.data() + 12,QssdUefiTcg2::log_format,4);
            capability[16] = 1;
            put(capability.data() + 18,PrimeTpm::max_command,2);
            put(capability.data() + 20,PrimeTpm::max_response,2);
            put(capability.data() + 24,tcg2_.manufacturer(),4);
            put(capability.data() + 28,1,4);
            put(capability.data() + 32,QssdUefiTcg2::sha256_bank,4);
            return store(args.b,capability.data(),written) ? success : invalid;
        }
        case Tcg2EventLog: {
            const auto truncated = stack(args);
            if (static_cast<std::uint32_t>(args.b) != QssdUefiTcg2::log_format ||
                !truncated || !can_store(*truncated,1) || !can_store(args.c,8) || !can_store(args.d,8))
                return invalid;
            put_number(args.c,tcg2_.log_address()); put_number(args.d,tcg2_.last_entry());
            put_number(*truncated,tcg2_.truncated(),1);
            tcg2_.retrieved();
            return success;
        }
        case Tcg2Measure: return tcg2_measure(args);
        case Tcg2Submit: {
            const auto output = stack(args);
            const auto input_size = static_cast<std::uint32_t>(args.b);
            const auto output_size = static_cast<std::uint32_t>(args.d);
            if (input_size < 10 || input_size > PrimeTpm::max_command || !output ||
                !can_store(*output,std::min<std::size_t>(output_size,PrimeTpm::max_response))) return invalid;
            std::vector<std::uint8_t> command(input_size), response;
            if (!load(args.c,command.data(),command.size())) return invalid;
            if (!tcg2_.submit(command.data(),command.size(),response)) return device_error;
            if (response.size() > output_size) return small;
            return store(*output,response.data(),response.size()) ? success : invalid;
        }
        case Tcg2GetBanks:
            return put_number(args.b,QssdUefiTcg2::sha256_bank,4) ? success : invalid;
        case Tcg2SetBanks:
            return unsupported; // Firmware exposes one fixed SHA-256 bank.
        case Tcg2BankResult:
            if (!can_store(args.b,4) || !can_store(args.c,4)) return invalid;
            put_number(args.b,0,4); put_number(args.c,0,4); // No pending PPI operation.
            return success;
        default: return unsupported;
        }
    }

    std::uint64_t tcg2_measure(const Arguments& args) {
        const auto event_address = stack(args);
        std::array<std::uint8_t,18> header{};
        if (!event_address || !load(*event_address,header.data(),header.size()) ||
            !args.c || !memory_.can_access(args.c,args.d) ||
            (args.b & ~(QssdUefiTcg2::extend_only | QssdUefiTcg2::pe_coff_image)) ||
            get(header.data() + 4,4) != 14 || get(header.data() + 8,2) != 1) return invalid;
        const auto total = get(header.data(),4), pcr = get(header.data() + 10,4), type = get(header.data() + 14,4);
        if (total < header.size() || total > QssdUefiTcg2::log_capacity || pcr > 23 ||
            *event_address > UINT64_MAX - header.size()) return invalid;
        std::vector<std::uint8_t> event(total - header.size());
        if (!load(*event_address + header.size(),event.data(),event.size())) return invalid;
        std::optional<QssdUefiDigest> digest;
        if (args.b & QssdUefiTcg2::pe_coff_image) {
            if (args.d > maximum_pe_file) return unsupported;
            std::vector<std::uint8_t> image(args.d);
            if (!load(args.c,image.data(),image.size())) return invalid;
            digest = qssd_uefi_measure_pe(image);
            if (!digest) return unsupported;
        } else {
            QssdUefiMeasurementHash hash;
            for (std::uint64_t offset = 0; offset < args.d;) {
                const auto bytes = std::min<std::uint64_t>(buffer_.size(),args.d - offset);
                if (!load(args.c + offset,buffer_.data(),bytes) || !hash.add(buffer_.data(),bytes))
                    return device_error;
                offset += bytes;
            }
            digest = hash.finish();
            if (!digest) return device_error;
        }
        const auto result = tcg2_.extend(static_cast<std::uint32_t>(pcr),static_cast<std::uint32_t>(type),
                                        *digest,event.data(),event.size(),args.b & QssdUefiTcg2::extend_only);
        constexpr auto volume_full = high_bit | 11;
        if (result == QssdUefiTcg2::Result::DeviceError) return device_error;
        return result == QssdUefiTcg2::Result::Full ? volume_full : success;
    }

    bool input_available(std::uint64_t event) const {
        if (event == key_event_extended) return !keys_.empty();
        return std::any_of(keys_.begin(),keys_.end(),[](const KeyData& data) { return data.key != 0; });
    }
    bool ready(std::uint64_t index,std::uint64_t event) const {
        return index != no_event && input_available(event);
    }
    std::uint64_t wait_for_input(const Arguments& args) {
        if (tpl_ != 4) return status_unsupported(WaitForEvent);
        if (!args.a || args.a > 64 || !can_store(args.c,8) || !memory_.can_access(args.b,args.a * 8)) return invalid;
        KeyWait wait{args.c,no_event,no_event};
        for (std::uint64_t i = 0; i < args.a; ++i) {
            const auto event = number(args.b + i * 8);
            if (event == key_event) wait.normal = std::min(wait.normal,i);
            else if (event == key_event_extended) wait.extended = std::min(wait.extended,i);
            else return invalid;
        }
        const auto index = input_available(key_event) ? std::min(wait.normal,wait.extended) :
            input_available(key_event_extended) ? wait.extended : no_event;
        if (index != no_event) return put_number(args.c,index) ? success : invalid;
        // Yield between the EFI thunk's OUT and RET until input completes the call.
        key_wait_ = wait;
        pc_.waiting_key = true;
        return not_ready;
    }
    std::uint64_t read_input(bool extended,const Arguments& args) {
        const auto length = extended ? 12 : 4;
        if (args.a != (extended ? console_input_extended : console_input) || !can_store(args.b,length)) return invalid;
        auto key = keys_.begin();
        if (!extended)
            key = std::find_if(key,keys_.end(),[](const KeyData& data) { return data.key != 0; });
        if (key == keys_.end()) return not_ready;
        std::array<std::uint8_t,12> data{};
        put(data.data(),key->key,4);
        if (extended) {
            put(data.data() + 4,key->shift,4);
            data[8] = key->toggle;
        }
        if (!store(args.b,data.data(),length)) return invalid;
        keys_.erase(key);
        ++stats_.keyboard_reads;
        return success;
    }
    std::uint64_t set_input_state(const Arguments& args) {
        if (args.a != console_input_extended) return invalid;
        const auto state = number(args.b,1);
        if (!state) return invalid;
        if (!(*state & toggle_state_valid) || (*state & 0x38)) return unsupported;
        toggle_state_ = static_cast<std::uint8_t>(*state);
        if (!(toggle_state_ & expose_key_state))
            keys_.erase(std::remove_if(keys_.begin(),keys_.end(),[](const KeyData& key) { return !key.key; }),keys_.end());
        return success;
    }
    bool update_key_state(unsigned scan,bool pressed) {
        constexpr std::array<unsigned,10> modifiers{0x36,0x2a,0xe01d,0x1d,0xe038,0x38,0xe05c,0xe05b,0xe05d,0xe037};
        const auto modifier = std::find(modifiers.begin(),modifiers.end(),scan);
        if (modifier != modifiers.end()) {
            const std::uint32_t bit = 1U << (modifier - modifiers.begin());
            const auto before = shift_state_;
            shift_state_ = pressed ? shift_state_ | bit : shift_state_ & ~bit;
            return before != shift_state_;
        }
        const unsigned lock_key = scan == 0x46 ? 1 : scan == 0x45 ? 2 : scan == 0x3a ? 4 : 0;
        if (!lock_key) return false;
        const auto before = toggle_state_;
        if (pressed && !(toggle_pressed_ & lock_key)) toggle_state_ ^= lock_key;
        toggle_pressed_ = pressed ? toggle_pressed_ | lock_key : toggle_pressed_ & ~lock_key;
        return before != toggle_state_;
    }
    static std::uint32_t input_key(unsigned ascii,unsigned scan) noexcept {
        if (ascii == 27 || scan == 0x01) return 0x17;
        if (ascii) return (ascii == '\n' ? '\r' : ascii) << 16;
        if (scan >= 0x3b && scan <= 0x44) return 0x0b + scan - 0x3b;
        switch (scan) {
        case 0x57: return 0x15;
        case 0x58: return 0x16;
        case 0xe048: return 1;
        case 0xe050: return 2;
        case 0xe04d: return 3;
        case 0xe04b: return 4;
        case 0xe047: return 5;
        case 0xe04f: return 6;
        case 0xe052: return 7;
        case 0xe053: return 8;
        case 0xe049: return 9;
        case 0xe051: return 10;
        default: return 0;
        }
    }
    bool is_image(std::uint64_t handle) const {
        return handle == image_handle ||
               (handle >= first_child && handle - first_child < images_.size() && images_[handle - first_child].base);
    }
    bool installer_storage_security() const noexcept {
        return installer_disk_.disk && installer_disk_.transport == QssdEfiVolume::Transport::Usb3;
    }
    bool target_storage_security() const noexcept {
        return target_.disk && target_.transport == QssdEfiVolume::Transport::Nvme;
    }
    std::optional<std::uint64_t> protocol(std::uint64_t handle,const Guid& guid) const noexcept {
        if (handle == tcg2_handle && tcg2_.ready() && guid == QssdUefiTcg2::guid) return tcg2_interface;
        if (handle == console_handle) {
            if (guid == text_input_guid) return console_input;
            if (guid == text_input_extended_guid) return console_input_extended;
            if (guid == text_output_guid) return console_output;
        }
        if (handle == rng_handle && rng_available_ && guid == rng_guid) return rng_interface;
        if (handle == boot_mode_handle && guid == boot_mode_guid) return boot_mode_interface;
        if (handle == hsti_handle && guid == QssdUefiHsti::adapter_guid) return hsti_interface;
        if (handle == target_handle && target_.disk) {
            if (guid == path_guid) return target_path;
            if (guid == block_guid) return target_block;
            if (guid == disk_guid) return target_disk;
            if (guid == storage_security_guid && target_storage_security()) return target_disk_security;
        }
        if (handle == target_esp_handle && target_esp_.disk) {
            if (guid == path_guid) return target_esp_path;
            if (guid == block_guid) return target_esp_block;
            if (guid == disk_guid) return target_esp_disk;
            if (guid == fs_guid && target_esp_.files) return target_esp_fs;
            if (guid == partition_info_guid) return target_esp_info;
            if (guid == QssdEfiVolume::esp_guid) return std::uint64_t{0}; // GUID marker, no interface.
        }
        if (handle == installer_disk_handle && installer_disk_.disk) {
            if (guid == path_guid) return installer_disk_path;
            if (guid == block_guid) return installer_disk_block;
            if (guid == disk_guid) return installer_disk_io;
            if (guid == storage_security_guid && installer_storage_security()) return installer_disk_security;
        }
        if (handle == QssdUefiGop::handle && gop_.available()) {
            if (guid == QssdUefiGop::guid) return QssdUefiGop::interface;
            if (guid == QssdUefiGop::edid_active_guid || guid == QssdUefiGop::edid_discovered_guid)
                return QssdUefiGop::edid_interface;
            if (guid == path_guid) return gop_.controller_path();
        }
        if (guid == loaded_guid && is_image(handle))
            return handle == image_handle ? loaded : child_load_record + (handle - first_child) * child_stride;
        if (handle != volume_handle || !volume_.files) return std::nullopt;
        if (guid == path_guid) return device_path;
        if (guid == fs_guid) return simple_file;
        if (guid == block_guid) return block_io;
        if (guid == disk_guid) return disk_io;
        if (volume_.partition) {
            if (guid == partition_info_guid) return volume_partition_info;
            if (std::equal(guid.begin(),guid.end(),volume_.gpt_entry.begin())) return std::uint64_t{0};
        }
        return std::nullopt;
    }
    std::uint64_t handle_protocol(unsigned operation,const Arguments& args) {
        Guid guid{};
        if (!load(args.b,guid.data(),guid.size())) return invalid;
        const auto value = protocol(args.a,guid);
        if (operation == OpenProtocol) {
            const auto attributes = stack(args,1);
            if (!attributes) return invalid;
            constexpr unsigned test_protocol = 4;
            if (static_cast<std::uint32_t>(*attributes) == test_protocol)
                return value ? success : unsupported;
            if (!value && guid == storage_security_guid) return put_number(args.c,0) ? unsupported : invalid;
        }
        if (!value) return unsupported;
        if (guid == QssdUefiGop::guid) gop_.ensure_active();
        return put_number(args.c,*value) ? success : invalid;
    }
    using HandleList = std::array<std::uint64_t,10 + child_count>;
    unsigned matching_handles(const Guid* guid,HandleList& list) const {
        unsigned found = 0;
        for (auto handle : {image_handle,console_handle,installer_disk_handle,volume_handle,target_handle,
                            rng_handle,boot_mode_handle,hsti_handle,tcg2_handle,target_esp_handle}) {
            if (handle == volume_handle && !volume_.files) continue;
            if (handle == target_handle && !target_.disk) continue;
            if (handle == installer_disk_handle && !installer_disk_.disk) continue;
            if (handle == rng_handle && !rng_available_) continue;
            if (handle == tcg2_handle && !tcg2_.ready()) continue;
            if (handle == target_esp_handle && !target_esp_.disk) continue;
            if (!guid || protocol(handle,*guid)) list[found++] = handle;
        }
        for (std::uint64_t child = first_child; child < first_child + images_.size(); ++child)
            if (is_image(child) && (!guid || protocol(child,*guid))) list[found++] = child;
        return found;
    }
    // UEFI 2.x InstallConfigurationTable: add, replace or (with a null table) remove the entry
    // for a GUID. The fixed slots hold three entries; the first change moves the array to a
    // firmware RuntimeServicesData page, and the system table header is rewritten with its CRC.
    std::uint64_t install_configuration_table(std::uint64_t guid_address,std::uint64_t table) {
        constexpr std::size_t entry = 24, capacity = QssdUefiMemory::page / entry;
        Guid guid{};
        if (!load(guid_address,guid.data(),guid.size())) return invalid;
        std::array<std::uint8_t,120> st{};
        pc_.cpu.memory.read_block(system_table,st.data(),st.size());
        std::uint64_t count = 0;
        for (unsigned i = 0; i < 8; ++i) count |= std::uint64_t(st[104 + i]) << (8 * i);
        if (count > capacity) return invalid;
        std::vector<std::uint8_t> entries(count * entry);
        if (count) pc_.cpu.memory.read_block(config_table_address_,entries.data(),entries.size());
        std::optional<std::size_t> found;
        for (std::size_t i = 0; i < count; ++i)
            if (std::equal(guid.begin(),guid.end(),entries.begin() + i * entry)) { found = i; break; }
        if (!table) {
            if (!found) return missing;
            entries.erase(entries.begin() + *found * entry,entries.begin() + (*found + 1) * entry);
        } else if (found) {
            put(entries.data() + *found * entry + 16,table,8);
        } else {
            if (count + 1 > capacity) return no_memory;
            entries.resize(entries.size() + entry);
            std::copy(guid.begin(),guid.end(),entries.end() - entry);
            put(entries.data() + entries.size() - 8,table,8);
        }
        if (config_table_address_ == config_table) {
            const auto moved = memory_.allocate(0,QssdUefiMemory::RuntimeData,1,0,QssdUefiMemory::Owned::Fixed);
            if (!moved) return no_memory;
            config_table_address_ = *moved;
        }
        std::vector<std::uint8_t> page(QssdUefiMemory::page,0);
        std::copy(entries.begin(),entries.end(),page.begin());
        pc_.cpu.memory.write_block(config_table_address_,page.data(),page.size());
        put(st.data() + 104,entries.size() / entry,8);
        put(st.data() + 112,config_table_address_,8);
        header(st,system_signature);
        install(system_table,st);
        return success;
    }
    std::uint64_t locate_protocol(const Arguments& args) {
        Guid guid{};
        if (args.b || !can_store(args.c,8) || !load(args.a,guid.data(),guid.size())) return invalid;
        HandleList list;
        const auto found = matching_handles(&guid,list);
        if (!found) return put_number(args.c,0) ? missing : invalid;
        // Keep the boot volume first for shared media interfaces; the USB
        // device is the preferred provider of Storage Security on the installer.
        auto handle = list[0];
        if (found > 1) {
            if (protocol(volume_handle,guid)) handle = volume_handle;
            else if (guid != storage_security_guid && protocol(target_handle,guid)) handle = target_handle;
        }
        if (guid == QssdUefiGop::guid) gop_.ensure_active();
        return put_number(args.c,*protocol(handle,guid)) ? success : invalid;
    }
    std::uint64_t locate_handles(unsigned operation,const Arguments& args) {
        Guid guid{};
        if (args.a > 2 || args.a == 1 || (args.a == 2 && !load(args.b,guid.data(),guid.size()))) return invalid;
        const auto buffer = stack(args);
        if (!buffer) return invalid;
        if (operation == LocateHandleBuffer && (!can_store(args.d,8) || !can_store(*buffer,8))) return invalid;
        HandleList list;
        const auto found = matching_handles(args.a == 2 ? &guid : nullptr,list);
        if (!found) return missing;
        const auto bytes = found * 8;
        auto target = *buffer;
        if (operation == LocateHandleBuffer) {
            const auto status = alloc_pool(QssdUefiMemory::BootData,bytes,target);
            if (status) return status;
            target = number(target).value_or(0);
            if (!put_number(args.d,found)) return invalid;
        } else {
            const auto limit = number(args.d);
            if (!limit || !put_number(args.d,bytes)) return invalid;
            if (*limit < bytes) return small;
        }
        if (!memory_.can_access(target,bytes)) return invalid;
        for (unsigned i = 0; i < found; ++i) if (!put_number(target + i * 8,list[i])) return invalid;
        return success;
    }
    std::uint64_t locate_path(const Arguments& args) {
        Guid guid{};
        const auto path = number(args.b);
        if (!path || !load(args.a,guid.data(),guid.size()) || !memory_.can_access(args.c,8)) return invalid;
        const std::array<std::uint64_t,4> handles{volume_handle,target_esp_handle,installer_disk_handle,target_handle};
        const std::array<std::uint64_t,4> addresses{device_path,target_esp_path,installer_disk_path,target_path};
        const std::array<unsigned,4> lengths{device_path_bytes_,target_esp_path_bytes_,installer_disk_path_bytes_,target_path_bytes_};
        for (std::size_t i = 0; i < handles.size(); ++i) {
            const auto bytes = lengths[i];
            if (protocol(handles[i],guid) && matches_path(*path,addresses[i],bytes))
                return put_number(args.b,*path + bytes) && put_number(args.c,handles[i]) ? success : invalid;
        }
        return missing;
    }
    bool matches_path(std::uint64_t guest,std::uint64_t registered,unsigned bytes) {
        std::array<std::uint8_t,80> actual{}, expected{};
        return bytes && load(guest,actual.data(),bytes) && load(registered,expected.data(),bytes) &&
               !std::memcmp(actual.data(),expected.data(),bytes);
    }
    std::optional<ImagePath> file_path(std::uint64_t address,std::uint64_t parent) {
        if (!address) return std::nullopt;
        auto device = parent == image_handle ? 0 : images_[parent - first_child].device;
        if (!device && volume_.files) device = volume_handle;
        if (matches_path(address,target_esp_path,target_esp_path_bytes_)) {
            address += target_esp_path_bytes_;
            device = target_esp_handle;
        } else if (matches_path(address,device_path,device_path_bytes_)) {
            address += device_path_bytes_;
            device = volume_handle;
        }
        constexpr auto max_characters = (child_stride - 128 - 4 - 6) / 2;
        const auto separator = [](char16_t value) { return value == u'\\' || value == u'/'; };
        std::u16string name;
        for (;;) {
            std::array<std::uint8_t,4> node{};
            if (!load(address,node.data(),node.size())) return std::nullopt;
            if (node == std::array<std::uint8_t,4>{0x7f,0xff,4,0} && !name.empty())
                return ImagePath{std::move(name),device};
            const auto length = get(node.data() + 2,2);
            if (node[0] != 4 || node[1] != 4 || length < 8 || (length & 1) ||
                length > 2 * max_characters + 6 || !memory_.can_access(address,length)) return std::nullopt;
            const auto part = string(address + node.size(),(length - node.size()) / 2);
            if (!part || part->size() * 2 + 6 != length) return std::nullopt;
            const bool join = !name.empty() && !separator(name.back()) && !separator(part->front());
            if (name.size() + part->size() + join > max_characters) return std::nullopt;
            if (join) name += u'\\';
            name += *part;
            address += length;
        }
    }
    std::vector<std::uint8_t> measurement_path(std::u16string_view path,std::uint64_t device=volume_handle) {
        if (path.empty()) return {};
        const bool from_esp = device == target_esp_handle;
        const auto prefix = from_esp ? target_esp_path_bytes_ : device_path_bytes_;
        const auto node = 6 + path.size() * 2;
        std::vector<std::uint8_t> result(prefix + node + 4);
        if (prefix) pc_.cpu.memory.read_block(from_esp ? target_esp_path : device_path,result.data(),prefix);
        auto* file = result.data() + prefix;
        file[0] = 4; file[1] = 4; put(file + 2,node,2);
        for (std::size_t i = 0; i < path.size(); ++i) put(file + 4 + i * 2,path[i],2);
        file[node] = 0x7f; file[node + 1] = 0xff; file[node + 2] = 4;
        return result;
    }
    std::uint64_t load_image(const Arguments& args,PrimeUefiTraceEvent* event) {
        const auto bytes = stack(args), output = stack(args,1);
        if (!is_image(args.b) || !bytes || !output || !memory_.can_access(*output,8)) return invalid;
        const auto slot = std::find_if(images_.begin(),images_.end(),[](const auto& image) { return !image.base; });
        if (slot == images_.end()) return no_memory;
        const auto index = static_cast<unsigned>(slot - images_.begin());
        const auto path = file_path(args.c,args.b);
        if (path) describe_file(event,path->name,path->device);
        std::vector<std::uint8_t> file_data;
        if (args.d) {
            if (*bytes < 256 || *bytes > maximum_pe_file || !memory_.can_access(args.d,*bytes)) return bad_size;
            file_data.resize(*bytes);
            if (!load(args.d,file_data.data(),file_data.size())) return invalid;
        } else {
            if (!path) return missing;
            const auto* files = path->device == target_esp_handle ? target_esp_.files : volume_.files;
            if (!files) return missing;
            const auto file = files->find(path->name);
            if (!file || files->entries()[*file].directory) return missing;
            const auto size = files->entries()[*file].bytes;
            if (size < 256 || size > maximum_pe_file) return bad_size;
            file_data.resize(size);
            if (!files->read(*file,0,file_data.data(),file_data.size())) return device_error;
        }
        std::optional<std::uint64_t> base;
        auto pages = std::uint64_t(0);
        try {
            if (secure_boot_ && secure_boot_->verify(file_data) != QssdUefiSecureBoot::Result::allowed)
                return security_violation;
            auto image = QssdUefiImage::executable(file_data);
            pages = QssdUefiMemory::up(image.memory.size()) / QssdUefiMemory::page;
            const auto owner = QssdUefiMemory::Owned::Pages;
            base = memory_.allocate(2,QssdUefiMemory::LoaderCode,pages,image.base,owner);
            if (!base) base = memory_.allocate(0,QssdUefiMemory::LoaderCode,pages,0,owner);
            if (!base) return no_memory;
            if (image.base != *base) image = QssdUefiImage::executable(file_data,*base);
            if (!store(*base,image.memory.data(),image.memory.size()))
                throw std::runtime_error("La memoria del cargador EFI dejó de ser accesible.");
            if (tcg2_.ready()) {
                const auto digest = qssd_uefi_measure_pe(file_data);
                if (!digest || !tcg2_.image(*digest,image.base,image.memory.size(),image.link_address,
                                            measurement_path(path ? std::u16string_view(path->name) : std::u16string_view{},
                                                             path ? path->device : 0)))
                    throw std::runtime_error("El TPM 2.0 no pudo medir la imagen EFI.");
            }
            publish_image(index,args.b,image,path);
            if (!put_number(*output,first_child + index))
                throw std::runtime_error("El identificador de imagen EFI dejó de ser accesible.");
            *slot = {*base,pages,image.entry,path ? path->device : 0,false};
        } catch (const std::runtime_error&) {
            if (base) memory_.free(*base,pages,QssdUefiMemory::Owned::Pages);
            return load_error;
        } catch (const std::bad_alloc&) {
            if (base) memory_.free(*base,pages,QssdUefiMemory::Owned::Pages);
            return no_memory;
        }
        ++stats_.allocations;
        return success;
    }
    void publish_image(unsigned index,std::uint64_t parent,const QssdEfiImage& image,
                       const std::optional<ImagePath>& path) {
        const auto address = child_load_record + index * child_stride;
        std::array<std::uint8_t,child_stride> record{};
        put(record.data(),0x1000,4); put(record.data() + 8,parent,8);
        put(record.data() + 16,system_table,8);
        put(record.data() + 24,path ? path->device : 0,8);
        put(record.data() + 64,image.base,8); put(record.data() + 72,image.memory.size(),8);
        put(record.data() + 80,QssdUefiMemory::LoaderCode,4); put(record.data() + 84,QssdUefiMemory::LoaderData,4);
        if (path) {
            put(record.data() + 32,address + 128,8);
            auto* node = record.data() + 128;
            const auto size = 6 + path->name.size() * 2;
            node[0] = 4; node[1] = 4; put(node + 2,size,2);
            for (std::size_t i = 0; i < path->name.size(); ++i) put(node + 4 + i * 2,path->name[i],2);
            node[size] = 0x7f; node[size + 1] = 0xff; node[size + 2] = 4;
        }
        install(address,record);
    }
    std::uint64_t start_image(const Arguments& args) {
        if (args.a == image_handle || !is_image(args.a) || args.sp < 8 ||
            !memory_.can_access(args.sp - 8,16) || (args.b && !memory_.can_access(args.b,8)) ||
            (args.c && !memory_.can_access(args.c,8))) return invalid;
        auto& image = images_[args.a - first_child];
        if (image.started || (args.sp & 15U) != 8) return invalid;
        const auto ip = number(args.sp);
        if (!ip) return invalid;
        frames_.push_back({args.a,args.sp,*ip,args.b,args.c});
        std::array<std::uint8_t,16> jump{};
        put(jump.data(),image.entry,8); put(jump.data() + 8,thunk(ImageReturn),8);
        if (!store(args.sp - 8,jump.data(),jump.size())) {
            frames_.pop_back();
            return invalid;
        }
        image.started = true;
        auto& regs = service_cpu().regs;
        regs[4] = args.sp - 8;
        regs[1] = args.a;
        regs[2] = system_table;
        return success;
    }
    std::uint64_t return_from_child(std::uint64_t status,std::uint64_t bytes=0,std::uint64_t data=0) {
        if (frames_.empty()) return invalid;
        const auto frame = frames_.back();
        if (!put_number(frame.sp,frame.ip)) return invalid;
        if ((frame.exit_size && !put_number(frame.exit_size,bytes)) ||
            (frame.exit_data && !put_number(frame.exit_data,data))) status = invalid;
        frames_.pop_back();
        service_cpu().regs[4] = frame.sp;
        return status;
    }
    std::uint64_t unload_image(std::uint64_t handle) {
        if (handle == image_handle || !is_image(handle)) return invalid;
        if (std::any_of(frames_.begin(),frames_.end(),[handle](const auto& frame) { return frame.handle == handle; }))
            return invalid;
        auto& image = images_[handle - first_child];
        if (!memory_.free(image.base,image.pages,QssdUefiMemory::Owned::Pages)) return invalid;
        image = {};
        return success;
    }
    std::uint64_t file_call(unsigned operation,const Arguments& args,PrimeUefiTraceEvent* event) {
        auto* handle = file(args.a);
        if (!handle) return invalid;
        const auto& volume = *handle->volume;
        const auto& current = volume.files->entries()[handle->index];
        switch (operation) {
        case FileOpen: {
            if (args.d != 1) return protected_media;
            const auto name = string(args.c);
            if (!name || !current.directory) return invalid;
            describe_file(event,*name,&volume == &target_esp_ ? target_esp_handle : volume_handle);
            const auto index = volume.files->find(*name,handle->index);
            return index ? open_file(volume,*index,args.b) : missing;
        }
        case FileClose: *handle = {}; return success;
        case FileDelete: *handle = {}; return 2; // EFI_WARN_DELETE_FAILURE
        case FileWrite: case FileSetInfo: return protected_media;
        case FileFlush: return success;
        case FileGetPosition:
            if (current.directory) return unsupported;
            return put_number(args.b,handle->offset) ? success : invalid;
        case FileSetPosition:
            if (current.directory && args.b) return unsupported;
            handle->offset = args.b == UINT64_MAX ? current.bytes : args.b;
            return success;
        case FileGetInfo: return file_info(volume,handle->index,args);
        case FileRead: return file_read(*handle,args);
        default: return status_unsupported(operation);
        }
    }
    std::uint64_t write_info(const QssdFileTree& files,QssdFileTree::Index index,std::uint64_t size_ptr,std::uint64_t to) {
        const auto& entry = files.entries()[index];
        std::array<std::uint8_t,592> info{};
        const auto bytes = 80 + (entry.name.size() + 1) * 2;
        put(info.data(),bytes,8); put(info.data() + 8,entry.bytes,8); put(info.data() + 16,entry.bytes,8);
        put(info.data() + 72,entry.directory ? 0x11 : 0x01,8);
        for (std::size_t i = 0; i < entry.name.size(); ++i) put(info.data() + 80 + i * 2,entry.name[i],2);
        return copy_info(size_ptr,to,info.data(),bytes);
    }
    std::uint64_t copy_info(std::uint64_t size_ptr,std::uint64_t to,const std::uint8_t* data,std::size_t bytes) {
        const auto capacity = number(size_ptr);
        if (!capacity || !put_number(size_ptr,bytes)) return invalid;
        if (*capacity < bytes) return small;
        return store(to,data,bytes) ? success : invalid;
    }
    std::uint64_t file_info(const QssdEfiVolume& volume,QssdFileTree::Index index,const Arguments& args) {
        Guid kind{};
        if (!load(args.b,kind.data(),kind.size())) return invalid;
        if (kind == file_info_guid) return write_info(*volume.files,index,args.c,args.d);
        if (kind != fs_info_guid) return unsupported;
        constexpr char16_t label[] = u"REVERSE QSSD";
        std::array<std::uint8_t,36 + sizeof(label)> info{};
        put(info.data(),info.size(),8); info[8] = 1;
        put(info.data() + 16,volume.sectors * 512,8);
        put(info.data() + 32,512,4);
        for (unsigned i = 0; i < sizeof(label) / 2; ++i) put(info.data() + 36 + i * 2,label[i],2);
        return copy_info(args.c,args.d,info.data(),info.size());
    }
    std::uint64_t file_read(FileHandle& handle,const Arguments& args) {
        const auto size = number(args.b);
        if (!size) return invalid;
        const auto& volume = *handle.volume;
        const auto& entry = volume.files->entries()[handle.index];
        if (entry.directory && handle.offset < entry.children.size()) {
            const auto status = write_info(*volume.files,entry.children[handle.offset],args.b,args.c);
            if (!status) ++handle.offset;
            return status;
        }
        const auto available = !entry.directory && handle.offset < entry.bytes ? entry.bytes - handle.offset : 0;
        const auto bytes = std::min(*size,available);
        if (!memory_.can_access(args.c,bytes)) return invalid;
        for (std::uint64_t done = 0; done < bytes;) {
            const auto n = std::min<std::uint64_t>(buffer_.size(),bytes - done);
            if (!volume.files->read(handle.index,handle.offset + done,buffer_.data(),n) ||
                !store(args.c + done,buffer_.data(),n)) return device_error;
            if (volume.source_media) {
                if (const auto source = volume.files->source_offset(handle.index,handle.offset + done,n))
                    pc_.defer_media_reference(args.c + done,*source,buffer_.data(),n);
            }
            done += n;
        }
        if (!put_number(args.b,bytes)) return invalid;
        handle.offset += bytes;
        stats_.file_bytes += bytes;
        return success;
    }
    std::uint64_t block_call(unsigned operation,const Arguments& args) {
        const bool blocks = operation < DiskRead;
        const bool target_disk_call = args.a == (blocks ? target_block : target_disk);
        const bool installer_disk_call = args.a == (blocks ? installer_disk_block : installer_disk_io);
        const bool target_esp_call = args.a == (blocks ? target_esp_block : target_esp_disk);
        const auto& volume = target_esp_call ? target_esp_ : target_disk_call ? target_ :
                             installer_disk_call ? installer_disk_ : volume_;
        if (!volume.disk || (!target_disk_call && !installer_disk_call &&
            !target_esp_call && args.a != (blocks ? block_io : disk_io))) return invalid;
        if (operation == BlockReset) return success;
        if (operation == BlockFlush) return !volume.writable || volume.disk->flush() ? success : device_error;
        if (args.b != media_id) return media_changed;
        const bool write = operation == BlockWrite || operation == DiskWrite;
        if (write && !volume.writable) return protected_media;
        const auto target = stack(args);
        if (!target) return invalid;
        if (blocks && ((args.d % 512) || args.c > UINT64_MAX / 512)) return bad_size;
        const auto offset = blocks ? args.c * 512 : args.c;
        const auto size = volume.sectors * 512;
        if (offset > size || args.d > size - offset || !memory_.can_access(*target,args.d))
            return invalid;
        if (!args.d) return success;
        if (write) {
            // Keep each firmware write as one recoverable QSSD transaction.
            if (args.d > (4U << 20)) return bad_size;
            std::vector<std::uint8_t> data(args.d);
            if (!load(*target,data.data(),data.size()) ||
                !volume.disk->write_bytes(volume.lba * 512 + offset,data.size(),data.data())) return device_error;
            ++stats_.target_writes;
            return success;
        }
        const auto disk_offset = volume.lba * 512 + offset;
        for (std::uint64_t done = 0; done < args.d;) {
            const auto address = *target + done;
            const auto page_offset = address % QssdUefiMemory::page;
            const auto n = std::min<std::uint64_t>(buffer_.size() - page_offset,args.d - done);
            if (!volume.disk->read_bytes(disk_offset + done,buffer_.data(),n) ||
                !store(address,buffer_.data(),n)) return device_error;
            if (volume.source_media) {
                if (const auto original = volume.source_media->source_offset(disk_offset + done,n))
                    pc_.defer_media_reference(address,*original,buffer_.data(),n,4U << 20);
            }
            done += n;
        }
        if (volume.disk == target_.disk) {
            ++stats_.target_reads; stats_.target_bytes += args.d;
        } else {
            ++stats_.block_reads; stats_.block_bytes += args.d;
        }
        return success;
    }
    std::uint64_t storage_security_call(unsigned operation,const Arguments& args,PrimeUefiTraceEvent* event) {
        const bool installer = args.a == installer_disk_security;
        if (!installer && args.a != target_disk_security) return invalid;
        const auto& volume = installer ? installer_disk_ : target_;
        if (event) event->handle = installer ? installer_disk_handle : target_handle;
        if (!volume.disk) return no_media;
        if (!(installer ? installer_storage_security() : target_storage_security())) return unsupported;
        const auto requested_media = static_cast<std::uint32_t>(args.b);
        if (requested_media != media_id) return media_changed;

        const auto specific = stack(args,0), capacity = stack(args,1), payload = stack(args,2);
        if (!specific || !capacity || !payload || !can_store(*payload,*capacity)) return invalid;
        // EFI passes the two bytes of the receive page in SCSI (big-endian) order.
        const auto encoded_page = static_cast<std::uint16_t>(*specific);
        const auto page = static_cast<std::uint16_t>((encoded_page >> 8) | (encoded_page << 8));
        const auto protocol_id = static_cast<std::uint8_t>(args.d);
        if (event) {
            event->size_requested = capacity;
            event->storage_security = PrimeUefiTraceEvent::StorageSecurityRequest{requested_media,protocol_id,page};
        }
        if (operation == StorageSecuritySend) return device_error;

        const auto transferred = stack(args,3);
        if (!transferred || (*capacity && !*transferred) ||
            (*transferred && !can_store(*transferred,8))) return invalid;
        const auto response = qssd_storage_security::receive(protocol_id,page);
        if (!response) return device_error;

        std::array<std::uint8_t,qssd_storage_security::ReceiveResponse::maximum_bytes> bytes{};
        const auto count = std::min<std::uint64_t>(*capacity,response->bytes);
        response->project(bytes.data(),count);
        if (!store(*payload,bytes.data(),count) || (*transferred && !put_number(*transferred,count)))
            return invalid;
        if (event) event->size_returned = count;
        return count < response->bytes ? warn_buffer_too_small : success;
    }
    std::uint64_t crc_call(const Arguments& args) {
        if (!memory_.can_access(args.a,args.b) || !memory_.can_access(args.c,4)) return invalid;
        std::uint32_t crc = 0;
        for (std::uint64_t done = 0; done < args.b;) {
            const auto n = std::min<std::uint64_t>(buffer_.size(),args.b - done);
            if (!load(args.a + done,buffer_.data(),n)) return invalid;
            crc = crc32(crc,buffer_.data(),n);
            done += n;
        }
        return put_number(args.c,crc,4) ? success : invalid;
    }
    std::uint64_t copy_call(const Arguments& args) {
        if (!memory_.can_access(args.a,args.c) || !memory_.can_access(args.b,args.c)) return invalid;
        const auto backwards = args.a > args.b && args.a - args.b < args.c;
        for (std::uint64_t done = 0; done < args.c;) {
            const auto n = std::min<std::uint64_t>(buffer_.size(),args.c - done);
            const auto offset = backwards ? args.c - done - n : done;
            if (!load(args.b + offset,buffer_.data(),n) || !store(args.a + offset,buffer_.data(),n)) return invalid;
            done += n;
        }
        return success;
    }
    std::uint64_t fill_call(const Arguments& args) {
        if (!memory_.can_access(args.a,args.b)) return invalid;
        pc_.cpu.memory.fill(args.a,std::uint8_t(args.c),args.b);
        return success;
    }
    std::uint64_t get_time(const Arguments& args) {
        std::array<std::uint8_t,16> time{};
        std::array<std::uint8_t,12> capabilities{};
        if (!can_store(args.a,time.size()) || (args.b && !can_store(args.b,capabilities.size()))) return invalid;
        const auto now = std::time(nullptr);
        std::tm utc{};
#if defined(_WIN32)
        if (gmtime_s(&utc,&now)) return device_error;
#else
        if (!gmtime_r(&now,&utc)) return device_error;
#endif
        put(time.data(),utc.tm_year + 1900,2);
        time[2] = utc.tm_mon + 1;
        time[3] = utc.tm_mday;
        time[4] = utc.tm_hour;
        time[5] = utc.tm_min;
        time[6] = std::min(utc.tm_sec,59);
        if (!store(args.a,time.data(),time.size())) return invalid;
        if (args.b) {
            put(capabilities.data(),1,4); // One reading per second.
            if (!store(args.b,capabilities.data(),capabilities.size())) return invalid;
        }
        return success;
    }
    std::optional<QssdUefiVariables::Key> variable_key(std::uint64_t name_address,std::uint64_t guid_address,
                                                       unsigned limit=QssdUefiVariables::max_name + 1) {
        auto name = string(name_address,limit);
        QssdUefiVariables::Key key;
        if (!name || !load(guid_address,key.vendor.data(),key.vendor.size())) return std::nullopt;
        key.name = std::move(*name);
        return key;
    }
    std::uint64_t get_variable(const Arguments& args,PrimeUefiTraceEvent* event) {
        const auto key = variable_key(args.a,args.b);
        const auto capacity = number(args.d);
        const auto data = stack(args);
        if (event) {
            describe_variable(event,key);
            event->size_requested = capacity;
            if (data) event->data_buffer = *data != 0;
            event->attributes_buffer = args.c != 0;
        }
        if (!key || !capacity || !data || !can_store(args.d,8) || (args.c && !can_store(args.c,4)))
            return invalid;
        QssdUefiVariables::Value value{};
        auto bytes = *capacity;
        const auto status = variables_.read(*key,stats_.exited,value,bytes);
        if (status != success && status != small) return status;
        if (status == success && !can_store(*data,value.data.size())) return invalid;
        if (!put_number(args.d,bytes) || (args.c && !put_number(args.c,value.attributes,4)))
            return invalid;
        if (event) {
            event->size_returned = bytes;
            if (args.c) event->attributes = value.attributes;
        }
        if (status == small) return small;
        return store(*data,value.data.data(),value.data.size()) ? success : invalid;
    }
    std::uint64_t get_next_variable(const Arguments& args) {
        const auto capacity = number(args.a);
        if (!capacity || *capacity < 2 || !can_store(args.a,8)) return invalid;
        const auto limit = std::min<std::uint64_t>(*capacity / 2,QssdUefiVariables::max_name + 1);
        const auto prior = variable_key(args.b,args.c,static_cast<unsigned>(limit));
        if (!prior) return invalid;
        QssdUefiVariables::Key result;
        const auto status = variables_.next(*prior,stats_.exited,result);
        if (status != success) return status;
        const auto bytes = (result.name.size() + 1) * 2;
        if (*capacity < bytes) return put_number(args.a,bytes) ? small : invalid;
        if (!can_store(args.b,bytes) || !can_store(args.c,result.vendor.size())) return invalid;
        std::array<std::uint8_t,(QssdUefiVariables::max_name+1)*2> name{};
        for (std::size_t i = 0; i < result.name.size(); ++i) put(name.data() + i * 2,result.name[i],2);
        return put_number(args.a,bytes) && store(args.b,name.data(),bytes) &&
               store(args.c,result.vendor.data(),result.vendor.size()) ? success : invalid;
    }
    std::uint64_t set_variable(const Arguments& args,PrimeUefiTraceEvent* event) {
        const auto key = variable_key(args.a,args.b);
        const auto data = stack(args);
        if (event) {
            describe_variable(event,key);
            event->size_requested = args.d;
            event->attributes = static_cast<std::uint32_t>(args.c);
            if (data) event->data_buffer = *data != 0;
        }
        if (!key || !data || args.d > QssdUefiVariables::max_data) return invalid;
        std::vector<std::uint8_t> value(static_cast<std::size_t>(args.d));
        if (!load(*data,value.data(),value.size())) return invalid;
        return variables_.set(*key,static_cast<std::uint32_t>(args.c),std::move(value),stats_.exited);
    }
    std::uint64_t query_variable(const Arguments& args) {
        if (!can_store(args.b,8) || !can_store(args.c,8) || !can_store(args.d,8)) return invalid;
        QssdUefiVariables::Capacity capacity{};
        const auto status = variables_.capacity(static_cast<std::uint32_t>(args.a),stats_.exited,capacity);
        if (status != success) return status;
        return put_number(args.b,capacity.maximum) && put_number(args.c,capacity.remaining) &&
               put_number(args.d,capacity.variable) ? success : invalid;
    }
};

} // namespace reverse_windows
