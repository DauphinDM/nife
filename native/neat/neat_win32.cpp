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
#include <map>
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

constexpr int kGutter = 12;
constexpr int kThumb = 6;

struct Control {
    Node *node = nullptr;
    WNDPROC proc = nullptr;
    bool hover = false;
    bool empty = false;
};

struct Surface {
    Node *node = nullptr;
    HWND hwnd = nullptr;
    int offset = 0;
    int max = 0;
    int grab = -1;
};

struct WinHost : std::enable_shared_from_this<WinHost> {
    std::unique_ptr<Document> doc;
    HWND hwnd = nullptr;
    int width = 0;
    int height = 0;
    bool closed = false;
    bool updating = false;
    bool flushing = false;
    bool dirtyStyle = false;
    bool dirtyLayout = true;
    bool showFocus = false;
    int wheelRest = 0;
    Node *focus = nullptr;
    EventQueue events;
    MessageQueue messages;
    std::string error;
    std::unordered_map<Node *, HWND> widgets;
    std::unordered_map<HWND, Control> controls;
    std::unordered_map<Node *, Surface> surfaces;
    std::unordered_map<Node *, int> gutters;
    std::unordered_map<Node *, std::pair<std::string, std::unique_ptr<Gdiplus::Bitmap>>> images;
    std::unordered_map<COLORREF, HBRUSH> brushes;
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

    ~WinHost() { destroyUi(); }

    void destroyUi() {
        updating = true;
#if defined(NIFE_NEAT_HAVE_WEBVIEW2) && NIFE_NEAT_HAVE_WEBVIEW2
        for (auto &[node, embed] : embeds) {
            (void)node;
            if (embed.controller) embed.controller->Close();
        }
        embeds.clear();
#endif
        if (hwnd) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        widgets.clear();
        controls.clear();
        surfaces.clear();
        images.clear();
        for (auto &[color, brush] : brushes) { (void)color; DeleteObject(brush); }
        brushes.clear();
    }

    HBRUSH brushFor(COLORREF color) {
        auto &brush = brushes[color];
        if (!brush) brush = CreateSolidBrush(color);
        return brush;
    }

    HWND widget(Node *node) const {
        auto it = widgets.find(node);
        return it == widgets.end() ? nullptr : it->second;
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

std::string selectedOption(HWND widget, const Node *node) {
    int index = static_cast<int>(SendMessageW(widget, CB_GETCURSEL, 0, 0));
    for (auto &child : node->children)
        if (child->tag == "option" && index-- == 0) return child->getAttr("value", child->text);
    return {};
}

std::string controlValue(WinHost &host, Node *node, bool &isBool) {
    isBool = node->tag == "checkbox";
    if (isBool) return node->boolAttr("checked", false) ? "true" : "false";
    HWND widget = host.widget(node);
    if (!widget) return node->text;
    if (node->tag == "select") return selectedOption(widget, node);
    if (node->tag == "slider") return std::to_string(static_cast<int>(SendMessageW(widget, TBM_GETPOS, 0, 0)));
    if (node->tag == "input" || node->tag == "textarea") return narrow(windowText(widget));
    return node->text;
}

void emitEvent(WinHost &host, Node *node, const std::string &type) {
    if (!node || host.updating || !allowsEvent(node, type)) return;
    bool isBool = false;
    std::string value = controlValue(host, node, isBool);
    host.messages.push(eventMessage(type, node->id, node->action, node->name, value, value == "true", isBool));
    if (type == "click" && node->action == "close") host.close();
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

HDC measureDc() {
    static HDC dc = CreateCompatibleDC(nullptr);
    return dc;
}

HFONT fontFor(double size, bool bold) {
    static std::map<std::pair<int, bool>, HFONT> fonts;
    const int height = std::max(1, static_cast<int>(std::lround(size)));
    HFONT &font = fonts[{height, bold}];
    if (!font) font = CreateFontW(-height, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    return font ? font : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
}

int measureText(const std::string &text, double size, bool bold) {
    if (text.empty()) return 0;
    std::wstring value = wide(text);
    SIZE extent{};
    SelectObject(measureDc(), fontFor(size, bold));
    GetTextExtentPoint32W(measureDc(), value.c_str(), static_cast<int>(value.size()), &extent);
    return extent.cx + 1;
}

int countLines(const std::string &text, int width, double size, bool bold) {
    if (text.empty()) return 1;
    TEXTMETRICW metrics{};
    RECT used{0, 0, width, 0};
    SelectObject(measureDc(), fontFor(size, bold));
    GetTextMetricsW(measureDc(), &metrics);
    DrawTextW(measureDc(), wide(text).c_str(), -1, &used, DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
    return std::max(1L, used.bottom / std::max(1L, metrics.tmHeight));
}

int lineHeight(const Style &style) {
    TEXTMETRICW metrics{};
    SelectObject(measureDc(), fontFor(style.font_size, style.bold));
    GetTextMetricsW(measureDc(), &metrics);
    return std::max(1L, metrics.tmHeight);
}

COLORREF mix(COLORREF a, COLORREF b, int percent) {
    auto part = [&](int x, int y) { return (x * percent + y * (100 - percent) + 50) / 100; };
    return RGB(part(GetRValue(a), GetRValue(b)), part(GetGValue(a), GetGValue(b)), part(GetBValue(a), GetBValue(b)));
}

COLORREF backdrop(const Node *node) {
    for (node = node->parent; node; node = node->parent)
        if (!node->style.bg.empty())
            return mix(colorRef(node->style.bg, RGB(30, 36, 46)), backdrop(node), node->style.opacity);
    return RGB(21, 25, 32);
}

struct Palette {
    COLORREF behind;
    int alpha;
    explicit Palette(const Node *node)
        : behind(backdrop(node)),
          alpha(node->style.opacity * (node->boolAttr("disabled", false) ? 55 : 100) / 100) {}
    COLORREF operator()(COLORREF color) const { return mix(color, behind, alpha); }
    COLORREF operator()(const std::string &hex, COLORREF fallback) const { return (*this)(colorRef(hex, fallback)); }
    COLORREF fg(const Style &s) const { return (*this)(s.fg, RGB(238, 242, 247)); }
    COLORREF bg(const Style &s) const { return s.bg.empty() ? behind : (*this)(s.bg, RGB(30, 36, 46)); }
    COLORREF accent(const Style &s) const { return (*this)(s.accent, RGB(107, 155, 255)); }
    COLORREF accentFg(const Style &s) const { return (*this)(s.accent_fg, RGB(255, 255, 255)); }
    COLORREF detail(const Style &s) const { return (*this)(s.detail_fg, RGB(165, 178, 194)); }
    COLORREF border(const Style &s) const { return (*this)(s.border_color, RGB(53, 65, 81)); }
};

void fillRect(HDC dc, int x, int y, int w, int h, COLORREF color) {
    if (w <= 0 || h <= 0) return;
    RECT rect{x, y, x + w, y + h};
    SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

Gdiplus::Color gdipColor(COLORREF color) {
    return Gdiplus::Color(255, GetRValue(color), GetGValue(color), GetBValue(color));
}

void addRound(Gdiplus::GraphicsPath &path, float x, float y, float w, float h, float radius) {
    const float d = std::min({radius * 2, w, h});
    if (d <= 0) { path.AddRectangle(Gdiplus::RectF(x, y, w, h)); return; }
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
}

void drawBox(HDC dc, const Rect &r, int radius, const COLORREF *fill, const COLORREF *border, int width) {
    if (r.w <= 0 || r.h <= 0) return;
    if (!border) width = 0;
    width = std::min({width, r.w / 2, r.h / 2});
    if (radius <= 0) {
        if (fill) fillRect(dc, r.x, r.y, r.w, r.h, *fill);
        if (width <= 0) return;
        fillRect(dc, r.x, r.y, r.w, width, *border);
        fillRect(dc, r.x, r.y + r.h - width, r.w, width, *border);
        fillRect(dc, r.x, r.y + width, width, r.h - width * 2, *border);
        fillRect(dc, r.x + r.w - width, r.y + width, width, r.h - width * 2, *border);
        return;
    }
    ensureGdiplus();
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    const float x = static_cast<float>(r.x), y = static_cast<float>(r.y);
    const float w = static_cast<float>(r.w), h = static_cast<float>(r.h);
    const float corner = std::min({static_cast<float>(radius), w / 2, h / 2});
    if (fill) {
        const float inset = width / 2.0f;
        Gdiplus::GraphicsPath path;
        addRound(path, x + inset, y + inset, w - inset * 2, h - inset * 2, corner - inset);
        Gdiplus::SolidBrush brush(gdipColor(*fill));
        graphics.FillPath(&brush, &path);
    }
    if (width > 0) {
        const float inset = static_cast<float>(width);
        Gdiplus::GraphicsPath path(Gdiplus::FillModeAlternate);
        addRound(path, x, y, w, h, corner);
        addRound(path, x + inset, y + inset, w - inset * 2, h - inset * 2, corner - inset);
        Gdiplus::SolidBrush brush(gdipColor(*border));
        graphics.FillPath(&brush, &path);
    }
}

enum class TextFit { Line, Wrap, Top };

void drawText(HDC dc, const std::wstring &text, RECT box, const Style &style, bool bold, COLORREF color,
              int align, TextFit fit) {
    if (text.empty() || box.right <= box.left) return;
    Style metrics = style;
    metrics.bold = bold;
    const int line = lineHeight(metrics);
    const int height = box.bottom - box.top;
    HGDIOBJ oldFont = SelectObject(dc, fontFor(style.font_size, bold));
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    UINT flags = DT_NOPREFIX | (align == 1 ? DT_CENTER : align == 2 ? DT_RIGHT : DT_LEFT);
    if (fit == TextFit::Top || (fit == TextFit::Wrap && height * 4 >= line * 7)) {
        flags |= DT_WORDBREAK | DT_EDITCONTROL;
        RECT used = box;
        DrawTextW(dc, text.c_str(), -1, &used, flags | DT_CALCRECT);
        if (fit == TextFit::Wrap) box.top += std::max(0L, (height - (used.bottom - used.top)) / 2);
    } else {
        flags |= DT_SINGLELINE | DT_END_ELLIPSIS;
        box.top += (height - line) / 2;
        box.bottom = box.top + line;
    }
    DrawTextW(dc, text.c_str(), -1, &box, flags);
    SelectObject(dc, oldFont);
}

template <class Draw> void buffered(HDC dc, const RECT &area, Draw draw) {
    const int w = area.right - area.left, h = area.bottom - area.top;
    if (w <= 0 || h <= 0) return;
    HDC memory = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, w, h);
    HGDIOBJ old = SelectObject(memory, bitmap);
    draw(memory, -area.left, -area.top);
    GdiFlush();
    BitBlt(dc, area.left, area.top, w, h, memory, 0, 0, SRCCOPY);
    SelectObject(memory, old);
    DeleteObject(bitmap);
    DeleteDC(memory);
}

Rect contentBox(const Style &s, const Rect &r) {
    return {r.x + s.padding.l + s.border_width, r.y + s.padding.t + s.border_width,
            std::max(0, r.w - s.padding.l - s.padding.r - s.border_width * 2),
            std::max(0, r.h - s.padding.t - s.padding.b - s.border_width * 2)};
}

RECT toRect(const Rect &r) { return {r.x, r.y, r.x + r.w, r.y + r.h}; }

bool drawImageNode(WinHost &host, HDC dc, Node *node, const Rect &r) {
    const std::string &src = node->src;
    if (src.empty()) return false;
    std::string low = toLower(src);
    if (low.rfind("http://", 0) == 0 || low.rfind("https://", 0) == 0 || low.rfind("data:", 0) == 0)
        return false;
    auto &[key, scaled] = host.images[node];
    const std::string want = std::to_string(r.w) + "x" + std::to_string(r.h) + ":" + src;
    if (key != want) {
        key = want;
        scaled.reset();
        std::wstring path = wide(src);
        if (!path.empty() && path[0] != L'/' && path[0] != L'\\' && !(path.size() > 1 && path[1] == L':')) {
            std::wstring base = wide(host.doc->base_dir);
            if (!base.empty()) path = base + L"\\" + path;
        }
        ensureGdiplus();
        Gdiplus::Bitmap source(path.c_str());
        if (source.GetLastStatus() != Gdiplus::Ok || !source.GetWidth() || !source.GetHeight()) return false;
        const int sw = static_cast<int>(source.GetWidth()), sh = static_cast<int>(source.GetHeight());
        const double scale = std::min(static_cast<double>(r.w) / sw, static_cast<double>(r.h) / sh);
        const int w = std::max(1, static_cast<int>(std::lround(sw * scale)));
        const int h = std::max(1, static_cast<int>(std::lround(sh * scale)));
        scaled = std::make_unique<Gdiplus::Bitmap>(w, h, PixelFormat32bppPARGB);
        Gdiplus::Graphics graphics(scaled.get());
        graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        Gdiplus::ImageAttributes wrap;
        wrap.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
        graphics.DrawImage(&source, Gdiplus::Rect(0, 0, w, h), 0, 0, sw, sh, Gdiplus::UnitPixel, &wrap);
    }
    if (!scaled) return false;
    const int w = static_cast<int>(scaled->GetWidth()), h = static_cast<int>(scaled->GetHeight());
    Gdiplus::Graphics graphics(dc);
    graphics.DrawImage(scaled.get(), r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h);
    return true;
}

std::pair<int, int> rangeOf(const Node *node) {
    const int max = std::max(1, node->intAttr("max", 100));
    return {std::clamp(node->intAttr("value", 0), 0, max), max};
}

void drawNode(WinHost &host, HDC dc, Node *node, const Rect &r) {
    const Style &s = node->style;
    const Palette colors(node);
    const bool input = node->tag == "input" || node->tag == "textarea";
    const COLORREF bg = colors.bg(s);
    const COLORREF border = input && host.focus == node && GetFocus() == host.widget(node) ? colors.accent(s)
                                                                                         : colors.border(s);
    drawBox(dc, r, s.radius, s.bg.empty() ? nullptr : &bg, s.border_color == "transparent" ? nullptr : &border,
            s.border_width);
    if (node->tag == "image" && drawImageNode(host, dc, node, contentBox(s, r))) return;
    if (node->tag == "progress") {
        const auto [value, max] = rangeOf(node);
        const COLORREF track = s.bg.empty() ? mix(colors.fg(s), colors.behind, 15) : bg;
        const COLORREF accent = colors.accent(s);
        const COLORREF fill = node->boolAttr("disabled", false) ? mix(accent, bg, 55) : accent;
        const int inset = s.border_width;
        const Rect bar{r.x + inset, r.y + inset, r.w - inset * 2, r.h - inset * 2};
        if (s.bg.empty()) drawBox(dc, bar, s.radius, &track, nullptr, 0);
        int width = static_cast<int>(static_cast<long long>(bar.w) * value / max);
        if (value > 0 && s.radius > 0) width = std::min(bar.w, std::max(width, std::min(bar.h, s.radius * 2)));
        drawBox(dc, {bar.x, bar.y, width, bar.h}, s.radius, &fill, nullptr, 0);
        return;
    }
    if (node->tag == "text" || node->tag == "label" || node->tag == "heading" || node->tag == "badge" ||
        node->tag == "image")
        drawText(dc, wide(node->tag == "image" ? node->getAttr("alt") : node->text), toRect(contentBox(s, r)), s, s.bold,
                 colors.fg(s), s.text_align, TextFit::Wrap);
}

void drawButton(WinHost &host, HDC dc, Node *node, const Rect &r, bool hover, bool pressed, bool focused) {
    const Style &s = node->style;
    const Palette colors(node);
    fillRect(dc, r.x, r.y, r.w, r.h, colors.behind);
    const COLORREF fill = mix(colors.fg(s), colors.bg(s), pressed ? 16 : hover ? 8 : 0);
    const COLORREF border = colors.border(s);
    const bool filled = !s.bg.empty() || hover || pressed;
    drawBox(dc, r, s.radius, filled ? &fill : nullptr, s.border_color == "transparent" ? nullptr : &border,
            s.border_width);
    if (focused && host.showFocus) {
        const COLORREF ring = colors.accent(s) == colors.bg(s) ? colors.accentFg(s) : colors.accent(s);
        const Rect inner{r.x + 2, r.y + 2, r.w - 4, r.h - 4};
        if (ring == colors.accent(s)) drawBox(dc, r, s.radius, nullptr, &ring, 2);
        else drawBox(dc, inner, std::max(0, s.radius - 2), nullptr, &ring, 1);
    }
    RECT box = toRect(contentBox(s, r));
    const std::string detail = node->getAttr("detail");
    if (!detail.empty()) {
        RECT side = box;
        side.left = std::max(box.left, box.right - measureText(detail, s.font_size, false));
        drawText(dc, wide(detail), side, s, false, colors.detail(s), 2, TextFit::Line);
        box.right = side.left - kDetailGap;
    }
    drawText(dc, wide(node->text), box, s, s.bold, colors.fg(s), s.text_align,
             s.height_set || !detail.empty() ? TextFit::Line : TextFit::Wrap);
}

void drawCheckbox(HDC dc, Node *node, const Rect &r, bool hover) {
    const Style &s = node->style;
    const Palette colors(node);
    fillRect(dc, r.x, r.y, r.w, r.h, colors.behind);
    const COLORREF bg = colors.bg(s), accent = colors.accent(s);
    if (!s.bg.empty()) drawBox(dc, r, s.radius, &bg, nullptr, 0);
    const Rect inner = contentBox(s, r);
    const Rect box{inner.x, r.y + (r.h - kCheckSize) / 2, kCheckSize, kCheckSize};
    const bool checked = node->boolAttr("checked", false);
    const bool plain = s.border_color.empty() || s.border_color == "transparent";
    const COLORREF border = checked || hover ? accent : plain ? colors.detail(s) : colors.border(s);
    drawBox(dc, box, 0, checked ? &accent : nullptr, &border, 1);
    if (checked) {
        ensureGdiplus();
        Gdiplus::Graphics graphics(dc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        Gdiplus::Pen pen(gdipColor(colors.accentFg(s)), 2.0f);
        const float x = static_cast<float>(box.x), y = static_cast<float>(box.y);
        const Gdiplus::PointF tick[] = {{x + 3.5f, y + 8.5f}, {x + 6.5f, y + 11.5f}, {x + 12.5f, y + 5.0f}};
        graphics.DrawLines(&pen, tick, 3);
    }
    const std::string detail = node->getAttr("detail");
    RECT label = toRect(inner);
    label.top = r.y;
    label.bottom = r.y + r.h;
    label.left += kCheckSize + kCheckGap;
    if (!detail.empty()) {
        RECT side = label;
        label.right = std::min<LONG>(label.right, label.left + std::max(node->intAttr("label-width", 0),
                                                                       measureText(node->text, s.font_size, s.bold)));
        side.left = label.right + kDetailGap;
        drawText(dc, wide(detail), side, s, false, colors.detail(s), 0, TextFit::Line);
    }
    drawText(dc, wide(node->text), label, s, s.bold, colors.fg(s), 0, TextFit::Line);
}

void drawSelect(HDC dc, HWND hwnd, Node *node, const Rect &r) {
    const Style &s = node->style;
    const Palette colors(node);
    fillRect(dc, r.x, r.y, r.w, r.h, colors.behind);
    const COLORREF bg = colors.bg(s), border = GetFocus() == hwnd ? colors.accent(s) : colors.border(s);
    drawBox(dc, r, s.radius, &bg, s.border_color == "transparent" ? nullptr : &border, s.border_width);
    Rect inner = contentBox(s, r);
    const int cx = inner.x + inner.w - 5, cy = r.y + r.h / 2;
    for (int i = 0; i < 5; ++i) fillRect(dc, cx - 4 + i, cy - 2 + i, 9 - i * 2, 1, colors.detail(s));
    inner.w -= 16;
    const int index = static_cast<int>(SendMessageW(hwnd, CB_GETCURSEL, 0, 0));
    int current = 0;
    for (auto &child : node->children)
        if (child->tag == "option" && current++ == index)
            drawText(dc, wide(child->text), toRect(inner), s, s.bold, colors.fg(s), 0, TextFit::Line);
}

Surface *surfaceOf(WinHost &host, const Node *node) {
    for (Node *parent = node->parent; parent; parent = parent->parent) {
        if (!parent->style.scroll) continue;
        auto it = host.surfaces.find(parent);
        if (it != host.surfaces.end()) return &it->second;
    }
    return nullptr;
}

Surface *surfaceAt(WinHost &host, HWND hwnd) {
    for (auto &[node, surface] : host.surfaces) {
        (void)node;
        if (surface.hwnd == hwnd) return &surface;
    }
    return nullptr;
}

Rect localRect(const Surface *surface, const Rect &r) {
    if (!surface) return r;
    return {r.x - surface->node->content_x, r.y - surface->node->content_y - surface->offset, r.w, r.h};
}

void invalidateNode(WinHost &host, Node *node) {
    Surface *surface = surfaceOf(host, node);
    RECT rect = toRect(localRect(surface, node->rect));
    InflateRect(&rect, 4, 4);
    InvalidateRect(surface ? surface->hwnd : host.hwnd, &rect, FALSE);
    if (HWND widget = host.widget(node)) InvalidateRect(widget, nullptr, FALSE);
}

RECT thumbRect(const Surface &surface) {
    RECT client;
    GetClientRect(surface.hwnd, &client);
    if (surface.max <= 0) return {};
    const int height = client.bottom;
    const int size = std::min(height, std::max(24, MulDiv(height, height, height + surface.max)));
    const int top = MulDiv(height - size, surface.offset, surface.max);
    return {client.right - kThumb - 1, top, client.right - 1, top + size};
}

void paintSurface(WinHost &host, HWND hwnd) {
    PAINTSTRUCT paint;
    HDC target = BeginPaint(hwnd, &paint);
    Surface *surface = surfaceAt(host, hwnd);
    Node *root = surface ? surface->node : host.doc->root.get();
    buffered(target, paint.rcPaint, [&](HDC dc, int dx, int dy) {
        RECT client;
        GetClientRect(hwnd, &client);
        Palette base(root);
        fillRect(dc, dx, dy, client.right, client.bottom, base.bg(root->style));
        std::function<void(Node *)> walk = [&](Node *node) {
            if (node->style.hidden) return;
            const bool nested = node->style.scroll && node->is_container && node != root;
            if (node != root || !surface) {
                Rect r = localRect(surface, node->rect);
                RECT bounds = toRect(r), hit;
                InflateRect(&bounds, 4, 4);
                r.x += dx;
                r.y += dy;
                if (IntersectRect(&hit, &bounds, &paint.rcPaint) && r.w > 0 && r.h > 0) {
                    if (node->tag == "checkbox") {
                        const COLORREF ring = Palette(node).accent(node->style);
                        if (host.showFocus && host.focus == node && GetFocus() == host.widget(node))
                            drawBox(dc, {r.x - 3, r.y - 3, r.w + 6, r.h + 6}, 0, nullptr, &ring, 1);
                    } else if (node->tag != "button" && node->tag != "select" && node->tag != "slider") {
                        drawNode(host, dc, node, r);
                    }
                }
            }
            if (node->is_container && !nested)
                for (auto &child : node->children) walk(child.get());
        };
        walk(root);
        if (surface && surface->max > 0) {
            const RECT thumb = thumbRect(*surface);
            const COLORREF color = mix(base.detail(root->style), base.bg(root->style), surface->grab >= 0 ? 75 : 45);
            drawBox(dc, {thumb.left + dx, thumb.top + dy, thumb.right - thumb.left, thumb.bottom - thumb.top},
                    root->style.radius > 0 ? kThumb / 2 : 0, &color, nullptr, 0);
        }
    });
    EndPaint(hwnd, &paint);
}

const wchar_t *controlClassFor(const std::string &tag) {
    if (tag == "button" || tag == "checkbox") return L"BUTTON";
    if (tag == "input" || tag == "textarea") return L"EDIT";
    if (tag == "select") return L"COMBOBOX";
    if (tag == "slider") return TRACKBAR_CLASSW;
    return nullptr;
}

LRESULT CALLBACK controlProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

HWND createControl(WinHost &host, Node *node, HWND parent) {
    const std::string &tag = node->tag;
    DWORD style = WS_CHILD | WS_CLIPSIBLINGS;
    std::wstring text;
    if (tag == "button" || tag == "checkbox") {
        style |= BS_OWNERDRAW;
        text = wide(node->text);
    } else if (tag == "input") {
        style |= ES_AUTOHSCROLL;
        if (toLower(node->getAttr("type")) == "password") style |= ES_PASSWORD;
        text = wide(node->getAttr("value"));
    } else if (tag == "textarea") {
        style |= ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | ES_WANTRETURN;
        text = wide(node->text.empty() ? node->getAttr("value") : node->text);
    } else if (tag == "select") {
        style |= CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL;
    } else if (tag == "slider") {
        style |= TBS_HORZ | TBS_NOTICKS;
    }
    if ((tag == "input" || tag == "textarea") && node->boolAttr("readonly", false)) style |= ES_READONLY;
    HWND widget = CreateWindowExW(0, controlClassFor(tag), text.c_str(), style, 0, 0, 1, 1, parent, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
    if (!widget) return nullptr;
    if (tag == "select") {
        int selected = 0, index = 0;
        const std::string want = node->getAttr("value");
        for (auto &child : node->children) {
            if (child->tag != "option") continue;
            SendMessageW(widget, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wide(child->text).c_str()));
            if ((!want.empty() && child->getAttr("value", child->text) == want) || child->boolAttr("selected", false))
                selected = index;
            ++index;
        }
        if (index > 0) SendMessageW(widget, CB_SETCURSEL, selected, 0);
    } else if (tag == "slider") {
        const int min = node->intAttr("min", 0);
        SendMessageW(widget, TBM_SETRANGE, TRUE, MAKELPARAM(min, node->intAttr("max", 100)));
        SendMessageW(widget, TBM_SETPOS, TRUE, node->intAttr("value", 0));
    }
    if (node->boolAttr("disabled", false)) EnableWindow(widget, FALSE);
    host.widgets[node] = widget;
    Control &control = host.controls[widget];
    control.node = node;
    control.empty = text.empty();
    SetWindowLongPtrW(widget, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&host));
    control.proc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(widget, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(controlProc)));
    return widget;
}

void moveWindow(HWND hwnd, HWND parent, const Rect &r, bool show, UINT flags, int drop = 0) {
    if (GetParent(hwnd) != parent) SetParent(hwnd, parent);
    const bool shown = (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_VISIBLE) != 0;
    flags |= SWP_NOZORDER | SWP_NOACTIVATE;
    if (!show) {
        if (shown) SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, flags | SWP_NOMOVE | SWP_NOSIZE | SWP_HIDEWINDOW);
        return;
    }
    RECT now;
    GetWindowRect(hwnd, &now);
    MapWindowPoints(nullptr, parent, reinterpret_cast<POINT *>(&now), 2);
    const int w = std::max(1, r.w), h = std::max(1, r.h);
    if (shown && now.left == r.x && now.top == r.y && now.right - now.left == w && now.bottom - now.top == h) return;
    SetWindowPos(hwnd, nullptr, r.x, r.y, w, h + drop, flags | (shown ? 0 : SWP_SHOWWINDOW));
}

void placeControl(WinHost &host, Node *node, HWND parent, Rect r, bool show, UINT flags) {
    HWND widget = host.widget(node);
    if (!widget) widget = createControl(host, node, parent);
    if (!widget) return;
    const Style &s = node->style;
    const HFONT font = fontFor(s.font_size, s.bold);
    if (reinterpret_cast<HFONT>(SendMessageW(widget, WM_GETFONT, 0, 0)) != font) {
        SendMessageW(widget, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        if (node->tag == "input" || node->tag == "textarea")
            SendMessageW(widget, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    }
    int drop = 0;
    if (node->tag == "input" || node->tag == "textarea") {
        const Rect frame = r;
        r = contentBox(s, r);
        if (node->tag == "input") {
            r.h = std::min(lineHeight(s), std::max(1, frame.h - s.border_width * 2));
            r.y = frame.y + (frame.h - r.h) / 2;
        }
    } else if (node->tag == "select" && show && r.h > 0) {
        const int item = lineHeight(s) + 8;
        SendMessageW(widget, CB_SETITEMHEIGHT, 0, item);
        RECT now;
        GetWindowRect(widget, &now);
        const int closed = now.bottom - now.top;
        if (closed != r.h) {
            const int field = static_cast<int>(SendMessageW(widget, CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0));
            SendMessageW(widget, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), std::max(1, field + r.h - closed));
        }
        drop = item * 8 + 2;
    }
    moveWindow(widget, parent, r, show, flags, drop);
}

void place(WinHost &host, UINT flags) {
    std::function<void(Node *, bool)> walk = [&](Node *node, bool show) {
        show = show && !node->style.hidden;
        Surface *outer = surfaceOf(host, node);
        const HWND parent = outer ? outer->hwnd : host.hwnd;
        const Rect r = localRect(outer, node->rect);
        const bool visible = show && r.w > 0 && r.h > 0;
        if (controlClassFor(node->tag)) {
            placeControl(host, node, parent, r, visible, flags);
#if defined(NIFE_NEAT_HAVE_WEBVIEW2) && NIFE_NEAT_HAVE_WEBVIEW2
        } else if (auto it = host.embeds.find(node); it != host.embeds.end()) {
            moveWindow(it->second.host, parent, r, visible, flags & ~static_cast<UINT>(SWP_NOREDRAW));
            if (it->second.controller) {
                if (visible) it->second.controller->put_Bounds({0, 0, r.w, r.h});
                it->second.controller->put_IsVisible(visible);
                it->second.controller->NotifyParentWindowPositionChanged();
            }
#endif
        } else if (node->is_container && node->style.scroll) {
            Surface &surface = host.surfaces[node];
            if (!surface.hwnd) {
                surface.node = node;
                surface.hwnd = CreateWindowExW(0, L"Nife.Neat.Scroll.1", L"",
                                               WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 1, 1, parent,
                                               nullptr, GetModuleHandleW(nullptr), nullptr);
                SetWindowLongPtrW(surface.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&host));
            }
            Rect view = contentBox(node->style, r);
            view.w += node->style.padding.r;
            if (visible) {
                surface.max = std::max(0, node->scroll_height - node->rect.h);
                surface.offset = std::clamp(surface.offset, 0, surface.max);
            }
            moveWindow(surface.hwnd, parent, view, visible && view.w > 0 && view.h > 0, flags);
        } else if (auto stale = host.surfaces.find(node); stale != host.surfaces.end()) {
            ShowWindow(stale->second.hwnd, SW_HIDE);
        }
        if (node->is_container)
            for (auto &child : node->children) walk(child.get(), show);
    };
    walk(host.doc->root.get(), true);
}

void layout(WinHost &host) {
    for (auto &[node, padding] : host.gutters) node->style.padding.r = padding;
    host.gutters.clear();
    bool again = true;
    std::function<void(Node *)> reserve = [&](Node *node) {
        if (node->style.hidden) return;
        int &padding = node->style.padding.r;
        if (node->is_container && node->style.scroll && node->scroll_height > node->rect.h && padding < kGutter) {
            host.gutters[node] = padding;
            padding = kGutter;
            again = true;
        }
        for (auto &child : node->children) reserve(child.get());
    };
    while (again) {
        again = false;
        layoutDocument(*host.doc, host.width, host.height);
        reserve(host.doc->root.get());
    }
}

void flush(WinHost &host) {
    if (host.flushing || !host.hwnd) return;
    host.flushing = true;
    while (host.dirtyStyle || host.dirtyLayout) {
        const bool restyled = host.dirtyStyle;
        if (restyled) {
            applyStyles(*host.doc);
            host.gutters.clear();
        }
        host.dirtyStyle = host.dirtyLayout = false;
        layout(host);
        place(host, SWP_NOREDRAW);
        RedrawWindow(host.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | (restyled ? RDW_ERASE : 0));
#if defined(NIFE_NEAT_HAVE_WEBVIEW2) && NIFE_NEAT_HAVE_WEBVIEW2
        std::vector<Node *> pending;
        std::function<void(Node *)> collect = [&](Node *node) {
            if (node->style.hidden) return;
            if (node->tag == "webview" && !host.embeds.count(node)) pending.push_back(node);
            for (auto &child : node->children) collect(child.get());
        };
        collect(host.doc->root.get());
        for (Node *node : pending) {
            Surface *surface = surfaceOf(host, node);
            const Rect r = localRect(surface, node->rect);
            startEmbed(host, node, surface ? surface->hwnd : host.hwnd, r.x, r.y, r.w, r.h);
        }
        if (!pending.empty()) place(host, 0);
#endif
    }
    host.flushing = false;
    HWND focused = GetFocus();
    if (GetActiveWindow() == host.hwnd && (!focused || !IsWindowEnabled(focused) || !IsWindowVisible(focused)))
        SetFocus(host.hwnd);
}

bool scrollTo(WinHost &host, Surface &surface, int offset) {
    offset = std::clamp(offset, 0, surface.max);
    const int delta = surface.offset - offset;
    if (!delta) return false;
    surface.offset = offset;
    RECT client;
    GetClientRect(surface.hwnd, &client);
    RECT gutter = client;
    client.right -= kGutter;
    gutter.left = client.right;
    ScrollWindowEx(surface.hwnd, 0, delta, &client, &client, nullptr, nullptr, SW_SCROLLCHILDREN | SW_INVALIDATE);
    place(host, 0);
    InvalidateRect(surface.hwnd, &gutter, FALSE);
    RedrawWindow(surface.hwnd, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    return true;
}

void reveal(WinHost &host, Node *node) {
    int top = node->rect.y - 4;
    const int height = node->rect.h + 8;
    for (Surface *surface = surfaceOf(host, node); surface; surface = surfaceOf(host, surface->node)) {
        RECT client;
        GetClientRect(surface->hwnd, &client);
        const int local = top - surface->node->content_y;
        int offset = surface->offset;
        if (local + height > offset + client.bottom) offset = local + height - client.bottom;
        if (local < offset) offset = local;
        scrollTo(host, *surface, offset);
        top -= surface->offset;
    }
}

bool wheel(WinHost &host, HWND target, WPARAM wParam, LPARAM lParam) {
    const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    HWND hit = WindowFromPoint(point);
    auto control = host.controls.find(target);
    if (control != host.controls.end()) {
        if (control->second.node->tag == "textarea" && hit == target) return false;
        if (control->second.node->tag == "select" && SendMessageW(target, CB_GETDROPPEDSTATE, 0, 0)) return false;
    }
    Surface *surface = nullptr;
    for (HWND at = hit; at && at != host.hwnd && !surface; at = GetParent(at)) surface = surfaceAt(host, at);
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    const int step = 20 * static_cast<int>(std::clamp(lines, 1u, 20u));
    host.wheelRest += GET_WHEEL_DELTA_WPARAM(wParam);
    const int pixels = host.wheelRest * step / WHEEL_DELTA;
    host.wheelRest -= pixels * WHEEL_DELTA / step;
    for (; surface; surface = surfaceOf(host, surface->node))
        if (scrollTo(host, *surface, surface->offset - pixels)) break;
    return true;
}

bool focusNext(WinHost &host, const MSG &message) {
    if (message.message != WM_KEYDOWN || message.wParam != VK_TAB || GetKeyState(VK_CONTROL) < 0) return false;
    if (message.hwnd != host.hwnd && !host.controls.count(message.hwnd) && !surfaceAt(host, message.hwnd)) return false;
    std::vector<Node *> order;
    std::function<void(Node *)> collect = [&](Node *node) {
        if (host.widget(node)) order.push_back(node);
        for (auto &child : node->children) collect(child.get());
    };
    collect(host.doc->root.get());
    const int count = static_cast<int>(order.size());
    const int step = GetKeyState(VK_SHIFT) < 0 ? -1 : 1;
    auto current = std::find(order.begin(), order.end(), host.focus);
    int index = current != order.end() ? static_cast<int>(current - order.begin()) : step > 0 ? -1 : count;
    for (int i = 0; i < count; ++i) {
        index = (index + step + count) % count;
        HWND widget = host.widget(order[static_cast<std::size_t>(index)]);
        if (!IsWindowEnabled(widget) || !IsWindowVisible(widget)) continue;
        host.showFocus = true;
        SetFocus(widget);
        if (order[static_cast<std::size_t>(index)]->tag == "input") SendMessageW(widget, EM_SETSEL, 0, -1);
        break;
    }
    return true;
}

LRESULT CALLBACK controlProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto *host = reinterpret_cast<WinHost *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    auto it = host ? host->controls.find(hwnd) : decltype(host->controls.end()){};
    if (!host || it == host->controls.end()) return DefWindowProcW(hwnd, message, wParam, lParam);
    Control &control = it->second;
    Node *node = control.node;
    const bool button = node->tag == "button" || node->tag == "checkbox";
    const bool edit = node->tag == "input" || node->tag == "textarea";
    switch (message) {
    case WM_ERASEBKGND:
        if (button || node->tag == "select") return 1;
        break;
    case WM_PAINT: {
        const bool disabled = node->boolAttr("disabled", false);
        const bool blank = edit && GetWindowTextLengthW(hwnd) == 0;
        if (node->tag != "select" && !(edit && (disabled || blank))) break;
        PAINTSTRUCT paint;
        HDC target = BeginPaint(hwnd, &paint);
        RECT client;
        GetClientRect(hwnd, &client);
        buffered(target, client, [&](HDC dc, int, int) {
            if (!edit) { drawSelect(dc, hwnd, node, {0, 0, client.right, client.bottom}); return; }
            const Palette colors(node);
            const Style &s = node->style;
            fillRect(dc, 0, 0, client.right, client.bottom, colors.bg(s));
            std::wstring text = blank ? wide(node->placeholder) : windowText(hwnd);
            if (!blank && (GetWindowLongPtrW(hwnd, GWL_STYLE) & ES_PASSWORD)) text.assign(text.size(), L'\u25CF');
            RECT box = client;
            if (node->tag == "textarea")
                box.top -= static_cast<int>(SendMessageW(hwnd, EM_GETFIRSTVISIBLELINE, 0, 0)) * lineHeight(s);
            drawText(dc, text, box, s, s.bold, blank ? colors.detail(s) : colors.fg(s), 0,
                     node->tag == "input" ? TextFit::Line : TextFit::Top);
        });
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (button && !control.hover) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            control.hover = TrackMouseEvent(&track) != FALSE;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (button) {
            control.hover = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONDOWN:
        host->showFocus = false;
        invalidateNode(*host, node);
        if (button) message = WM_LBUTTONDOWN;
        break;
    case WM_MOUSEWHEEL:
        if (wheel(*host, hwnd, wParam, lParam)) return 0;
        break;
    case WM_SETFOCUS: {
        host->focus = node;
        const LRESULT result = CallWindowProcW(control.proc, hwnd, message, wParam, lParam);
        invalidateNode(*host, node);
        if (host->showFocus) reveal(*host, node);
        return result;
    }
    case WM_KILLFOCUS:
        invalidateNode(*host, node);
        break;
    case WM_KEYDOWN:
        if (node->tag == "button" && wParam == VK_RETURN) {
            if (!(lParam & (1 << 30))) emitEvent(*host, node, "click");
            return 0;
        }
        if (button && (wParam == VK_PRIOR || wParam == VK_NEXT)) {
            if (Surface *surface = surfaceOf(*host, node)) {
                RECT client;
                GetClientRect(surface->hwnd, &client);
                scrollTo(*host, *surface, surface->offset + (wParam == VK_NEXT ? 1 : -1) * client.bottom * 9 / 10);
            }
            return 0;
        }
        break;
    case WM_CHAR:
        if (node->tag == "input" && (wParam == VK_RETURN || wParam == VK_ESCAPE)) return 0;
        break;
    case WM_CTLCOLORLISTBOX: {
        const Palette colors(node);
        SetBkColor(reinterpret_cast<HDC>(wParam), colors.bg(node->style));
        return reinterpret_cast<LRESULT>(host->brushFor(colors.bg(node->style)));
    }
    case BM_GETCHECK:
        if (node->tag == "checkbox") return node->boolAttr("checked", false) ? BST_CHECKED : BST_UNCHECKED;
        break;
    default:
        break;
    }
    return CallWindowProcW(control.proc, hwnd, message, wParam, lParam);
}

void drawItem(WinHost &host, const DRAWITEMSTRUCT &item, const Control &control) {
    Node *node = control.node;
    if (node->tag == "select") {
        if (item.itemState & ODS_COMBOBOXEDIT) { InvalidateRect(item.hwndItem, nullptr, FALSE); return; }
        const Style &s = node->style;
        const Palette colors(node);
        const bool selected = (item.itemState & ODS_SELECTED) != 0;
        int current = 0;
        buffered(item.hDC, item.rcItem, [&](HDC dc, int dx, int dy) {
            RECT box = item.rcItem;
            OffsetRect(&box, dx, dy);
            fillRect(dc, 0, 0, box.right, box.bottom, selected ? colors.accent(s) : colors.bg(s));
            box.left += 8;
            for (auto &child : node->children)
                if (child->tag == "option" && current++ == static_cast<int>(item.itemID))
                    drawText(dc, wide(child->text), box, s, s.bold, selected ? colors.accentFg(s) : colors.fg(s), 0,
                             TextFit::Line);
        });
        return;
    }
    RECT client;
    GetClientRect(item.hwndItem, &client);
    buffered(item.hDC, client, [&](HDC dc, int, int) {
        const Rect r{0, 0, client.right, client.bottom};
        if (node->tag == "checkbox") drawCheckbox(dc, node, r, control.hover);
        else drawButton(host, dc, node, r, control.hover, (item.itemState & ODS_SELECTED) != 0,
                        GetFocus() == item.hwndItem);
    });
}

LRESULT drawSlider(const NMCUSTOMDRAW &draw, Node *node) {
    const Style &s = node->style;
    const Palette colors(node);
    const COLORREF accent = colors.accent(s);
    if (draw.dwDrawStage == CDDS_PREPAINT) {
        RECT client;
        GetClientRect(draw.hdr.hwndFrom, &client);
        fillRect(draw.hdc, 0, 0, client.right, client.bottom, colors.bg(s));
        return CDRF_NOTIFYITEMDRAW;
    }
    if (draw.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
    if (draw.dwItemSpec == TBCD_CHANNEL) {
        RECT channel, thumb;
        SendMessageW(draw.hdr.hwndFrom, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&channel));
        SendMessageW(draw.hdr.hwndFrom, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumb));
        const int y = (thumb.top + thumb.bottom) / 2 - 2;
        fillRect(draw.hdc, channel.left, y, channel.right - channel.left, 4, mix(colors.fg(s), colors.bg(s), 18));
        fillRect(draw.hdc, channel.left, y, thumb.left - channel.left, 4, accent);
    } else if (draw.dwItemSpec == TBCD_THUMB) {
        const RECT &t = draw.rc;
        drawBox(draw.hdc, {t.left, t.top, t.right - t.left, t.bottom - t.top}, 3, &accent, nullptr, 0);
    }
    return CDRF_SKIPDEFAULT;
}

Node *inputAt(WinHost &host, HWND hwnd, POINT point) {
    Surface *surface = surfaceAt(host, hwnd);
    for (auto &[node, widget] : host.widgets) {
        if ((node->tag != "input" && node->tag != "textarea") || GetParent(widget) != hwnd ||
            !IsWindowVisible(widget) || !IsWindowEnabled(widget)) continue;
        const RECT frame = toRect(localRect(surface, node->rect));
        if (PtInRect(&frame, point)) return node;
    }
    return nullptr;
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto *host = reinterpret_cast<WinHost *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!host) return DefWindowProcW(hwnd, message, wParam, lParam);
    const bool main = hwnd == host->hwnd;
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paintSurface(*host, hwnd);
        return 0;
    case WM_DRAWITEM: {
        const auto &item = *reinterpret_cast<DRAWITEMSTRUCT *>(lParam);
        auto it = host->controls.find(item.hwndItem);
        if (it == host->controls.end()) break;
        drawItem(*host, item, it->second);
        return TRUE;
    }
    case WM_NOTIFY: {
        const auto &header = *reinterpret_cast<NMHDR *>(lParam);
        auto it = host->controls.find(header.hwndFrom);
        if (it == host->controls.end() || it->second.node->tag != "slider" || header.code != NM_CUSTOMDRAW) break;
        return drawSlider(*reinterpret_cast<NMCUSTOMDRAW *>(lParam), it->second.node);
    }
    case WM_COMMAND: {
        HWND widget = reinterpret_cast<HWND>(lParam);
        auto it = host->controls.find(widget);
        if (it == host->controls.end()) break;
        Node *node = it->second.node;
        const int code = HIWORD(wParam);
        if (node->tag == "button" && code == BN_CLICKED) emitEvent(*host, node, "click");
        else if (node->tag == "checkbox" && code == BN_CLICKED) {
            node->setAttr("checked", node->boolAttr("checked", false) ? "false" : "true");
            InvalidateRect(widget, nullptr, FALSE);
            emitEvent(*host, node, "change");
        } else if ((node->tag == "input" || node->tag == "textarea") && code == EN_CHANGE) {
            const bool empty = GetWindowTextLengthW(widget) == 0;
            if (empty != it->second.empty) InvalidateRect(widget, nullptr, TRUE);
            it->second.empty = empty;
            if (!host->updating) {
                node->setAttr("value", narrow(windowText(widget)));
                emitEvent(*host, node, "input");
                emitEvent(*host, node, "change");
            }
        } else if (node->tag == "select" && code == CBN_SELCHANGE) {
            node->setAttr("value", selectedOption(widget, node));
            InvalidateRect(widget, nullptr, FALSE);
            emitEvent(*host, node, "change");
        }
        break;
    }
    case WM_HSCROLL: {
        HWND widget = reinterpret_cast<HWND>(lParam);
        auto it = host->controls.find(widget);
        if (it == host->controls.end() || it->second.node->tag != "slider" || host->updating) break;
        Node *node = it->second.node;
        node->setAttr("value", std::to_string(static_cast<int>(SendMessageW(widget, TBM_GETPOS, 0, 0))));
        emitEvent(*host, node, "input");
        emitEvent(*host, node, "change");
        break;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        auto it = host->controls.find(reinterpret_cast<HWND>(lParam));
        if (it == host->controls.end()) break;
        const Palette colors(it->second.node);
        const COLORREF bg = colors.bg(it->second.node->style);
        SetTextColor(reinterpret_cast<HDC>(wParam), colors.fg(it->second.node->style));
        SetBkColor(reinterpret_cast<HDC>(wParam), bg);
        return reinterpret_cast<LRESULT>(host->brushFor(bg));
    }
    case WM_SETCURSOR: {
        POINT point;
        GetCursorPos(&point);
        ScreenToClient(hwnd, &point);
        if (LOWORD(lParam) != HTCLIENT || reinterpret_cast<HWND>(wParam) != hwnd || !inputAt(*host, hwnd, point)) break;
        SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
        return TRUE;
    }
    case WM_LBUTTONDOWN: {
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        host->showFocus = false;
        if (Surface *surface = surfaceAt(*host, hwnd); surface && surface->max > 0) {
            RECT client;
            GetClientRect(hwnd, &client);
            const RECT thumb = thumbRect(*surface);
            if (point.x >= client.right - kGutter) {
                if (point.y >= thumb.top && point.y < thumb.bottom) {
                    surface->grab = point.y - thumb.top;
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, &thumb, FALSE);
                } else {
                    scrollTo(*host, *surface,
                             surface->offset + (point.y < thumb.top ? -1 : 1) * client.bottom * 9 / 10);
                }
                return 0;
            }
        }
        if (Node *node = inputAt(*host, hwnd, point)) {
            SetFocus(host->widget(node));
        } else {
            host->focus = nullptr;
            SetFocus(host->hwnd);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        Surface *surface = surfaceAt(*host, hwnd);
        if (!surface || surface->grab < 0) break;
        RECT client;
        GetClientRect(hwnd, &client);
        const RECT thumb = thumbRect(*surface);
        const int travel = client.bottom - (thumb.bottom - thumb.top);
        if (travel > 0) scrollTo(*host, *surface, MulDiv(GET_Y_LPARAM(lParam) - surface->grab, surface->max, travel));
        return 0;
    }
    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        if (Surface *surface = surfaceAt(*host, hwnd)) {
            surface->grab = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEWHEEL:
        wheel(*host, hwnd, wParam, lParam);
        return 0;
    case WM_SETFOCUS: {
        HWND widget = main && host->focus ? host->widget(host->focus) : nullptr;
        if (!main) SetFocus(host->hwnd);
        else if (widget && IsWindowEnabled(widget) && IsWindowVisible(widget)) SetFocus(widget);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        const Style &s = host->doc->root->style;
        if (!main || (s.min_w <= 0 && s.min_h <= 0)) break;
        RECT rect{0, 0, s.min_w, s.min_h};
        AdjustWindowRectEx(&rect, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)), FALSE, 0);
        auto &track = reinterpret_cast<MINMAXINFO *>(lParam)->ptMinTrackSize;
        if (s.min_w > 0) track.x = std::max(track.x, rect.right - rect.left);
        if (s.min_h > 0) track.y = std::max(track.y, rect.bottom - rect.top);
        return 0;
    }
    case WM_SIZE: {
        const int width = LOWORD(lParam), height = HIWORD(lParam);
        if (main && width > 0 && height > 0 && (width != host->width || height != host->height)) {
            host->width = width;
            host->height = height;
            host->dirtyLayout = true;
            flush(*host);
            RedrawWindow(hwnd, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
        }
        return 0;
    }
    case WM_CLOSE:
        if (main) host->close();
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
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
        host.dirtyStyle = true;
        ++host.rebuilds;
        return;
    }
    Node *node = findById(*host.doc, command.id);
    if (!node) return;
    HWND widget = host.widget(node);
    bool previous = host.updating;
    host.updating = true;
    if (command.kind == "update") {
        if (command.has_text) {
            node->text = command.text;
            if (widget && (node->tag == "button" || node->tag == "checkbox"))
                SetWindowTextW(widget, wide(node->text).c_str());
        }
        if (command.has_detail) node->setAttr("detail", command.detail);
        host.dirtyLayout = host.dirtyLayout || command.has_text || command.has_detail;
    } else if (command.kind == "value") {
        if (command.has_value) node->setAttr("value", command.value);
        if (command.has_checked) node->setAttr("checked", command.checked ? "true" : "false");
        if (command.has_disabled) node->setAttr("disabled", command.disabled ? "true" : "false");
        if (widget && command.has_value) {
            if (node->tag == "input" || node->tag == "textarea") {
                const std::wstring value = wide(command.value);
                if (windowText(widget) != value) {
                    SetWindowTextW(widget, value.c_str());
                    if (GetFocus() == widget) SendMessageW(widget, EM_SETSEL, value.size(), static_cast<LPARAM>(value.size()));
                }
            } else if (node->tag == "select") {
                int index = 0, selected = -1;
                for (auto &child : node->children) {
                    if (child->tag != "option") continue;
                    if (child->getAttr("value", child->text) == command.value) selected = index;
                    ++index;
                }
                if (selected >= 0) SendMessageW(widget, CB_SETCURSEL, selected, 0);
            } else if (node->tag == "slider") {
                try { SendMessageW(widget, TBM_SETPOS, TRUE, std::stoi(command.value)); } catch (...) {}
            }
        }
        if (widget && command.has_disabled) EnableWindow(widget, !command.disabled);
        invalidateNode(host, node);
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
        setTextMeasure(measureText, countLines);

        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        WNDCLASSW cls{};
        cls.lpfnWndProc = windowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.lpszClassName = L"Nife.Neat.Native.1";
        RegisterClassW(&cls);
        const wchar_t *mainClass = cls.lpszClassName;
        cls.lpszClassName = L"Nife.Neat.Scroll.1";
        RegisterClassW(&cls);
        RECT desired{0, 0, width, height};
        AdjustWindowRectEx(&desired, WS_OVERLAPPEDWINDOW, FALSE, 0);
        host->hwnd = CreateWindowExW(0, mainClass, wide(title).c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                     CW_USEDEFAULT, CW_USEDEFAULT, desired.right - desired.left,
                                     desired.bottom - desired.top, nullptr, nullptr, cls.hInstance, nullptr);
        if (!host->hwnd) throw std::runtime_error("Cannot create native Neat window");
        SetWindowLongPtrW(host->hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(host.get()));
        RECT client;
        GetClientRect(host->hwnd, &client);
        if (client.right > 0 && client.bottom > 0) {
            host->width = client.right;
            host->height = client.bottom;
        }
        flush(*host);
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
    flush(*host);
    for (;;) {
        if (!host->events.empty() || !host->messages.empty()) return 1;
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) return NEATUI_ERROR_INTERNAL;
            if (focusNext(*host, message)) continue;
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
}

} // extern "C"
