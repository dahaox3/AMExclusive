#pragma once

#include <windows.h>
#include <inspectable.h>
#include "WinRtMetadataResolver.h"

namespace ammod::playback {

template <typename OutValue>
HRESULT InvokeGetter(::IInspectable* object, const AmWinRtMethodBinding& binding,
                     OutValue* out) noexcept {
    if (!object || !out || !binding.valid || binding.vtableSlot < 6u) return E_NOINTERFACE;
    void* iface{};
    HRESULT hr = object->QueryInterface(binding.iid, &iface);
    if (FAILED(hr) || !iface) return FAILED(hr) ? hr : E_NOINTERFACE;
    auto** vtable = *reinterpret_cast<void***>(iface);
    using GetterFn = HRESULT(__stdcall*)(void*, OutValue*);
    const auto getter = reinterpret_cast<GetterFn>(vtable[binding.vtableSlot]);
    hr = getter(iface, out);
    reinterpret_cast<::IUnknown*>(iface)->Release();
    return hr;
}

} // namespace ammod::playback
