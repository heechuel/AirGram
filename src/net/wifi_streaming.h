#pragma once
#include <windows.h>

#include <string>
#include <vector>

namespace mar::net {

// Wi-Fi "media streaming mode" (WlanSetInterface, wlan_intf_opcode_media_streaming_mode) while an
// AirPlay session is active. It asks the Wi-Fi driver to favour a steady low-latency stream, e.g.
// fewer background scans and less power saving, which on a single-radio USB adapter otherwise
// cause multi-second stalls of the mirroring TCP stream.
//
// The setting belongs to this process's WLAN client handle: Windows keeps the mode on while at
// least one client asks for it and clears it when the interface disconnects. Nothing is written to
// the registry or the adapter configuration; Set(false) and closing the handle (destructor, app
// exit) give it back.
class WifiStreamingMode {
 public:
  WifiStreamingMode() = default;
  ~WifiStreamingMode() { Set(false); }
  WifiStreamingMode(const WifiStreamingMode&) = delete;
  WifiStreamingMode& operator=(const WifiStreamingMode&) = delete;

  // Window thread. Acts only when the wanted state changes.
  void Set(bool on);
  bool active() const { return on_; }
  // False when wlanapi.dll (loaded at run time from System32) is missing or incomplete, e.g. on
  // Windows Server without the Wireless LAN Service. Set() then does nothing.
  static bool Available();

 private:
  HANDLE handle_ = nullptr;
  bool on_ = false;
  std::vector<GUID> enabled_;  // interfaces switched on by us
};

}  // namespace mar::net
