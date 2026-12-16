#pragma once

// Red de usuario para el invitado (como la "slirp" de QEMU): una LAN virtual
// 10.0.2.0/24 donde el anfitrión es la puerta de enlace 10.0.2.2 y el DNS
// 10.0.2.3, y el invitado recibe 10.0.2.15 por DHCP. No necesita permisos de
// administrador: cada conexión TCP o intercambio UDP del invitado se vuelve un
// socket normal del anfitrión (en Android, de la app).
//
// TCP con escalado de ventana (RFC 7323, hasta 8 MB en vuelo), retransmisión
// por tiempo y por tres ACK duplicados (una trama perdida ya no cuelga la
// conexión), DNS por TCP hacia el primer servidor, y puertos reenviados: una
// conexión a 127.0.0.1:P del anfitrión entra al invitado por su puerto. El
// ping a cualquier dirección sale por sockets ICMP de datagrama (sin root).
// Los paquetes IP fragmentados se rearman, y lo que no cabe en 1500 bytes se
// le manda al invitado en fragmentos. La puerta 10.0.2.2 responde además en
// UDP/5 el tamaño de la terminal de Android y avisa cuando cambia.
//
// IPv6 también: el anfitrión anuncia el prefijo fd00::/64 (dirección local
// única, así los programas siguen prefiriendo IPv4 hacia internet), responde
// NDP como fe80::2 / fd00::2, el DNS está además en fd00::3, y las conexiones
// a direcciones IPv6 se vuelven sockets AF_INET6 del anfitrión (fd00::2 es el
// propio teléfono, como 10.0.2.2: va a 127.0.0.1).
//
// La placa llama from_guest() con cada trama Ethernet que el invitado
// transmite, poll() entre ventanas del motor, y take() para recoger las tramas
// que van al invitado. Todo ocurre en el hilo dueño de la máquina.

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/icmp6.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <ostream>
#include <random>
#include <string>
#include <tuple>
#include <vector>

namespace reverse_windows {

class UserNet final {
 public:
  using Frame = std::vector<std::uint8_t>;
  using Clock = std::chrono::steady_clock;
  // Every address is 16 bytes: IPv4 ones as ::ffff:a.b.c.d.
  using Addr = std::array<std::uint8_t, 16>;

  static constexpr std::uint32_t kNetwork = 0x0a000200;  // 10.0.2.0
  static constexpr std::uint32_t kGateway = 0x0a000202;  // 10.0.2.2
  static constexpr std::uint32_t kDns = 0x0a000203;      // 10.0.2.3
  static constexpr std::uint32_t kGuest = 0x0a00020f;    // 10.0.2.15
  static constexpr std::array<std::uint8_t, 6> kGatewayMac{0x52, 0x55, 0x0a, 0x00, 0x02, 0x02};
  static constexpr std::array<std::uint8_t, 6> kGuestMac{0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
  static constexpr std::size_t kMss = 1460, kMaxQueuedFrames = 4096;
  static constexpr Addr kPrefix6{0xfd, 0x00};                                   // fd00::/64
  static constexpr Addr kGateway6{0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};  // fd00::2
  static constexpr Addr kDns6{0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3};      // fd00::3
  static constexpr Addr kRouterLink{0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};  // fe80::2

  struct Options {
    // Upstream DNS servers (IPv4, host order). The first that answers wins.
    std::vector<std::uint32_t> dns{0x08080808, 0x01010101};
    std::uint16_t dns_port = 53;  // another port only for tests with a local server
    // 10.0.2.2 maps to the host's loopback, so the guest reaches host services.
    std::uint32_t gateway_target = 0x7f000001;
    // Inbound: a connection to 127.0.0.1:first on the host reaches the guest's port second.
    std::vector<std::pair<std::uint16_t, std::uint16_t>> forwards;
    // Tests only: lose every Nth frame on its way to the guest (0 never).
    unsigned test_drop_every = 0;
  };

  struct Evidence {
    std::uint64_t frames_in = 0, frames_out = 0, arp = 0, dhcp = 0, dns = 0, icmp = 0;
    std::uint64_t tcp_opened = 0, tcp_refused = 0, tcp_bytes_out = 0, tcp_bytes_in = 0;
    std::uint64_t udp_datagrams_out = 0, udp_datagrams_in = 0, dropped = 0;
    std::uint64_t ipv6_in = 0, ndp = 0, router_adverts = 0;
    std::uint64_t retransmits = 0, fast_retransmits = 0, tcp_timeouts = 0, scaled_windows = 0;
    std::uint64_t pings_out = 0, pings_in = 0, fragments_in = 0, reassembled = 0, fragments_out = 0;
    std::uint64_t forwarded_in = 0, dns_tcp = 0, size_updates = 0;
    std::size_t tcp_live = 0, udp_live = 0, listeners = 0;
  };

  UserNet() : UserNet(Options{}) {}
  explicit UserNet(Options options) : options_(std::move(options)) {
    std::random_device seed;
    rng_.seed((std::uint64_t(seed()) << 32) ^ seed());
    for (const auto& [host_port, guest_port] : options_.forwards) listen_on(host_port, guest_port);
  }
  ~UserNet() {
    for (auto& [key, c] : tcp_) if (c.fd >= 0) ::close(c.fd);
    for (auto& [key, u] : udp_) if (u.fd >= 0) ::close(u.fd);
    for (auto& [key, f] : ping_) if (f.fd >= 0) ::close(f.fd);
    for (auto& l : listeners_) ::close(l.fd);
  }

  // The size of the Android terminal, answered on UDP 10.0.2.2:5 and pushed
  // to whoever asked when it changes (Linux applies it with TIOCSWINSZ).
  void set_terminal_size(unsigned columns, unsigned rows) {
    if (columns == columns_ && rows == rows_) return;
    columns_ = columns; rows_ = rows;
    if (size_subscriber_) send_size(size_subscriber_);
  }
  UserNet(const UserNet&) = delete;
  UserNet& operator=(const UserNet&) = delete;

  const Evidence& evidence() const noexcept { return evidence_; }
  bool has_output() const noexcept { return !out_.empty(); }

  // Frames for the guest, oldest first.
  bool take(Frame& frame) {
    if (out_.empty()) return false;
    frame = std::move(out_.front());
    out_.pop_front();
    ++evidence_.frames_out;
    return true;
  }

  void from_guest(const std::uint8_t* data, std::size_t size) {
    ++evidence_.frames_in;
    if (size < 14) return;
    const auto type = be16(data + 12);
    if (type == 0x0806) arp(data + 14, size - 14);
    else if (type == 0x0800) ipv4(data + 14, size - 14);
    else if (type == 0x86dd) ipv6(data + 14, size - 14);
  }

  // Moves data between host sockets and the guest; never blocks.
  void poll() {
    const auto now = Clock::now();
    // The board polls from its owner thread. Rebuild descriptors and
    // associations on every poll, retaining only the allocation.
    auto& fds=poll_fds_;
    auto& owners=poll_owners_;
    fds.clear();
    owners.clear();
    for (std::size_t i = 0; i < listeners_.size(); ++i) {
      fds.push_back({listeners_[i].fd, POLLIN, 0});
      owners.push_back({2, Key{std::uint16_t(i), Addr{}, 0}});
    }
    for (auto& [key, f] : ping_) {
      fds.push_back({f.fd, POLLIN, 0});
      owners.push_back({3, Key{f.guest_id, key.first, 0}});
    }
    for (auto& [key, c] : tcp_) {
      if (c.fd < 0) continue;
      short events = 0;
      if (c.state == Tcp::Connecting || !c.to_host.empty()) events |= POLLOUT;
      if (c.state == Tcp::Established && !c.host_eof && window_room(c) > 0) events |= POLLIN;
      if (!events) continue;
      fds.push_back({c.fd, events, 0});
      owners.push_back({0, key});
    }
    for (auto& [key, u] : udp_) {
      fds.push_back({u.fd, POLLIN, 0});
      owners.push_back({1, key});
    }
    if (!fds.empty() && ::poll(fds.data(), fds.size(), 0) > 0) {
      for (std::size_t i = 0; i < fds.size(); ++i) {
        if (!fds[i].revents) continue;
        const auto& key = owners[i].second;
        if (owners[i].first == 0) {
          auto it = tcp_.find(key);
          if (it != tcp_.end()) tcp_ready(it->second, fds[i].revents);
        } else if (owners[i].first == 1) {
          auto it = udp_.find(key);
          if (it != udp_.end()) udp_ready(it->first, it->second, now);
        } else if (owners[i].first == 2) {
          accept_forward(listeners_[std::get<0>(key)]);
        } else {
          auto it = ping_.find({std::get<1>(key), std::get<0>(key)});
          if (it != ping_.end()) ping_ready(it->second, now);
        }
      }
    }
    // Lost segments go again; then forget finished TCP connections, idle UDP
    // and ping flows, and fragments that never completed.
    for (auto& [key, c] : tcp_)
      if (c.state != Tcp::Closed && c.rto_at != Clock::time_point{} && now >= c.rto_at) retransmit(c, now, false);
    for (auto it = ping_.begin(); it != ping_.end();) {
      if (now - it->second.last > std::chrono::seconds(30)) {
        ::close(it->second.fd);
        it = ping_.erase(it);
      } else ++it;
    }
    for (auto it = pieces_.begin(); it != pieces_.end();) {
      if (now - it->second.first > std::chrono::seconds(15)) it = pieces_.erase(it);
      else ++it;
    }
    for (auto it = tcp_.begin(); it != tcp_.end();) {
      if (it->second.state == Tcp::Closed) {
        if (it->second.fd >= 0) ::close(it->second.fd);
        it = tcp_.erase(it);
      } else ++it;
    }
    for (auto it = udp_.begin(); it != udp_.end();) {
      if (now - it->second.last > std::chrono::seconds(it->second.dns ? 10 : 120)) {
        ::close(it->second.fd);
        it = udp_.erase(it);
      } else ++it;
    }
    evidence_.tcp_live = tcp_.size();
    evidence_.udp_live = udp_.size();
    evidence_.listeners = listeners_.size();
  }

  void write_json(std::ostream& out) const {
    const auto& e = evidence_;
    out << "{\"guest\":\"10.0.2.15\",\"gateway\":\"10.0.2.2\",\"frames_in\":" << e.frames_in
        << ",\"frames_out\":" << e.frames_out << ",\"arp\":" << e.arp << ",\"dhcp\":" << e.dhcp
        << ",\"dns\":" << e.dns << ",\"icmp\":" << e.icmp << ",\"tcp_opened\":" << e.tcp_opened
        << ",\"tcp_refused\":" << e.tcp_refused << ",\"tcp_bytes_out\":" << e.tcp_bytes_out
        << ",\"tcp_bytes_in\":" << e.tcp_bytes_in << ",\"udp_out\":" << e.udp_datagrams_out
        << ",\"udp_in\":" << e.udp_datagrams_in << ",\"tcp_live\":" << e.tcp_live
        << ",\"udp_live\":" << e.udp_live << ",\"dropped\":" << e.dropped << ",\"ipv6_in\":" << e.ipv6_in
        << ",\"ndp\":" << e.ndp << ",\"router_adverts\":" << e.router_adverts
        << ",\"retransmits\":" << e.retransmits << ",\"fast_retransmits\":" << e.fast_retransmits
        << ",\"tcp_timeouts\":" << e.tcp_timeouts << ",\"scaled_windows\":" << e.scaled_windows
        << ",\"pings_out\":" << e.pings_out << ",\"pings_in\":" << e.pings_in
        << ",\"fragments_in\":" << e.fragments_in << ",\"reassembled\":" << e.reassembled
        << ",\"fragments_out\":" << e.fragments_out << ",\"forwarded_in\":" << e.forwarded_in
        << ",\"listeners\":" << e.listeners << ",\"dns_tcp\":" << e.dns_tcp
        << ",\"size_updates\":" << e.size_updates << '}';
  }

 private:
  // Connecting: our socket to the host is not up yet. SynSent: a forwarded
  // connection, our SYN is out to the guest. SynReceived: our SYN+ACK is out.
  enum class Tcp { Connecting, SynSent, SynReceived, Established, Closed };
  struct TcpConn {
    int fd = -1;
    Tcp state = Tcp::Connecting;
    Addr guest_ip{}, remote_ip{};  // remote_ip as the guest sees it
    std::uint16_t guest_port = 0, remote_port = 0;
    std::uint32_t iss = 0;                   // our SYN's number
    std::uint32_t snd_una = 0, snd_nxt = 0;  // our sequence space
    std::uint32_t rcv_nxt = 0;               // next byte expected from the guest
    std::uint32_t guest_window = 0;          // bytes, scale already applied
    std::uint8_t guest_shift = 0, our_shift = 0;  // window scale, both 0 unless agreed
    std::size_t mss = 536;
    std::vector<std::uint8_t> to_host;
    std::deque<std::uint8_t> unacked;        // data bytes sent and not yet acknowledged
    std::size_t advertised = 0;              // the receive window we last told the guest
    Clock::time_point rto_at{};              // when the oldest unacknowledged byte goes again
    std::chrono::milliseconds rto{3000};
    unsigned retries = 0, dup_acks = 0;
    bool host_eof = false, fin_sent = false, guest_fin = false, host_shut = false;
  };
  struct Listener { int fd = -1; std::uint16_t host_port = 0, guest_port = 0; };
  struct PingFlow {
    int fd = -1;
    Addr remote{}, guest{};
    std::uint16_t guest_id = 0;
    Clock::time_point last;
  };
  struct Pieces {  // one datagram being reassembled
    std::map<std::size_t, std::vector<std::uint8_t>> parts;  // by byte offset
    std::size_t total = 0;  // known once the last fragment arrived
    Clock::time_point first;
  };
  struct UdpFlow {
    int fd = -1;
    Addr remote_ip{}, guest_ip{};  // remote as the guest addressed it
    std::uint16_t remote_port = 0;
    bool dns = false;
    Clock::time_point last;
  };

  Options options_;
  Evidence evidence_;
  std::deque<Frame> out_;
  using Key = std::tuple<std::uint16_t, Addr, std::uint16_t>;  // guest port, remote, remote port
  std::map<Key, TcpConn> tcp_;
  std::map<Key, UdpFlow> udp_;
  std::mt19937_64 rng_;
  std::uint16_t ip_id_ = 1;
  std::uint32_t frag_id6_ = 1;
  std::uint16_t next_forward_port_ = 40000;
  std::vector<Listener> listeners_;
  std::vector<pollfd> poll_fds_;
  std::vector<std::pair<int, Key>> poll_owners_;
  std::map<std::pair<Addr, std::uint16_t>, PingFlow> ping_;  // remote, guest's echo id
  // Fragments: source, destination, protocol and identification.
  std::map<std::tuple<Addr, Addr, std::uint8_t, std::uint32_t>, Pieces> pieces_;
  unsigned columns_ = 80, rows_ = 24;
  std::uint64_t test_frames_ = 0;
  std::uint16_t size_subscriber_ = 0;  // guest UDP port that asked for the terminal size
  static constexpr std::size_t kReceiveWindow = 1U << 20;  // with scaling; 65535 without
  static constexpr std::uint8_t kOurShift = 7;

  static std::uint16_t be16(const std::uint8_t* p) noexcept { return std::uint16_t(p[0] << 8 | p[1]); }
  static std::uint32_t be32(const std::uint8_t* p) noexcept {
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
  }
  static void put16(std::uint8_t* p, std::uint16_t v) noexcept { p[0] = std::uint8_t(v >> 8); p[1] = std::uint8_t(v); }
  static void put32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = std::uint8_t(v >> 24); p[1] = std::uint8_t(v >> 16); p[2] = std::uint8_t(v >> 8); p[3] = std::uint8_t(v);
  }
  static std::uint32_t sum(const std::uint8_t* p, std::size_t n, std::uint32_t acc = 0) noexcept {
    for (std::size_t i = 0; i + 1 < n; i += 2) acc += be16(p + i);
    if (n & 1) acc += std::uint32_t(p[n - 1]) << 8;
    return acc;
  }
  static std::uint16_t fold(std::uint32_t acc) noexcept {
    while (acc >> 16) acc = (acc & 0xffff) + (acc >> 16);
    return std::uint16_t(~acc);
  }

  static Addr v4(std::uint32_t ip) noexcept {
    Addr a{};
    a[10] = a[11] = 0xff;
    a[12] = std::uint8_t(ip >> 24); a[13] = std::uint8_t(ip >> 16); a[14] = std::uint8_t(ip >> 8); a[15] = std::uint8_t(ip);
    return a;
  }
  static bool is_v4(const Addr& a) noexcept {
    for (int i = 0; i < 10; ++i) if (a[std::size_t(i)]) return false;
    return a[10] == 0xff && a[11] == 0xff;
  }
  static std::uint32_t v4_of(const Addr& a) noexcept { return be32(a.data() + 12); }
  static Addr addr6(const std::uint8_t* p) noexcept { Addr a; std::memcpy(a.data(), p, 16); return a; }
  static bool local(std::uint32_t ip) noexcept { return ip == kGateway || ip == kDns; }
  static bool local(const Addr& a) noexcept {
    return is_v4(a) ? local(v4_of(a)) : (a == kGateway6 || a == kDns6 || a == kRouterLink);
  }
  static bool dns_address(const Addr& a) noexcept { return is_v4(a) ? v4_of(a) == kDns : a == kDns6; }
  static bool gateway_address(const Addr& a) noexcept {
    return is_v4(a) ? v4_of(a) == kGateway : (a == kGateway6 || a == kRouterLink);
  }
  // The guest's own IPv6 address on fd00::/64, from its MAC (EUI-64).
  static Addr guest6() noexcept {
    Addr a = kPrefix6;
    a[8] = std::uint8_t(kGuestMac[0] ^ 2); a[9] = kGuestMac[1]; a[10] = kGuestMac[2];
    a[11] = 0xff; a[12] = 0xfe; a[13] = kGuestMac[3]; a[14] = kGuestMac[4]; a[15] = kGuestMac[5];
    return a;
  }

  void queue(Frame&& frame) {
    if (out_.size() >= kMaxQueuedFrames) { ++evidence_.dropped; return; }
    if (options_.test_drop_every && ++test_frames_ % options_.test_drop_every == 0) { ++evidence_.dropped; return; }
    out_.push_back(std::move(frame));
  }

  Frame ethernet(std::uint16_t type, std::size_t payload) const {
    Frame f(14 + payload);
    std::copy(kGuestMac.begin(), kGuestMac.end(), f.begin());
    std::copy(kGatewayMac.begin(), kGatewayMac.end(), f.begin() + 6);
    put16(f.data() + 12, type);
    return f;
  }

  void send_ip(std::uint8_t protocol, const Addr& from, const Addr& to, const std::uint8_t* payload,
               std::size_t length) {
    if (is_v4(from)) { send_ip(protocol, v4_of(from), v4_of(to), payload, length); return; }
    if (40 + length > 1500) {  // in fragments of 1448 bytes behind a fragment header
      const auto id = frag_id6_++;
      for (std::size_t at = 0; at < length; at += 1448) {
        const auto piece = std::min<std::size_t>(1448, length - at);
        auto f = ethernet(0x86dd, 48 + piece);
        auto* ip = f.data() + 14;
        ip[0] = 0x60;
        put16(ip + 4, std::uint16_t(8 + piece));
        ip[6] = 44; ip[7] = 64;
        std::memcpy(ip + 8, from.data(), 16);
        std::memcpy(ip + 24, to.data(), 16);
        ip[40] = protocol;
        put16(ip + 42, std::uint16_t(at | (at + piece < length ? 1 : 0)));
        put32(ip + 44, id);
        std::memcpy(ip + 48, payload + at, piece);
        ++evidence_.fragments_out;
        queue(std::move(f));
      }
      return;
    }
    auto f = ethernet(0x86dd, 40 + length);
    auto* ip = f.data() + 14;
    ip[0] = 0x60;
    put16(ip + 4, std::uint16_t(length));
    ip[6] = protocol;
    ip[7] = 255;  // neighbour discovery requires 255; harmless for the rest
    std::memcpy(ip + 8, from.data(), 16);
    std::memcpy(ip + 24, to.data(), 16);
    std::memcpy(ip + 40, payload, length);
    queue(std::move(f));
  }

  // IPv4 packet from `from` to the guest with the given protocol and payload.
  void send_ip(std::uint8_t protocol, std::uint32_t from, std::uint32_t to, const std::uint8_t* payload,
               std::size_t length) {
    const auto id = ip_id_++;
    const bool split = 20 + length > 1500;
    for (std::size_t at = 0; at < length || at == 0; at += 1480) {  // fragments of 1480 bytes
      const auto piece = std::min<std::size_t>(1480, length - at);
      auto f = ethernet(0x0800, 20 + piece);
      auto* ip = f.data() + 14;
      ip[0] = 0x45; ip[1] = 0;
      put16(ip + 2, std::uint16_t(20 + piece));
      put16(ip + 4, id);
      put16(ip + 6, split ? std::uint16_t((at / 8) | (at + piece < length ? 0x2000 : 0)) : 0x4000);
      ip[8] = 64; ip[9] = protocol;
      put32(ip + 12, from); put32(ip + 16, to);
      put16(ip + 10, fold(sum(ip, 20)));
      std::memcpy(ip + 20, payload + at, piece);
      if (split) ++evidence_.fragments_out;
      queue(std::move(f));
      if (!length) break;
    }
  }

  static std::uint32_t pseudo(std::uint32_t src, std::uint32_t dst, std::uint8_t protocol, std::size_t length) {
    return (src >> 16) + (src & 0xffff) + (dst >> 16) + (dst & 0xffff) + protocol + std::uint32_t(length);
  }
  static std::uint32_t pseudo(const Addr& src, const Addr& dst, std::uint8_t protocol, std::size_t length) {
    if (is_v4(src)) return pseudo(v4_of(src), v4_of(dst), protocol, length);
    return sum(src.data(), 16, sum(dst.data(), 16)) + protocol + std::uint32_t(length >> 16) +
           std::uint32_t(length & 0xffff);
  }

  void arp(const std::uint8_t* p, std::size_t n) {
    if (n < 28 || be16(p) != 1 || be16(p + 2) != 0x0800 || be16(p + 6) != 1) return;
    const auto target = be32(p + 24);
    if (!local(target) && (target & 0xffffff00) != kNetwork) return;
    if (target == kGuest) return;
    ++evidence_.arp;
    auto f = ethernet(0x0806, 28);
    std::copy(p + 8, p + 14, f.begin());  // to the asker's MAC
    auto* r = f.data() + 14;
    put16(r, 1); put16(r + 2, 0x0800); r[4] = 6; r[5] = 4; put16(r + 6, 2);
    std::copy(kGatewayMac.begin(), kGatewayMac.end(), r + 8);
    put32(r + 14, target);
    std::copy(p + 8, p + 18, r + 18);  // sender MAC and IP become the target
    queue(std::move(f));
  }

  void ipv4(const std::uint8_t* ip, std::size_t n) {
    if (n < 20 || (ip[0] >> 4) != 4) return;
    const std::size_t header = std::size_t(ip[0] & 15) * 4, total = be16(ip + 2);
    if (header < 20 || total < header || total > n) return;
    const auto src = be32(ip + 12), dst = be32(ip + 16);
    const auto* l4 = ip + header;
    const auto length = total - header;
    const auto fragment = be16(ip + 6);
    if (fragment & 0x3fff) {  // more fragments, or an offset: reassemble first
      std::vector<std::uint8_t> whole;
      if (reassemble({v4(src), v4(dst), ip[9], be16(ip + 4)}, std::size_t(fragment & 0x1fff) * 8,
                     (fragment & 0x2000) != 0, l4, length, whole))
        deliver(ip[9], v4(src), v4(dst), whole.data(), whole.size());
      return;
    }
    deliver(ip[9], v4(src), v4(dst), l4, length);
  }

  void deliver(std::uint8_t protocol, const Addr& src, const Addr& dst, const std::uint8_t* l4, std::size_t length) {
    switch (protocol) {
      case 1: if (is_v4(src)) icmp(v4_of(src), v4_of(dst), l4, length); break;
      case 58: icmp6(src, dst, l4, length); break;
      case 6: tcp(src, dst, l4, length); break;
      case 17: udp(src, dst, l4, length); break;
      default: ++evidence_.dropped; break;
    }
  }

  // Keeps a fragment; true with the whole datagram once every byte is there.
  bool reassemble(const std::tuple<Addr, Addr, std::uint8_t, std::uint32_t>& key, std::size_t offset, bool more,
                  const std::uint8_t* data, std::size_t n, std::vector<std::uint8_t>& whole) {
    ++evidence_.fragments_in;
    if (offset + n > 65535 || pieces_.size() > 64) { ++evidence_.dropped; return false; }
    auto& p = pieces_[key];
    if (p.parts.empty()) p.first = Clock::now();
    p.parts[offset].assign(data, data + n);
    if (!more) p.total = offset + n;
    if (!p.total) return false;
    std::size_t covered = 0;
    for (const auto& [at, bytes] : p.parts) {
      if (at > covered) return false;  // a hole
      covered = std::max(covered, at + bytes.size());
    }
    if (covered < p.total) return false;
    whole.assign(p.total, 0);
    for (const auto& [at, bytes] : p.parts)
      std::memcpy(whole.data() + at, bytes.data(), std::min(bytes.size(), p.total - std::min(at, p.total)));
    pieces_.erase(key);
    ++evidence_.reassembled;
    return true;
  }

  void ipv6(const std::uint8_t* ip, std::size_t n) {
    if (n < 40 || (ip[0] >> 4) != 6) return;
    const std::size_t length = be16(ip + 4);
    if (40 + length > n) return;
    ++evidence_.ipv6_in;
    const auto src = addr6(ip + 8), dst = addr6(ip + 24);
    const auto* l4 = ip + 40;
    std::size_t left = length;
    std::uint8_t next = ip[6];
    // Hop-by-hop, routing and destination options are stepped over; a fragment
    // header sends the rest to reassembly.
    while (next == 0 || next == 43 || next == 60 || next == 44) {
      if (left < 8) return;
      if (next == 44) {
        const auto offset = std::size_t(be16(l4 + 2) & 0xfff8);
        const bool more = l4[3] & 1;
        std::vector<std::uint8_t> whole;
        if (reassemble({src, dst, l4[0], be32(l4 + 4)}, offset, more, l4 + 8, left - 8, whole))
          deliver(l4[0], src, dst, whole.data(), whole.size());
        return;
      }
      const std::size_t skip = (std::size_t(l4[1]) + 1) * 8;
      if (skip > left) return;
      next = l4[0];
      l4 += skip;
      left -= skip;
    }
    deliver(next, src, dst, l4, left);
  }

  void send_icmp6(const Addr& from, const Addr& to, std::vector<std::uint8_t> m) {
    put16(m.data() + 2, 0);
    put16(m.data() + 2, fold(sum(m.data(), m.size(), pseudo(from, to, 58, m.size()))));
    send_ip(58, from, to, m.data(), m.size());
  }

  // Router and neighbour discovery for fe80::2 / fd00::2 / fd00::3, and echo.
  void icmp6(const Addr& src, const Addr& dst, const std::uint8_t* p, std::size_t n) {
    if (n < 4) return;
    const auto type = p[0];
    if (type == 133) {  // router solicitation: advertise fd00::/64 and the DNS
      ++evidence_.router_adverts;
      std::vector<std::uint8_t> m(16, 0);
      m[0] = 134; m[4] = 64;                 // hop limit
      put16(m.data() + 6, 1800);             // router lifetime
      const auto option = [&](std::initializer_list<std::uint8_t> bytes) { m.insert(m.end(), bytes); };
      option({1, 1}); m.insert(m.end(), kGatewayMac.begin(), kGatewayMac.end());   // source link layer
      option({5, 1, 0, 0, 0, 0, 0x05, 0xdc});                                       // MTU 1500
      option({3, 4, 64, 0xc0, 0, 1, 0x51, 0x80, 0, 0, 0x38, 0x40, 0, 0, 0, 0});     // prefix, L+A
      m.insert(m.end(), kPrefix6.begin(), kPrefix6.end());
      option({25, 3, 0, 0, 0, 0, 0x0e, 0x10});                                      // RDNSS, 3600 s
      m.insert(m.end(), kDns6.begin(), kDns6.end());
      const Addr all{0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
      const bool unspecified = src == Addr{};
      send_icmp6(kRouterLink, unspecified ? all : src, std::move(m));
      return;
    }
    if (type == 135 && n >= 24) {  // neighbour solicitation for one of ours
      const auto target = addr6(p + 8);
      if (!local(target)) return;
      ++evidence_.ndp;
      std::vector<std::uint8_t> m(24, 0);
      m[0] = 136;
      put32(m.data() + 4, 0xe0000000);  // router, solicited, override
      std::memcpy(m.data() + 8, target.data(), 16);
      m.insert(m.end(), {2, 1});
      m.insert(m.end(), kGatewayMac.begin(), kGatewayMac.end());
      const Addr all{0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
      send_icmp6(target, src == Addr{} ? all : src, std::move(m));
      return;
    }
    if (type == 128 && n >= 8) {  // echo request
      if (!local(dst)) { ping_out(src, dst, p, n); return; }
      ++evidence_.icmp;
      std::vector<std::uint8_t> m(p, p + n);
      m[0] = 129;
      send_icmp6(dst, src, std::move(m));
    }
  }

  // Echo to the gateway or the DNS address is answered here; to anywhere else
  // it goes out through a ping socket of the host.
  void icmp(std::uint32_t src, std::uint32_t dst, const std::uint8_t* p, std::size_t n) {
    if (n < 8 || p[0] != 8) return;
    if (!local(dst)) { ping_out(v4(src), v4(dst), p, n); return; }
    ++evidence_.icmp;
    std::vector<std::uint8_t> reply(p, p + n);
    reply[0] = 0;
    put16(reply.data() + 2, 0);
    put16(reply.data() + 2, fold(sum(reply.data(), n)));
    send_ip(1, dst, src, reply.data(), n);
  }

  // Unprivileged ICMP sockets (Android lets every app use them): the kernel
  // puts its own identifier on the way out, so replies get the guest's back.
  void ping_out(const Addr& guest, const Addr& remote, const std::uint8_t* p, std::size_t n) {
    const bool v4_ping = is_v4(remote);
    const std::uint16_t id = be16(p + 4);
    auto it = ping_.find({remote, id});
    if (it == ping_.end()) {
      const int fd = ::socket(v4_ping ? AF_INET : AF_INET6, SOCK_DGRAM, v4_ping ? int(IPPROTO_ICMP) : int(IPPROTO_ICMPV6));
      if (fd < 0) { ++evidence_.dropped; return; }
      nonblocking(fd);
      PingFlow f;
      f.fd = fd; f.remote = remote; f.guest = guest; f.guest_id = id;
      it = ping_.emplace(std::make_pair(remote, id), f).first;
    }
    it->second.last = Clock::now();
    sockaddr_storage to;
    std::memset(&to, 0, sizeof to);
    socklen_t length;
    if (v4_ping) {
      auto& in = reinterpret_cast<sockaddr_in&>(to);
      in.sin_family = AF_INET;
      in.sin_addr.s_addr = htonl(v4_of(remote));
      length = sizeof in;
    } else {
      auto& in6 = reinterpret_cast<sockaddr_in6&>(to);
      in6.sin6_family = AF_INET6;
      std::memcpy(&in6.sin6_addr, remote.data(), 16);
      length = sizeof in6;
    }
    if (::sendto(it->second.fd, p, n, 0, reinterpret_cast<const sockaddr*>(&to), length) >= 0) ++evidence_.pings_out;
  }

  void ping_ready(PingFlow& f, Clock::time_point now) {
    std::array<std::uint8_t, 65536> buffer;
    for (;;) {
      const auto got = ::recv(f.fd, buffer.data(), buffer.size(), 0);
      if (got < 8) break;
      f.last = now;
      ++evidence_.pings_in;
      std::vector<std::uint8_t> m(buffer.data(), buffer.data() + got);
      put16(m.data() + 4, f.guest_id);
      if (is_v4(f.remote)) {
        if (m[0] != 0) continue;
        put16(m.data() + 2, 0);
        put16(m.data() + 2, fold(sum(m.data(), m.size())));
        send_ip(1, f.remote, f.guest, m.data(), m.size());
      } else {
        if (m[0] != 129) continue;
        send_icmp6(f.remote, f.guest, std::move(m));
      }
    }
  }

  std::uint32_t host_address(std::uint32_t guest_view) const noexcept {
    return guest_view == kGateway ? options_.gateway_target : guest_view;
  }
  // A host socket address for what the guest addressed: the gateway is the
  // host's loopback (127.0.0.1 or ::1).
  socklen_t host_sockaddr(const Addr& a, std::uint16_t port, sockaddr_storage& out) const noexcept {
    std::memset(&out, 0, sizeof out);
    if (is_v4(a)) {
      auto& in = reinterpret_cast<sockaddr_in&>(out);
      in.sin_family = AF_INET;
      in.sin_port = htons(port);
      in.sin_addr.s_addr = htonl(host_address(v4_of(a)));
      return sizeof in;
    }
    // fd00::2 / fe80::2 are the phone itself, reached over IPv4 loopback like
    // 10.0.2.2: servers bound to 127.0.0.1 or to the dual-stack :: both answer.
    if (gateway_address(a)) {
      auto& in = reinterpret_cast<sockaddr_in&>(out);
      in.sin_family = AF_INET;
      in.sin_port = htons(port);
      in.sin_addr.s_addr = htonl(options_.gateway_target);
      return sizeof in;
    }
    auto& in6 = reinterpret_cast<sockaddr_in6&>(out);
    in6.sin6_family = AF_INET6;
    in6.sin6_port = htons(port);
    std::memcpy(&in6.sin6_addr, a.data(), 16);
    return sizeof in6;
  }

  // ---------------------------------------------------------------- UDP
  void send_udp(std::uint32_t from, std::uint16_t from_port, std::uint32_t to, std::uint16_t to_port,
                const std::uint8_t* payload, std::size_t n) {
    send_udp(v4(from), from_port, v4(to), to_port, payload, n);
  }
  void send_udp(const Addr& from, std::uint16_t from_port, const Addr& to, std::uint16_t to_port,
                const std::uint8_t* payload, std::size_t n) {
    std::vector<std::uint8_t> u(8 + n);
    put16(u.data(), from_port); put16(u.data() + 2, to_port); put16(u.data() + 4, std::uint16_t(8 + n));
    std::memcpy(u.data() + 8, payload, n);
    auto c = fold(sum(u.data(), u.size(), pseudo(from, to, 17, u.size())));
    put16(u.data() + 6, c ? c : 0xffff);
    send_ip(17, from, to, u.data(), u.size());
  }

  void udp(const Addr& src, const Addr& dst, const std::uint8_t* p, std::size_t n) {
    if (n < 8) return;
    const auto sport = be16(p), dport = be16(p + 2);
    const std::size_t length = std::min<std::size_t>(be16(p + 4), n);
    if (length < 8) return;
    const auto* data = p + 8;
    const auto size = length - 8;
    if (dport == 67 && is_v4(dst)) { dhcp(data, size); return; }
    if (dport == 5 && gateway_address(dst) && is_v4(dst)) {  // the terminal's size, now and on every change
      size_subscriber_ = sport;
      send_size(sport);
      return;
    }
    const bool dns = dns_address(dst) && dport == 53;
    if (local(dst) && !dns && !gateway_address(dst)) return;
    const auto key = std::make_tuple(sport, dst, dport);
    auto it = udp_.find(key);
    if (it == udp_.end()) {
      // DNS always goes to the IPv4 resolvers, whatever family the guest used.
      sockaddr_storage probe;
      const int family = dns ? AF_INET : (host_sockaddr(dst, dport, probe), probe.ss_family);
      const int fd = ::socket(family, SOCK_DGRAM, 0);
      if (fd < 0) { ++evidence_.dropped; return; }
      nonblocking(fd);
      UdpFlow flow;
      flow.fd = fd; flow.remote_ip = dst; flow.guest_ip = src; flow.remote_port = dport; flow.dns = dns;
      it = udp_.emplace(key, flow).first;
    }
    it->second.last = Clock::now();
    if (dns) {
      ++evidence_.dns;
      for (const auto server : options_.dns) sendto_host(it->second.fd, server, options_.dns_port, data, size);
    } else {
      sockaddr_storage to;
      const auto length = host_sockaddr(dst, dport, to);
      (void)::sendto(it->second.fd, data, size, 0, reinterpret_cast<const sockaddr*>(&to), length);
    }
    ++evidence_.udp_datagrams_out;
  }

  void send_size(std::uint16_t port) {
    const auto text = std::to_string(columns_) + " " + std::to_string(rows_) + "\n";
    ++evidence_.size_updates;
    send_udp(kGateway, 5, kGuest, port, reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
  }

  static void sendto_host(int fd, std::uint32_t ip, std::uint16_t port, const std::uint8_t* data, std::size_t n) {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(ip);
    (void)::sendto(fd, data, n, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
  }

  void udp_ready(const Key& key, UdpFlow& flow, Clock::time_point now) {
    std::array<std::uint8_t, 65536> buffer;
    for (;;) {
      const auto got = ::recv(flow.fd, buffer.data(), buffer.size(), 0);
      if (got <= 0) break;
      flow.last = now;
      ++evidence_.udp_datagrams_in;
      send_udp(flow.remote_ip, flow.remote_port, flow.guest_ip, std::get<0>(key), buffer.data(), std::size_t(got));
      if (flow.dns) break;  // the first answer is enough; later duplicates are dropped
    }
  }

  // ---------------------------------------------------------------- DHCP
  void dhcp(const std::uint8_t* p, std::size_t n) {
    if (n < 240 || p[0] != 1 || be32(p + 236) != 0x63825363) return;
    unsigned type = 0;
    for (std::size_t i = 240; i < n && p[i] != 255;) {
      if (p[i] == 0) { ++i; continue; }
      if (i + 1 >= n) break;
      const std::size_t len = p[i + 1];
      if (p[i] == 53 && len >= 1 && i + 2 < n) type = p[i + 2];
      i += 2 + len;
    }
    if (type != 1 && type != 3) return;  // DISCOVER or REQUEST
    ++evidence_.dhcp;
    std::vector<std::uint8_t> r(240, 0);
    r[0] = 2; r[1] = 1; r[2] = 6;
    std::memcpy(r.data() + 4, p + 4, 4);       // xid
    std::memcpy(r.data() + 10, p + 10, 2);     // flags
    put32(r.data() + 16, kGuest);              // yiaddr
    put32(r.data() + 20, kGateway);            // siaddr
    std::memcpy(r.data() + 28, p + 28, 16);    // chaddr
    put32(r.data() + 236, 0x63825363);
    const auto option = [&](std::uint8_t code, std::initializer_list<std::uint8_t> bytes) {
      r.push_back(code); r.push_back(std::uint8_t(bytes.size()));
      r.insert(r.end(), bytes.begin(), bytes.end());
    };
    option(53, {std::uint8_t(type == 1 ? 2 : 5)});
    option(54, {10, 0, 2, 2});
    option(51, {0, 1, 0x51, 0x80});  // 86400 s
    option(1, {255, 255, 255, 0});
    option(3, {10, 0, 2, 2});
    option(6, {10, 0, 2, 3});
    r.push_back(255);
    send_udp(kGateway, 67, 0xffffffff, 68, r.data(), r.size());
  }

  // ---------------------------------------------------------------- TCP
  static void nonblocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  }

  std::size_t window_room(const TcpConn& c) const noexcept {
    const auto in_flight = c.snd_nxt - c.snd_una;
    return c.guest_window > in_flight ? c.guest_window - in_flight : 0;
  }
  // How much the guest may still send us: the host socket's backlog is ours to hold.
  std::size_t receive_room(const TcpConn& c) const noexcept {
    const std::size_t capacity = c.our_shift ? kReceiveWindow : 65535;
    return c.to_host.size() < capacity ? capacity - c.to_host.size() : 0;
  }
  bool syn_outstanding(const TcpConn& c) const noexcept {
    return (c.state == Tcp::SynSent || c.state == Tcp::SynReceived) && c.snd_una == c.iss;
  }

  // One segment with sequence number seq; snd_nxt is the caller's business.
  void segment(TcpConn& c, std::uint32_t seq, std::uint8_t flags, const std::uint8_t* data, std::size_t n) {
    const bool syn = flags & 0x02;
    // SYN: MSS, then window scale when both sides take part (in our SYN
    // always; in a SYN+ACK only if the guest offered it).
    const bool scale_option = syn && (c.state == Tcp::SynSent || c.our_shift);
    const std::size_t header = syn ? (scale_option ? 28 : 24) : 20;
    std::vector<std::uint8_t> t(header + n, 0);
    put16(t.data(), c.remote_port); put16(t.data() + 2, c.guest_port);
    put32(t.data() + 4, seq);
    put32(t.data() + 8, (flags & 0x10) ? c.rcv_nxt : 0);
    t[12] = std::uint8_t((header / 4) << 4);
    t[13] = flags;
    const auto room = receive_room(c);
    const auto field = syn ? std::min<std::size_t>(room, 65535) : std::min<std::size_t>(room >> c.our_shift, 65535);
    c.advertised = syn ? field : field << c.our_shift;
    put16(t.data() + 14, std::uint16_t(field));
    if (syn) {
      t[20] = 2; t[21] = 4; put16(t.data() + 22, std::uint16_t(is_v4(c.remote_ip) ? kMss : kMss - 20));
      if (scale_option) { t[24] = 1; t[25] = 3; t[26] = 3; t[27] = kOurShift; }
    }
    if (n) std::memcpy(t.data() + header, data, n);
    put16(t.data() + 16, fold(sum(t.data(), t.size(), pseudo(c.remote_ip, c.guest_ip, 6, t.size()))));
    send_ip(6, c.remote_ip, c.guest_ip, t.data(), t.size());
  }

  // New data or a SYN/FIN: sent once, kept until acknowledged.
  void send_tcp(TcpConn& c, std::uint8_t flags, const std::uint8_t* data, std::size_t n) {
    segment(c, c.snd_nxt, flags, data, n);
    c.unacked.insert(c.unacked.end(), data, data + n);
    c.snd_nxt += std::uint32_t(n) + ((flags & 0x03) ? 1 : 0);  // SYN and FIN take one number
    if (c.snd_nxt != c.snd_una && c.rto_at == Clock::time_point{}) c.rto_at = Clock::now() + c.rto;
  }
  void ack_guest(TcpConn& c) { segment(c, c.snd_nxt, 0x10, nullptr, 0); }

  // Everything outstanding goes again from snd_una (the guest keeps what it
  // already has). The first wait is 3 s (an emulated guest can be slow to
  // answer), doubling to 30 s; after 30 tries in a row (about 13 minutes
  // without an answer) the connection ends. On a phone the guest can stall
  // for minutes (screen off, the system slowing the app, a long JIT pause):
  // the old limit of 10 (about 4 minutes) could end a long download halfway.
  static constexpr unsigned kMaxRetries = 30;
  void retransmit(TcpConn& c, Clock::time_point now, bool fast) {
    if (c.snd_una == c.snd_nxt) { c.rto_at = {}; return; }
    if (!fast && ++c.retries > kMaxRetries) {
      ++evidence_.tcp_timeouts;
      reset_guest(c.guest_ip, c.remote_ip, c.guest_port, c.remote_port, c.rcv_nxt);
      c.state = Tcp::Closed;
      return;
    }
    ++(fast ? evidence_.fast_retransmits : evidence_.retransmits);
    if (syn_outstanding(c)) {
      segment(c, c.iss, c.state == Tcp::SynSent ? 0x02 : 0x12, nullptr, 0);
    } else {
      std::uint32_t seq = c.snd_una;
      const auto limit = std::max<std::size_t>(std::min<std::size_t>(c.guest_window, c.unacked.size()), 1);
      std::vector<std::uint8_t> piece;
      for (std::size_t at = 0; at < c.unacked.size() && at < limit; at += c.mss) {
        const auto n = std::min({c.mss, c.unacked.size() - at, limit - at});
        piece.assign(c.unacked.begin() + std::ptrdiff_t(at), c.unacked.begin() + std::ptrdiff_t(at + n));
        segment(c, seq, 0x18, piece.data(), n);
        seq += std::uint32_t(n);
      }
      if (c.fin_sent && seq + 1 == c.snd_nxt) segment(c, seq, 0x11, nullptr, 0);
    }
    if (!fast) c.rto = std::min(c.rto * 2, std::chrono::milliseconds(30000));
    c.rto_at = now + c.rto;
  }

  void reset_guest(const Addr& src, const Addr& dst, std::uint16_t sport, std::uint16_t dport,
                   std::uint32_t ack) {
    TcpConn c;
    c.guest_ip = src; c.remote_ip = dst; c.guest_port = sport; c.remote_port = dport;
    c.rcv_nxt = ack;
    segment(c, 0, 0x14, nullptr, 0);  // RST+ACK
  }

  // MSS and window scale from a SYN's options.
  static void syn_options(TcpConn& c, const std::uint8_t* p, std::size_t header, bool& scale) {
    scale = false;
    for (std::size_t i = 20; i + 1 < header;) {
      const auto kind = p[i];
      if (kind == 0) break;
      if (kind == 1) { ++i; continue; }
      const std::size_t len = p[i + 1];
      if (len < 2 || i + len > header) break;
      if (kind == 2 && len == 4) c.mss = std::min<std::size_t>(be16(p + i + 2), kMss);
      if (kind == 3 && len == 3) { c.guest_shift = std::min<std::uint8_t>(p[i + 2], 14); scale = true; }
      i += len;
    }
    if (!is_v4(c.remote_ip)) c.mss = std::min<std::size_t>(c.mss, kMss - 20);  // IPv6 header is 20 bytes larger
  }

  void tcp(const Addr& src, const Addr& dst, const std::uint8_t* p, std::size_t n) {
    if (n < 20) return;
    const auto sport = be16(p), dport = be16(p + 2);
    auto seq = be32(p + 4);
    const auto ack = be32(p + 8);
    const std::size_t header = std::size_t(p[12] >> 4) * 4;
    if (header < 20 || header > n) return;
    const auto flags = p[13];
    const std::uint32_t window = be16(p + 14);
    const auto* data = p + header;
    auto size = n - header;
    const auto key = std::make_tuple(sport, dst, dport);
    auto it = tcp_.find(key);
    if (flags & 0x04) {  // RST from the guest
      if (it != tcp_.end()) it->second.state = Tcp::Closed;
      return;
    }
    if (it == tcp_.end()) {
      if ((flags & 0x12) != 0x02) {  // not a fresh SYN: refuse it
        reset_guest(src, dst, sport, dport, seq + std::uint32_t(size) + ((flags & 1) ? 1 : 0));
        return;
      }
      TcpConn c;
      c.guest_ip = src; c.remote_ip = dst; c.guest_port = sport; c.remote_port = dport;
      c.rcv_nxt = seq + 1;
      c.iss = c.snd_una = c.snd_nxt = std::uint32_t(rng_());
      c.guest_window = window;
      bool scale = false;
      syn_options(c, p, header, scale);
      if (scale) { c.our_shift = kOurShift; ++evidence_.scaled_windows; }
      else c.guest_shift = 0;
      sockaddr_storage to;
      socklen_t to_length;
      if (dns_address(dst)) {  // DNS over TCP: to the first upstream server
        if (dport != 53 || options_.dns.empty()) { reset_guest(src, dst, sport, dport, seq + 1); return; }
        std::memset(&to, 0, sizeof to);
        auto& in = reinterpret_cast<sockaddr_in&>(to);
        in.sin_family = AF_INET;
        in.sin_port = htons(options_.dns_port);
        in.sin_addr.s_addr = htonl(options_.dns.front());
        to_length = sizeof in;
        ++evidence_.dns_tcp;
      } else {
        to_length = host_sockaddr(dst, dport, to);
      }
      c.fd = ::socket(to.ss_family, SOCK_STREAM, 0);
      if (c.fd < 0) { reset_guest(src, dst, sport, dport, seq + 1); return; }
      nonblocking(c.fd);
      const int r = ::connect(c.fd, reinterpret_cast<const sockaddr*>(&to), to_length);
      if (r < 0 && errno != EINPROGRESS) {
        ::close(c.fd);
        ++evidence_.tcp_refused;
        reset_guest(src, dst, sport, dport, seq + 1);
        return;
      }
      ++evidence_.tcp_opened;
      tcp_.emplace(key, std::move(c));
      return;
    }
    auto& c = it->second;
    if (c.state == Tcp::SynSent) {  // a forwarded connection: the guest's SYN+ACK
      if ((flags & 0x12) != 0x12 || ack != c.snd_nxt) return;
      bool scale = false;
      syn_options(c, p, header, scale);
      if (scale) ++evidence_.scaled_windows;
      else c.guest_shift = c.our_shift = 0;
      c.rcv_nxt = seq + 1;
      c.snd_una = ack;
      c.guest_window = window;
      c.state = Tcp::Established;
      c.rto_at = {}; c.retries = 0;
      ack_guest(c);
      return;
    }
    if (flags & 0x02) return;  // a retransmitted SYN while connecting
    const auto scaled_window = window << c.guest_shift;
    if (flags & 0x10) {
      const auto advance = ack - c.snd_una;
      if (std::int32_t(advance) > 0 && std::int32_t(c.snd_nxt - ack) >= 0) {
        // Acknowledged data leaves the retransmission queue (SYN and FIN are numbers, not bytes).
        auto bytes = std::size_t(advance);
        if (syn_outstanding(c)) --bytes;
        c.unacked.erase(c.unacked.begin(), c.unacked.begin() + std::ptrdiff_t(std::min(bytes, c.unacked.size())));
        c.snd_una = ack;
        c.retries = c.dup_acks = 0;
        c.rto = std::chrono::milliseconds(3000);
        c.rto_at = c.snd_una == c.snd_nxt ? Clock::time_point{} : Clock::now() + c.rto;
        if (c.state == Tcp::SynReceived) c.state = Tcp::Established;
      } else if (ack == c.snd_una && c.snd_una != c.snd_nxt && !size && !(flags & 0x01) &&
                 scaled_window == c.guest_window) {
        if (++c.dup_acks == 3) retransmit(c, Clock::now(), true);  // the guest is missing a segment
      }
    }
    c.guest_window = scaled_window;
    // A retransmission may start before what we already took.
    if (size && std::int32_t(c.rcv_nxt - seq) > 0) {
      const auto old = std::min<std::size_t>(c.rcv_nxt - seq, size);
      data += old; size -= old; seq += std::uint32_t(old);
    }
    if (size && seq == c.rcv_nxt && c.state == Tcp::Established && !c.guest_fin) {
      const auto take = std::min(size, receive_room(c));
      c.to_host.insert(c.to_host.end(), data, data + take);
      c.rcv_nxt += std::uint32_t(take);
      evidence_.tcp_bytes_out += take;
      flush_to_host(c);
    }
    if ((flags & 0x01) && seq + std::uint32_t(size) == c.rcv_nxt && !c.guest_fin && c.state == Tcp::Established) {
      c.guest_fin = true;
      c.rcv_nxt += 1;
    }
    if (size || (flags & 0x01)) ack_guest(c);
    if (c.guest_fin && c.to_host.empty() && !c.host_shut && c.fd >= 0) {
      ::shutdown(c.fd, SHUT_WR);
      c.host_shut = true;
    }
    if (c.guest_fin && c.fin_sent && c.snd_una == c.snd_nxt) c.state = Tcp::Closed;
  }

  void flush_to_host(TcpConn& c) {
    const auto before = c.advertised;
    while (!c.to_host.empty()) {
      const auto sent = ::send(c.fd, c.to_host.data(), c.to_host.size(), MSG_NOSIGNAL);
      if (sent <= 0) break;
      c.to_host.erase(c.to_host.begin(), c.to_host.begin() + sent);
    }
    // The guest stopped for lack of room: tell it there is room again.
    const std::size_t capacity = c.our_shift ? kReceiveWindow : 65535;
    if (c.state == Tcp::Established && before < capacity / 2 && receive_room(c) >= capacity / 2) ack_guest(c);
    if (c.guest_fin && c.to_host.empty() && !c.host_shut) {
      ::shutdown(c.fd, SHUT_WR);
      c.host_shut = true;
    }
  }

  void tcp_ready(TcpConn& c, short revents) {
    if (c.state == Tcp::Connecting) {
      int error = 0;
      socklen_t len = sizeof error;
      ::getsockopt(c.fd, SOL_SOCKET, SO_ERROR, &error, &len);
      if (error || (revents & (POLLERR | POLLHUP) && !(revents & POLLOUT))) {
        ++evidence_.tcp_refused;
        reset_guest(c.guest_ip, c.remote_ip, c.guest_port, c.remote_port, c.rcv_nxt);
        c.state = Tcp::Closed;
        return;
      }
      if (!(revents & POLLOUT)) return;
      c.state = Tcp::SynReceived;
      send_tcp(c, 0x12, nullptr, 0);  // SYN+ACK with our MSS (and window scale if offered)
      return;
    }
    if (c.state == Tcp::SynSent) return;  // the guest has not answered our SYN yet
    if (revents & POLLOUT) flush_to_host(c);
    if ((revents & (POLLIN | POLLHUP | POLLERR)) && c.state == Tcp::Established && !c.host_eof) {
      std::array<std::uint8_t, 65536> buffer;
      for (;;) {
        const auto room = window_room(c);
        if (!room) break;
        const auto got = ::recv(c.fd, buffer.data(), std::min(room, buffer.size()), 0);
        if (got == 0) { c.host_eof = true; break; }
        if (got < 0) {
          if (errno != EAGAIN && errno != EWOULDBLOCK) {
            reset_guest(c.guest_ip, c.remote_ip, c.guest_port, c.remote_port, c.rcv_nxt);
            c.state = Tcp::Closed;
            return;
          }
          break;
        }
        evidence_.tcp_bytes_in += std::size_t(got);
        for (std::size_t at = 0; at < std::size_t(got); at += c.mss) {
          const auto piece = std::min(c.mss, std::size_t(got) - at);
          send_tcp(c, at + piece == std::size_t(got) ? 0x18 : 0x10, buffer.data() + at, piece);
        }
      }
    }
    if (c.host_eof && !c.fin_sent && c.state == Tcp::Established) {
      send_tcp(c, 0x11, nullptr, 0);  // FIN+ACK
      c.fin_sent = true;
    }
    if (c.guest_fin && c.fin_sent && c.snd_una == c.snd_nxt) c.state = Tcp::Closed;
  }

  // ---------------------------------------------------------------- forwarded ports
  void listen_on(std::uint16_t host_port, std::uint16_t guest_port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return;
    const int yes = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(host_port);
    at.sin_addr.s_addr = htonl(0x7f000001);  // only the phone itself, never its LAN
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&at), sizeof at) < 0 || ::listen(fd, 8) < 0) {
      ::close(fd);
      return;
    }
    nonblocking(fd);
    listeners_.push_back({fd, host_port, guest_port});
  }

  // A host program connected: open the same connection into the guest, from 10.0.2.2.
  void accept_forward(const Listener& l) {
    for (;;) {
      const int fd = ::accept(l.fd, nullptr, nullptr);
      if (fd < 0) break;
      nonblocking(fd);
      TcpConn c;
      c.fd = fd;
      c.state = Tcp::SynSent;
      c.guest_ip = v4(kGuest); c.remote_ip = v4(kGateway);
      c.guest_port = l.guest_port;
      c.remote_port = next_forward_port_++;
      if (next_forward_port_ < 40000) next_forward_port_ = 40000;
      c.iss = c.snd_una = c.snd_nxt = std::uint32_t(rng_());
      c.mss = kMss;
      c.our_shift = kOurShift;
      const auto key = std::make_tuple(c.guest_port, c.remote_ip, c.remote_port);
      auto& placed = tcp_.emplace(key, std::move(c)).first->second;
      send_tcp(placed, 0x02, nullptr, 0);  // SYN with MSS and window scale
      ++evidence_.forwarded_in;
    }
  }
};

}  // namespace reverse_windows
