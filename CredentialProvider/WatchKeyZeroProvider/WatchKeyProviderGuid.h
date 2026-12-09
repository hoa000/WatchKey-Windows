#pragma once

#include <guiddef.h>

// Fresh, unique CLSID for WatchKey Zero-Credential Provider MVP.
// {9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}
static const GUID CLSID_WatchKeyZeroProvider =
{
    0x9c7b4e21, 0x6a38, 0x4f1d,
    { 0x9b, 0x2a, 0x7e, 0x5c, 0x8d, 0x1f, 0x4a, 0x01 }
};

#define WATCHKEY_PROVIDER_CLSID_STRING L"{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}"
#define WATCHKEY_PROVIDER_FRIENDLY_NAME L"WatchKey Zero-Credential Provider (MVP)"
