#include "android_boot_session.hpp"
#include "qssd_ntfs.hpp"
#include "laplace_crypto_probe.hpp"
#include "qssd_uefi_secure_boot.hpp"

#include <atomic>
#include <jni.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
using Session = reverse_windows::AndroidBootSession;
constexpr jint kVideoDirty = 0x100; // Kept in sync with NativeMachine.STEP_VIDEO_DIRTY.

struct Instance {
    explicit Instance(std::unique_ptr<Session> machine) : machine(std::move(machine)) {}
    std::mutex mutex;
    std::unique_ptr<Session> machine;
};

std::mutex registry_mutex;
std::unordered_map<jlong, std::shared_ptr<Instance>> registry;
jlong next_handle = 1;
// Protected only during handle lookup/publication by the existing registry
// mutex. Formatting never holds this lock or the machine's Instance::mutex.
std::unordered_map<jlong, std::shared_ptr<const reverse_windows::DiagnosticSnapshot>> diagnostics;
jlong next_diagnostic = 1;

void throw_java(JNIEnv* env, const char* type, const char* message) {
    if (env->ExceptionCheck()) return;
    jclass error = env->FindClass(type);
    if (error) env->ThrowNew(error, message);
}

template <typename Return, typename Action>
Return call(JNIEnv* env, Return error_value, Action action) {
    try {
        return action();
    } catch (const std::invalid_argument& error) {
        throw_java(env, "java/lang/IllegalArgumentException", error.what());
    } catch (const std::bad_alloc&) {
        throw_java(env, "java/lang/OutOfMemoryError", "Memoria insuficiente para la máquina.");
    } catch (const std::exception& error) {
        throw_java(env, "java/lang/IllegalStateException", error.what());
    } catch (...) {
        throw_java(env, "java/lang/IllegalStateException", "Fallo nativo desconocido.");
    }
    return error_value;
}

std::string string_from(JNIEnv* env, jstring value) {
    if (!value) return {};
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (!chars) throw std::bad_alloc();
    struct Release {
        JNIEnv* env;
        jstring value;
        const char* chars;
        ~Release() { env->ReleaseStringUTFChars(value, chars); }
    } release{env, value, chars};
    return chars;
}

template <typename Action>
auto session(jlong handle, Action action) {
    std::shared_ptr<Instance> instance;
    {
        std::lock_guard<std::mutex> lock(registry_mutex);
        const auto it = registry.find(handle);
        if (it == registry.end()) throw std::invalid_argument("La máquina está cerrada.");
        instance = it->second;
    }
    std::lock_guard<std::mutex> lock(instance->mutex);
    if (!instance->machine) throw std::invalid_argument("La máquina está cerrada.");
    return action(*instance->machine);
}

// Diagnostic only, chosen in the app before a session opens: installed guest
// RAM in GiB. 0 keeps the profile of the build (64 GiB in QRAM). A new
// session reads it once.
static std::atomic<int> guest_ram_diagnostic_gib{0};

Session::RamProfile ram_profile(jlong available, jlong threshold, jboolean low_memory,
                                jboolean prime_ram, jlong ceiling, jint ram_rule_mode, jlong ram_seed) {
    const auto diagnostic_gib = guest_ram_diagnostic_gib.load(std::memory_order_relaxed);
    if ((ram_rule_mode != 0 && ram_rule_mode != 1) ||
        (!reverse_windows::kQramPackedBuild && ram_rule_mode != 0))
        throw std::invalid_argument("Perfil de reglas de RAM no admitido por esta APK.");
    const bool have_memory_info = available != -1;
    if (!have_memory_info) {
        available = 2 * Session::kDefaultRamProfile.backing_bytes;
        threshold = 0;
    }
    if (available < 0 || threshold < 0 || ceiling < 0 ||
        (ceiling && (static_cast<std::uint64_t>(ceiling) < Session::kMinResidentBytes ||
                     static_cast<std::uint64_t>(ceiling) > Session::kPrimeRamBytes)))
        throw std::invalid_argument("Android devolvió un perfil de RAM inválido.");
    auto profile = Session::ram_profile(static_cast<std::uint64_t>(available),
            static_cast<std::uint64_t>(threshold), low_memory == JNI_TRUE, prime_ram == JNI_TRUE,
            static_cast<std::uint64_t>(ceiling),
            diagnostic_gib > 0 ? std::uint64_t(diagnostic_gib) << 30 : 0);
    if (!have_memory_info) profile.backing_bytes = Session::kDefaultRamProfile.backing_bytes;
    profile.ram_rule_mode = static_cast<Session::RamRuleMode>(ram_rule_mode);
    // A Java long carries all 64 seed bits, including values above INT64_MAX.
    profile.ram_seed = static_cast<std::uint64_t>(ram_seed);
    return profile;
}
cosmic_pc::CpuTopology topology(jint cores) {
    if (cores != 2 && cores != 4 && cores != 8)
        throw std::invalid_argument("Selecciona 2, 4 u 8 núcleos virtuales.");
    return {static_cast<unsigned>(cores),Session::kPrimeCpuTopology.threads_per_core};
}

std::vector<std::uint8_t> secure_boot_profile(JNIEnv* env, jbyteArray profile) {
    const auto count = env->GetArrayLength(profile);
    if (count <= 0 || static_cast<std::size_t>(count) > reverse_windows::QssdUefiSecureBoot::max_profile_bytes)
        throw std::invalid_argument("El perfil de Secure Boot tiene un tamaño inválido.");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(count));
    env->GetByteArrayRegion(profile, 0, count, reinterpret_cast<jbyte*>(bytes.data()));
    if (env->ExceptionCheck()) throw std::runtime_error("Android no pudo leer el perfil de Secure Boot.");
    return bytes;
}
} // namespace

extern "C" {

JNIEXPORT jboolean JNICALL Java_com_reversewindows_android_NativeMachine_validateSecureBootPolicy(
        JNIEnv* env, jclass, jbyteArray profile) {
    return call<jboolean>(env, JNI_FALSE, [&] {
        if (!profile) return JNI_FALSE;
        return reverse_windows::QssdUefiSecureBoot::parse(secure_boot_profile(env, profile)).has_value()
                ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jstring JNICALL Java_com_reversewindows_android_NativeMachine_checkHardwareWithRam(
        JNIEnv* env, jclass, jstring disk, jint iso_fd, jlong iso_bytes, jstring iso_error,
        jlong available, jlong threshold, jboolean low_memory, jboolean prime_ram,
        jint cores, jlong resident_ceiling, jstring ram_cache, jboolean sata_ahci,
        jint ram_rule_mode, jlong ram_seed) {
    return call<jstring>(env, nullptr, [&] {
        if (iso_bytes < 0) throw std::invalid_argument("Tamaño de medio inválido.");
        const auto result = Session::check_hardware(string_from(env, disk), iso_fd,
                static_cast<std::uint64_t>(iso_bytes), string_from(env, iso_error),
                ram_profile(available, threshold, low_memory, prime_ram, resident_ceiling, ram_rule_mode, ram_seed),
                string_from(env, ram_cache), topology(cores), true, sata_ahci);
        return env->NewStringUTF(result.c_str());
    });
}

// Chosen in the app before a session opens: 0 canonical, 1 QSSD -> QRAM by
// relation, 2 and causal waits, 3 and Laplace computes, 4 and the composer of laws.
// A new session reads it once.
static std::atomic<int> state_level{4};
extern "C" JNIEXPORT void JNICALL
Java_com_reversewindows_android_NativeMachine_setStateLevel(JNIEnv*, jclass, jint level) {
    state_level.store(level, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_reversewindows_android_NativeMachine_setGuestRamDiagnosticGib(JNIEnv*, jclass, jint gib) {
    guest_ram_diagnostic_gib.store(gib > 0 ? gib : 0, std::memory_order_relaxed);
}

JNIEXPORT jlong JNICALL Java_com_reversewindows_android_NativeMachine_openWithRam(
        JNIEnv* env, jclass, jstring disk, jlong capacity, jint iso_fd, jlong iso_bytes, jint source,
        jlong available, jlong threshold, jboolean low_memory, jboolean prime_ram,
        jint cores, jlong resident_ceiling, jstring ram_cache,
        jstring graphics_vram, jstring data_disk, jboolean sata_ahci, jbyteArray secure_boot_policy,
        jboolean extended_rtc, jint ram_rule_mode, jlong ram_seed, jint ether_branch_mode,
        jstring pci_write_journal, jlong session_started_ms, jint laplace_mode, jint processor_identity,
        jboolean quantum_x86) {
    return call<jlong>(env, 0, [&] {
        if (capacity < 0 || iso_bytes < 0)
            throw std::invalid_argument("Tamaño de medio inválido.");
        auto route = static_cast<Session::BootSource>(source);
        switch (route) {
        case Session::BootSource::Iso:
        case Session::BootSource::UefiNvmeInstaller: route = Session::BootSource::UefiUsbInstaller; break;
        case Session::BootSource::Disk: route = Session::BootSource::UefiDisk; break;
        case Session::BootSource::SelfTest: route = Session::BootSource::UefiCheck; break;
        case Session::BootSource::UefiUsbInstaller:
        case Session::BootSource::UefiDisk:
        case Session::BootSource::UefiCheck: break;
        default: throw std::invalid_argument("Selecciona un origen de arranque UEFI.");
        }
        auto policy = secure_boot_policy ? secure_boot_profile(env, secure_boot_policy)
                                         : std::vector<std::uint8_t>{};
        using BranchMode = cosmic_pc::Cpu::EtherBranchMode;
        const auto branches = ether_branch_mode == 2 ? BranchMode::Live :
            ether_branch_mode == 1 ? BranchMode::Prepare : BranchMode::Off;
        // 0 off (alpha v1 dispatch), 1 observe, 2 act. Anything else is off.
        using LaplaceMode = cosmic_pc::Cpu::LaplaceCycleMode;
        const auto laplace = laplace_mode == 2 ? LaplaceMode::Act :
            laplace_mode == 1 ? LaplaceMode::Observe : LaplaceMode::Off;
        auto machine = std::make_unique<Session>(
            string_from(env, disk), 0,
            route, iso_fd,
            static_cast<std::uint64_t>(iso_bytes),
            ram_profile(available, threshold, low_memory, prime_ram, resident_ceiling, ram_rule_mode, ram_seed),
            string_from(env, ram_cache), string_from(env, graphics_vram), string_from(env, data_disk),
            topology(cores), true, Session::kPrimeCpuClock,
            static_cast<std::uint64_t>(capacity), Session::OpticalAccess::EtherConnectors, sata_ahci, std::move(policy),
            true, extended_rtc ? reverse_windows::PcMotherboardC06::RtcClock::Extended
                               : reverse_windows::PcMotherboardC06::RtcClock::Standard, branches, laplace,
            // 0 is the processor of every earlier build; anything above the
            // highest level means the highest.
            reverse_windows::ProcessorIdentity::clamp(processor_identity < 0 ? 0U : unsigned(processor_identity)),
            // How much of the machine runs under the state domain of Mundo X.
            unsigned(std::clamp(state_level.load(std::memory_order_relaxed), 0, 4)));
        machine->enable_quantum_x86(quantum_x86 == JNI_TRUE);
        if (session_started_ms > 0)
            machine->attach_pci_config_write_journal(string_from(env, pci_write_journal), session_started_ms);
        auto instance = std::make_shared<Instance>(std::move(machine));
        std::lock_guard<std::mutex> lock(registry_mutex);
        if (next_handle == std::numeric_limits<jlong>::max())
            throw std::overflow_error("Se agotaron los identificadores de máquina.");
        const jlong handle = next_handle++;
        registry.emplace(handle, std::move(instance));
        return handle;
    });
}

JNIEXPORT void JNICALL Java_com_reversewindows_android_NativeMachine_close(
        JNIEnv* env, jclass, jlong handle) {
    call(env, false, [&] {
        std::shared_ptr<Instance> instance;
        {
            std::lock_guard<std::mutex> lock(registry_mutex);
            const auto it = registry.find(handle);
            if (it == registry.end()) return false;
            instance = std::move(it->second);
            registry.erase(it);
        }
        std::lock_guard<std::mutex> lock(instance->mutex);
        instance->machine.reset();
        return true;
    });
}

JNIEXPORT void JNICALL Java_com_reversewindows_android_NativeMachine_createDisk(
        JNIEnv* env, jclass, jstring disk, jlong capacity) {
    call(env, false, [&] {
        if (capacity <= 0) throw std::invalid_argument("Capacidad QSSD inválida.");
        reverse_windows::QssdDisk::create_bytes(string_from(env, disk), static_cast<std::uint64_t>(capacity));
        return true;
    });
}

JNIEXPORT jlong JNICALL Java_com_reversewindows_android_NativeMachine_defaultSystemDiskBytes(JNIEnv*, jclass) {
    return Session::kPrimeQssdBytes;
}

JNIEXPORT void JNICALL Java_com_reversewindows_android_NativeMachine_createQssdNtfs(
        JNIEnv* env,jclass,jstring disk,jint ntfs_fd,jlong ntfs_offset,jlong ntfs_bytes,
        jint esp_fd,jlong esp_offset,jlong esp_bytes) {
    call(env,false,[&] {
        const auto region = [](jint fd,jlong offset,jlong bytes) {
            if (fd < 0 || offset < 0 || bytes <= 0)
                throw std::invalid_argument("Región de semilla de disco inválida.");
            return reverse_windows::QssdNtfs::FileRegion{
                fd,static_cast<std::uint64_t>(offset),static_cast<std::uint64_t>(bytes)};
        };
        reverse_windows::QssdNtfs::create(string_from(env,disk),region(ntfs_fd,ntfs_offset,ntfs_bytes),
                                         region(esp_fd,esp_offset,esp_bytes));
        return true;
    });
}

JNIEXPORT jlong JNICALL Java_com_reversewindows_android_NativeMachine_engineTargetHz(JNIEnv*, jclass) {
    return Session::kEngineTargetHz;
}

JNIEXPORT jlong JNICALL Java_com_reversewindows_android_NativeMachine_engineWindowNs(JNIEnv*, jclass) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Session::kDefaultEngineWindow).count();
}

JNIEXPORT jlong JNICALL Java_com_reversewindows_android_NativeMachine_engineDelayNs(JNIEnv* env, jclass, jlong handle) {
    return call<jlong>(env, 0, [&] {
        return session(handle, [](Session& machine) { return static_cast<jlong>(machine.engine_delay().count()); });
    });
}

JNIEXPORT jlong JNICALL Java_com_reversewindows_android_NativeMachine_step(
        JNIEnv* env, jclass, jlong handle, jlong hostBudgetNs, jboolean coordinatorSharedBus) {
    return call<jlong>(env, 3, [&] {
        return session(handle, [hostBudgetNs, coordinatorSharedBus](Session& machine) {
            const auto result = machine.step_engine_window(std::chrono::nanoseconds(hostBudgetNs),
                                                           coordinatorSharedBus == JNI_TRUE);
            const auto outcome = result == Session::Step::Halted && machine.is_stopped()
                ? jint{4} : static_cast<jint>(result);
            const auto flags = outcome | (machine.video_pending() ? kVideoDirty : 0);
            return static_cast<jlong>((machine.last_engine_retired() << 9) | static_cast<unsigned>(flags));
        });
    });
}

JNIEXPORT void JNICALL Java_com_reversewindows_android_NativeMachine_setBackingReadTiming(
        JNIEnv* env, jclass, jlong handle, jboolean enabled) {
    call(env, false, [&] {
        // session() shares the execution mutex with step(), so no guest reader
        // is in flight while its owner changes the detailed measurement mode.
        return session(handle, [=](Session& machine) {
            machine.set_backing_read_timing_enabled(enabled == JNI_TRUE);
            return true;
        });
    });
}

JNIEXPORT jintArray JNICALL Java_com_reversewindows_android_NativeMachine_cpuThreadIds(
        JNIEnv* env, jclass, jlong handle) {
    return call<jintArray>(env, nullptr, [&] {
        return session(handle, [env](Session& machine) {
            const auto tids = machine.host_thread_ids();
            const auto count = static_cast<jsize>(tids.size());
            auto array = env->NewIntArray(count);
            if (array) env->SetIntArrayRegion(array, 0, count, tids.data());
            return array;
        });
    });
}

JNIEXPORT void JNICALL Java_com_reversewindows_android_NativeMachine_pointer(
        JNIEnv* env, jclass, jlong handle, jint dx, jint dy, jint buttons) {
    call<int>(env, 0, [&] {
        return session(handle, [=](Session& machine) {
            machine.pointer(dx, dy, static_cast<unsigned>(buttons) & 3U);
            return 0;
        });
    });
}

JNIEXPORT jboolean JNICALL Java_com_reversewindows_android_NativeMachine_key(
        JNIEnv* env, jclass, jlong handle, jint ascii, jint scancode, jboolean pressed) {
    return call<jboolean>(env, JNI_FALSE, [&] {
        return session(handle, [=](Session& machine) -> jboolean {
            return machine.key(static_cast<unsigned>(ascii), static_cast<unsigned>(scancode),
                               pressed != JNI_FALSE) ? JNI_TRUE : JNI_FALSE;
        });
    });
}

JNIEXPORT jboolean JNICALL Java_com_reversewindows_android_NativeMachine_sampleRamPressure(
        JNIEnv* env, jclass, jlong handle, jlong available, jlong threshold, jboolean low_memory) {
    return call<jboolean>(env, JNI_FALSE, [&] {
        if (available < 0 || threshold < 0)
            throw std::invalid_argument("Android devolvió un perfil de RAM inválido.");
        return session(handle, [=](Session& machine) -> jboolean {
            machine.sample_ram_pressure(static_cast<std::uint64_t>(available),
                    static_cast<std::uint64_t>(threshold), low_memory != JNI_FALSE);
            return machine.maintain_ram_budget() ? JNI_TRUE : JNI_FALSE;
        });
    });
}

JNIEXPORT jboolean JNICALL Java_com_reversewindows_android_NativeMachine_maintainRamBudget(
        JNIEnv* env, jclass, jlong handle) {
    return call<jboolean>(env, JNI_FALSE, [&] {
        return session(handle, [](Session& machine) -> jboolean {
            return machine.maintain_ram_budget() ? JNI_TRUE : JNI_FALSE;
        });
    });
}

JNIEXPORT jboolean JNICALL Java_com_reversewindows_android_NativeMachine_hasRamReclaimBacking(
        JNIEnv* env, jclass, jlong handle) {
    return call<jboolean>(env, JNI_FALSE, [&] {
        return session(handle, [](Session& machine) -> jboolean {
            return machine.has_ram_reclaim_backing() ? JNI_TRUE : JNI_FALSE;
        });
    });
}

JNIEXPORT jboolean JNICALL Java_com_reversewindows_android_NativeMachine_prepareRamReclaim(
        JNIEnv* env, jclass, jlong handle) {
    return call<jboolean>(env, JNI_FALSE, [&] {
        return session(handle, [](Session& machine) -> jboolean {
            return machine.prepare_ram_reclaim() ? JNI_TRUE : JNI_FALSE;
        });
    });
}

JNIEXPORT void JNICALL Java_com_reversewindows_android_NativeMachine_flush(
        JNIEnv* env, jclass, jlong handle) {
    call(env, false, [&] {
        return session(handle, [](Session& machine) {
            machine.flush();
            return true;
        });
    });
}

// Opt-in KDCOM byte transport. The same instance mutex as step() protects
// the UART, and no I/O waits occur while that mutex is held.
JNIEXPORT void JNICALL Java_com_reversewindows_android_NativeMachine_enableKernelDebug(
        JNIEnv* env, jclass, jlong handle) {
    call(env,false,[&]{return session(handle,[](Session& m){m.enable_kd_serial();return true;});});
}
JNIEXPORT void JNICALL Java_com_reversewindows_android_NativeMachine_kdConnected(
        JNIEnv* env, jclass, jlong handle, jboolean connected) {
    call(env,false,[&]{return session(handle,[&](Session& m){m.kd_serial().connected(connected==JNI_TRUE);return true;});});
}
JNIEXPORT jint JNICALL Java_com_reversewindows_android_NativeMachine_kdOffer(
        JNIEnv* env, jclass, jlong handle, jbyteArray input, jint offset, jint count) {
    return call<jint>(env,0,[&]{
        if(!input || offset<0 || count<0 || count>4096 || offset>env->GetArrayLength(input)-count)
            throw std::invalid_argument("Bloque KD inválido.");
        std::array<std::uint8_t,4096> bytes{};
        env->GetByteArrayRegion(input,offset,count,reinterpret_cast<jbyte*>(bytes.data()));
        if(env->ExceptionCheck())return jint{0};
        return session(handle,[&](Session& m){return static_cast<jint>(m.kd_serial().offer(bytes.data(),count));});
    });
}
JNIEXPORT jint JNICALL Java_com_reversewindows_android_NativeMachine_kdDrain(
        JNIEnv* env, jclass, jlong handle, jbyteArray output) {
    return call<jint>(env,0,[&]{
        if(!output || env->GetArrayLength(output)>4096)throw std::invalid_argument("Bloque KD inválido.");
        std::array<std::uint8_t,4096> bytes{};
        const auto size=session(handle,[&](Session& m){return static_cast<jint>(m.kd_serial().drain(bytes.data(),env->GetArrayLength(output)));});
        if(size)env->SetByteArrayRegion(output,0,size,reinterpret_cast<jbyte*>(bytes.data()));
        return size;
    });
}
JNIEXPORT jstring JNICALL Java_com_reversewindows_android_NativeMachine_kernelSnapshot(
        JNIEnv* env, jclass, jlong handle) {
    return call<jstring>(env,nullptr,[&]{return session(handle,[&](Session& m){return env->NewStringUTF(m.kernel_snapshot().c_str());});});
}

JNIEXPORT jbyteArray JNICALL Java_com_reversewindows_android_NativeMachine_kernelMinidump(
        JNIEnv* env, jclass, jlong handle, jint cpu_id) {
    return call<jbyteArray>(env, nullptr, [&]() -> jbyteArray {
        if (cpu_id < 0) throw std::invalid_argument("Identificador de vCPU inválido.");
        const auto dump = session(handle, [cpu_id](Session& machine) {
            return machine.kernel_minidump(static_cast<unsigned>(cpu_id));
        });
        if (dump.size() > static_cast<std::size_t>(std::numeric_limits<jsize>::max()))
            throw std::length_error("El volcado supera el tamaño de un arreglo Java.");
        const auto size = static_cast<jsize>(dump.size());
        auto bytes = env->NewByteArray(size);
        if (!bytes) return nullptr;
        if (size) env->SetByteArrayRegion(bytes, 0, size, reinterpret_cast<const jbyte*>(dump.data()));
        return env->ExceptionCheck() ? nullptr : bytes;
    });
}

JNIEXPORT jstring JNICALL Java_com_reversewindows_android_NativeMachine_diagnostic(
        JNIEnv* env, jclass, jlong handle, jboolean detailed) {
    return call<jstring>(env, nullptr, [&] {
        return session(handle, [env, detailed](Session& machine) {
            return env->NewStringUTF(machine.diagnostic(detailed == JNI_TRUE).c_str());
        });
    });
}

JNIEXPORT jlong JNICALL Java_com_reversewindows_android_NativeMachine_captureDiagnostic(
        JNIEnv* env, jclass, jlong handle, jboolean detailed) {
    return call<jlong>(env, 0, [&] {
        auto snapshot = session(handle, [detailed](Session& machine) {
            return std::make_shared<const reverse_windows::DiagnosticSnapshot>(
                    machine.capture_diagnostic_snapshot(detailed == JNI_TRUE));
        });
        std::lock_guard<std::mutex> lock(registry_mutex);
        if (next_diagnostic == std::numeric_limits<jlong>::max())
            throw std::runtime_error("Se agotaron los identificadores de diagnóstico.");
        const auto id = next_diagnostic++;
        diagnostics.emplace(id, std::move(snapshot));
        return id;
    });
}

JNIEXPORT jstring JNICALL Java_com_reversewindows_android_NativeMachine_serializeDiagnostic(
        JNIEnv* env, jclass, jlong id) {
    return call<jstring>(env, nullptr, [&] {
        std::shared_ptr<const reverse_windows::DiagnosticSnapshot> snapshot;
        {
            std::lock_guard<std::mutex> lock(registry_mutex);
            const auto it = diagnostics.find(id);
            if (it == diagnostics.end())
                throw std::invalid_argument("La muestra de diagnóstico está cerrada.");
            snapshot = it->second;
        }
        const auto json = snapshot->serialize();
        return env->NewStringUTF(json.c_str());
    });
}

JNIEXPORT void JNICALL Java_com_reversewindows_android_NativeMachine_releaseDiagnostic(
        JNIEnv* env, jclass, jlong id) {
    call(env, false, [&] {
        std::shared_ptr<const reverse_windows::DiagnosticSnapshot> snapshot;
        {
            std::lock_guard<std::mutex> lock(registry_mutex);
            const auto it = diagnostics.find(id);
            if (it == diagnostics.end()) return false;
            snapshot = std::move(it->second);
            diagnostics.erase(it);
        }
        // Free the (bounded) snapshot storage after releasing the registry lock.
        return true;
    });
}

JNIEXPORT jstring JNICALL Java_com_reversewindows_android_NativeMachine_guestDiagnostic(
        JNIEnv* env, jclass, jlong handle, jboolean detailed) {
    return call<jstring>(env, nullptr, [&] {
        return session(handle, [env, detailed](Session& machine) {
            return env->NewStringUTF(machine.guest_diagnostic(detailed == JNI_TRUE).c_str());
        });
    });
}

JNIEXPORT jintArray JNICALL Java_com_reversewindows_android_NativeMachine_captureVideo(
        JNIEnv* env, jclass, jlong handle, jbyteArray text) {
    return call<jintArray>(env, nullptr, [&] {
        std::array<std::uint8_t, 4000> cells{};
        if (!text || env->GetArrayLength(text) < static_cast<jsize>(cells.size()))
            throw std::invalid_argument("Buffer VGA insuficiente.");
        return session(handle, [&](Session& machine) -> jintArray {
            try {
                const auto frame = machine.capture_video(cells.data(), cells.size());
                if (!frame.graphics && !frame.text_bytes) return nullptr;
                const jint dimensions[]{static_cast<jint>(frame.width), static_cast<jint>(frame.height),
                                         static_cast<jint>(xgpu::FramebufferWorkAuthority::kStripeHeight)};
                const auto words = frame.graphics ? frame.graphics->size() : 0;
                const auto header = frame.graphics ? 3 : 2;
                if (words > std::size_t(std::numeric_limits<jsize>::max()) - header)
                    throw std::length_error("Actualización de video demasiado grande.");
                auto result = env->NewIntArray(static_cast<jsize>(words + header));
                if (!result) {
                    machine.retry_video();
                    return nullptr;
                }
                if (frame.graphics) {
                    auto* out = env->GetPrimitiveArrayCritical(result, nullptr);
                    if (!out) {
                        machine.retry_video();
                        return nullptr;
                    }
                    static_assert(sizeof(jint) == sizeof(std::uint32_t), "JNI color size");
                    std::memcpy(out, dimensions, sizeof(dimensions));
                    std::memcpy(static_cast<jint*>(out) + header, frame.graphics->data(),
                                words * sizeof(jint));
                    env->ReleasePrimitiveArrayCritical(result, out, 0);
                } else {
                    env->SetIntArrayRegion(result, 0, 2, dimensions);
                    env->SetByteArrayRegion(text, 0, static_cast<jsize>(frame.text_bytes),
                                            reinterpret_cast<const jbyte*>(cells.data()));
                }
                if (env->ExceptionCheck()) {
                    machine.retry_video();
                    return nullptr;
                }
                return result;
            } catch (...) {
                machine.retry_video();
                throw;
            }
        });
    });
}

JNIEXPORT void JNICALL Java_com_reversewindows_android_NativeMachine_retryVideo(
        JNIEnv* env, jclass, jlong handle) {
    call(env, false, [&] {
        return session(handle, [](Session& machine) { machine.retry_video(); return true; });
    });
}

JNIEXPORT jstring JNICALL Java_com_reversewindows_android_NativeMachine_cryptoProbe(JNIEnv* env, jclass) {
    return call<jstring>(env, nullptr, [&] {
        return env->NewStringUTF(reverse_windows::laplace_probe::report().c_str());
    });
}

} // extern "C"
