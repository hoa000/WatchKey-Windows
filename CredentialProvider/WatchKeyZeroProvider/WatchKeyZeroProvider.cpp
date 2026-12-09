#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <unknwn.h>
#include <credentialprovider.h>
#include <new>

#include "WatchKeyProviderGuid.h"
#include "WatchKeyPipeProtocol.h"

// Stage 1: Zero-Credential Empty Credential Provider MVP.
// - Always enumerates 0 credentials.
// - Performs NO Bluetooth operations, NO cryptography, NO password storage,
//   and NO filtering/wrapping of built-in Windows PIN/Password providers.

namespace
{
    volatile LONG g_dllRefCount = 0;

    void DllAddRef()
    {
        InterlockedIncrement(&g_dllRefCount);
    }

    void DllRelease()
    {
        InterlockedDecrement(&g_dllRefCount);
    }

    class WatchKeyZeroProvider final : public ICredentialProvider
    {
    public:
        WatchKeyZeroProvider()
            : m_refCount(1)
            , m_usageScenario(CPUS_INVALID)
        {
            DllAddRef();
        }

        // IUnknown
        IFACEMETHODIMP_(ULONG) AddRef() override
        {
            return InterlockedIncrement(&m_refCount);
        }

        IFACEMETHODIMP_(ULONG) Release() override
        {
            LONG count = InterlockedDecrement(&m_refCount);
            if (count == 0)
            {
                delete this;
            }
            return count;
        }

        IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
        {
            if (ppv == nullptr)
            {
                return E_POINTER;
            }

            if (IsEqualIID(riid, IID_IUnknown) ||
                IsEqualIID(riid, IID_ICredentialProvider))
            {
                *ppv = static_cast<ICredentialProvider*>(this);
                AddRef();
                return S_OK;
            }

            *ppv = nullptr;
            return E_NOINTERFACE;
        }

        // ICredentialProvider
        IFACEMETHODIMP SetUsageScenario(
            CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus,
            DWORD /*dwFlags*/) override
        {
            switch (cpus)
            {
            case CPUS_LOGON:
            case CPUS_UNLOCK_WORKSTATION:
                m_usageScenario = cpus;
                return S_OK;

            case CPUS_CHANGE_PASSWORD:
            case CPUS_CREDUI:
            default:
                return E_NOTIMPL;
            }
        }

        IFACEMETHODIMP SetSerialization(
            const CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* /*pcpcs*/) override
        {
            return S_OK;
        }

        IFACEMETHODIMP Advise(
            ICredentialProviderEvents* /*pcpe*/,
            UINT_PTR /*upAdviseContext*/) override
        {
            return S_OK;
        }

        IFACEMETHODIMP UnAdvise() override
        {
            return S_OK;
        }

        IFACEMETHODIMP GetFieldDescriptorCount(DWORD* pdwCount) override
        {
            if (pdwCount == nullptr)
            {
                return E_POINTER;
            }
            *pdwCount = 0;
            return S_OK;
        }

        IFACEMETHODIMP GetFieldDescriptorAt(
            DWORD /*dwIndex*/,
            CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR** ppcpfd) override
        {
            if (ppcpfd != nullptr)
            {
                *ppcpfd = nullptr;
            }
            return E_INVALIDARG;
        }

        IFACEMETHODIMP GetCredentialCount(
            DWORD* pdwCount,
            DWORD* pdwDefault,
            BOOL* pbAutoLogonWithDefault) override
        {
            if (pdwCount == nullptr ||
                pdwDefault == nullptr ||
                pbAutoLogonWithDefault == nullptr)
            {
                return E_POINTER;
            }

            // Stage 1 MVP strictly enumerates zero credentials.
            *pdwCount = 0;
            *pdwDefault = CREDENTIAL_PROVIDER_NO_DEFAULT;
            *pbAutoLogonWithDefault = FALSE;
            return S_OK;
        }

        IFACEMETHODIMP GetCredentialAt(
            DWORD /*dwIndex*/,
            ICredentialProviderCredential** ppcpc) override
        {
            if (ppcpc != nullptr)
            {
                *ppcpc = nullptr;
            }
            return E_INVALIDARG;
        }

    private:
        ~WatchKeyZeroProvider()
        {
            DllRelease();
        }

        volatile LONG m_refCount;
        CREDENTIAL_PROVIDER_USAGE_SCENARIO m_usageScenario;
    };

    class WatchKeyClassFactory final : public IClassFactory
    {
    public:
        WatchKeyClassFactory() : m_refCount(1)
        {
            DllAddRef();
        }

        IFACEMETHODIMP_(ULONG) AddRef() override
        {
            return InterlockedIncrement(&m_refCount);
        }

        IFACEMETHODIMP_(ULONG) Release() override
        {
            LONG count = InterlockedDecrement(&m_refCount);
            if (count == 0)
            {
                delete this;
            }
            return count;
        }

        IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
        {
            if (ppv == nullptr)
            {
                return E_POINTER;
            }

            if (IsEqualIID(riid, IID_IUnknown) ||
                IsEqualIID(riid, IID_IClassFactory))
            {
                *ppv = static_cast<IClassFactory*>(this);
                AddRef();
                return S_OK;
            }

            *ppv = nullptr;
            return E_NOINTERFACE;
        }

        IFACEMETHODIMP CreateInstance(
            IUnknown* pUnkOuter,
            REFIID riid,
            void** ppv) override
        {
            if (ppv == nullptr)
            {
                return E_POINTER;
            }
            *ppv = nullptr;

            if (pUnkOuter != nullptr)
            {
                return CLASS_E_NOAGGREGATION;
            }

            WatchKeyZeroProvider* provider = new (std::nothrow) WatchKeyZeroProvider();
            if (provider == nullptr)
            {
                return E_OUTOFMEMORY;
            }

            HRESULT hr = provider->QueryInterface(riid, ppv);
            provider->Release();
            return hr;
        }

        IFACEMETHODIMP LockServer(BOOL fLock) override
        {
            if (fLock)
            {
                DllAddRef();
            }
            else
            {
                DllRelease();
            }
            return S_OK;
        }

    private:
        ~WatchKeyClassFactory()
        {
            DllRelease();
        }

        volatile LONG m_refCount;
    };
}

BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD dwReason, LPVOID /*lpReserved*/)
{
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hInstance);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow()
{
    return g_dllRefCount == 0 ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv)
{
    if (ppv == nullptr)
    {
        return E_POINTER;
    }
    *ppv = nullptr;

    if (!IsEqualCLSID(rclsid, CLSID_WatchKeyZeroProvider))
    {
        return CLASS_E_CLASSNOTAVAILABLE;
    }

    WatchKeyClassFactory* factory = new (std::nothrow) WatchKeyClassFactory();
    if (factory == nullptr)
    {
        return E_OUTOFMEMORY;
    }

    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}
