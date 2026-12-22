#pragma once
#include <windows.h>
#include <mmdeviceapi.h>

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace mar::audio {

struct AudioDevice {
  std::string id;    // IMMDevice id, UTF-8
  std::string name;  // friendly name, UTF-8 (e.g. "스피커(Realtek(R) Audio)")
  bool is_default = false;
};

// Active render endpoints, default device first. Call from a thread with COM initialized.
std::vector<AudioDevice> EnumerateOutputDevices();

// Friendly name of an endpoint ("" on failure).
std::string DeviceFriendlyName(IMMDevice* device);

// IMMNotificationClient that forwards endpoint changes to a callback. The callback runs on a
// system thread and must not block or call back into IMMDeviceEnumerator synchronously
// (documented WASAPI rule): it only sets flags and signals other threads.
class DeviceNotifier final : public IMMNotificationClient {
 public:
  enum class Event { DefaultChanged, DeviceListChanged };
  // device_id: the endpoint that changed (UTF-8, may be empty for DefaultChanged with no device).
  using Callback = std::function<void(Event, const std::string& device_id)>;

  explicit DeviceNotifier(Callback cb) : cb_(std::move(cb)) {}

  // IUnknown (the object is owned by its creator; reference counting is only for COM's sake).
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override { return --refs_; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override;

  // IMMNotificationClient
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR id, DWORD state) override;
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR id) override;
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR id) override;
  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR id) override;
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

 private:
  Callback cb_;
  std::atomic<ULONG> refs_{1};
};

}  // namespace mar::audio
