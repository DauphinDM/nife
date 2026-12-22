#pragma once

#include <windows.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <WebView2.h>

#include <atomic>
#include <utility>

namespace {
using Microsoft::WRL::ComPtr;

template <class Derived, class First, class... Rest> struct Object : First, Rest... {
    std::atomic<ULONG> references{1};

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (id == IID_IUnknown || id == __uuidof(First))
            *out = static_cast<First *>(this);
        else
            ((id == __uuidof(Rest) ? *out = static_cast<Rest *>(this) : nullptr), ...);
        if (!*out)
            return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG left = --references;
        if (!left)
            delete static_cast<Derived *>(this);
        return left;
    }
};

template <class I, class F, class Signature = decltype(&I::Invoke)> struct Callback;

template <class I, class F, class A, class B>
struct Callback<I, F, HRESULT (STDMETHODCALLTYPE I::*)(A, B)> final
    : Object<Callback<I, F>, I> {
    F fn;
    explicit Callback(F f) : fn(std::move(f)) {}
    HRESULT STDMETHODCALLTYPE Invoke(A a, B b) override {
        try {
            fn(a, b);
            return S_OK;
        } catch (...) {
            return E_FAIL;
        }
    }
};

template <class I, class F> ComPtr<I> callback(F fn) {
    ComPtr<I> ptr;
    ptr.Attach(new Callback<I, F>(std::move(fn)));
    return ptr;
}

struct Options final
    : Object<Options, ICoreWebView2EnvironmentOptions, ICoreWebView2EnvironmentOptions4,
             ICoreWebView2CustomSchemeRegistration> {
    HRESULT STDMETHODCALLTYPE get_AdditionalBrowserArguments(LPWSTR *out) override {
        *out = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Language(LPWSTR *out) override {
        *out = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_TargetCompatibleBrowserVersion(LPWSTR *out) override {
        return SHStrDupW(L"131.0.2903.40", out);
    }
    HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL *out) override {
        *out = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_SchemeName(LPWSTR *out) override {
        return SHStrDupW(L"nife", out);
    }
    HRESULT STDMETHODCALLTYPE get_TreatAsSecure(BOOL *out) override {
        *out = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_HasAuthorityComponent(BOOL *out) override {
        *out = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAllowedOrigins(UINT32 *count, LPWSTR **out) override {
        *count = 0;
        *out = nullptr;
        return S_OK;
    }
    using Scheme = ICoreWebView2CustomSchemeRegistration;
    HRESULT STDMETHODCALLTYPE GetCustomSchemeRegistrations(UINT32 *count,
                                                           Scheme ***out) override {
        *count = 0;
        *out = static_cast<Scheme **>(CoTaskMemAlloc(sizeof(Scheme *)));
        if (!*out)
            return E_OUTOFMEMORY;
        **out = this;
        AddRef();
        *count = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE put_AdditionalBrowserArguments(LPCWSTR) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE put_Language(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion(LPCWSTR) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE put_TreatAsSecure(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_HasAuthorityComponent(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetAllowedOrigins(UINT32, LPCWSTR *) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetCustomSchemeRegistrations(UINT32, Scheme **) override {
        return E_NOTIMPL;
    }
};
}
