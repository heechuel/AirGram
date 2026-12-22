// INITGUID defines PKEY_Device_FriendlyName in this translation unit (selectany, so it cannot clash
// with other definitions at link time).
#include <initguid.h>

#include "audio/audio_devices.h"

#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>
#include <wrl/client.h>

#include "common/strings.h"

using Microsoft::WRL::ComPtr;

namespace mar::audio {

std::string DeviceFriendlyName(IMMDevice* device) {
  if (!device) return {};
  ComPtr<IPropertyStore> props;
  if (FAILED(device->OpenPropertyStore(STGM_READ, &props))) return {};
  PROPVARIANT v;
  PropVariantInit(&v);
  std::string name;
  if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal)
    name = WideToUtf8(v.pwszVal);
  PropVariantClear(&v);
  return name;
}

std::vector<AudioDevice> EnumerateOutputDevices() {
  std::vector<AudioDevice> out;
  ComPtr<IMMDeviceEnumerator> en;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return out;
  std::wstring default_id;
  ComPtr<IMMDevice> def;
  if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &def))) {
    LPWSTR id = nullptr;
    if (SUCCEEDED(def->GetId(&id))) default_id = id;
    CoTaskMemFree(id);
  }
  ComPtr<IMMDeviceCollection> col;
  if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) return out;
  UINT n = 0;
  col->GetCount(&n);
  for (UINT i = 0; i < n; ++i) {
    ComPtr<IMMDevice> d;
    if (FAILED(col->Item(i, &d))) continue;
    LPWSTR id = nullptr;
    if (FAILED(d->GetId(&id))) continue;
    AudioDevice ad;
    ad.id = WideToUtf8(id);
    ad.is_default = default_id == id;
    CoTaskMemFree(id);
    ad.name = DeviceFriendlyName(d.Get());
    if (ad.name.empty()) ad.name = ad.id;
    if (ad.is_default) out.insert(out.begin(), std::move(ad));
    else out.push_back(std::move(ad));
  }
  return out;
}

HRESULT DeviceNotifier::QueryInterface(REFIID riid, void** out) {
  if (!out) return E_POINTER;
  if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
    *out = static_cast<IMMNotificationClient*>(this);
    AddRef();
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

HRESULT DeviceNotifier::OnDeviceStateChanged(LPCWSTR id, DWORD) {
  if (cb_) cb_(Event::DeviceListChanged, id ? WideToUtf8(id) : std::string());
  return S_OK;
}

HRESULT DeviceNotifier::OnDeviceAdded(LPCWSTR id) {
  if (cb_) cb_(Event::DeviceListChanged, id ? WideToUtf8(id) : std::string());
  return S_OK;
}

HRESULT DeviceNotifier::OnDeviceRemoved(LPCWSTR id) {
  if (cb_) cb_(Event::DeviceListChanged, id ? WideToUtf8(id) : std::string());
  return S_OK;
}

HRESULT DeviceNotifier::OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR id) {
  if (flow == eRender && role == eConsole && cb_) cb_(Event::DefaultChanged, id ? WideToUtf8(id) : std::string());
  return S_OK;
}

}  // namespace mar::audio
