#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <ostream>

namespace reverse_windows {
// COM1, a byte-stream UART for the polled KDCOM transport. This is not KDNET
// and never fabricates KD packets. All calls occur at the board's serialized
// port/owner boundary. By default it is polled only, as KDCOM uses it. With
// enable_interrupts() it also raises the 16550 interrupt sources (received
// data, THR empty, line status) through OUT2, for a console such as Linux's
// ttyS0; the board turns each rising edge of that output into ISA IRQ 4.
class KdSerial {
  template<std::size_t N> struct Ring {
    std::array<std::uint8_t,N> bytes{};
    std::size_t head=0, used=0;
    bool push(std::uint8_t b) noexcept {
      if(used==N) return false;
      bytes[(head+used)%N]=b; ++used; return true;
    }
    bool pop(std::uint8_t& b) noexcept {
      if(!used) return false;
      b=bytes[head]; head=(head+1)%N; --used; return true;
    }
    void clear() noexcept {head=used=0;}
    bool full() const noexcept {return used==N;}
  };
  Ring<65536> rx_,tx_;
  std::uint8_t dll_=1,dlm_=0,ier_=0,lcr_=0,mcr_=0,scr_=0,fcr_=0;
  bool connected_=false,overrun_=false;
  bool interrupts_=false,thre_pending_=false,irq_line_=false,irq_edge_=false;
  std::uint64_t guest_tx_=0,guest_rx_=0,host_rx_=0,host_tx_=0,tx_overruns_=0,discarded_=0,irq_edges_=0;
  void clear_rx() noexcept {discarded_+=rx_.used; rx_.clear();}
  void clear_tx() noexcept {discarded_+=tx_.used; tx_.clear();}
  // Highest-priority pending source in IIR encoding; 1 means none.
  unsigned pending_iir() const noexcept {
    if(!interrupts_) return 1;
    if((ier_&4) && overrun_) return 6;
    if((ier_&1) && rx_.used) return 4;
    if((ier_&2) && thre_pending_) return 2;
    return 1;
  }
  void update_irq() noexcept {
    const bool level=interrupts_ && (mcr_&8) && pending_iir()!=1;
    if(level && !irq_line_){irq_edge_=true;++irq_edges_;}
    irq_line_=level;
  }
 public:
  static constexpr std::uint16_t base=0x3f8;
  static constexpr unsigned capacity=65536;
  static bool handles(std::uint16_t p) noexcept {return p>=base && p<base+8;}
  void reset() noexcept {
    clear_rx(); clear_tx(); dll_=1; dlm_=ier_=lcr_=mcr_=scr_=fcr_=0; overrun_=false;
    thre_pending_=irq_line_=irq_edge_=false;
  }
  void enable_interrupts() noexcept {interrupts_=true;}
  bool interrupts() const noexcept {return interrupts_;}
  // One rising edge of the interrupt output since the last call, coalesced.
  bool take_irq_edge() noexcept {const bool e=irq_edge_; irq_edge_=false; return e;}
  bool irq_edge_pending() const noexcept {return irq_edge_;}
  void connected(bool on) noexcept {
    if(on==connected_) return;
    connected_=on;
    // Never deliver bytes from a previous debugger connection. The real KD
    // protocol is responsible for a reset/retry after reconnecting.
    clear_rx(); clear_tx();
  }
  std::size_t offer(const std::uint8_t* data,std::size_t n) noexcept {
    if(!connected_) return 0;
    std::size_t i=0; for(;i<n && rx_.push(data[i]);++i){} host_rx_+=i;
    update_irq(); return i;
  }
  std::size_t available_to_host() const noexcept {return connected_ ? tx_.used : 0;}
  std::size_t drain(std::uint8_t* data,std::size_t n) noexcept {
    if(!connected_) return 0;
    std::size_t i=0; for(;i<n && tx_.pop(data[i]);++i){} host_tx_+=i;
    if(i && interrupts_ && (ier_&2)){thre_pending_=true; update_irq();}
    return i;
  }
  std::uint32_t read(std::uint16_t port,unsigned width) noexcept {
    if(width!=1 || !handles(port)) return UINT32_MAX;
    const bool dlab=(lcr_&0x80)!=0, loop=(mcr_&0x10)!=0;
    switch(port-base){
      case 0: {
        if(dlab)return dll_;
        std::uint8_t b=0; if(rx_.pop(b))++guest_rx_;
        update_irq(); return b;
      }
      case 1: return dlab?dlm_:ier_;
      case 2: {
        // Polled mode always reads "no interrupt", as KDCOM expects.
        const unsigned id=pending_iir();
        if(id==2){thre_pending_=false; update_irq();}
        return id|((fcr_&1)?0xc0U:0U);
      }
      case 3: return lcr_;
      case 4: return mcr_;
      case 5: {
        // No baud-delay simulation. Space in the output queue is the actual
        // transport backpressure; don't advertise THRE when it cannot accept.
        const bool space=loop?!rx_.full():!tx_.full();
        const unsigned v=(rx_.used?1U:0U)|(overrun_?2U:0U)|(space?0x60U:0U);
        overrun_=false; update_irq(); return v;
      }
      case 6: return loop ? ((mcr_&2?0x10U:0U)|(mcr_&1?0x20U:0U)|
                              (mcr_&4?0x40U:0U)|(mcr_&8?0x80U:0U)) : (connected_?0xb0U:0U);
      case 7: return scr_;
    }
    return 0xff;
  }
  bool write(std::uint16_t port,unsigned width,std::uint32_t value) noexcept {
    if(width!=1 || !handles(port)) return false;
    const std::uint8_t b=static_cast<std::uint8_t>(value);
    const bool dlab=(lcr_&0x80)!=0;
    switch(port-base){
      case 0:
        if(dlab){dll_=b;break;}
        if(mcr_&0x10){if(!rx_.push(b)){overrun_=true;++discarded_;}}
        else if(!tx_.push(b)){++tx_overruns_;++discarded_;}
        else ++guest_tx_;
        // The byte leaves at once, so THR is empty again unless the queue is full.
        thre_pending_=!tx_.full();
        break;
      case 1:
        if(dlab){dlm_=b;break;}
        // Enabling the THR-empty source while THR is empty raises it again.
        if((b&2) && !(ier_&2) && !tx_.full()) thre_pending_=true;
        ier_=b&15;
        break;
      case 2: fcr_=b&0xc1; if(b&2)clear_rx(); /* TX bytes already delivered to transport */ break;
      case 3: lcr_=b; break;
      case 4: mcr_=b&31; break;
      case 7: scr_=b; break;
      default: break; // LSR/MSR read-only
    }
    update_irq();
    return true;
  }
  void write_json(std::ostream& out) const {
    out<<"{\"enabled\":true,\"transport\":\""<<(interrupts_?"irq4-com1":"polled-com1")<<"\",\"connected\":"<<(connected_?"true":"false")
       <<",\"guest_tx\":"<<guest_tx_<<",\"guest_rx\":"<<guest_rx_
       <<",\"host_rx\":"<<host_rx_<<",\"host_tx\":"<<host_tx_
       <<",\"queued_rx\":"<<rx_.used<<",\"queued_tx\":"<<tx_.used
       <<",\"tx_overruns\":"<<tx_overruns_<<",\"discarded\":"<<discarded_;
    if(interrupts_) out<<",\"irq_edges\":"<<irq_edges_;
    out<<'}';
  }
};
} // namespace reverse_windows
