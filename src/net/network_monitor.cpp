#include "net/network_monitor.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>

#include <algorithm>
#include <array>

#include <spdlog/spdlog.h>

#include "common/strings.h"

namespace mar::net {
namespace {

bool Contains(const std::wstring& hay, const wchar_t* needle) {
  std::wstring h = hay, n = needle;
  std::transform(h.begin(), h.end(), h.begin(), ::towlower);
  std::transform(n.begin(), n.end(), n.begin(), ::towlower);
  return h.find(n) != std::wstring::npos;
}

InterfaceKind Classify(const IP_ADAPTER_ADDRESSES* a) {
  const std::wstring desc = a->Description ? a->Description : L"";
  const std::wstring name = a->FriendlyName ? a->FriendlyName : L"";
  if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->IfType == IF_TYPE_TUNNEL) return InterfaceKind::Other;
  static constexpr std::array kSkip = {L"virtual", L"vpn", L"fortinet", L"hyper-v", L"vmware",
                                       L"virtualbox", L"wan miniport", L"loopback", L"bluetooth",
                                       L"tap-", L"wireguard", L"tailscale", L"zerotier"};
  for (auto s : kSkip) {
    if (Contains(desc, s)) return InterfaceKind::Other;
  }
  if (Contains(desc, L"thunderbolt") || Contains(name, L"thunderbolt") || Contains(desc, L"usb4"))
    return InterfaceKind::Thunderbolt;
  if (a->IfType == IF_TYPE_IEEE80211) return InterfaceKind::WiFi;
  if (a->IfType == IF_TYPE_ETHERNET_CSMACD) return InterfaceKind::Wired;
  return InterfaceKind::Other;
}

int Rank(InterfaceKind k) {
  switch (k) {
    case InterfaceKind::Thunderbolt: return 0;
    case InterfaceKind::Wired: return 1;
    case InterfaceKind::WiFi: return 2;
    default: return 3;
  }
}

}  // namespace

const char* ToString(InterfaceKind k) {
  switch (k) {
    case InterfaceKind::Thunderbolt: return "thunderbolt";
    case InterfaceKind::Wired: return "wired";
    case InterfaceKind::WiFi: return "wifi";
    default: return "other";
  }
}

std::vector<NetInterface> EnumerateInterfaces() {
  std::vector<NetInterface> out;
  ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  ULONG size = 32 * 1024;
  std::vector<std::uint8_t> buf(size);
  ULONG rc = ERROR_BUFFER_OVERFLOW;
  for (int i = 0; i < 3 && rc == ERROR_BUFFER_OVERFLOW; ++i) {
    buf.resize(size);
    rc = GetAdaptersAddresses(AF_INET, flags, nullptr,
                              reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &size);
  }
  if (rc != NO_ERROR) {
    spdlog::error("GetAdaptersAddresses failed: {}", rc);
    return out;
  }
  for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()); a; a = a->Next) {
    if (a->OperStatus != IfOperStatusUp) continue;
    for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
      if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
      auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
      NetInterface ni;
      ni.if_index = a->IfIndex;
      ni.alias = a->FriendlyName ? a->FriendlyName : L"";
      ni.description = a->Description ? a->Description : L"";
      ni.kind = Classify(a);
      ni.ipv4 = sin->sin_addr.S_un.S_addr;
      ni.link_local = (ntohl(ni.ipv4) & 0xFFFF0000u) == 0xA9FE0000u;
      char text[INET_ADDRSTRLEN] = {};
      inet_ntop(AF_INET, &sin->sin_addr, text, sizeof(text));
      ni.ipv4_text = text;
      out.push_back(std::move(ni));
      break;  // one IPv4 per interface is enough for advertising
    }
  }
  return out;
}

std::vector<NetInterface> SelectInterfaces(const std::vector<NetInterface>& all, BindMode mode) {
  std::vector<NetInterface> out;
  for (const auto& ni : all) {
    switch (mode) {
      case BindMode::Thunderbolt:
        if (ni.kind == InterfaceKind::Thunderbolt) out.push_back(ni);
        break;
      case BindMode::WiFi:
        if (ni.kind == InterfaceKind::WiFi) out.push_back(ni);
        break;
      case BindMode::Wired:
        if (ni.kind == InterfaceKind::Thunderbolt || ni.kind == InterfaceKind::Wired) out.push_back(ni);
        break;
      case BindMode::Auto:
        if (ni.kind != InterfaceKind::Other) out.push_back(ni);
        break;
    }
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const NetInterface& a, const NetInterface& b) { return Rank(a.kind) < Rank(b.kind); });
  return out;
}

NetworkMonitor::~NetworkMonitor() { Stop(); }

void __stdcall NetworkMonitor::OnChange(void* ctx, void* /*row*/, int /*type*/) {
  auto* self = static_cast<NetworkMonitor*>(ctx);
  if (self && self->cb_) self->cb_();
}

bool NetworkMonitor::Start(ChangeCallback cb) {
  cb_ = std::move(cb);
  HANDLE h1 = nullptr, h2 = nullptr;
  PIPINTERFACE_CHANGE_CALLBACK if_cb = [](PVOID ctx, PMIB_IPINTERFACE_ROW row,
                                          MIB_NOTIFICATION_TYPE type) {
    OnChange(ctx, row, static_cast<int>(type));
  };
  PUNICAST_IPADDRESS_CHANGE_CALLBACK addr_cb = [](PVOID ctx, PMIB_UNICASTIPADDRESS_ROW row,
                                                  MIB_NOTIFICATION_TYPE type) {
    OnChange(ctx, row, static_cast<int>(type));
  };
  if (NotifyIpInterfaceChange(AF_UNSPEC, if_cb, this, FALSE, &h1) != NO_ERROR) {
    spdlog::error("NotifyIpInterfaceChange failed");
    return false;
  }
  if (NotifyUnicastIpAddressChange(AF_INET, addr_cb, this, FALSE, &h2) != NO_ERROR) {
    spdlog::error("NotifyUnicastIpAddressChange failed");
    CancelMibChangeNotify2(h1);
    return false;
  }
  if_handle_ = h1;
  addr_handle_ = h2;
  return true;
}

void NetworkMonitor::Stop() {
  if (if_handle_) CancelMibChangeNotify2(static_cast<HANDLE>(if_handle_));
  if (addr_handle_) CancelMibChangeNotify2(static_cast<HANDLE>(addr_handle_));
  if_handle_ = addr_handle_ = nullptr;
}

}  // namespace mar::net
