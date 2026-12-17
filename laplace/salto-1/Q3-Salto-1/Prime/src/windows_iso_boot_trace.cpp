#include "android_boot_session.hpp"
#include "host_media.hpp"
#include "../experiments/kd/kd_iso_probe.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string_view>
#include <sys/stat.h>
#include <thread>

namespace {
using namespace std::chrono_literals;
using Session = reverse_windows::AndroidBootSession;
using Clock = std::chrono::steady_clock;
using reverse_windows::PrimeStorageTraceEvent;
using reverse_windows::PrimeUefiTraceEvent;
constexpr auto iso_bytes = 5'827'438'592ULL;
constexpr std::string_view iso_sha = "bf02c401644a4a9249ee206faa9fd1691f4ec18bb37a9ea4ffe5c010dc147492";
constexpr PrimeUefiTraceEvent::Guid windows_vendor{
    0xbd,0x9a,0xfa,0x77,0x59,0x03,0x32,0x4d,0xbd,0x60,0x28,0xf4,0xe7,0x8f,0x78,0x4b};
constexpr auto efi_error = 1ULL << 63;
volatile std::sig_atomic_t signal_received = 0;

void stop(int signal) { signal_received = signal; }

template<typename Bytes> std::string hex_bytes(const Bytes& bytes) {
    std::ostringstream text;
    text << std::hex << std::setfill('0');
    for (const auto byte : bytes) text << std::setw(2) << unsigned(byte);
    return text.str();
}

void text_json(std::ostream& out,std::u16string_view text) {
    out << '"';
    for (const auto ch : text) {
        if (ch == '"' || ch == '\\') out << '\\' << char(ch);
        else if (ch >= 0x20 && ch <= 0x7e) out << char(ch);
        else out << "\\u" << std::hex << std::setfill('0') << std::setw(4) << unsigned(ch) << std::dec;
    }
    out << '"';
}

template<typename T> void number(std::ostream& out,const char* field,const std::optional<T>& value) {
    if (value) out << ",\"" << field << "\":" << *value;
}
void boolean(std::ostream& out,const char* field,const std::optional<bool>& value) {
    if (value) out << ",\"" << field << "\":" << (*value ? "true" : "false");
}

const char* uefi_name(std::uint32_t service) {
    switch (service) {
    case 2: return "AllocatePages";
    case 3: return "FreePages";
    case 4: return "GetMemoryMap";
    case 5: return "AllocatePool";
    case 6: return "FreePool";
    case 16: return "HandleProtocol";
    case 19: return "LocateHandle";
    case 20: return "LocateDevicePath";
    case 22: return "LoadImage";
    case 23: return "StartImage";
    case 24: return "Exit";
    case 25: return "UnloadImage";
    case 26: return "ExitBootServices";
    case 32: return "OpenProtocol";
    case 33: return "CloseProtocol";
    case 36: return "LocateHandleBuffer";
    case 37: return "LocateProtocol";
    case 68: return "SetVirtualAddressMap";
    case 70: return "GetVariable";
    case 71: return "GetNextVariableName";
    case 72: return "SetVariable";
    case 74: return "ResetSystem";
    case 77: return "QueryVariableInfo";
    case 80: return "OpenVolume";
    case 81: return "FileOpen";
    case 84: return "FileRead";
    case 98: return "ImageReturn";
    case 103: return "ReturnBootImage";
    case 106: return "StorageSecurityReceive";
    case 107: return "StorageSecuritySend";
    default: return "EFI";
    }
}

const char* missing_query(const PrimeUefiTraceEvent& event) {
    if (event.status != (efi_error | 14)) return nullptr;
    switch (event.service) {
    case 19: case 36: case 37: return "protocolo_ausente";
    case 70: return "variable_ausente";
    case 71: return "fin_enumeracion_variables";
    case 72:
        if (event.size_requested == 0 && event.attributes == 0 && event.data_buffer == false)
            return "borrado_de_variable_ausente";
        break;
    }
    return nullptr;
}

class Capture final {
public:
    Capture(const std::filesystem::path& folder,std::string_view mode)
        : events_(folder/"comandos.jsonl"), rejected_(folder/"rechazos.jsonl"),
          mode_(mode), row_(mode == "ahci" ? 12 : mode == "nvme" ? 57 : 0) {
        if (!events_ || !rejected_) throw std::runtime_error("No se pudieron abrir los archivos de captura.");
    }

    void record(const PrimeUefiTraceEvent& event) noexcept {
        try {
            const bool size_probe = event.status == (efi_error | 5);
            const auto* absent = missing_query(event);
            const bool rejected = (event.status & efi_error) && !size_probe && !absent;
            const bool platform = event.service == 70 && event.guid == windows_vendor &&
                                  event.variable == u"SecureBootPlatformID";
            std::ostringstream out;
            out << "\"componente\":\"uefi\",\"operacion\":\"" << uefi_name(event.service)
                << "\",\"servicio\":" << event.service << ",\"estado\":\"0x" << std::hex << event.status
                << "\",\"rip\":\"0x" << event.rip << "\"" << std::dec
                << ",\"fase\":\"" << (event.runtime ? "runtime" : "boot") << "\""
                << ",\"apic_id\":" << event.apic_id
                << ",\"secure_boot\":" << (event.secure_boot ? "true" : "false");
            if (event.guid) out << ",\"guid_le\":\"" << hex_bytes(*event.guid) << '"';
            if (!event.variable.empty()) {
                out << ",\"variable\":";
                text_json(out,event.variable);
            }
            if (!event.file_path.empty()) {
                out << ",\"ruta\":";
                text_json(out,event.file_path);
            }
            number(out,"handle",event.handle);
            number(out,"dispositivo_efi",event.device_handle);
            number(out,"capacidad_solicitada",event.size_requested);
            number(out,"bytes_devuelto",event.size_returned);
            number(out,"atributos",event.attributes);
            if (event.storage_security) {
                const auto& request = *event.storage_security;
                out << ",\"media_id\":" << request.media_id
                    << ",\"protocolo_seguridad\":" << unsigned(request.protocol)
                    << ",\"pagina_seguridad\":" << request.page;
            }
            boolean(out,"buffer_datos",event.data_buffer);
            boolean(out,"buffer_atributos",event.attributes_buffer);
            if (event.page_allocation) {
                const auto& allocation = *event.page_allocation;
                out << ",\"modo_asignacion\":" << allocation.mode
                    << ",\"tipo_memoria\":" << allocation.type << ",\"paginas\":" << allocation.pages;
                number(out,"direccion_solicitada",allocation.requested_address);
                number(out,"direccion_asignada",allocation.allocated_address);
            }
            if (platform && row_) out << ",\"fila_zip\":" << row_;
            if (size_probe) out << ",\"resultado\":\"sondeo_tamano\"";
            if (event.status == (efi_error | 14)) out << ",\"resultado\":\"ausente\"";
            if (absent) out << ",\"consulta_efi\":\"" << absent << '"';
            publish(out.str(),rejected,platform,absent != nullptr);
        } catch (...) { healthy_ = false; }
    }

    void record(const PrimeStorageTraceEvent& event) noexcept {
        try {
            std::ostringstream out;
            out << "\"componente\":\"" << event.device << "\",\"operacion\":\"" << event.phase
                << "\",\"unidad\":" << event.unit << ",\"etiqueta\":" << event.tag;
            number(out,"opcode",event.opcode);
            number(out,"estado",event.status);
            number(out,"detalle",event.detail);
            if (event.nvme_feature) event.nvme_feature->write_operands(out);
            if (event.nvme_log) {
                const auto& request = *event.nvme_log;
                out << ",\"lid\":" << request.lid << ",\"bytes_solicitados\":" << request.bytes
                    << ",\"offset_log\":" << request.offset << ",\"nsid\":" << request.namespace_id
                    << ",\"flags_comando\":" << request.command_flags;
            }
            if (event.nvme_security) {
                const auto& request = *event.nvme_security;
                out << ",\"protocolo_seguridad\":" << unsigned(request.protocol)
                    << ",\"pagina_seguridad\":" << request.page
                    << ",\"bytes_solicitados\":" << request.bytes
                    << ",\"nsid\":" << request.namespace_id
                    << ",\"nssf\":" << unsigned(request.nvme_specific);
            }
            if (event.nvme_io) {
                const auto& request = *event.nvme_io;
                out << ",\"nvme_lba\":" << request.lba << ",\"nvme_sectores\":" << request.sectors
                    << ",\"nsid\":" << request.namespace_id;
            }
            if (event.ata_set_features) {
                const auto& ata = *event.ata_set_features;
                out << ",\"ata_feature\":" << unsigned(ata.feature)
                    << ",\"ata_feature_exp\":" << unsigned(ata.feature_exp)
                    << ",\"ata_device\":" << unsigned(ata.device)
                    << ",\"ata_sector_count\":" << ata.count << ",\"ata_lba\":" << ata.lba;
            }
            if (event.usb_control) {
                const auto& request = *event.usb_control;
                out << ",\"usb_wValue\":" << request.value << ",\"usb_wIndex\":" << request.index
                    << ",\"usb_wLength\":" << request.length;
            }
            if (event.scsi_read) {
                out << ",\"scsi_lba\":" << event.scsi_read->lba << ",\"scsi_blocks\":" << event.scsi_read->blocks;
            }
            number(out,"xhci_buffer_offset",event.xhci_buffer_offset);
            publish(out.str(),event.rejected,false);
        } catch (...) { healthy_ = false; }
    }

    void checkpoint() {
        std::lock_guard<std::mutex> lock(mutex_);
        events_.flush();
        rejected_.flush();
        if (!healthy_ || !events_ || !rejected_)
            throw std::runtime_error("La captura dejó de poder registrar eventos.");
        std::cout << "modo=" << mode_ << " ms=" << elapsed()
                  << " comandos=" << sequence_ << " rechazos=" << failures_
                  << " consultas_ausentes=" << missing_queries_
                  << " lecturas_PlatformID=" << platform_ << '\n' << std::flush;
    }

    void machine_fault() {
        publish("\"componente\":\"maquina\",\"operacion\":\"detencion_por_fallo\","
                "\"diagnostico\":\"estado-final.json\"",true,false);
    }

private:
    std::ofstream events_, rejected_;
    const std::string mode_;
    const unsigned row_;
    const Clock::time_point start_ = Clock::now();
    std::mutex mutex_;
    std::atomic<bool> healthy_{true};
    std::uint64_t sequence_ = 0, failures_ = 0, platform_ = 0, missing_queries_ = 0;

    std::int64_t elapsed() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start_).count();
    }
    void publish(const std::string& fields,bool rejected,bool platform,bool absent=false) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::ostringstream row;
        row << "{\"secuencia\":" << ++sequence_ << ",\"ms\":" << elapsed()
            << ",\"rechazo\":" << (rejected ? "true" : "false") << ',' << fields << "}\n";
        const auto line = row.str();
        events_ << line;
        if (rejected) {
            rejected_ << line;
            ++failures_;
        }
        if (platform) ++platform_;
        if (absent) ++missing_queries_;
        if (!events_ || !rejected_) healthy_ = false;
    }
};

class CpuidCapture final {
    using Event = cosmic_pc::Cpu::CpuidTrace;
    struct Query {
        Event first{}, last{};
        std::uint64_t count = 0, flushed = 0;
        std::int64_t first_ms = 0, last_ms = 0;
    };
    struct Phase {
        std::array<Query,128> queries{};
        std::size_t used = 0;
        std::uint64_t dropped = 0, flushed_dropped = 0;
    };
    std::array<std::array<Phase,2>,cosmic_pc::CpuTopology::kMaxLogical> processors_{};
    std::ofstream output_;
    std::mutex mutex_;
    std::atomic<bool> after_handoff_{false};
    const Clock::time_point start_;

    static std::uint32_t subleaf_key(const Event& event) {
        switch (event.leaf) {
        // Leaves modeled by Prime with no subleaf selector. Preserve raw ECX
        // in each sample, but avoid grouping random ECX values separately.
        case 0: case 1: case 2:
        case 0x80000000: case 0x80000001: case 0x80000002: case 0x80000003:
        case 0x80000004: case 0x80000005: case 0x80000006: case 0x80000007:
        case 0x80000008:
            return 0;
        default:
            return event.subleaf;
        }
    }

    void write_sample(const Event& event,std::int64_t ms) {
        output_ << "{\"ms\":" << ms << ",\"instruccion_cpu\":" << event.sequence << std::hex
                << ",\"ecx_entrada\":\"0x" << event.subleaf
                << "\",\"eax\":\"0x" << event.eax << "\",\"ebx\":\"0x" << event.ebx
                << "\",\"ecx\":\"0x" << event.ecx << "\",\"edx\":\"0x" << event.edx
                << "\"}" << std::dec;
    }

public:
    CpuidCapture(const std::filesystem::path& folder,Clock::time_point start)
        : output_(folder/"cpuid.jsonl"), start_(start) {
        output_.exceptions(std::ios::badbit | std::ios::failbit);
    }

    void observe_firmware(const PrimeUefiTraceEvent& event) {
        if (!event.runtime && event.service == 26 && event.status == 0)
            after_handoff_.store(true,std::memory_order_release);
    }

    void record(const Event& event) {
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start_).count();
        const auto after_handoff = after_handoff_.load(std::memory_order_acquire);
        const auto subleaf = subleaf_key(event);
        std::lock_guard<std::mutex> lock(mutex_);
        auto& phase = processors_.at(event.apic_id)[after_handoff];
        const auto end = phase.queries.begin() + phase.used;
        auto query = std::find_if(phase.queries.begin(),end,[&](const auto& item) {
            return item.first.cs == event.cs && item.first.rip == event.rip && item.first.cpl == event.cpl &&
                item.first.leaf == event.leaf && subleaf_key(item.first) == subleaf;
        });
        if (query == end) {
            if (phase.used == phase.queries.size()) {
                ++phase.dropped;
                return;
            }
            ++phase.used;
            query->first = event;
            query->first_ms = now;
        }
        query->last = event;
        query->last_ms = now;
        ++query->count;
    }

    void checkpoint() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (unsigned id = 0; id < processors_.size(); ++id) {
            write_phase(id,processors_[id][0],"antes_del_traspaso");
            write_phase(id,processors_[id][1],"desde_primer_traspaso");
        }
        output_.flush();
    }

private:
    void write_phase(unsigned id,Phase& phase,std::string_view name) {
        for (std::size_t i = 0; i < phase.used; ++i) {
            auto& query = phase.queries[i];
            if (query.count == query.flushed) continue;
            const auto& event = query.first;
            output_ << "{\"apic_id\":" << id << ",\"fase\":\"" << name
                    << "\",\"cpl\":" << event.cpl
                    << ",\"cs\":\"0x" << std::hex << event.cs << "\",\"rip\":\"0x" << event.rip
                    << "\",\"hoja\":\"0x" << event.leaf << "\",\"subhoja\":\"0x" << subleaf_key(event)
                    << "\",\"consultas\":" << std::dec << query.count << ",\"primera\":";
            write_sample(event,query.first_ms);
            output_ << ",\"ultima\":";
            write_sample(query.last,query.last_ms);
            output_ << "}\n";
            query.flushed = query.count;
        }
        if (phase.dropped != phase.flushed_dropped) {
            output_ << "{\"apic_id\":" << id << ",\"fase\":\"" << name
                    << "\",\"fuera_de_capacidad\":" << phase.dropped << "}\n";
            phase.flushed_dropped = phase.dropped;
        }
    }
};

struct CloseIso {
    void operator()(std::FILE* file) const noexcept { std::fclose(file); }
};
using Iso = std::unique_ptr<std::FILE,CloseIso>;
Iso open_original_iso(const char* path) {
    const int fd=reverse_windows::host_media::open_existing(path,O_RDONLY);
    Iso input(fd<0?nullptr : ::fdopen(fd,"rb"));
    if(fd>=0 && !input) ::close(fd);
    struct stat file{};
    if (!input || ::fstat(fileno(input.get()),&file) != 0 || !S_ISREG(file.st_mode) ||
        file.st_size != static_cast<off_t>(iso_bytes))
        throw std::runtime_error("Se requiere la ISO original x64 es-MX de 5.827.438.592 bytes.");
    reverse_windows::QssdUefiMeasurementHash hash;
    std::vector<std::uint8_t> buffer(1U << 20);
    std::uint64_t remaining = iso_bytes;
    while (remaining) {
        const auto count = std::min<std::uint64_t>(remaining,buffer.size());
        if (std::fread(buffer.data(),1,count,input.get()) != count || !hash.add(buffer.data(),count))
            throw std::runtime_error("Error durante la verificación de la ISO.");
        remaining -= count;
    }
    const auto digest = hash.finish();
    if (!digest || hex_bytes(*digest) != iso_sha)
        throw std::runtime_error("El SHA-256 de la ISO difiere del publicado por Microsoft.");
    return input;
}

void require_qssd_2tb(const std::filesystem::path& disk) {
    if (!std::filesystem::is_regular_file(disk))
        throw std::runtime_error("Se requiere un archivo QSSD existente.");
    reverse_windows::QssdDisk checked(disk,reverse_windows::QssdDisk::Access::ReadOnly);
    if (checked.bytes() != Session::kPrimeQssdBytes)
        throw std::runtime_error("El QSSD debe tener 2 TB lógicos.");
}

std::vector<std::uint8_t> read_profile(const std::filesystem::path& path) {
    // Match a guest session with Secure Boot disabled without changing the
    // firmware implementation or manufacturing an empty profile file.
    if (path == "-") return {};
    const auto size = std::filesystem::file_size(path);
    if (!size || size > reverse_windows::QssdUefiSecureBoot::max_profile_bytes)
        throw std::runtime_error("Tamaño de perfil Secure Boot inválido.");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    std::ifstream file(path,std::ios::binary);
    if (!file.read(reinterpret_cast<char*>(bytes.data()),static_cast<std::streamsize>(size)))
        throw std::runtime_error("No se pudo leer el perfil Secure Boot.");
    return bytes;
}

void save_screen(Session& session,const std::filesystem::path& folder) {
    session.retry_video();
    std::array<std::uint8_t,4000> text{};
    const auto screen = session.capture_video(text.data(),text.size());
    if (!screen.graphics) return;
    const auto& tiles = *screen.graphics;
    std::vector<std::uint32_t> pixels(std::size_t(screen.width)*screen.height);
    std::size_t index = 1;
    for (unsigned tile = 0; tile < tiles.at(0); ++tile) {
        const auto x = tiles.at(index++), y = tiles.at(index++);
        const auto width = tiles.at(index++), height = tiles.at(index++);
        if (x > screen.width || width > screen.width-x || y > screen.height || height > screen.height-y)
            throw std::runtime_error("Rectángulo de pantalla fuera de rango.");
        for (unsigned row = 0; row < height; ++row)
            for (unsigned col = 0; col < width; ++col)
                pixels[(y+row)*screen.width+x+col] = tiles.at(index++);
    }
    const auto temporary = folder/"pantalla.tmp";
    std::ofstream image(temporary,std::ios::binary);
    image.exceptions(std::ios::badbit | std::ios::failbit);
    image << "P6\n" << screen.width << ' ' << screen.height << "\n255\n";
    for (const auto pixel : pixels) {
        const char color[]{char(pixel >> 16),char(pixel >> 8),char(pixel)};
        image.write(color,sizeof color);
    }
    image.close();
    std::filesystem::rename(temporary,folder/"pantalla.ppm");
}

void try_save_screen(Session& session,const std::filesystem::path& folder) {
    try {
        save_screen(session,folder);
    } catch (const std::exception& error) {
        std::cerr << "Captura de pantalla: " << error.what() << '\n';
    }
}

void apply_input(Session& session,const std::filesystem::path& folder,Clock::duration elapsed) {
    const auto pending = folder/"entrada.txt";
    const auto accepted = folder/"entrada-procesando.txt";
    std::error_code error;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(pending,error))) return;
    if (std::filesystem::file_size(pending,error) > 4096 || error) return;
    std::filesystem::rename(pending,accepted,error);
    if (error) return;
    std::ifstream commands(accepted);
    std::ofstream log(folder/"entrada-aplicada.log",std::ios::app);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    std::string line;
    while (std::getline(commands,line)) {
        std::istringstream fields(line);
        std::string action;
        if (!(fields >> action)) continue;
        if (action == "capturar") {
            try_save_screen(session,folder);
        } else if (action == "captura-kernel" || action == "minidump-vcpu") {
            std::filesystem::path partial;
            try {
                std::filesystem::path path;
                std::vector<std::uint8_t> bytes;
                std::string json;
                if (action == "minidump-vcpu") {
                    unsigned id = 0;
                    std::string value, extra;
                    if (!(fields >> value) || fields >> extra)
                        throw std::invalid_argument("Usa minidump-vcpu N.");
                    const auto result = std::from_chars(value.data(), value.data() + value.size(), id);
                    if (result.ec != std::errc{} || result.ptr != value.data() + value.size())
                        throw std::invalid_argument("El identificador de vCPU debe ser un entero sin signo.");
                    bytes = session.kernel_minidump(id);
                    path = folder / ("vcpu-" + std::to_string(id) + "-" + std::to_string(ms) + ".dmp");
                } else {
                    json = session.kernel_snapshot();
                    json.push_back('\n');
                    path = folder / ("kernel-" + std::to_string(ms) + ".json");
                }
                partial = path.string() + ".tmp";
                std::ofstream out(partial, std::ios::binary | std::ios::trunc);
                out.exceptions(std::ios::badbit | std::ios::failbit);
                if (action == "minidump-vcpu")
                    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                else out.write(json.data(), json.size());
                out.close();
                std::filesystem::rename(partial, path);
            } catch (const std::exception& failure) {
                if (!partial.empty()) std::filesystem::remove(partial, error);
                log << ms << ' ' << line << " ERROR " << failure.what() << '\n';
                continue;
            }
        } else if (action == "tecla") {
            unsigned ascii = 0, scan = 0;
            if (!(fields >> ascii >> scan) || ascii > 255 || scan > 255) continue;
            session.key(ascii,scan,true);
            session.key(ascii,scan,false);
        } else if (action == "puntero") {
            int dx = 0, dy = 0;
            unsigned buttons = 0;
            if (!(fields >> dx >> dy >> buttons) || dx < -4096 || dx > 4096 ||
                dy < -4096 || dy > 4096 || buttons > 7) continue;
            session.pointer(dx,dy,buttons);
        } else {
            continue;
        }
        log << ms << ' ' << line << '\n';
    }
    std::filesystem::remove(accepted,error);
}
}

int main(int argc,char** argv) try {
    bool serial_cpu = false, trace_cpuid = false, kd_probe = false;
    std::string kd_wire;
    bool black_box_enabled = true, stop_at_handoff = false, boot_wait_probe = false;
    auto ram_rule_mode = Session::RamRuleMode::Seeded;
    std::uint64_t ram_seed = 0;
    using RtcClock = reverse_windows::PcMotherboardC06::RtcClock;
    auto rtc_clock = RtcClock::Standard;
    auto engine_window = Session::kDefaultEngineWindow;
    constexpr std::string_view turn_option = "--turno-ms=";
    while (argc >= 7) {
        const std::string_view option(argv[argc-1]);
        if (option == "--serial-cpu") serial_cpu = true;
        else if (option == "--blackbox-off") black_box_enabled = false;
        else if (option == "--stop-at-handoff") stop_at_handoff = true;
        else if (option == "--boot-wait-probe") boot_wait_probe = true;
        else if (option == "--ram-mode=packed") ram_rule_mode = Session::RamRuleMode::Packed;
        else if (option == "--ram-mode=seeded") ram_rule_mode = Session::RamRuleMode::Seeded;
        else if (option.substr(0,7) == "--seed=") {
            auto value=option.substr(7);
            if(value.substr(0,2)=="0x") value.remove_prefix(2);
            const auto parsed_seed=std::from_chars(value.data(),value.data()+value.size(),ram_seed,16);
            if(value.empty() || value.size()>16 || parsed_seed.ec!=std::errc{} ||
                parsed_seed.ptr!=value.data()+value.size()) throw std::invalid_argument("Semilla hexadecimal inválida.");
        }
        else if (option == "--kd-probe") kd_probe=true;
        else if(option.substr(0,10)=="--kd-wire=") {kd_probe=true;kd_wire=option.substr(10);if(kd_wire.empty())throw std::invalid_argument("Falta el prefijo FIFO de COM1.");}
        else if (option == "--trace-cpuid") trace_cpuid = true;
        else if (option == "--rtc-extended") rtc_clock = RtcClock::Extended;
        else if (option.substr(0,turn_option.size()) == turn_option) {
            const auto value = option.substr(turn_option.size());
            unsigned milliseconds = 0;
            const auto parsed = std::from_chars(value.data(),value.data()+value.size(),milliseconds);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data()+value.size() || !milliseconds ||
                std::chrono::milliseconds(milliseconds) > Session::kMaxEngineWindow)
                throw std::invalid_argument("El turno de la prueba debe estar entre 1 y 8 ms.");
            engine_window = std::chrono::milliseconds(milliseconds);
        }
        else break;
        --argc;
    }
    if (argc < 6 || argc > 7)
        throw std::invalid_argument(
            "Uso: reverse_windows_iso_trace ISO DIRECTORIO_NUEVO ahci|nvme|control-ata PERFIL.rwsb SEGUNDOS [QSSD.rqvd] [--serial-cpu] [--trace-cpuid] [--rtc-extended] [--turno-ms=N] [--blackbox-off] [--ram-mode=packed|seeded] [--seed=HEX] [--stop-at-handoff] [--boot-wait-probe] [--kd-probe | --kd-wire=PREFIJO_FIFO]\n"
            "     reverse_windows_iso_trace QSSD.rqvd DIRECTORIO_NUEVO qssd PERFIL.rwsb SEGUNDOS [--serial-cpu] [--trace-cpuid] [--rtc-extended] [--turno-ms=N]");
    const std::string_view mode(argv[3]);
    const bool installed_disk = mode == "qssd";
    const bool nvme_media = mode == "control-ata";
    if (mode != "ahci" && mode != "nvme" && !nvme_media && !installed_disk)
        throw std::invalid_argument("Modo de almacenamiento inválido.");
    if (installed_disk && argc != 6)
        throw std::invalid_argument("El arranque desde QSSD usa el disco existente, sin argumento de plantilla.");
    const auto source = installed_disk ? Session::BootSource::UefiDisk :
                        nvme_media ? Session::BootSource::UefiNvmeInstaller : Session::BootSource::UefiUsbInstaller;
    const std::string_view duration(argv[5]);
    unsigned seconds = 0;
    const auto parsed = std::from_chars(duration.data(),duration.data()+duration.size(),seconds);
    if (parsed.ec != std::errc{} || parsed.ptr != duration.data()+duration.size() || !seconds)
        throw std::invalid_argument("La duración debe ser un número positivo de segundos.");
    Iso iso;
    if (!installed_disk) iso = open_original_iso(argv[1]);
    auto profile = read_profile(argv[4]);
    const std::filesystem::path folder(argv[2]);
    const auto disk = installed_disk ? std::filesystem::canonical(argv[1]) : folder/"qssd.rqvd";
    if (installed_disk) require_qssd_2tb(disk);
    if (!std::filesystem::create_directory(folder)) throw std::invalid_argument("El directorio de prueba debe ser nuevo.");
    if (argc == 7) {
        require_qssd_2tb(argv[6]);
        std::filesystem::copy_file(argv[6],disk);
    }
    if (iso) {
        std::ofstream media(folder/"iso.sha256");
        media.exceptions(std::ios::badbit | std::ios::failbit);
        media << iso_sha << '\n';
        media.close();
    }
    Capture capture(folder,mode);
    std::unique_ptr<CpuidCapture> cpuid;
    const Session::RamProfile ram{Session::kDefaultRamProfile.physical_bytes,2560ULL << 20,
                                  Session::kPrimeRamBytes,ram_rule_mode,ram_seed};
    const auto create_capacity = installed_disk || argc == 7 ? 0 : Session::kPrimeQssdBytes;
    Session session(disk,0,source,iso ? fileno(iso.get()) : -1,iso ? iso_bytes : 0,
                    ram,{},folder/"vram.rqvd",{},Session::kPrimeCpuTopology,true,
                    Session::kPrimeCpuClock,create_capacity,
                    Session::OpticalAccess::Direct,mode == "ahci",std::move(profile),!serial_cpu,rtc_clock);
    std::unique_ptr<KdIsoProbe> serial_probe;
    if (kd_probe) {
        session.enable_kd_serial();
        serial_probe=std::make_unique<KdIsoProbe>(session.kd_serial(),folder,kd_wire);
    }
    bool kd_stop=false;
    session.set_boot_black_box_enabled(black_box_enabled);
    std::atomic<bool> handoff_seen{false};
    const auto run_started = Clock::now();
    std::atomic<std::uint64_t> handoff_elapsed_ns{0};
    {
        std::ofstream config(folder/"run-configuration.json");
        config << "{\"schema\":\"prime-boot-run-configuration-v1\",\"source\":\"real_windows_iso\","
                  "\"host_execution\":true,\"android_device\":false,\"black_box_enabled\":"
               << (black_box_enabled?"true":"false") << ",\"ram_rule_mode\":\""
               << (ram_rule_mode==Session::RamRuleMode::Seeded?"seeded":"packed")
               << "\",\"ram_seed_hex\":\"0x" << std::hex << std::setw(16) << std::setfill('0') << ram_seed
               << "\",\"mundo_x_sha\":\"" << REVERSE_MUNDO_X_SOURCE_SHA << "\",\"ram_bus_bits\":"
               << std::dec << cosmic_pc::MemoryFabric::kRamBusBits
               << ",\"stop_at_handoff\":" << (stop_at_handoff?"true":"false")
               << ",\"boot_wait_probe\":" << (boot_wait_probe?"true":"false")
               << ",\"duration_limit_seconds\":" << seconds << "}\n";
    }
    session.set_boot_trace([&](const auto& event) {
                               if(!event.runtime && event.service==26 && event.status==0 && !handoff_seen.load()) {
                                   handoff_elapsed_ns.store(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-run_started).count());
                                   handoff_seen.store(true);
                               }
                               if (cpuid) cpuid->observe_firmware(event);
                               capture.record(event);
                           },
                           [&](const auto& event) { capture.record(event); });
    std::signal(SIGINT,stop);
    std::signal(SIGTERM,stop);
    std::ofstream progress(folder/"progreso.jsonl");
    progress.exceptions(std::ios::badbit | std::ios::failbit);
    std::ofstream privilege(folder/"muestras-cpl.jsonl");
    privilege.exceptions(std::ios::badbit | std::ios::failbit);
    std::ofstream boot_wait;
    if(boot_wait_probe) {
        boot_wait.exceptions(std::ios::badbit | std::ios::failbit);
        boot_wait.open(folder/"boot-wait-probe.jsonl");
    }
    std::uint64_t privilege_samples = 0;
    std::uint64_t userspace_samples = 0;
    std::uint32_t userspace_processors = 0;
    std::cout << "turno_ms=" << engine_window.count() << '\n' << std::flush;
    const auto start = Clock::now();
    if (trace_cpuid) {
        cpuid = std::make_unique<CpuidCapture>(folder,start);
        session.set_cpuid_trace([&](const auto& event) { cpuid->record(event); });
    }
    auto next_report = start, next_screen = start;
    auto step = Session::Step::Running;
    while (!signal_received && Clock::now()-start < std::chrono::seconds(seconds) &&
           !kd_stop && !(stop_at_handoff && handoff_seen.load()) &&
           (step == Session::Step::Running || step == Session::Step::WaitingKey || step == Session::Step::WaitingRam)) {
        const auto now = Clock::now();
        if (now >= next_report) {
            capture.checkpoint();
            if (cpuid) cpuid->checkpoint();
            progress << session.diagnostic(false,true) << '\n' << std::flush;
            if(boot_wait_probe) {
                session.write_boot_wait_probe(boot_wait);
                boot_wait << '\n' << std::flush;
            }
            privilege << "{\"ms\":"
                      << std::chrono::duration_cast<std::chrono::milliseconds>(now-start).count()
                      << ",\"ventanas_muestreadas\":" << privilege_samples
                      << ",\"ventanas_con_cpl3\":" << userspace_samples
                      << ",\"procesadores_con_cpl3\":" << userspace_processors << "}\n" << std::flush;
            apply_input(session,folder,now-start);
            next_report = now+5s;
        }
        if (now >= next_screen) {
            try_save_screen(session,folder);
            next_screen = now+30s;
        }
        if (step == Session::Step::WaitingKey) std::this_thread::sleep_for(20ms);
        step = session.step_engine_window(engine_window);
        if (serial_probe) kd_stop=serial_probe->poll(session.session_steps());
        if (const auto sample = session.sample_userspace_processors()) {
            ++privilege_samples;
            if (*sample) {
                ++userspace_samples;
                userspace_processors |= *sample;
            }
        }
        const auto delay = session.engine_delay();
        if (delay > 0ns) std::this_thread::sleep_for(delay);
    }
    const int signal = signal_received;
    const char* reason = step == Session::Step::Fault ? "fallo_invitado" :
                         step == Session::Step::Halted ? "invitado_detenido" :
                         stop_at_handoff && handoff_seen.load() ? "hito_exit_boot_services" :
                         kd_stop ? "kd_guest_state_change64" :
                         signal ? "senal" : "limite_tiempo";
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count();
    session.finish_boot_trace();
    std::ofstream final(folder/"estado-final.json");
    final.exceptions(std::ios::badbit | std::ios::failbit);
    final << session.diagnostic(false,true) << '\n';
    final.close();
    if (step == Session::Step::Fault) capture.machine_fault();
    capture.checkpoint();
    if (cpuid) cpuid->checkpoint();
    try_save_screen(session,folder);
    std::ofstream completion(folder/"fin.json");
    completion.exceptions(std::ios::badbit | std::ios::failbit);
    completion << "{\"motivo\":\"" << reason << "\",\"tiempo_ms\":" << elapsed
               << ",\"turno_ms\":" << engine_window.count() << ",\"senal\":" << signal
               << ",\"exit_boot_services_observed\":" << (handoff_seen.load()?"true":"false")
               << ",\"exit_boot_services_elapsed_ns\":";
    if(handoff_seen.load()) completion<<'"'<<handoff_elapsed_ns.load()<<'"'; else completion<<"null";
    completion<<"}\n";
    completion.close();
    return step == Session::Step::Fault ? 1 : 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
