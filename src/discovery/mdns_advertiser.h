#pragma once
#include <functional>
#include <string>
#include <vector>

#include "common/config.h"
#include "net/network_monitor.h"

namespace mar::discovery {

struct AdvertiseEvent {
  std::string service;    // "_airplay._tcp" / "_raop._tcp"
  std::string instance;
  std::string interface_alias;
  bool ok = false;
  unsigned long status = 0;
};

// Backend-neutral mDNS advertiser.
class IMdnsAdvertiser {
 public:
  using EventCallback = std::function<void(const AdvertiseEvent&)>;
  virtual ~IMdnsAdvertiser() = default;
  virtual const char* Name() const = 0;
  // Registers _airplay._tcp and _raop._tcp on each given interface. Completion is reported
  // asynchronously through the callback.
  virtual bool AdvertiseOn(const Config& cfg, const std::vector<net::NetInterface>& ifaces) = 0;
  // Withdraws every registration and waits (bounded) for the goodbye packets to go out.
  virtual void WithdrawAll() = 0;
};

}  // namespace mar::discovery
