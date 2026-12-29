/*
 * Nife.Neat native Windows backend: Win32 controls and GDI rendering. Optional
 * <webview>/<webframe> elements embed a WebView2 controller parented to a
 * native child window. The Neat UI itself is native and never loads a page.
 */
#ifndef NEATUI_BUILDING_LIBRARY
#define NEATUI_BUILDING_LIBRARY 1
#endif

#include "neatui.h"
#include "neat_common.h"
#include "neat_doc.h"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shlobj.h>
#include <objidl.h>
#include <gdiplus.h>

#if defined(NIFE_NEAT_HAVE_WEBVIEW2) && NIFE_NEAT_HAVE_WEBVIEW2
#include "../webframe/windows/webview2_com.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

using namespace neatu;

std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (!size) return {};
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::string narrow(const std::wstring &text) {
    if (text.empty()) return {};
    int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (!size) return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

COLORREF colorRef(const std::string &hex, COLORREF fallback) {
    if (hex.size() != 7 || hex[0] != '#') return fallback;
    auto component = [&](int index) -> int {
        try { return std::stoi(hex.substr(static_cast<std::size_t>(index), 2), nullptr, 16); }
        catch (...) { return 0; }
    };
    return RGB(component(1), component(3), component(5));
}

std::wstring windowText(HWND window) {
    int length = GetWindowTextLengthW(window);
    std::wstring text(static_cast<std::size_t>(length + 1), L'\0');
    GetWindowTextW(window, text.data(), length + 1);
    text.resize(static_cast<std::size_t>(length));
    return text;
}

#if defined(NIFE_NEAT_HAVE_WEBVIEW2) && NIFE_NEAT_HAVE_WEBVIEW2
using CreateEnvironmentFn = HRESULT(STDAPICALLTYPE *)(LPCWSTR, LPCWSTR,
                                                      ICoreWebView2EnvironmentOptions *,
                                                      ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);

CreateEnvironmentFn webviewLoader() {
    static CreateEnvironmentFn create = [] {
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&webviewLoader), &module))
            throw std::runtime_error("Cannot locate neatui.dll");
        std::wstring path(32768, L'\0');
        DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) throw std::runtime_error("Cannot resolve neatui.dll path");
        path.resize(length);
        path.resize(path.rfind(L'\\') + 1);
        path += L"WebView2Loader.dll";
        HMODULE loader = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto proc = loader ? GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions") : nullptr;
        if (!proc) throw std::runtime_error("WebView2Loader.dll missing or invalid beside neatui.dll");
        return reinterpret_cast<CreateEnvironmentFn>(reinterpret_cast<void *>(proc));
    }();
    return create;
}

template <class Ready> int pumpMessages(int timeout, Ready ready) {
    auto deadline = GetTickCount64() + static_cast<ULONGLONG>(timeout);
    for (;;) {
        if (ready()) return 1;
        MSG message;
        if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) return NEATUI_ERROR_INTERNAL;
            TranslateMessage(&message);
            DispatchMessageW(&message);
            if (ready()) return 1;
            continue;
        }
        auto now = GetTickCount64();
        if (now >= deadline) return 0;
        if (MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(deadline - now), QS_ALLINPUT,
                                        MWMO_INPUTAVAILABLE) == WAIT_FAILED)
            return NEATUI_ERROR_INTERNAL;
    }
}

template <class Interface, class Handler, class Start>
ComPtr<Interface> awaitWebView(Start start) {
    struct Result {
        bool done = false;
        HRESULT hr = E_FAIL;
        ComPtr<Interface> value;
    };
    auto result = std::make_shared<Result>();
    auto handler = callback<Handler>([result](HRESULT hr, auto value) {
        result->hr = hr;
        if constexpr (!std::is_same_v<Interface, IUnknown>) result->value = value;
        result->done = true;
    });
    HRESULT hr = start(handler.Get());
    if (FAILED(hr)) throw std::runtime_error("WebView2 request failed");
    if (pumpMessages(30000, [&] { return result->done; }) != 1)
        throw std::runtime_error("WebView2 startup timed out");
    if (FAILED(result->hr)) throw std::runtime_error("WebView2 startup failed");
    if constexpr (!std::is_same_v<Interface, IUnknown>) {
        if (!result->value) throw std::runtime_error("WebView2 unavailable");
    }
    return result->value;
}
#endif

struct WinHost : std::enable_shared_from_this<WinHost> {
    std::unique_ptr<Document> doc;
    HWND hwnd = nullptr;
    int width = 0;
    int height = 0;
    bool closed = false;
    bool updating = false;
    bool relayouting = false;
    EventQueue events;
    MessageQueue messages;
    std::string error;
    std::unordered_map<Node *, HWND> widgets;
    std::unordered_map<HWND, Node *> nodeForHwnd;
    std::unordered_map<Node *, HFONT> fonts;
    std::unordered_map<COLORREF, HBRUSH> brushes;
    std::vector<Node *> drawNodes;
    uint64_t rebuilds = 0;
    uint64_t messagesIn = 0;
    uint64_t messagesOut = 0;
#if defined(NIFE_NEAT_HAVE_WEBVIEW2) && NIFE_NEAT_HAVE_WEBVIEW2
    struct Embed {
        HWND host = nullptr;
        ComPtr<ICoreWebView2Controller> controller;
        ComPtr<ICoreWebView2> view;
    };
    std::unordered_map<Node *, Embed> embeds;
    ComPtr<ICoreWebView2Environment> environment;
#endif

    ~WinHost() { destroyUi(); if (hwnd) DestroyWindow(hwnd); releaseGdi(); }

    void releaseGdi() {
        for (auto &[node, font] : fonts) { (void)node; if (font) DeleteObject(font); }
        fonts.clear();
        for (auto &[color, brush] : brushes) { (void)color; if (brush) DeleteObject(brush); }
        brushes.clear();
    }

    void destroyUi() {
#if defined(NIFE_NEAT_HAVE_WEBVIEW2) && NIFE_NEAT_HAVE_WEBVIEW2
        for (auto &[node, embed] : embeds) {
            (void)node;
            if (embed.controller) embed.controller->Close();
            if (embed.host) DestroyWindow(embed.host);
        }
        embeds.clear();
#endif
        for (auto &[node, widget] : widgets) {
            (void)node;
            if (widget) DestroyWindow(widget);
        }
        widgets.clear();
        nodeForHwnd.clear();
        drawNodes.clear();
        releaseGdi();
    }

    HFONT fontFor(const Style &style) {
        int height = -std::max(9, static_cast<int>(std::lround(style.font_size * 96.0 / 72.0)));
        HFONT font = CreateFontW(height, 0, 0, 0, style.bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        return font ? font : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    }

    HBRUSH brushFor(COLORREF color) {
        auto it = brushes.find(color);
        if (it != brushes.end()) return it->second;
        HBRUSH brush = CreateSolidBrush(color);
        brushes[color] = brush;
        return brush;
    }

    void close() {
        if (closed) return;
        closed = true;
        events.push(NEATUI_EVENT_CLOSE_REQUESTED);
        if (hwnd) ShowWindow(hwnd, SW_HIDE);
    }
};

thread_local std::string g_lastStartupError;
std::atomic<uint64_t> g_nextId{1};
thread_local std::unordered_map<uint64_t, std::shared_ptr<WinHost>> g_hosts;

std::shared_ptr<WinHost> lookup(uint64_t id) {
    auto it = g_hosts.find(id);
    return it == g_hosts.end() ? nullptr : it->second;
}

bool allowsEvent(const Node *node, const std::string &type) {
    if (node->boolAttr("disabled", false)) return false;
    const std::string events = node->getAttr("events");
    if (!events.empty()) {
        std::string padded = " " + events + " ";
        return padded.find(" " + type + " ") != std::string::npos;
    }
    if (node->tag == "button") return type == "click";
    if (node->tag == "input" || node->tag == "textarea" || node->tag == "slider")
        return type == "input" || type == "change";
    if (node->tag == "checkbox" || node->tag == "select") return type == "change";
    return false;
}

std::string controlValue(WinHost &host, Node *node, bool &isBool) {
    isBool = false;
    auto it = host.widgets.find(node);
    if (node->tag == "checkbox") {
        isBool = true;
        bool checked = it != host.widgets.end() && Button_GetCheck(it->second) == BST_CHECKED;
        return checked ? "true" : "false";
    }
    if (node->tag == "select" && it != host.widgets.end()) {
        int index = static_cast<int>(SendMessageW(it->second, CB_GETCURSEL, 0, 0));
        int current = 0;
        for (auto &child : node->children) {
            if (child->tag != "option") continue;
            if (current++ == index) return child->getAttr("value", child->text);
        }
        return {};
    }
    if (node->tag == "slider" && it != host.widgets.end()) {
        int position = static_cast<int>(SendMessageW(it->second, TBM_GETPOS, 0, 0));
        return std::to_string(position);
    }
    if ((node->tag == "input" || node->tag == "textarea") && it != host.widgets.end())
        return narrow(windowText(it->second));
    return node->text;
}

void emitEvent(WinHost &host, Node *node, const std::string &type) {
    if (!node || host.updating || !allowsEvent(node, type)) return;
    bool isBool = false;
    std::string value = controlValue(host, node, isBool);
    host.messages.push(eventMessage(type, node->id, node->action, node->name, value, isBool, isBool));
    if (type == "click" && node->action == "close") host.close();
}

void captureState(WinHost &host) {
    bool previous = host.updating;
    host.updating = true;
    for (auto &[node, widget] : host.widgets) {
        if (!widget) continue;
        if (node->tag == "input" || node->tag == "textarea") node->setAttr("value", narrow(windowText(widget)));
        else if (node->tag == "checkbox") node->setAttr("checked", Button_GetCheck(widget) == BST_CHECKED ? "true" : "false");
        else if (node->tag == "slider") node->setAttr("value", std::to_string(static_cast<int>(SendMessageW(widget, TBM_GETPOS, 0, 0))));
        else if (node->tag == "select") {
            int index = static_cast<int>(SendMessageW(widget, CB_GETCURSEL, 0, 0));
            int current = 0;
            for (auto &child : node->children) {
                if (child->tag != "option") continue;
                if (current++ == index) { node->setAttr("value", child->getAttr("value", child->text)); break; }
            }
        }
    }
    host.updating = previous;
}

#if defined(NIFE_NEAT_HAVE_WEBVIEW2) && NIFE_NEAT_HAVE_WEBVIEW2
std::string webUri(const WinHost &host, const std::string &src) {
    if (src.empty()) return {};
    std::string low = toLower(src);
    if (low.rfind("http://", 0) == 0 || low.rfind("https://", 0) == 0 || low.rfind("data:", 0) == 0)
        return src;
    std::wstring path = wide(src);
    if (!path.empty() && path[0] != L'/' && path[0] != L'\\' && !(path.size() > 1 && path[1] == L':')) {
        std::wstring base = wide(host.doc->base_dir);
        if (!base.empty()) path = base + L"\\" + path;
    }
    std::wstring url = L"file:///";
    for (wchar_t &ch : path) url += ch == L'\\' ? L'/' : ch;
    return narrow(url);
}

bool sandboxAllows(const Node *node, const char *token) {
    const std::string sandbox = node->sandbox;
    if (sandbox.empty()) return true;
    for (const auto &item : splitClasses(sandbox))
        if (item == token) return true;
    return false;
}

void startEmbed(WinHost &host, Node *node, HWND parent, int x, int y, int w, int h) {
    if (!host.environment) {
        try {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            PWSTR local = nullptr;
            if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) || !local)
                throw std::runtime_error("Cannot locate LocalAppData");
            std::wstring folder = std::wstring(local) + L"\\Nife\\Neat\\WebView2";
            CoTaskMemFree(local);
            auto create = webviewLoader();
            host.environment = awaitWebView<ICoreWebView2Environment,
                ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [&](auto *handler) { return create(nullptr, folder.c_str(), nullptr, handler); });
        } catch (...) {
            host.environment.Reset();
        }
    }
    WinHost::Embed embed;
    embed.host = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                                 x, y, std::max(1, w), std::max(1, h), parent, nullptr,
                                 GetModuleHandleW(nullptr), nullptr);
    if (!embed.host) return;
    if (!host.environment) {
        SetWindowTextW(embed.host, L"Embedded WebView unavailable (WebView2 runtime or loader missing)");
        host.embeds[node] = std::move(embed);
        return;
    }
    try {
        embed.controller = awaitWebView<ICoreWebView2Controller,
            ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [&](auto *handler) { return host.environment->CreateCoreWebView2Controller(embed.host, handler); });
        if (embed.controller) {
            embed.controller->get_CoreWebView2(&embed.view);
            RECT bounds{0, 0, std::max(1, w), std::max(1, h)};
            embed.controller->put_Bounds(bounds);
            embed.controller->put_IsVisible(TRUE);
            if (embed.view) {
                ComPtr<ICoreWebView2Settings> settings;
                if (SUCCEEDED(embed.view->get_Settings(&settings)) && settings) {
                    settings->put_AreDevToolsEnabled(FALSE);
                    settings->put_AreDefaultContextMenusEnabled(FALSE);
                    settings->put_AreDefaultScriptDialogsEnabled(FALSE);
                    settings->put_IsScriptEnabled(sandboxAllows(node, "allow-scripts") ? TRUE : FALSE);
                }
                EventRegistrationToken token{};
                auto newWindow = callback<ICoreWebView2NewWindowRequestedEventHandler>(
                    [](ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *args) {
                        args->put_Handled(TRUE);
                        return S_OK;
                    });
                embed.view->add_NewWindowRequested(newWindow.Get(), &token);
                auto permission = callback<ICoreWebView2PermissionRequestedEventHandler>(
                    [](ICoreWebView2 *, ICoreWebView2PermissionRequestedEventArgs *args) {
                        args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
                        return S_OK;
                    });
                embed.view->add_PermissionRequested(permission.Get(), &token);
                ComPtr<ICoreWebView2_4> view4;
                if (SUCCEEDED(embed.view.As(&view4)) && view4) {
                    auto download = callback<ICoreWebView2DownloadStartingEventHandler>(
                        [](ICoreWebView2 *, ICoreWebView2DownloadStartingEventArgs *args) {
                            args->put_Cancel(TRUE);
                            return S_OK;
                        });
                    view4->add_DownloadStarting(download.Get(), &token);
                }
                std::weak_ptr<WinHost> weak = host.shared_from_this();
                auto completed = callback<ICoreWebView2NavigationCompletedEventHandler>(
                    [weak, node](ICoreWebView2 *, ICoreWebView2NavigationCompletedEventArgs *args) {
                        BOOL ok = FALSE;
                        if (args) args->get_IsSuccess(&ok);
                        if (!ok) return S_OK;
                        if (auto locked = weak.lock()) {
                            if (locked->closed) return S_OK;
                            std::string message = "{\"neat\":\"webview\",\"event\":\"loaded\",\"id\":\"" +
                                jsonEscape(node->id) + "\",\"src\":\"" + jsonEscape(node->getAttr("src")) + "\"}";
                            locked->messages.push(std::move(message));
                        }
                        return S_OK;
                    });
                embed.view->add_NavigationCompleted(completed.Get(), &token);
                std::string uri = webUri(host, node->src);
                if (!uri.empty()) embed.view->Navigate(wide(uri).c_str());
            }
        }
    } catch (...) {
        if (embed.controller) { embed.controller->Close(); embed.controller.Reset(); }
    }
    host.embeds[node] = std::move(embed);
}
#endif

void ensureGdiplus() {
    static const bool ready = [] {
        Gdiplus::GdiplusStartupInput input;
        ULONG_PTR token = 0;
        return Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok;
    }();
    (void)ready;
}

bool drawImageNode(WinHost &host, HDC dc, Node *node) {
    const std::string &src = node->src;
    if (src.empty()) return false;
    std::string low = toLower(src);
    if (low.rfind("http://", 0) == 0 || low.rfind("https://", 0) == 0 || low.rfind("data:", 0) == 0)
        return false;
    std::wstring path = wide(src);
    if (!path.empty() && path[0] != L'/' && path[0] != L'\\' && !(path.size() > 1 && path[1] == L':')) {
        std::wstring base = wide(host.doc->base_dir);
        if (!base.empty()) path = base + L"\\" + path;
    }
    ensureGdiplus();
    Gdiplus::Bitmap bitmap(path.c_str());
    if (bitmap.GetLastStatus() != Gdiplus::Ok) return false;
    Gdiplus::Graphics graphics(dc);
    graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    const Rect &r = node->rect;
    graphics.DrawImage(&bitmap, r.x, r.y, r.w, r.h);
    return true;
}

void drawNode(WinHost &host, HDC dc, Node *node) {
    const Style &s = node->style;
    const Rect &r = node->rect;
    if (s.hidden || r.w <= 0 || r.h <= 0) return;
    if (!s.bg.empty()) {
        HBRUSH brush = host.brushFor(colorRef(s.bg, RGB(30, 36, 46)));
        if (s.radius > 0) {
            HPEN pen = CreatePen(PS_SOLID, 1, colorRef(s.bg, RGB(30, 36, 46)));
            HGDIOBJ oldBrush = SelectObject(dc, brush);
            HGDIOBJ oldPen = SelectObject(dc, pen);
            RoundRect(dc, r.x, r.y, r.x + r.w, r.y + r.h, s.radius * 2, s.radius * 2);
            SelectObject(dc, oldPen);
            SelectObject(dc, oldBrush);
            DeleteObject(pen);
        } else {
            RECT rect{r.x, r.y, r.x + r.w, r.y + r.h};
            FillRect(dc, &rect, brush);
        }
    }
    if (s.border_width > 0) {
        HPEN pen = CreatePen(PS_SOLID, std::max(1, s.border_width),
                             colorRef(s.border_color, RGB(53, 65, 81)));
        HGDIOBJ oldPen = SelectObject(dc, pen);
        HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
        if (s.radius > 0) RoundRect(dc, r.x, r.y, r.x + r.w, r.y + r.h, s.radius * 2, s.radius * 2);
        else Rectangle(dc, r.x, r.y, r.x + r.w, r.y + r.h);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(pen);
    }
    if (node->tag == "image" && drawImageNode(host, dc, node)) return;
    const bool isText = node->tag == "text" || node->tag == "label" || node->tag == "heading" ||
                        node->tag == "badge" || node->tag == "button" || node->tag == "option" ||
                        node->tag == "image";
    const std::string text = node->tag == "image" ? node->getAttr("alt") : node->text;
    if (isText && !text.empty()) {
        RECT rect{r.x + s.padding.l + s.border_width, r.y + s.padding.t + s.border_width,
                  r.x + r.w - s.padding.r - s.border_width, r.y + r.h - s.padding.b - s.border_width};
        HFONT font = host.fontFor(s);
        HGDIOBJ oldFont = SelectObject(dc, font);
        SetTextColor(dc, colorRef(s.fg, RGB(238, 242, 247)));
        SetBkMode(dc, TRANSPARENT);
        UINT flags = DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX;
        if (node->tag == "button") {
            flags = DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
        } else if (s.text_align == 1) flags |= DT_CENTER;
        else if (s.text_align == 2) flags |= DT_RIGHT;
        DrawTextW(dc, wide(text).c_str(), -1, &rect, flags);
        SelectObject(dc, oldFont);
        if (font != GetStockObject(DEFAULT_GUI_FONT)) DeleteObject(font);
    }
}

struct EventCtx {
    WinHost *host = nullptr;
    Node *node = nullptr;
};

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto *host = reinterpret_cast<WinHost *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!host) return DefWindowProcW(hwnd, message, wParam, lParam);
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(hwnd, &paint);
        RECT client;
        GetClientRect(hwnd, &client);
        COLORREF bg = RGB(21, 25, 32);
        if (host->doc && host->doc->root) bg = colorRef(host->doc->root->style.bg, bg);
        FillRect(dc, &client, host->brushFor(bg));
        for (Node *node : host->drawNodes) drawNode(*host, dc, node);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_COMMAND: {
        HWND control = reinterpret_cast<HWND>(lParam);
        auto it = host->nodeForHwnd.find(control);
        if (it == host->nodeForHwnd.end()) break;
        Node *node = it->second;
        const int id = LOWORD(wParam);
        const int code = HIWORD(wParam);
        if (node->tag == "button" && code == BN_CLICKED) emitEvent(*host, node, "click");
        else if (node->tag == "checkbox" && code == BN_CLICKED) {
            host->updating = true;
            node->setAttr("checked", Button_GetCheck(control) == BST_CHECKED ? "true" : "false");
            host->updating = false;
            emitEvent(*host, node, "change");
        } else if (node->tag == "input" || node->tag == "textarea") {
            if (code == EN_CHANGE) {
                if (!host->updating) {
                    node->setAttr("value", narrow(windowText(control)));
                    emitEvent(*host, node, "input");
                    emitEvent(*host, node, "change");
                }
            }
        } else if (node->tag == "select" && code == CBN_SELCHANGE) {
            bool isBool = false;
            std::string value = controlValue(*host, node, isBool);
            node->setAttr("value", value);
            emitEvent(*host, node, "change");
        }
        (void)id;
        break;
    }
    case WM_HSCROLL: {
        HWND control = reinterpret_cast<HWND>(lParam);
        auto it = host->nodeForHwnd.find(control);
        if (it == host->nodeForHwnd.end()) break;
        Node *node = it->second;
        if (node->tag != "slider" || host->updating) break;
        node->setAttr("value", std::to_string(static_cast<int>(SendMessageW(control, TBM_GETPOS, 0, 0))));
        emitEvent(*host, node, "input");
        emitEvent(*host, node, "change");
        break;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORLISTBOX: {
        HWND control = reinterpret_cast<HWND>(lParam);
        auto it = host->nodeForHwnd.find(control);
        HDC dc = reinterpret_cast<HDC>(wParam);
        COLORREF fg = RGB(238, 242, 247), bg = RGB(30, 36, 46);
        if (it != host->nodeForHwnd.end()) {
            fg = colorRef(it->second->style.fg, fg);
            bg = colorRef(it->second->style.bg, bg);
        }
        SetTextColor(dc, fg);
        SetBkColor(dc, bg);
        return reinterpret_cast<LRESULT>(host->brushFor(bg));
    }
    case WM_SIZE: {
        int width = LOWORD(lParam);
        int height = HIWORD(lParam);
        if (width > 0 && height > 0 && (width != host->width || height != host->height)) {
            host->width = width;
            host->height = height;
            if (host->doc && !host->relayouting) {
                host->relayouting = true;
                layoutDocument(*host->doc, width, height);
                for (auto &[node, widget] : host->widgets) {
                    if (!widget) continue;
                    MoveWindow(widget, node->rect.x, node->rect.y, std::max(1, node->rect.w), std::max(1, node->rect.h), TRUE);
                }
#if defined(NIFE_NEAT_HAVE_WEBVIEW2) && NIFE_NEAT_HAVE_WEBVIEW2
                for (auto &[node, embed] : host->embeds) {
                    if (embed.host) MoveWindow(embed.host, node->rect.x, node->rect.y, std::max(1, node->rect.w), std::max(1, node->rect.h), TRUE);
                    if (embed.controller) { RECT bounds{0, 0, std::max(1, node->rect.w), std::max(1, node->rect.h)}; embed.controller->put_Bounds(bounds); }
                }
#endif
                host->relayouting = false;
                InvalidateRect(hwnd, nullptr, TRUE);
            }
        }
        return 0;
    }
    case WM_CLOSE:
        host->close();
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

HFONT makeFont(const Style &s) {
    int height = -std::max(9, static_cast<int>(std::lround(s.font_size * 96.0 / 72.0)));
    HFONT font = CreateFontW(height, 0, 0, 0, s.bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    return font ? font : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
}

CONST WCHAR *controlClassFor(const std::string &tag) {
    if (tag == "button" || tag == "checkbox") return L"BUTTON";
    if (tag == "input" || tag == "textarea") return L"EDIT";
    if (tag == "select") return L"COMBOBOX";
    if (tag == "slider") return TRACKBAR_CLASSW;
    if (tag == "progress") return PROGRESS_CLASSW;
    return nullptr;
}

void createControls(WinHost &host, HINSTANCE instance) {
    std::vector<Node *> pending;
    pending.reserve(host.widgets.size());
    for (auto &[node, widget] : host.widgets) {
        (void)widget;
        pending.push_back(node);
    }
    for (Node *node : pending) {
        const std::string &tag = node->tag;
        if (tag == "webview") {
#if defined(NIFE_NEAT_HAVE_WEBVIEW2) && NIFE_NEAT_HAVE_WEBVIEW2
            startEmbed(host, node, host.hwnd, node->rect.x, node->rect.y, node->rect.w, node->rect.h);
            host.drawNodes.push_back(node);
#else
            host.drawNodes.push_back(node);
#endif
            continue;
        }
        DWORD style = WS_CHILD | WS_VISIBLE;
        DWORD exStyle = 0;
        std::wstring text;
        if (tag == "button") {
            style |= BS_PUSHBUTTON;
            text = wide(node->text);
        } else if (tag == "checkbox") {
            style |= BS_AUTOCHECKBOX;
            text = wide(node->text);
        } else if (tag == "input") {
            style |= ES_AUTOHSCROLL;
            if (toLower(node->getAttr("type")) == "password") style |= ES_PASSWORD;
            text = wide(node->getAttr("value"));
        } else if (tag == "textarea") {
            style |= ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | ES_WANTRETURN;
            text = wide(node->text.empty() ? node->getAttr("value") : node->text);
        } else if (tag == "select") {
            style |= CBS_DROPDOWNLIST | WS_VSCROLL;
        } else if (tag == "slider") {
            style |= TBS_HORZ | TBS_NOTICKS;
        } else if (tag == "progress") {
            style |= PBS_SMOOTH;
        }
        HWND widget = CreateWindowExW(exStyle, controlClassFor(tag), text.c_str(), style,
                                      node->rect.x, node->rect.y, std::max(1, node->rect.w), std::max(1, node->rect.h),
                                      host.hwnd, nullptr, instance, nullptr);
        if (!widget) continue;
        HFONT font = makeFont(node->style);
        SendMessageW(widget, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        host.fonts[node] = font;
        host.widgets[node] = widget;
        host.nodeForHwnd[widget] = node;
        if (tag == "checkbox") Button_SetCheck(widget, node->boolAttr("checked", false) ? BST_CHECKED : BST_UNCHECKED);
        else if (tag == "select") {
            int selected = 0, index = 0;
            const std::string want = node->getAttr("value");
            for (auto &child : node->children) {
                if (child->tag != "option") continue;
                std::wstring optionText = wide(child->text);
                SendMessageW(widget, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(optionText.c_str()));
                std::string value = child->getAttr("value", child->text);
                if ((!want.empty() && value == want) || child->boolAttr("selected", false)) selected = index;
                ++index;
            }
            if (index > 0) SendMessageW(widget, CB_SETCURSEL, selected, 0);
        } else if (tag == "slider") {
            int min = 0, max = 100;
            try { min = std::stoi(node->getAttr("min", "0")); } catch (...) {}
            try { max = std::stoi(node->getAttr("max", "100")); } catch (...) {}
            int value = min;
            try { value = std::stoi(node->getAttr("value", "0")); } catch (...) {}
            SendMessageW(widget, TBM_SETRANGE, TRUE, MAKELPARAM(min, max));
            SendMessageW(widget, TBM_SETPOS, TRUE, value);
        } else if (tag == "progress") {
            int max = 100, value = 0;
            try { max = std::max(1, std::stoi(node->getAttr("max", "100"))); } catch (...) {}
            try { value = std::stoi(node->getAttr("value", "0")); } catch (...) {}
            SendMessageW(widget, PBM_SETRANGE, 0, MAKELPARAM(0, max));
            SendMessageW(widget, PBM_SETPOS, std::clamp(value, 0, max), 0);
        }
        if (node->boolAttr("disabled", false) ||
            (node->boolAttr("readonly", false) && (tag == "input" || tag == "textarea")))
            EnableWindow(widget, FALSE);
    }
}

void buildUi(WinHost &host) {
    host.destroyUi();
    host.nodeForHwnd.clear();
    host.drawNodes.clear();
    HINSTANCE instance = GetModuleHandleW(nullptr);
    // Create control placeholders in node order, then container backgrounds
    // first and remaining drawn content on top.
    std::vector<Node *> containers;
    std::vector<Node *> leaves;
    std::function<void(Node *)> collect = [&](Node *node) {
        if (node->style.hidden) return;
        if (node->is_container) containers.push_back(node);
        else if (controlClassFor(node->tag) || node->tag == "webview") leaves.push_back(node);
        for (auto &child : node->children) collect(child.get());
    };
    if (host.doc->root) collect(host.doc->root.get());
    for (Node *node : leaves) {
        if (controlClassFor(node->tag)) host.widgets[node] = nullptr;
        else if (node->tag == "webview") host.widgets[node] = nullptr;
    }
    (void)instance;
    createControls(host, GetModuleHandleW(nullptr));
    host.drawNodes = containers;
    std::function<void(Node *)> collectDrawnLeaves = [&](Node *node) {
        if (node->style.hidden) return;
        if (!node->is_container && host.widgets.find(node) == host.widgets.end())
            host.drawNodes.push_back(node);
        for (auto &child : node->children) collectDrawnLeaves(child.get());
    };
    if (host.doc->root) collectDrawnLeaves(host.doc->root.get());
    InvalidateRect(host.hwnd, nullptr, TRUE);
    UpdateWindow(host.hwnd);
}

void applyCommand(WinHost &host, const HostCommand &command) {
    if (command.kind == "class" || command.kind == "visible") {
        std::vector<Node *> targets;
        auto addTarget = [&](Node *node) {
            if (node && std::find(targets.begin(), targets.end(), node) == targets.end())
                targets.push_back(node);
        };
        if (!command.id.empty()) addTarget(findById(*host.doc, command.id));
        for (const auto &id : command.ids) addTarget(findById(*host.doc, id));
        if (targets.empty()) return;
        captureState(host);
        for (Node *node : targets) {
            if (command.kind == "class") {
                std::vector<std::string> classes = splitClasses(node->getAttr("class"));
                for (const auto &name : command.remove_classes)
                    classes.erase(std::remove(classes.begin(), classes.end(), name), classes.end());
                for (const auto &name : command.add_classes)
                    if (std::find(classes.begin(), classes.end(), name) == classes.end()) classes.push_back(name);
                std::string joined;
                for (const auto &name : classes) joined += (joined.empty() ? "" : " ") + name;
                node->setAttr("class", joined);
            } else {
                node->has_hidden_override = true;
                node->hidden_override = !command.visible;
            }
        }
        applyStyles(*host.doc);
        layoutDocument(*host.doc, host.width, host.height);
        ++host.rebuilds;
        buildUi(host);
        return;
    }
    Node *node = findById(*host.doc, command.id);
    if (!node) return;
    bool previous = host.updating;
    host.updating = true;
    if (command.kind == "update" && command.has_text) {
        node->text = command.text;
        auto widget = host.widgets.find(node);
        if (widget != host.widgets.end() && widget->second &&
            (node->tag == "button" || node->tag == "checkbox"))
            SetWindowTextW(widget->second, wide(node->text).c_str());
        InvalidateRect(host.hwnd, nullptr, TRUE);
    } else if (command.kind == "value") {
        if (command.has_value) node->setAttr("value", command.value);
        if (command.has_checked) node->setAttr("checked", command.checked ? "true" : "false");
        if (command.has_disabled) node->setAttr("disabled", command.disabled ? "true" : "false");
        auto it = host.widgets.find(node);
        if (it != host.widgets.end() && it->second) {
            HWND widget = it->second;
            if (command.has_value) {
                if (node->tag == "input" || node->tag == "textarea") SetWindowTextW(widget, wide(command.value).c_str());
                else if (node->tag == "select") {
                    int index = 0, selected = -1;
                    for (auto &child : node->children) {
                        if (child->tag != "option") continue;
                        if (child->getAttr("value", child->text) == command.value) selected = index;
                        ++index;
                    }
                    if (selected >= 0) SendMessageW(widget, CB_SETCURSEL, selected, 0);
                } else if (node->tag == "slider") {
                    try { SendMessageW(widget, TBM_SETPOS, TRUE, std::stoi(command.value)); } catch (...) {}
                } else if (node->tag == "progress") {
                    int max = 100, value = 0;
                    try { max = std::max(1, std::stoi(node->getAttr("max", "100"))); } catch (...) { max = 100; }
                    try { value = std::stoi(command.value); } catch (...) { value = 0; }
                    SendMessageW(widget, PBM_SETPOS, std::clamp(value, 0, max), 0);
                }
            }
            if (command.has_checked && node->tag == "checkbox")
                Button_SetCheck(widget, command.checked ? BST_CHECKED : BST_UNCHECKED);
            if (command.has_disabled) EnableWindow(widget, !command.disabled);
        }
    } else if (command.kind == "navigate") {
        if (!command.src.empty()) node->setAttr("src", command.src);
#if defined(NIFE_NEAT_HAVE_WEBVIEW2) && NIFE_NEAT_HAVE_WEBVIEW2
        auto it = host.embeds.find(node);
        if (it != host.embeds.end() && it->second.view) {
            std::string uri = webUri(host, command.src);
            if (!uri.empty()) it->second.view->Navigate(wide(uri).c_str());
        }
#endif
    }
    host.updating = previous;
}

void metricsJson(const WinHost &host, std::string &out) {
    std::function<int(const Node *)> count = [&](const Node *node) -> int {
        int total = 1;
        for (const auto &child : node->children) total += count(child.get());
        return total;
    };
    out = "{\"abi_version\":1,\"native\":\"win32\",\"nodes\":" +
          std::to_string(host.doc && host.doc->root ? count(host.doc->root.get()) : 0) +
          ",\"rebuilds\":" + std::to_string(host.rebuilds) +
          ",\"messages_out\":" + std::to_string(host.messagesOut) +
          ",\"messages_in\":" + std::to_string(host.messagesIn) + "}";
}

} // namespace

extern "C" {

int32_t neatui_abi_version(void) { return static_cast<int32_t>(NEATUI_ABI_VERSION); }

uint64_t neatui_host_create(const char *title, int32_t width, int32_t height,
                            const char *markup_path, const char *css_path) {
    try {
        if (!title || std::strlen(title) > 4096 || width < 1 || height < 1 || width > 16384 ||
            height > 16384 || !markup_path || !*markup_path || std::strlen(markup_path) > 131072)
            throw std::runtime_error("Invalid title, dimensions, or markup path");
        auto host = std::make_shared<WinHost>();
        host->width = width;
        host->height = height;
        std::string error;
        host->doc = loadDocument(markup_path, css_path ? css_path : "", error);
        if (!host->doc) throw std::runtime_error(error.empty() ? "Neat document load failed" : error);
        layoutDocument(*host->doc, width, height);

        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        WNDCLASSW cls{};
        cls.lpfnWndProc = windowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.lpszClassName = L"Nife.Neat.Native.1";
        cls.style = CS_HREDRAW | CS_VREDRAW;
        RegisterClassW(&cls);
        RECT desired{0, 0, width, height};
        AdjustWindowRectEx(&desired, WS_OVERLAPPEDWINDOW, FALSE, 0);
        host->hwnd = CreateWindowExW(0, cls.lpszClassName, wide(title).c_str(), WS_OVERLAPPEDWINDOW,
                                     CW_USEDEFAULT, CW_USEDEFAULT, desired.right - desired.left,
                                     desired.bottom - desired.top, nullptr, nullptr, cls.hInstance, nullptr);
        if (!host->hwnd) throw std::runtime_error("Cannot create native Neat window");
        SetWindowLongPtrW(host->hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(host.get()));
        buildUi(*host);
        host->events.push(NEATUI_EVENT_LOAD_STARTED, host->doc->markup_path);
        host->events.push(NEATUI_EVENT_LOAD_FINISHED, host->doc->markup_path);
        host->messages.push("{\"neat\":\"ready\",\"version\":1}");
        ShowWindow(host->hwnd, SW_SHOW);
        UpdateWindow(host->hwnd);
        const uint64_t id = g_nextId++;
        g_hosts.emplace(id, std::move(host));
        g_lastStartupError.clear();
        return id;
    } catch (const std::exception &error) {
        g_lastStartupError = std::string(error.what()).substr(0, 1000);
    } catch (...) {
        g_lastStartupError = "Neat native startup failed";
    }
    return 0;
}

int32_t neatui_host_load(uint64_t id, const char *asset_path) {
    auto host = lookup(id);
    if (!host || !asset_path) return NEATUI_ERROR_INVALID_ARGUMENT;
    return NEATUI_OK;
}

int32_t neatui_host_wait(uint64_t id, int32_t timeout_ms) {
    auto host = lookup(id);
    if (!host || timeout_ms < 0) return NEATUI_ERROR_INVALID_ARGUMENT;
    auto deadline = GetTickCount64() + static_cast<ULONGLONG>(timeout_ms);
    for (;;) {
        if (!host->events.empty() || !host->messages.empty()) return 1;
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) return NEATUI_ERROR_INTERNAL;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (!host->events.empty() || !host->messages.empty()) return 1;
        auto now = GetTickCount64();
        if (now >= deadline) return 0;
        DWORD wait = static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, 4));
        MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
}

int32_t neatui_poll_event(uint64_t id, void *out, int32_t capacity) {
    auto host = lookup(id);
    if (!host) return NEATUI_ERROR_INVALID_ARGUMENT;
    return host->events.poll(out, capacity);
}

int32_t neatui_host_poll_message(uint64_t id, char *out, int32_t capacity) {
    auto host = lookup(id);
    if (!host) return NEATUI_ERROR_INVALID_ARGUMENT;
    return host->messages.poll(out, capacity);
}

int32_t neatui_host_send_buffer(uint64_t id, const void *data, int32_t length) {
    auto host = lookup(id);
    if (!host || !data || length <= 0 || length > static_cast<int32_t>(NEATUI_MESSAGE_MAX_SIZE))
        return NEATUI_ERROR_INVALID_ARGUMENT;
    std::string text(static_cast<const char *>(data), static_cast<std::size_t>(length));
    if (text.find('\0') != std::string::npos) return NEATUI_ERROR_INVALID_ARGUMENT;
    HostCommand command;
    if (!parseHostCommand(text, command)) return NEATUI_ERROR_INVALID_ARGUMENT;
    ++host->messagesIn;
    applyCommand(*host, command);
    return NEATUI_OK;
}

int32_t neatui_last_error(uint64_t id, char *out, int32_t capacity) {
    if (id == 0) return writeTextOut(g_lastStartupError, out, capacity);
    auto host = lookup(id);
    if (!host) return NEATUI_ERROR_INVALID_ARGUMENT;
    return writeTextOut(host->error, out, capacity);
}

int32_t neatui_metrics(uint64_t id, char *out, int32_t capacity) {
    if (id == 0) return NEATUI_ERROR_INVALID_ARGUMENT;
    auto host = lookup(id);
    if (!host) return NEATUI_ERROR_INVALID_ARGUMENT;
    std::string json;
    metricsJson(*host, json);
    return writeTextOut(json, out, capacity);
}

void neatui_host_destroy(uint64_t id) {
    auto it = g_hosts.find(id);
    if (it == g_hosts.end()) return;
    auto host = it->second;
    g_hosts.erase(it);
    host->closed = true;
    host->messages.clear();
    host->destroyUi();
    if (host->hwnd) {
        SetWindowLongPtrW(host->hwnd, GWLP_USERDATA, 0);
        DestroyWindow(host->hwnd);
        host->hwnd = nullptr;
    }
}

} // extern "C"
