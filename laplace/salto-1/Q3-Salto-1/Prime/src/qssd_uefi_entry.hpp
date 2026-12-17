#pragma once

#include "pc_machine.hpp"
#include "qssd_uefi_image.hpp"
#include "qssd_uefi_services.hpp"

namespace reverse_windows {

// Enter the original x64 EFI application with the firmware tables installed.
class QssdUefiEntry final {
public:
    static constexpr auto system_table = QssdUefiServices::system_table;

    explicit QssdUefiEntry(cosmic_pc::PcMachine& pc,std::filesystem::path variable_backing={},
                           PrimeTpm* tpm=nullptr,std::optional<QssdUefiSecureBoot> secure_boot=std::nullopt)
        : pc_(pc),services_(pc,std::move(variable_backing),tpm,std::move(secure_boot)) {}
    const auto& evidence() const noexcept { return services_.evidence(); }
    const auto& graphics() const noexcept { return services_.graphics(); }
    bool has_console_input() const noexcept { return services_.has_console_input(); }
    bool set_load_options(std::u16string_view options) { return services_.set_load_options(options); }
    bool secure_boot_enabled() const noexcept { return services_.secure_boot_policy() != nullptr; }
    void set_trace(PrimeUefiTrace trace) { services_.set_trace(std::move(trace)); }
    std::uint64_t tpm_event_log_address() const noexcept { return services_.tpm_event_log_address(); }
    void key(unsigned ascii,unsigned scan,bool pressed=true) { services_.key(ascii,scan,pressed); }

    void boot(QssdInstallerMedia& disk,bool usb3=false,BlockDisk* target=nullptr,
              QssdEfiVolume::Transport target_transport=QssdEfiVolume::Transport::Nvme) {
        const auto transport = usb3 ? QssdEfiVolume::Transport::Usb3 : QssdEfiVolume::Transport::Nvme;
        start(QssdUefiImage::boot_image(disk,loader_base,services_.tpm_requested(),services_.secure_boot_policy()),
              QssdEfiVolume::installer(disk,transport),"qssd-uefi",target,target_transport);
    }
    void boot_usb(QssdEfiVolume volume,BlockDisk* target,QssdEfiVolume::Transport transport) {
        if (!volume.files || volume.loader.empty() || !volume.source_media || volume.writable)
            throw std::invalid_argument("Falta una partición EFI en el medio USB.");
        start(QssdUefiImage::boot_image(*volume.files,volume.loader,loader_base,services_.tpm_requested(),
                                       services_.secure_boot_policy()),
              volume,"qssd-uefi",target,transport);
    }
    auto select_disk(BlockDisk& disk) { return services_.select_disk(disk); }

    void boot(QssdEfiVolume volume) {
        if (!volume.files || volume.loader.empty())
            throw std::invalid_argument("Falta una partición EFI de arranque en QSSD.");
        start(QssdUefiImage::boot_image(*volume.files,volume.loader,loader_base,services_.tpm_requested(),
                                       services_.secure_boot_policy()),
              volume,"qssd-uefi-installed",volume.disk,volume.transport);
    }
    void self_test() {
        if (secure_boot_enabled()) throw std::invalid_argument("La prueba interna no usa una imagen EFI firmada.");
        constexpr std::uint64_t base = 0x100000;
        QssdEfiImage program{std::vector<std::uint8_t>(4096),base,base};
        // The test uses the AMD64 EFI ABI and the real console protocol.
        constexpr std::array<std::uint8_t,26> code{
            0x48,0x8b,0x4a,0x40,0x48,0x8b,0x41,0x08,0x48,0x8d,0x15,0xf1,0,0,0,
            0x48,0x83,0xec,0x28,0xff,0xd0,0x48,0x83,0xc4,0x28,0xc3};
        std::copy(code.begin(),code.end(),program.memory.begin());
        constexpr char16_t message[] = u"UEFI x64 listo";
        for (unsigned i = 0; i < sizeof(message) / sizeof(message[0]); ++i)
            QssdUefiServices::put(program.memory.data() + 256 + i * 2,message[i],2);
        start(program,{},"qssd-uefi-check");
    }

private:
    // The boot application may request pages at fixed addresses just above 1 MiB.
    static constexpr std::uint64_t loader_base = 16ULL << 20;

    void start(const QssdEfiImage& image,QssdEfiVolume volume,const char* boot_kind,BlockDisk* target=nullptr,
               QssdEfiVolume::Transport target_transport=QssdEfiVolume::Transport::Disk) {
        auto& cpu = pc_.cpu;
        constexpr auto gib = 1ULL << 30;
        const auto mapped = std::max<std::uint64_t>(cpu.memory.size(),4 * gib);
        const auto directories = (mapped + gib - 1) / gib;
        const auto tables = QssdUefiMemory::up(image.base + image.memory.size());
        const auto tables_end = tables + (directories - 1) * QssdUefiMemory::page;
        if (tables_end > cpu.memory.size()) throw std::runtime_error("RAM insuficiente para la aplicación EFI.");

        pc_.reserve_pci_mmio(true);
        const auto reset = reset_program();
        pc_.boot_firmware(reset_address,reset);
        cpu.write64(0x1000,0x2003);
        for (std::uint64_t index = 0; index < directories; ++index) {
            const auto address = index ? tables + (index - 1) * QssdUefiMemory::page : 0x3000;
            std::array<std::uint8_t,QssdUefiMemory::page> directory{};
            for (unsigned page = 0; page < 512; ++page)
                QssdUefiServices::put(directory.data() + page * 8,(index * gib + (std::uint64_t(page) << 21)) | 0x83,8);
            cpu.memory.write_block(address,directory.data(),directory.size());
            cpu.write64(0x2000 + index * 8,address | 3);
        }
        cpu.memory.invalidate_page_tables();
        for (unsigned steps = 0; steps < 96 && !cpu.is_long_mode() && !cpu.fault; ++steps) pc_.run(1);
        if (!cpu.is_long_mode() || cpu.fault)
            throw std::runtime_error("Mundo X no pudo iniciar el firmware EFI x64.");
        cpu.memory.write_block(image.base, image.memory.data(), image.memory.size());
        services_.initialize(volume,image.base,image.memory.size(),tables_end,target,target_transport);
        if (boot_kind != std::string_view("qssd-uefi-check")) services_.begin_tpm(reset_address,reset,image);
        install_tables(cpu,services_.configuration_table_count());
        cpu.eip = image.entry;
        cpu.regs[cosmic_pc::Cpu::ECX] = QssdUefiServices::image_handle;
        cpu.regs[cosmic_pc::Cpu::EDX] = system_table;
        cpu.regs[cosmic_pc::Cpu::ESP] = 0x9dff8;
        cpu.write64(0x9dff8, return_from_image);
        cpu.eflags = 2;
        cpu.halted = false;
        pc_.boot_kind = boot_kind;
    }

    static constexpr std::uint16_t reset_address = 0x7000;
    static constexpr std::uint64_t conout = QssdUefiServices::console_output,
        vendor = QssdUefiServices::vendor_address,
        return_from_image = 0x80760;
    cosmic_pc::PcMachine& pc_;
    QssdUefiServices services_;

    // The x86 reset program establishes flat segments and enters long mode.
    // Mundo X provides A20 and the firmware's own page tables at reset.
    static std::vector<std::uint8_t> reset_program() {
        std::vector<std::uint8_t> code;
        const auto emit = [&](std::initializer_list<std::uint8_t> bytes) {
            code.insert(code.end(),bytes);
        };
        const auto number = [&](std::uint64_t value,unsigned width) {
            const auto position = code.size();
            code.resize(position + width);
            QssdUefiServices::put(code.data() + position,value,width);
            return position;
        };
        const auto patch = [&](std::size_t offset,std::size_t target,unsigned width) {
            QssdUefiServices::put(code.data() + offset,reset_address + target,width);
        };
        emit({0xfa,0x31,0xc0,0x8e,0xd8}); // CLI, zero DS, LGDT with a 32-bit base.
        emit({0x66,0x0f,0x01,0x16});
        const auto gdtr_pointer = number(0,2);
        emit({0x0f,0x20,0xc0,0x0c,0x01,0x0f,0x22,0xc0,0x66,0xea});
        const auto protected_pointer = number(0,4);
        number(8,2);
        const auto protected_entry = code.size();
        emit({0x66,0xb8,0x10,0,0x8e,0xd8,0x8e,0xc0,0x8e,0xd0});
        emit({0xb8}); number(0x620,4); emit({0x0f,0x22,0xe0}); // PAE and XMM state.
        emit({0xb8}); number(0x1000,4); emit({0x0f,0x22,0xd8}); // CR3.
        emit({0xb9}); number(0xc0000080,4); emit({0x0f,0x32,0x0d});
        number(0x100,4); emit({0x0f,0x30}); // EFER.LME.
        emit({0x0f,0x20,0xc0,0x0d}); number(0x80010000,4);
        emit({0x0f,0x22,0xc0,0xea}); // PG, WP and a far jump to CS.L.
        const auto long_pointer = number(0,4);
        number(0x18,2);
        const auto long_entry = code.size();
        emit({0xfa,0xf4});
        const auto gdt = code.size();
        number(0,8);
        number(0x00cf9a000000ffffULL,8);
        number(0x00cf92000000ffffULL,8);
        number(0x00af9a000000ffffULL,8);
        const auto gdtr = number(31,2);
        number(reset_address + gdt,4);
        patch(gdtr_pointer,gdtr,2);
        patch(protected_pointer,protected_entry,4);
        patch(long_pointer,long_entry,4);
        return code;
    }

    static void install_tables(cosmic_pc::Cpu& cpu,unsigned configuration_tables) {
        const auto put = QssdUefiServices::put;
        std::array<std::uint8_t,14> halt{0x49,0x89,0xc2,0xb8,0,0,0,0,0x66,0xba,0,0,0xef,0xf4};
        put(halt.data() + 4,QssdUefiServices::ReturnBootImage,4);
        put(halt.data() + 10,QssdUefiServices::port,2);
        cpu.memory.write_block(return_from_image,halt.data(),halt.size());
        constexpr char16_t name[] = u"REVERSE Windows";
        for (unsigned i = 0; i < sizeof(name) / sizeof(name[0]); ++i) cpu.write16(vendor + i * 2,name[i]);
        std::array<std::uint8_t,120> st{};
        put(st.data() + 24,vendor,8);
        put(st.data() + 32,1,4);
        put(st.data() + 40,QssdUefiServices::console_handle,8);
        put(st.data() + 48,QssdUefiServices::console_input,8);
        put(st.data() + 56,QssdUefiServices::console_handle,8); put(st.data() + 64,conout,8);
        put(st.data() + 72,QssdUefiServices::console_handle,8); put(st.data() + 80,conout,8);
        put(st.data() + 88,QssdUefiServices::runtime_services,8);
        put(st.data() + 96,QssdUefiServices::boot_services,8);
        put(st.data() + 104,configuration_tables,8); put(st.data() + 112,QssdUefiServices::config_table,8);
        QssdUefiServices::header(st,QssdUefiServices::system_signature);
        cpu.memory.write_block(system_table,st.data(),st.size());
    }
};

} // namespace reverse_windows
