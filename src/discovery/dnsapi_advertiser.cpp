#include "discovery/dnsapi_advertiser.h"

#include <winsock2.h>
#include <windows.h>
#include <windns.h>

#include <atomic>

#include <spdlog/spdlog.h>

#include "common/strings.h"

namespace mar::discovery {

struct DnsApiAdvertiser::Registration {
  DnsApiAdvertiser* owner = nullptr;
  std::string service;
  std::string instance;
  std::string alias;
  DNS_SERVICE_REGISTER_REQUEST request{};
  DNS_SERVICE_CANCEL cancel{};
  PDNS_SERVICE_INSTANCE svc = nullptr;
  std::atomic<bool> withdrawing{false};
  HANDLE withdrawn_event = nullptr;

  ~Registration() {
    if (svc) DnsServiceFreeInstance(svc);
    if (withdrawn_event) CloseHandle(withdrawn_event);
  }
};

namespace {

// DNS-SD instance labels may contain any UTF-8, but '.' and '\' must be escaped.
std::wstring EscapeInstance(const std::string& instance) {
  std::wstring w = Utf8ToWide(instance), out;
  for (wchar_t c : w) {
    if (c == L'.' || c == L'\\') out.push_back(L'\\');
    out.push_back(c);
  }
  return out;
}

std::wstring LocalHostName() {
  wchar_t buf[256] = {};
  DWORD n = 256;
  if (!GetComputerNameExW(ComputerNameDnsHostname, buf, &n)) return L"my-airplay-receiver.local";
  return std::wstring(buf) + L".local";
}

VOID WINAPI OnRegisterComplete(DWORD status, PVOID ctx, PDNS_SERVICE_INSTANCE instance) {
  auto* reg = static_cast<DnsApiAdvertiser::Registration*>(ctx);
  if (instance) DnsServiceFreeInstance(instance);
  if (!reg) return;
  if (reg->withdrawing.load()) {
    spdlog::info("mDNS withdrawn: {} {} on {} (status {})", reg->service, reg->instance, reg->alias,
                 status);
    SetEvent(reg->withdrawn_event);
    return;
  }
  AdvertiseEvent ev{reg->service, reg->instance, reg->alias, status == ERROR_SUCCESS, status};
  if (ev.ok) {
    spdlog::info("mDNS registered: {} \"{}\" on {}", reg->service, reg->instance, reg->alias);
  } else {
    spdlog::error("mDNS registration failed: {} \"{}\" on {} (status {})", reg->service,
                  reg->instance, reg->alias, status);
  }
  if (reg->owner) reg->owner->Notify(ev);
}

}  // namespace

DnsApiAdvertiser::DnsApiAdvertiser(EventCallback cb) : cb_(std::move(cb)) {}

DnsApiAdvertiser::~DnsApiAdvertiser() { WithdrawAll(); }

void DnsApiAdvertiser::Notify(const AdvertiseEvent& ev) {
  if (cb_) cb_(ev);
}

bool DnsApiAdvertiser::AdvertiseOn(const Config& cfg, const std::vector<net::NetInterface>& ifaces) {
  if (ifaces.empty()) {
    spdlog::warn("mDNS: no interface matches bind mode '{}', nothing advertised",
                 ToString(cfg.bind_mode));
    return false;
  }
  bool all_ok = true;
  const TxtRecord airplay = BuildAirplayTxt(cfg);
  const TxtRecord raop = BuildRaopTxt(cfg);
  for (const auto& ni : ifaces) {
    all_ok &= RegisterOne("_airplay._tcp", cfg.device_name, airplay, cfg, ni);
    all_ok &= RegisterOne("_raop._tcp", RaopInstanceName(cfg), raop, cfg, ni);
  }
  return all_ok;
}

bool DnsApiAdvertiser::RegisterOne(const std::string& service, const std::string& instance,
                                   const TxtRecord& txt, const Config& cfg,
                                   const net::NetInterface& ni) {
  auto reg = std::make_unique<Registration>();
  reg->owner = this;
  reg->service = service;
  reg->instance = instance;
  reg->alias = WideToUtf8(ni.alias) + " (" + ni.ipv4_text + ")";
  reg->withdrawn_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);

  const std::wstring full_name = EscapeInstance(instance) + L"." + Utf8ToWide(service) + L".local";
  const std::wstring host = LocalHostName();

  std::vector<std::wstring> keys, values;
  for (const auto& [k, v] : txt) {
    keys.push_back(Utf8ToWide(k));
    values.push_back(Utf8ToWide(v));
  }
  std::vector<PCWSTR> kp, vp;
  for (size_t i = 0; i < keys.size(); ++i) {
    kp.push_back(keys[i].c_str());
    vp.push_back(values[i].c_str());
  }

  IP4_ADDRESS ip4 = ni.ipv4;
  // SRV priority: lower is preferred. Wired paths first ("auto, wired first").
  const WORD priority = ni.kind == net::InterfaceKind::WiFi ? 10 : 0;
  reg->svc = DnsServiceConstructInstance(full_name.c_str(), host.c_str(), &ip4, nullptr,
                                         cfg.airplay_port, priority, 0,
                                         static_cast<DWORD>(kp.size()), kp.data(), vp.data());
  if (!reg->svc) {
    spdlog::error("DnsServiceConstructInstance failed for {}", WideToUtf8(full_name));
    return false;
  }

  reg->request.Version = DNS_QUERY_REQUEST_VERSION1;
  reg->request.InterfaceIndex = ni.if_index;
  reg->request.pServiceInstance = reg->svc;
  reg->request.pRegisterCompletionCallback = &OnRegisterComplete;
  reg->request.pQueryContext = reg.get();
  reg->request.unicastEnabled = FALSE;

  DWORD rc = DnsServiceRegister(&reg->request, &reg->cancel);
  if (rc != DNS_REQUEST_PENDING) {
    spdlog::error("DnsServiceRegister({}) returned {}", WideToUtf8(full_name), rc);
    if (cb_) cb_({service, instance, reg->alias, false, rc});
    return false;
  }
  spdlog::debug("mDNS register pending: {} on if#{} host {} port {}", WideToUtf8(full_name),
                ni.if_index, WideToUtf8(host), cfg.airplay_port);
  std::lock_guard lock(mu_);
  regs_.push_back(std::move(reg));
  return true;
}

void DnsApiAdvertiser::WithdrawAll() {
  std::list<std::unique_ptr<Registration>> regs;
  {
    std::lock_guard lock(mu_);
    regs.swap(regs_);
  }
  for (auto& reg : regs) {
    reg->withdrawing = true;
    DWORD rc = DnsServiceDeRegister(&reg->request, nullptr);
    if (rc == DNS_REQUEST_PENDING) {
      if (WaitForSingleObject(reg->withdrawn_event, 3000) != WAIT_OBJECT_0) {
        spdlog::warn("mDNS withdraw timed out: {} on {}", reg->service, reg->alias);
        reg.release();  // callback may still fire; leak rather than free memory in use
      }
    } else {
      spdlog::warn("DnsServiceDeRegister({}) returned {}", reg->service, rc);
    }
  }
}

}  // namespace mar::discovery
