// JNI de Terminal-X. Arranca la ISO de Linux incluida en la APK sobre la placa
// completa de Prime (UEFI propio, APIC, HPET, PCI, NVMe) con COM1 encendido, y
// mueve bytes entre la terminal de Android y el puerto serie del invitado.
// Un solo hilo de la actividad llama a step() y drain(); offer() puede llegar
// desde la interfaz. El mutex de la instancia protege la sesión en ambos casos.
#include "android_boot_session.hpp"
#include "terminal_video.hpp"

#include <jni.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
using Session = reverse_windows::AndroidBootSession;

struct Terminal {
  std::mutex mutex;
  std::unique_ptr<Session> machine;
  // virtio-snd output; the audio thread reads it without the session mutex.
  std::shared_ptr<reverse_windows::AudioRing> audio = std::make_shared<reverse_windows::AudioRing>();
};

std::mutex registry_mutex;
std::unordered_map<jlong, std::shared_ptr<Terminal>> registry;
jlong next_handle = 1;

void throw_java(JNIEnv* env, const char* type, const char* message) {
  if (env->ExceptionCheck()) return;
  if (jclass error = env->FindClass(type)) env->ThrowNew(error, message);
}

template <typename Return, typename Action>
Return guarded(JNIEnv* env, Return error_value, Action action) {
  try {
    return action();
  } catch (const std::invalid_argument& error) {
    throw_java(env, "java/lang/IllegalArgumentException", error.what());
  } catch (const std::bad_alloc&) {
    throw_java(env, "java/lang/OutOfMemoryError", "Memoria insuficiente para Linux.");
  } catch (const std::exception& error) {
    throw_java(env, "java/lang/IllegalStateException", error.what());
  } catch (...) {
    throw_java(env, "java/lang/IllegalStateException", "Fallo nativo desconocido.");
  }
  return error_value;
}

std::string utf8(JNIEnv* env, jstring value) {
  if (!value) return {};
  const char* chars = env->GetStringUTFChars(value, nullptr);
  if (!chars) throw std::bad_alloc();
  std::string out(chars);
  env->ReleaseStringUTFChars(value, chars);
  return out;
}

template <typename Action>
auto with_terminal(jlong handle, Action action) {
  std::shared_ptr<Terminal> terminal;
  {
    std::lock_guard<std::mutex> lock(registry_mutex);
    const auto it = registry.find(handle);
    if (it == registry.end()) throw std::invalid_argument("La terminal está cerrada.");
    terminal = it->second;
  }
  std::lock_guard<std::mutex> lock(terminal->mutex);
  if (!terminal->machine) throw std::invalid_argument("La terminal está cerrada.");
  return action(*terminal->machine);
}

std::shared_ptr<reverse_windows::AudioRing> audio_of(jlong handle) {
  std::lock_guard<std::mutex> lock(registry_mutex);
  const auto it = registry.find(handle);
  if (it == registry.end()) throw std::invalid_argument("La terminal está cerrada.");
  return it->second->audio;
}

// Keep the Terminal-X Ubuntu profile tied to the full Prime board.
static_assert(Session::kPrimeRamBytes == (64ULL << 30));
static_assert(Session::kPrimeCpuTopology.cores == 8 && Session::kPrimeCpuTopology.threads_per_core == 2);
}  // namespace

extern "C" {

JNIEXPORT jlong JNICALL Java_com_reversewindows_android_TerminalNative_open(
    JNIEnv* env, jclass, jstring folder, jint iso_fd, jlong iso_bytes, jlong available, jlong threshold,
    jboolean low_memory, jintArray dns_servers, jstring boot_options, jint engine) {
  return guarded<jlong>(env, 0, [&] {
    if (iso_fd < 0 || iso_bytes <= 0) throw std::invalid_argument("La ISO de Linux no se pudo abrir.");
    if (available < 0 || threshold < 0) throw std::invalid_argument("Android devolvió un perfil de RAM inválido.");
    const std::filesystem::path dir(utf8(env, folder));
    // RAM pages Android cannot keep resident go to this folder (a phone with little free RAM).
    std::filesystem::create_directories(dir / "ram");
    auto profile = Session::terminal_ram_profile(std::uint64_t(available), std::uint64_t(threshold),
                                                 low_memory == JNI_TRUE);
    // El disco NVMe de Linux se conserva entre arranques: solo se crea la primera vez.
    const auto disk = dir / "ubuntu-disco.rqvd";
    const std::uint64_t create = std::filesystem::exists(disk) ? 0 : Session::kPrimeQssdBytes;
    // The engine, as the app chose it (TerminalMachine.ENGINE_*): bits 0-1 Laplace
    // (0 off, 1 observe, 2 act), 2-3 Éter branches (0 off, 1 prepare, 2 live),
    // 4-6 processor identity, bit 7 the ISO through Éter's connectors, bit 8 no
    // Éter ARM64 blocks at all (diagnostics), bit 9 every processor on this
    // thread (no worker lanes: Linux's processors mostly wait, and the shared
    // bus costs more than the lanes give).
    using Laplace = cosmic_pc::Cpu::LaplaceCycleMode;
    using Branches = cosmic_pc::Cpu::EtherBranchMode;
    const unsigned e = unsigned(engine);
    const bool installed_boot = (e & 0x400U) != 0;
    if (installed_boot && create) throw std::runtime_error("Falta el QSSD de Linux. Inserta la ISO completa.");
    const auto laplace = (e & 3U) == 2 ? Laplace::Act : (e & 3U) == 1 ? Laplace::Observe : Laplace::Off;
    const auto branches = ((e >> 2) & 3U) == 2 ? Branches::Live : ((e >> 2) & 3U) == 1 ? Branches::Prepare
                                                                                     : Branches::Off;
    const auto identity = reverse_windows::ProcessorIdentity::clamp((e >> 4) & 7U);
    const auto optical = (e & 0x80U) ? Session::OpticalAccess::EtherConnectors : Session::OpticalAccess::Direct;
    auto machine = std::make_unique<Session>(
        disk, 0, Session::BootSource::UefiUsbInstaller, iso_fd, std::uint64_t(iso_bytes),
        profile, dir / "ram", dir / "linux-vram.rqvd", std::filesystem::path{},
        Session::kPrimeCpuTopology, true, Session::kPrimeCpuClock, create,
        optical, false, std::vector<std::uint8_t>{}, (e & 0x200U) == 0,
        reverse_windows::PcMotherboardC06::RtcClock::Standard, branches, laplace, identity);
    machine->select_linux_guest();
    if (e & 0x100U) machine->disable_ether_blocks();
    machine->enable_com1();
    machine->enable_open_bus();
    machine->declare_sse41();
    machine->enable_pc_details();  // no ACPI or keylock warnings at boot
    machine->enable_laplace_stream();  // with worker lanes too: the stream service has its own lock
    // Direct EFI entry. Keep the longest command line within the firmware's 79 UTF-16 units.
    // The 16 processors run on worker lanes (on one host thread the kernel's stop_machine
    // waits never finished: soft lockups). COM1 is emulated: no baud rate (79 units max).
    std::string options = "initrd=\\initrd quiet console=ttyS0";
    if (boot_options) options += " " + utf8(env, boot_options);
    // A brand-new QSSD can be left at its pristine header if Android stopped
    // the VM before Linux started. Never infer freshness from a mount error.
    if (machine->system_disk_pristine()) {
      if (installed_boot) throw std::runtime_error("QSSD vacío. Inserta la ISO completa para instalar Linux.");
      options += " txfresh";
    }
    // One guest processor per worker lane (a host core, up to kPrimeHostWorkers). With more
    // processors than lanes, two of them share a lane and each one waits its turn for whole
    // guest seconds: the kernel's watchdog reported soft lockups and stop_machine stalled.
    // Measured on the probe: 16 processors on 2 lanes locked up at 60 s of guest time;
    // matched to the lanes, no lockups. 10 units ("nr_cpus=8"), still within the 79.
    const unsigned lanes = std::min(reverse_windows::AndroidBootSession::kPrimeHostWorkers,
                                    std::max(1U, std::thread::hardware_concurrency()));
    options += " nr_cpus=" + std::to_string(lanes);
    machine->set_boot_options(options);
    // The phone's own resolvers first (IPv4, host order), then public ones.
    reverse_windows::UserNet::Options net;
    std::vector<std::uint32_t> dns;
    if (dns_servers) {
      const auto count = std::min<jsize>(env->GetArrayLength(dns_servers), 8);
      std::vector<jint> values(std::size_t(count > 0 ? count : 0));
      if (count > 0) env->GetIntArrayRegion(dns_servers, 0, count, values.data());
      for (const auto v : values) if (v) dns.push_back(std::uint32_t(v));
    }
    for (const auto fallback : net.dns) dns.push_back(fallback);
    net.dns = std::move(dns);
    // Ubuntu starts with outbound NAT only. No forwarded SSH or development ports.
    machine->enable_network(std::move(net));
    auto terminal = std::make_shared<Terminal>();
    machine->enable_sound(terminal->audio);  // virtio-snd at PCI 00:08
    machine->enable_free_page_reporting();  // virtio-balloon at PCI 00:09 → QRAM field
    machine->kd_serial().connected(true);
    // Saved state (S3) from the last "Apagar": Linux wakes where it was. An image
    // from another ISO, disk or RAM is deleted and the machine boots normally.
    // medio.libre: the app has just swapped the full ISO for the small boot one, which
    // the guest does not use once it runs from the QSSD; allowed for this one wake only.
    const auto saved = dir / "estado.s3";
    const auto free_medium = dir / "medio.libre";
    std::error_code ignored;
    const bool any_medium = installed_boot && std::filesystem::exists(free_medium, ignored);
    if (std::filesystem::exists(saved, ignored)) machine->resume_sleep_image(saved, any_medium);
    std::filesystem::remove(free_medium, ignored);
    terminal->machine = std::move(machine);
    std::lock_guard<std::mutex> lock(registry_mutex);
    if (next_handle == std::numeric_limits<jlong>::max()) throw std::overflow_error("Sin identificadores.");
    const jlong handle = next_handle++;
    registry.emplace(handle, std::move(terminal));
    return handle;
  });
}

// 0 corre, 1 espera tecla, 2 detenida, 3 fallo, 4 apagada, 5 espera RAM.
// Low byte is the original status. Above it report retired instructions
// only for windows that actually exercised the shared bus. A single JNI
// transition accounts for work, including waits, in either scheduling mode.
JNIEXPORT jlong JNICALL Java_com_reversewindows_android_TerminalNative_stepMeasured(
    JNIEnv* env, jclass, jlong handle, jlong budget_ns, jboolean coordinator) {
  return guarded<jlong>(env, 3, [&] {
    return with_terminal(handle, [&](Session& machine) {
      const auto ns = std::clamp<jlong>(budget_ns, 1'000'000, 8'000'000);
      const auto before = machine.shared_bus_rounds();
      const auto result = machine.step_engine_window(std::chrono::nanoseconds(ns), coordinator == JNI_TRUE);
      if (result == Session::Step::Halted && machine.is_stopped()) return jlong{4};
      const auto retired = machine.last_engine_retired();
      if (result != Session::Step::Running || machine.shared_bus_rounds() <= before ||
          retired > (std::uint64_t(std::numeric_limits<jlong>::max()) >> 8))
        return static_cast<jlong>(result);
      return static_cast<jlong>((retired << 8) | static_cast<unsigned>(result));
    });
  });
}

JNIEXPORT jint JNICALL Java_com_reversewindows_android_TerminalNative_drain(
    JNIEnv* env, jclass, jlong handle, jbyteArray output) {
  return guarded<jint>(env, 0, [&] {
    if (!output) throw std::invalid_argument("Búfer nulo.");
    const auto room = std::min<jsize>(env->GetArrayLength(output), 4096);
    std::array<std::uint8_t, 4096> bytes{};
    const auto size = with_terminal(handle, [&](Session& machine) {
      return static_cast<jint>(machine.kd_serial().drain(bytes.data(), std::size_t(room)));
    });
    if (size > 0) env->SetByteArrayRegion(output, 0, size, reinterpret_cast<const jbyte*>(bytes.data()));
    return size;
  });
}

JNIEXPORT jint JNICALL Java_com_reversewindows_android_TerminalNative_offer(
    JNIEnv* env, jclass, jlong handle, jbyteArray input, jint offset, jint count) {
  return guarded<jint>(env, 0, [&] {
    if (!input || offset < 0 || count < 0 || count > 4096 || offset > env->GetArrayLength(input) - count)
      throw std::invalid_argument("Bloque de teclado inválido.");
    std::array<std::uint8_t, 4096> bytes{};
    env->GetByteArrayRegion(input, offset, count, reinterpret_cast<jbyte*>(bytes.data()));
    if (env->ExceptionCheck()) return jint{0};
    return with_terminal(handle, [&](Session& machine) {
      return static_cast<jint>(machine.kd_serial().offer(bytes.data(), std::size_t(count)));
    });
  });
}

// Lo que falta para la siguiente ventana del motor; 0 si ya toca correr.
JNIEXPORT jlong JNICALL Java_com_reversewindows_android_TerminalNative_delayNs(JNIEnv* env, jclass, jlong handle) {
  return guarded<jlong>(env, 0, [&] {
    return with_terminal(handle, [](Session& machine) { return static_cast<jlong>(machine.engine_delay().count()); });
  });
}

JNIEXPORT jlong JNICALL Java_com_reversewindows_android_TerminalNative_steps(JNIEnv* env, jclass, jlong handle) {
  return guarded<jlong>(env, 0, [&] {
    return with_terminal(handle, [](Session& machine) { return static_cast<jlong>(machine.session_steps()); });
  });
}

JNIEXPORT void JNICALL Java_com_reversewindows_android_TerminalNative_sampleRamPressure(
    JNIEnv* env, jclass, jlong handle, jlong available, jlong threshold, jboolean low_memory) {
  guarded<int>(env, 0, [&] {
    if (available < 0 || threshold < 0) return 0;
    with_terminal(handle, [&](Session& machine) {
      machine.sample_ram_pressure(std::uint64_t(available), std::uint64_t(threshold), low_memory == JNI_TRUE);
      machine.maintain_ram_budget();
    });
    return 1;
  });
}

JNIEXPORT jstring JNICALL Java_com_reversewindows_android_TerminalNative_diagnostic(
    JNIEnv* env, jclass, jlong handle) {
  return guarded<jstring>(env, nullptr, [&] {
    const auto text = with_terminal(handle, [](Session& machine) { return machine.diagnostic(false, true); });
    return env->NewStringUTF(text.c_str());
  });
}

// The guest screen: null when nothing changed, otherwise {width, height,
// count, then count rectangles of x, y, w, h and w*h opaque ARGB pixels}.
JNIEXPORT jintArray JNICALL Java_com_reversewindows_android_TerminalNative_video(
    JNIEnv* env, jclass, jlong handle, jboolean full, jintArray reuse) {
  return guarded<jintArray>(env, nullptr, [&] {
    return with_terminal(handle, [&](Session& machine) {
      return terminal_video(env, machine, full == JNI_TRUE, reuse);
    });
  });
}

// A key for the guest's PS/2 keyboard (set 1 scancode, 0xE0xx for extended).
JNIEXPORT jboolean JNICALL Java_com_reversewindows_android_TerminalNative_key(
    JNIEnv* env, jclass, jlong handle, jint ascii, jint scancode, jboolean down) {
  return guarded<jboolean>(env, JNI_FALSE, [&] {
    return with_terminal(handle, [&](Session& machine) {
      return machine.key(unsigned(ascii) & 0xffU, unsigned(scancode), down == JNI_TRUE) ? JNI_TRUE : JNI_FALSE;
    });
  });
}

// The guest's PS/2 mouse: relative motion and buttons (bit 0 left, bit 1 right).
JNIEXPORT void JNICALL Java_com_reversewindows_android_TerminalNative_pointer(
    JNIEnv* env, jclass, jlong handle, jint dx, jint dy, jint buttons) {
  guarded<jboolean>(env, JNI_FALSE, [&] {
    return with_terminal(handle, [&](Session& machine) {
      machine.pointer(int(dx), int(dy), unsigned(buttons) & 3U);
      return JNI_TRUE;
    });
  });
}

// Sound format the guest chose: {rate, channels, bits, generation}.
JNIEXPORT jintArray JNICALL Java_com_reversewindows_android_TerminalNative_audioFormat(
    JNIEnv* env, jclass, jlong handle) {
  return guarded<jintArray>(env, nullptr, [&]() -> jintArray {
    const auto f = audio_of(handle)->format();
    const jint words[4] = {jint(f.rate), jint(f.channels), jint(f.bits), jint(f.generation)};
    auto result = env->NewIntArray(4);
    if (result) env->SetIntArrayRegion(result, 0, 4, words);
    return result;
  });
}

// PCM bytes waiting for the speaker; 0 when the guest is silent.
JNIEXPORT jint JNICALL Java_com_reversewindows_android_TerminalNative_audio(
    JNIEnv* env, jclass, jlong handle, jbyteArray output) {
  return guarded<jint>(env, 0, [&] {
    if (!output) throw std::invalid_argument("Búfer nulo.");
    const auto room = std::min<jsize>(env->GetArrayLength(output), 16384);
    std::array<std::uint8_t, 16384> bytes{};
    const auto size = jint(audio_of(handle)->take(bytes.data(), std::size_t(room)));
    if (size > 0) env->SetByteArrayRegion(output, 0, size, reinterpret_cast<const jbyte*>(bytes.data()));
    return size;
  });
}

JNIEXPORT void JNICALL Java_com_reversewindows_android_TerminalNative_size(
    JNIEnv* env, jclass, jlong handle, jint columns, jint rows) {
  guarded<bool>(env, false, [&] {
    if (columns <= 0 || rows <= 0) return false;
    return with_terminal(handle, [&](Session& machine) {
      machine.set_terminal_size(unsigned(columns), unsigned(rows));
      return true;
    });
  });
}

// S3: whether this open woke from a saved state.
JNIEXPORT jboolean JNICALL Java_com_reversewindows_android_TerminalNative_resumed(JNIEnv* env, jclass, jlong handle) {
  return guarded<jboolean>(env, JNI_FALSE, [&] {
    return with_terminal(handle, [&](Session& machine) { return machine.sleep_resumes() ? JNI_TRUE : JNI_FALSE; });
  });
}

// S3: the ACPI sleep button; Linux decides whether to sleep.
JNIEXPORT void JNICALL Java_com_reversewindows_android_TerminalNative_sleepButton(JNIEnv* env, jclass, jlong handle) {
  guarded<bool>(env, false, [&] {
    return with_terminal(handle, [&](Session& machine) { machine.press_sleep_button(); return true; });
  });
}

JNIEXPORT jboolean JNICALL Java_com_reversewindows_android_TerminalNative_sleeping(JNIEnv* env, jclass, jlong handle) {
  return guarded<jboolean>(env, JNI_FALSE, [&] {
    return with_terminal(handle, [&](Session& machine) { return machine.sleeping() ? JNI_TRUE : JNI_FALSE; });
  });
}

// S3: RAM to FOLDER/estado.s3 once Linux sleeps; bytes written.
JNIEXPORT jlong JNICALL Java_com_reversewindows_android_TerminalNative_saveSleep(
    JNIEnv* env, jclass, jlong handle, jstring folder) {
  return guarded<jlong>(env, -1, [&] {
    const std::filesystem::path dir(utf8(env, folder));
    return with_terminal(handle, [&](Session& machine) {
      return static_cast<jlong>(machine.save_sleep_image(dir / "estado.s3"));
    });
  });
}

JNIEXPORT void JNICALL Java_com_reversewindows_android_TerminalNative_close(JNIEnv* env, jclass, jlong handle) {
  guarded<bool>(env, false, [&] {
    std::shared_ptr<Terminal> terminal;
    {
      std::lock_guard<std::mutex> lock(registry_mutex);
      const auto it = registry.find(handle);
      if (it == registry.end()) return false;
      terminal = std::move(it->second);
      registry.erase(it);
    }
    std::lock_guard<std::mutex> lock(terminal->mutex);
    terminal->machine.reset();
    return true;
  });
}


// Pantalla de juego (opción A del traductor DirectX Mundo X): la superficie del teléfono donde el
// motor DirectX presenta directo, sin pasar por Linux. La lleva libmundox_dx.so.
namespace {
void* mundox_dx_lib() {
  static void* lib = dlopen("libmundox_dx.so", RTLD_NOW | RTLD_LOCAL);
  return lib;
}
}  // namespace

JNIEXPORT void JNICALL Java_com_reversewindows_android_TerminalNative_gameSurface(JNIEnv* env, jclass, jobject surface) {
  static ANativeWindow* current = nullptr;
  auto set = mundox_dx_lib() ? reinterpret_cast<void (*)(void*)>(dlsym(mundox_dx_lib(), "mxdx_set_window")) : nullptr;
  ANativeWindow* window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
  if (set) set(window);
  // la superficie Vulkan guarda su propia referencia: la anterior se suelta aquí
  if (current) ANativeWindow_release(current);
  current = window;
}

JNIEXPORT jlong JNICALL Java_com_reversewindows_android_TerminalNative_gamePresents(JNIEnv*, jclass) {
  auto get = mundox_dx_lib() ? reinterpret_cast<std::uint64_t (*)()>(dlsym(mundox_dx_lib(), "mxdx_presents")) : nullptr;
  return get ? jlong(get()) : 0;
}
}  // extern "C"
