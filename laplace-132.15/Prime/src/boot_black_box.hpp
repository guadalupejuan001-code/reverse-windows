#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <ostream>

namespace reverse_windows {

// Bounded observations of a paused VM, plus serialized device trace events.
// This is a flight recorder, not an instruction trace. No per-instruction hook
// is installed and a repeated sample never proves a guest deadlock.
class BootBlackBox {
 public:
  static constexpr std::size_t kCapacity=2048, kMaxCpus=16;
  static constexpr std::uint64_t kSampleNs=250'000'000, kStallNs=30'000'000'000;
  static constexpr std::uint64_t kCaptureRefreshNs=5'000'000'000;
  static constexpr std::uint32_t kFirmwareStage=1;
  enum class Kind : std::uint8_t { Session, Machine, Cpu, Uefi, Storage, SuspectedStall, Progress, Capture };
  struct CpuSample {
    std::uint64_t rip=0,cr3=0,steps=0,irq_delivery_id=0,exception_deliveries=0;
    std::uint32_t flags=0;
    std::int32_t exception=-1,last_exception_vector=-1;
    std::uint8_t id=0,mode=0,pending=0,in_service=0;
    bool halted=false,nmi_pending=false;
    std::array<std::uint8_t,16> instruction{};
    std::uint8_t instruction_bytes=0,instruction_status=0;
  };
  struct MachineSample {
    std::uint64_t steps=0,restarts=0,storage_reads=0,storage_writes=0;
    std::uint64_t video_updates=0,video_fingerprint=0,irq_delivered=0;
    std::uint64_t firmware_write_operations=0;
    std::uint32_t stage=0,started=0;
    bool expected_wait=false,video_pending=false,powered_off=false,terminal_fault=false;
  };
  struct Event {
    std::uint64_t sequence=0,wall_ns=0,steps=0,rip=0,cr3=0,a=0,b=0,c=0,d=0,exception_deliveries=0;
    std::uint64_t firmware_write_operations=0;
    std::uint32_t flags=0,stage=0;
    std::int32_t exception=-1,last_exception_vector=-1;
    std::array<std::uint8_t,16> instruction{};
    char source[12]{},phase[28]{};
    Kind kind=Kind::Session;
    std::uint8_t cpu=255,mode=0,pending=0,in_service=0,instruction_bytes=0,instruction_status=0;
    bool halted=false,nmi_pending=false,steps_exact=true,error=false;
  };
  static_assert(sizeof(Event)*kCapacity < 512*1024,"flight recorder exceeds its memory cap");
  struct Decision { bool sampled=false,capture_due=false,suspected_stall=false; };

  explicit BootBlackBox(bool enabled=true) noexcept : enabled_(enabled) {}
  bool enabled() const noexcept{return enabled_;}
  bool due(std::uint64_t now) const noexcept {return enabled_ && (!sampled_ || now<last_sample_ns_ || now-last_sample_ns_>=kSampleNs);}
  void set_enabled(bool enabled,std::uint64_t now) noexcept {
    if(enabled_==enabled)return;
    enabled_=enabled;sampled_=false;suspected_=false;last_progress_ns_=now;
    repeats_={}; last_capture_ns_=0;capture_recorded_=false;
    last_retirement_ns_=now;last_step_delta_=last_sample_elapsed_ns_=0;
  }
  void reset(std::uint64_t now) noexcept {
    begin_=size_=0;dropped_=trace_suppressed_=0;sequence_=0;sample_count_=0;
    sampled_=suspected_=capture_recorded_=false;last_sample_ns_=last_progress_ns_=now;last_capture_ns_=0;
    run_wall_ns_=sampler_wall_ns_=sampler_peak_ns_=trace_wall_ns_=0;
    capture_wall_ns_=capture_peak_ns_=capture_budget_overruns_=0;
    repeats_={};last_={};trace_events_in_window_=0;++session_;
    last_retirement_ns_=now;last_step_delta_=last_sample_elapsed_ns_=0;
    if(enabled_){Event e;e.kind=Kind::Session;e.wall_ns=now;e.a=session_;push(e);}
  }
  std::size_t size() const noexcept{return size_;}
  std::uint64_t dropped()const noexcept{return dropped_;}
  std::uint64_t session()const noexcept{return session_;}
  bool suspected_stall()const noexcept{return suspected_;}
  const Event& at(std::size_t index)const{return events_.at((begin_+index)%kCapacity);}
  void add_run_wall(std::uint64_t elapsed)noexcept{if(enabled_)run_wall_ns_+=elapsed;}
  void add_sampler_wall(std::uint64_t elapsed)noexcept{if(enabled_){sampler_wall_ns_+=elapsed;sampler_peak_ns_=std::max(sampler_peak_ns_,elapsed);}}
  void add_trace_wall(std::uint64_t elapsed)noexcept{if(enabled_)trace_wall_ns_+=elapsed;}
  void note_capture(std::uint64_t now,bool success,bool identity,std::uint64_t code,std::uint64_t elapsed)noexcept{
    if(!enabled_)return;
    Event e;e.kind=Kind::Capture;e.wall_ns=now;e.steps=last_.steps;e.a=success;e.b=identity;e.c=code;e.d=elapsed;push(e);
    capture_wall_ns_+=elapsed;capture_peak_ns_=std::max(capture_peak_ns_,elapsed);
    if(elapsed>8'000'000)++capture_budget_overruns_;
  }
  void trace(std::uint64_t now,Kind kind,const char* source,const char* phase,
             std::uint64_t a,std::uint64_t b,std::uint64_t c,std::uint64_t d,
             bool error=false,std::uint64_t rip=0,unsigned cpu=255)noexcept{
    if(!enabled_)return;
    // Keep execution samples useful even when firmware polls thousands of
    // times between samples. Counts explicitly expose discarded trace detail.
    if(trace_events_in_window_>=128 || (trace_events_in_window_>=64 && !error)){++trace_suppressed_;return;}
    ++trace_events_in_window_;Event e;e.kind=kind;e.wall_ns=now;e.steps=last_.steps;e.steps_exact=false;
    e.rip=rip;e.cpu=std::uint8_t(cpu);e.a=a;e.b=b;e.c=c;e.d=d;e.error=error;
    copy(e.source,source);copy(e.phase,phase);push(e);
  }

  Decision sample(std::uint64_t now,const MachineSample& machine,
                  const std::array<CpuSample,kMaxCpus>& cpus,std::size_t count,bool force=false)noexcept{
    Decision decision;if(!enabled_ || (!force && !due(now)))return decision;
    count=std::min(count,kMaxCpus);decision.sampled=true;
    const bool clock_reset=sampled_ && now<last_sample_ns_;
    const bool restarted=sampled_ && machine.restarts!=last_.restarts;
    // Retirement and boot milestones are independent. A changing instruction
    // count is not proof of boot progress, but neither is a repeated RIP proof
    // of zero execution. Reset deltas on counter/clock discontinuities.
    const bool discontinuity=!sampled_ || clock_reset || restarted || machine.steps<last_.steps;
    last_step_delta_=discontinuity?0:machine.steps-last_.steps;
    last_sample_elapsed_ns_=discontinuity?0:now-last_sample_ns_;
    if(discontinuity || last_step_delta_)last_retirement_ns_=now;
    const bool progress=discontinuity || machine.stage!=last_.stage ||
        machine.started!=last_.started || machine.storage_reads!=last_.storage_reads ||
        machine.storage_writes!=last_.storage_writes ||
        (machine.video_updates!=last_.video_updates && machine.video_fingerprint!=last_.video_fingerprint) ||
        machine.firmware_write_operations!=last_.firmware_write_operations;
    if(progress || machine.expected_wait || machine.powered_off)last_progress_ns_=now;
    if(discontinuity){repeats_={};last_capture_ns_=0;capture_recorded_=false;}
    Event m;m.kind=Kind::Machine;m.wall_ns=now;m.steps=machine.steps;m.stage=machine.stage;
    m.a=machine.storage_reads;m.b=machine.storage_writes;m.c=machine.video_updates;m.d=machine.irq_delivered;
    m.rip=machine.video_fingerprint;m.flags=(machine.expected_wait?1U:0U)|(machine.video_pending?2U:0U)|(machine.powered_off?4U:0U)|(machine.terminal_fault?8U:0U);
    m.firmware_write_operations=machine.firmware_write_operations;
    m.cr3=machine.restarts;m.cpu=std::uint8_t(machine.started);push(m);
    bool repeating=false;unsigned repeated_cpu=255;
    for(std::size_t i=0;i<count;++i){const auto& s=cpus[i];if(s.id>=kMaxCpus)continue;
      auto& p=repeats_[s.id];
      const bool same=p.valid && p.page==(s.rip>>12) && p.cr3==s.cr3 && p.mode==s.mode;
      if(!same){p.since=now;p.samples=1;}else ++p.samples;
      if(same && now>=p.since && now-p.since>=kStallNs && p.samples>=4){repeating=true;repeated_cpu=s.id;}
      p.valid=true;p.page=s.rip>>12;p.cr3=s.cr3;p.mode=s.mode;p.steps=s.steps;
      Event e;e.kind=Kind::Cpu;e.wall_ns=now;e.steps=machine.steps;e.cpu=s.id;e.rip=s.rip;e.cr3=s.cr3;
      e.a=s.steps;e.b=s.irq_delivery_id;e.c=p.samples;e.d=now>=p.since?now-p.since:0;
      e.flags=s.flags;e.exception=s.exception;e.mode=s.mode;e.pending=s.pending;e.in_service=s.in_service;
      e.halted=s.halted;e.nmi_pending=s.nmi_pending;e.instruction=s.instruction;
      e.instruction_bytes=std::min<std::uint8_t>(s.instruction_bytes,s.instruction.size());
      e.instruction_status=s.instruction_status;e.exception_deliveries=s.exception_deliveries;
      e.last_exception_vector=s.last_exception_vector;push(e);
    }
    const bool no_progress=now>=last_progress_ns_ && now-last_progress_ns_>=kStallNs;
    const bool suspected=no_progress && repeating && !machine.expected_wait && !machine.powered_off;
    if(suspected!=suspected_){Event e;e.kind=suspected?Kind::SuspectedStall:Kind::Progress;
      e.wall_ns=now;e.steps=machine.steps;e.cpu=std::uint8_t(repeated_cpu);e.a=now-last_progress_ns_;push(e);}
    suspected_=suspected;
    bool terminal=machine.terminal_fault;for(std::size_t i=0;i<count;++i)terminal|=cpus[i].exception>=0;
    if((suspected || terminal) && (!capture_recorded_ || now<last_capture_ns_ || now-last_capture_ns_>=kCaptureRefreshNs)){
      last_capture_ns_=now;capture_recorded_=true;decision.capture_due=true;
    }
    decision.suspected_stall=suspected_;last_=machine;sampled_=true;last_sample_ns_=now;
    trace_events_in_window_=0;++sample_count_;return decision;
  }

  void write_json(std::ostream& out,bool events=true)const{
    const auto flags=out.flags();const auto fill=out.fill();const auto width=out.width();
    const auto without_retirement=sampled_ && last_sample_ns_>=last_retirement_ns_?last_sample_ns_-last_retirement_ns_:0;
    out<<std::dec<<std::noshowpos<<std::noshowbase<<std::nouppercase;out.width(0);
    out<<"{\"schema\":\"reverse-windows-flight-recorder-v1\",\"enabled\":"<<(enabled_?"true":"false")
       <<",\"sample_period_ms\":250,\"capacity\":"<<kCapacity<<",\"resident_bytes\":"<<sizeof(events_)
       <<",\"session\":\""<<session_<<"\",\"records\":"<<size_<<",\"dropped\":\""<<dropped_
       <<"\",\"trace_suppressed\":\""<<trace_suppressed_<<"\",\"sample_count\":\""<<sample_count_
       <<"\",\"oldest_sequence\":\""<<(size_?at(0).sequence:0)<<"\",\"newest_sequence\":\""<<(size_?at(size_-1).sequence:0)
       <<"\",\"oldest_monotonic_ns\":\""<<(size_?at(0).wall_ns:0)<<"\",\"newest_monotonic_ns\":\""<<(size_?at(size_-1).wall_ns:0)
       <<"\",\"suspected_stall\":"<<(suspected_?"true":"false")
       <<",\"sample_steps_delta\":\""<<last_step_delta_<<"\",\"sample_elapsed_ns\":\""<<last_sample_elapsed_ns_
       <<"\",\"no_observed_guest_retirement_ns\":\""<<without_retirement
       <<"\",\"retirement_observed_in_last_interval\":"<<(last_step_delta_?"true":"false")
       <<",\"hypothesis\":\""<<(suspected_?"same_sampled_code_page_without_storage_or_output_progress":"none")
       <<"\",\"firmware_stall_reason\":";
    if(suspected_ && last_.stage==kFirmwareStage)
      quoted(out,without_retirement>=kStallNs?"same_sampled_page_without_guest_retirement":
          "same_sampled_page_with_guest_retirement");
    else out<<"null";
    out<<",\"deadlock_proven\":false,\"sampling_can_miss_transient_exceptions\":true,\"output_fingerprint_is_sampled\":true"
       <<",\"timing\":{\"run_wall_ns\":\""<<run_wall_ns_<<"\",\"trace_inside_run_ns\":\""<<trace_wall_ns_
       <<"\",\"sampler_outside_run_ns\":\""<<sampler_wall_ns_<<"\",\"sampler_peak_ns\":\""<<sampler_peak_ns_
       <<"\",\"capture_inside_sampler_ns\":\""<<capture_wall_ns_<<"\",\"capture_peak_ns\":\""<<capture_peak_ns_
       <<"\",\"capture_budget_overruns\":\""<<capture_budget_overruns_
       <<"\",\"nested_timings_must_not_be_summed\":true,\"host_io_deadline_is_cooperative\":true}";
    if(events){out<<",\"events\":[";for(std::size_t i=0;i<size_;++i){if(i)out<<',';write_event(out,at(i));}out<<']';}
    out<<'}';out.flags(flags);out.fill(fill);out.width(width);
  }
 private:
  struct Repeat {std::uint64_t page=0,cr3=0,steps=0,since=0,samples=0;std::uint8_t mode=0;bool valid=false;};
  std::array<Event,kCapacity> events_{};std::array<Repeat,kMaxCpus> repeats_{};
  std::size_t begin_=0,size_=0;std::uint64_t sequence_=0,dropped_=0,trace_suppressed_=0,session_=0,sample_count_=0;
  std::uint64_t last_sample_ns_=0,last_progress_ns_=0,last_capture_ns_=0;
  std::uint64_t last_retirement_ns_=0,last_step_delta_=0,last_sample_elapsed_ns_=0;
  std::uint64_t run_wall_ns_=0,sampler_wall_ns_=0,sampler_peak_ns_=0,trace_wall_ns_=0;
  std::uint64_t capture_wall_ns_=0,capture_peak_ns_=0,capture_budget_overruns_=0;
  unsigned trace_events_in_window_=0;bool enabled_=true,sampled_=false,suspected_=false,capture_recorded_=false;MachineSample last_{};
  template<std::size_t N>static void copy(char(&dest)[N],const char* text)noexcept{
    if(!text)return;
    std::size_t n=0;while(n+1<N && text[n]){dest[n]=text[n];++n;}dest[n]=0;
  }
  void push(Event e)noexcept{
    e.sequence=++sequence_;if(size_==kCapacity){begin_=(begin_+1)%kCapacity;--size_;++dropped_;}
    events_[(begin_+size_)%kCapacity]=e;++size_;
  }
  static void quoted(std::ostream& o,const char* s){o<<'"';for(;*s;++s){const auto c=static_cast<unsigned char>(*s);
    if(c=='"'||c=='\\')o<<'\\'<<char(c);else if(c>=32)o<<char(c);else o<<'?';}o<<'"';}
  static void hex(std::ostream& o,std::uint64_t v){o<<"\"0x"<<std::hex<<std::setw(16)<<std::setfill('0')<<v<<std::dec<<'"';}
  static const char* name(Kind k){switch(k){case Kind::Session:return "session";case Kind::Machine:return "machine_sample";
    case Kind::Cpu:return "cpu_sample";case Kind::Uefi:return "uefi";case Kind::Storage:return "storage";
    case Kind::SuspectedStall:return "suspected_stall";case Kind::Progress:return "progress_resumed";case Kind::Capture:return "bugcheck_capture";}return "unknown";}
  static void write_event(std::ostream& o,const Event&e){
    o<<"{\"seq\":\""<<e.sequence<<"\",\"monotonic_ns\":\""<<e.wall_ns<<"\",\"steps\":\""<<e.steps
     <<"\",\"steps_exact\":"<<(e.steps_exact?"true":"false")<<",\"kind\":\""<<name(e.kind)<<"\",\"cpu\":"<<unsigned(e.cpu);
    if(e.kind==Kind::Cpu){o<<",\"rip\":";hex(o,e.rip);o<<",\"cr3\":";hex(o,e.cr3);
      o<<",\"cpu_steps\":\""<<e.a<<"\",\"last_irq_delivery_id\":\""<<e.b<<"\",\"same_page_samples\":\""<<e.c
       <<"\",\"same_page_ns\":\""<<e.d<<"\",\"rflags\":"<<e.flags<<",\"mode_id\":"<<unsigned(e.mode)
       <<",\"pending_irq\":"<<unsigned(e.pending)<<",\"in_service_irq\":"<<unsigned(e.in_service)
       <<",\"halted\":"<<(e.halted?"true":"false")<<",\"nmi_pending\":"<<(e.nmi_pending?"true":"false")
       <<",\"terminal_exception_code\":"<<e.exception<<",\"delivered_exceptions\":\""<<e.exception_deliveries
       <<"\",\"last_delivered_exception_vector\":"<<e.last_exception_vector
       <<",\"instruction_read_status\":"<<unsigned(e.instruction_status)<<",\"next_instruction_hex\":\"";
      constexpr char h[]="0123456789abcdef";for(unsigned i=0;i<std::min<std::size_t>(e.instruction_bytes,e.instruction.size());++i)o<<h[e.instruction[i]>>4]<<h[e.instruction[i]&15];o<<'"';
    }else if(e.kind==Kind::Machine){o<<",\"stage\":"<<e.stage<<",\"restarts\":\""<<e.cr3<<"\",\"storage_reads\":\""<<e.a
      <<"\",\"storage_writes\":\""<<e.b<<"\",\"output_updates\":\""<<e.c<<"\",\"irq_delivered\":\""<<e.d
      <<"\",\"firmware_write_operations\":\""<<e.firmware_write_operations
      <<"\",\"output_packet_fingerprint\":";hex(o,e.rip);o<<",\"flags\":"<<e.flags
      <<",\"terminal_fault\":"<<((e.flags&8U)?"true":"false");
    }else{o<<",\"a\":\""<<e.a<<"\",\"b\":\""<<e.b<<"\",\"c\":\""<<e.c<<"\",\"d\":\""<<e.d
      <<"\",\"error\":"<<(e.error?"true":"false");if(e.source[0]){o<<",\"source\":";quoted(o,e.source);}
      if(e.phase[0]){o<<",\"phase\":";quoted(o,e.phase);}if(e.rip){o<<",\"rip\":";hex(o,e.rip);}}
    o<<'}';
  }
};
} // namespace reverse_windows
