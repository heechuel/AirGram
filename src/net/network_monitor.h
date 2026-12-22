#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "common/config.h"

namespace mar::net {

enum class InterfaceKind { Thunderbolt, Wired, WiFi, Other };

const char* ToString(InterfaceKind k);

struct NetInterface {
  std::uint32_t if_index = 0;
  std::wstring alias;        // e.g. "Wi-Fi"
  std::wstring description;  // driver description
  InterfaceKind kind = InterfaceKind::Other;
  std::uint32_t ipv4 = 0;    // network byte order
  bool link_local = false;   // 169.254.0.0/16
  std::string ipv4_text;
};

// Enumerates interfaces that are up and have an IPv4 address. Virtual, VPN and loopback
// adapters are classified as Other.
std::vector<NetInterface> EnumerateInterfaces();

// Applies the bind mode and orders the result: Thunderbolt, then wired, then Wi-Fi.
std::vector<NetInterface> SelectInterfaces(const std::vector<NetInterface>& all, BindMode mode);

// Watches interface and unicast address changes (cable hot-plug, link-local assignment).
// The callback runs on a system thread; callers should debounce and hop to their own thread.
class NetworkMonitor {
 public:
  using ChangeCallback = std::function<void()>;
  NetworkMonitor() = default;
  ~NetworkMonitor();
  NetworkMonitor(const NetworkMonitor&) = delete;
  NetworkMonitor& operator=(const NetworkMonitor&) = delete;

  bool Start(ChangeCallback cb);
  void Stop();

 private:
  static void __stdcall OnChange(void* ctx, void* row, int type);
  ChangeCallback cb_;
  void* if_handle_ = nullptr;
  void* addr_handle_ = nullptr;
};

}  // namespace mar::net
