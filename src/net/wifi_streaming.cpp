#include "net/wifi_streaming.h"

#include <wlanapi.h>

#include <spdlog/spdlog.h>

#include "common/strings.h"

namespace mar::net {

namespace {

// wlanapi.dll is loaded at run time instead of being linked: Windows Server without the
// "Wireless LAN Service" feature and some editions do not ship it, and a missing import would stop
// the whole app before main(). Without it only the Wi-Fi media streaming mode is skipped.
struct WlanApi {
  decltype(&::WlanOpenHandle) open = nullptr;
  decltype(&::WlanCloseHandle) close = nullptr;
  decltype(&::WlanEnumInterfaces) enum_interfaces = nullptr;
  decltype(&::WlanSetInterface) set_interface = nullptr;
  decltype(&::WlanFreeMemory) free_memory = nullptr;
  bool ok = false;
};

template <typename T>
bool Resolve(HMODULE m, const char* name, T& fn) {
  fn = reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(m, name)));
  return fn != nullptr;
}

const WlanApi& Api() {
  static const WlanApi api = [] {
    WlanApi a;
    // System32 only: never pick up a wlanapi.dll placed next to the exe or in the current folder.
    HMODULE m = LoadLibraryExW(L"wlanapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) {
      spdlog::info("Wi-Fi media streaming mode unavailable: wlanapi.dll not present (error {})", GetLastError());
      return a;
    }
    a.ok = Resolve(m, "WlanOpenHandle", a.open) && Resolve(m, "WlanCloseHandle", a.close) &&
           Resolve(m, "WlanEnumInterfaces", a.enum_interfaces) && Resolve(m, "WlanSetInterface", a.set_interface) &&
           Resolve(m, "WlanFreeMemory", a.free_memory);
    if (!a.ok) {
      spdlog::info("Wi-Fi media streaming mode unavailable: wlanapi.dll lacks an expected function");
      FreeLibrary(m);
    }
    return a;  // kept loaded for the life of the process
  }();
  return api;
}

}  // namespace

bool WifiStreamingMode::Available() { return Api().ok; }

void WifiStreamingMode::Set(bool on) {
  if (on == on_) return;
  on_ = on;
  const WlanApi& api = Api();
  if (!on) {
    if (handle_) {
      for (const GUID& g : enabled_) {
        BOOL off = FALSE;
        api.set_interface(handle_, &g, wlan_intf_opcode_media_streaming_mode, sizeof(off), &off, nullptr);
      }
      api.close(handle_, nullptr);
      handle_ = nullptr;
      if (!enabled_.empty()) spdlog::info("Wi-Fi media streaming mode off");
    }
    enabled_.clear();
    return;
  }
  if (!api.ok) return;  // logged once when the library was looked up

  DWORD version = 0;
  DWORD err = api.open(2, nullptr, &version, &handle_);
  if (err != ERROR_SUCCESS) {
    handle_ = nullptr;
    if (err != ERROR_SERVICE_NOT_ACTIVE) spdlog::info("Wi-Fi media streaming mode unavailable (WlanOpenHandle {})", err);
    return;  // no WLAN service (wired only): nothing to do
  }
  WLAN_INTERFACE_INFO_LIST* list = nullptr;
  err = api.enum_interfaces(handle_, nullptr, &list);
  if (err != ERROR_SUCCESS || !list) {
    spdlog::info("Wi-Fi media streaming mode unavailable (WlanEnumInterfaces {})", err);
    return;
  }
  for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
    const WLAN_INTERFACE_INFO& info = list->InterfaceInfo[i];
    if (info.isState != wlan_interface_state_connected) continue;  // only settable while connected
    BOOL yes = TRUE;
    const DWORD r = api.set_interface(handle_, &info.InterfaceGuid, wlan_intf_opcode_media_streaming_mode, sizeof(yes),
                                      &yes, nullptr);
    const std::string name = WideToUtf8(info.strInterfaceDescription);
    if (r == ERROR_SUCCESS) {
      enabled_.push_back(info.InterfaceGuid);
      spdlog::info("Wi-Fi media streaming mode on for {} (during the AirPlay session)", name);
    } else {
      spdlog::info("Wi-Fi media streaming mode not accepted by {} (error {})", name, r);
    }
  }
  api.free_memory(list);
}

}  // namespace mar::net
