#include "boot_black_box.hpp"
#include <iostream>
#include <sstream>
#include <stdexcept>

int main() try {
  using Recorder = reverse_windows::BootBlackBox;
  unsigned checks = 0;
  const auto check = [&](bool condition, const char* why) {
    ++checks;
    if (!condition) throw std::runtime_error(why);
  };
  Recorder recorder;
  recorder.reset(1);
  Recorder::MachineSample machine;
  machine.started = 1;
  std::array<Recorder::CpuSample,Recorder::kMaxCpus> cpus{};
  cpus[0].id = 0; cpus[0].rip = 0x12345000; cpus[0].cr3 = 0x1000;
  for (unsigned second : {0U,10U,20U,30U,40U}) {
    machine.firmware_write_operations = second / 10;
    const auto result = recorder.sample(1 + std::uint64_t(second)*1'000'000'000, machine, cpus, 1, true);
    check(!result.suspected_stall && !result.capture_due, "UEFI writes must count as observable progress");
  }
  const auto stalled = recorder.sample(71'000'000'001ULL, machine, cpus, 1, true);
  check(stalled.suspected_stall && stalled.capture_due, "No new writes and repeated code page remain a stall hypothesis");
  std::ostringstream progress_json;
  recorder.write_json(progress_json);
  check(progress_json.str().find("\"firmware_write_operations\":\"4\"") != std::string::npos,
        "Firmware write count must survive the recorder JSON");

  recorder.reset(1);
  machine.terminal_fault = true;
  const auto failed = recorder.sample(2, machine, cpus, 1, true);
  check(failed.capture_due && !failed.suspected_stall,
        "Terminal host or platform fault must trigger capture without inventing a deadlock");
  const auto repeated = recorder.sample(3, machine, cpus, 1, true);
  check(!repeated.capture_due, "Terminal fault captures respect the refresh budget");
  std::ostringstream fault_json;
  recorder.write_json(fault_json);
  check(fault_json.str().find("\"terminal_fault\":true") != std::string::npos,
        "Terminal fault must survive the recorder JSON");
  recorder.set_enabled(false,4);
  check(!recorder.sample(5,machine,cpus,1,true).sampled, "Disabled recorder must remain disabled");
  Recorder frozen_display;
  frozen_display.reset(1);
  machine.terminal_fault=false;
  machine.video_fingerprint=0x1234;
  Recorder::Decision display_result;
  for (unsigned second : {0U,10U,20U,30U,40U}) {
    machine.video_updates=second+1;
    display_result=frozen_display.sample(1+std::uint64_t(second)*1'000'000'000,machine,cpus,1,true);
  }
  check(display_result.suspected_stall,
        "Republishing the same sampled output must not hide a possible frozen display");
  // The same sampled page can be a long-running checksum or a spin. Keep the
  // stall hypothesis but report whether the actual retirement counter changes.
  Recorder executing;
  executing.reset(1);
  machine={};machine.started=1;machine.stage=Recorder::kFirmwareStage;
  for (unsigned second : {0U,10U,20U,30U,40U}) {
    machine.steps=std::uint64_t(second)*1000;
    executing.sample(1+std::uint64_t(second)*1'000'000'000,machine,cpus,1,true);
  }
  std::ostringstream executing_json;executing.write_json(executing_json,false);
  check(executing.suspected_stall(),"Active polling is still a stall hypothesis");
  check(executing_json.str().find("\"sample_steps_delta\":\"10000\"")!=std::string::npos,"Retired guest delta must be visible");
  check(executing_json.str().find("\"retirement_observed_in_last_interval\":true")!=std::string::npos,"Active guest must not look inactive");
  check(executing_json.str().find("\"firmware_stall_reason\":\"same_sampled_page_with_guest_retirement\"")!=std::string::npos,
        "Repeated firmware page with retirement must be distinguishable from a frozen CPU");
  executing.sample(71'000'000'001ULL,machine,cpus,1,true);
  std::ostringstream inactive_json;executing.write_json(inactive_json,false);
  check(inactive_json.str().find("\"no_observed_guest_retirement_ns\":\"31000000000\"")!=std::string::npos,"No retirement duration must be visible");
  check(inactive_json.str().find("\"firmware_stall_reason\":\"same_sampled_page_without_guest_retirement\"")!=std::string::npos,
        "Repeated firmware page with no observed retirement must be identified");
  machine.steps=3;
  executing.sample(72'000'000'001ULL,machine,cpus,1,true);
  std::ostringstream reset_json;executing.write_json(reset_json,false);
  check(reset_json.str().find("\"sample_steps_delta\":\"0\"")!=std::string::npos,"Counter reset must not wrap the delta");
  check(reset_json.str().find("\"no_observed_guest_retirement_ns\":\"0\"")!=std::string::npos,"Counter reset must reset retirement time");
  check(reset_json.str().find("\"firmware_stall_reason\":null")!=std::string::npos,
        "Counter discontinuity must clear any firmware stall reason");
  machine.stage=2;
  for (unsigned second : {80U,90U,100U,110U,120U})
    executing.sample(1+std::uint64_t(second)*1'000'000'000,machine,cpus,1,true);
  std::ostringstream post_uefi_json;executing.write_json(post_uefi_json,false);
  check(executing.suspected_stall() && post_uefi_json.str().find("\"firmware_stall_reason\":null")!=std::string::npos,
        "A post-UEFI stall may still be reported without implying a firmware stall");
  std::ostringstream formatted;
  formatted << std::hex << std::showpos << std::showbase << std::uppercase;
  formatted.width(17);
  const auto saved_flags=formatted.flags();
  frozen_display.write_json(formatted);
  check(formatted.str().find("\"capacity\":2048")!=std::string::npos && formatted.str().front()=='{',
        "Caller stream formatting must not corrupt JSON numbers or add padding");
  check(formatted.flags()==saved_flags && formatted.width()==17, "Reporter must restore stream formatting");
  std::cout << "BOOT_BLACK_BOX_INTEGRATION_PASS checks=" << checks << '\n';
  return 0;
} catch (const std::exception& error) {
  std::cerr << "BOOT_BLACK_BOX_INTEGRATION_FAIL " << error.what() << '\n';
  return 1;
}
