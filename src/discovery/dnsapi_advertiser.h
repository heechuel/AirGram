#pragma once
#include <list>
#include <memory>
#include <mutex>

#include "discovery/mdns_advertiser.h"
#include "discovery/txt_records.h"

namespace mar::discovery {

// Uses the mDNS responder built into Windows 10 1809+ (DnsServiceRegister in dnsapi.dll).
class DnsApiAdvertiser final : public IMdnsAdvertiser {
 public:
  explicit DnsApiAdvertiser(EventCallback cb);
  ~DnsApiAdvertiser() override;

  const char* Name() const override { return "dnsapi"; }
  bool AdvertiseOn(const Config& cfg, const std::vector<net::NetInterface>& ifaces) override;
  void WithdrawAll() override;

  struct Registration;  // defined in the .cpp
  void Notify(const AdvertiseEvent& ev);  // called from the dnsapi completion callback

 private:
  bool RegisterOne(const std::string& service, const std::string& instance, const TxtRecord& txt,
                   const Config& cfg, const net::NetInterface& ni);

  EventCallback cb_;
  std::mutex mu_;
  std::list<std::unique_ptr<Registration>> regs_;
};

}  // namespace mar::discovery
