#include "nifeweb.h"
#include "nifeweb_pack.h"
#include "webview2_com.h"
#include <shlobj.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <unordered_map>

namespace {
using namespace nifeweb;
using Clock = std::chrono::steady_clock;
constexpr size_t queueBytes = 2 * 1024 * 1024;
constexpr wchar_t bridge[] = LR"JS(
if (window === window.top && location.protocol === "nife:" && location.host === "app") {
    const post = value => {
        const text = String(value);
        if (text.length && text.length <= 65536 && !text.includes("\0"))
            window.chrome.webview.postMessage(text);
    };
    window.nife = {
        send(value) { post(value); },
        window: {
            minimize() { post("__nife_window:minimize"); },
            maximize() { post("__nife_window:maximize"); },
            toggleMaximize() { post("__nife_window:toggleMaximize"); },
            restore() { post("__nife_window:restore"); },
            close() { post("__nife_window:close"); },
            drag() { post("__nife_window:drag"); },
            resize(edge) {
                if (typeof edge !== "number" || edge !== Math.floor(edge) || edge < 0 || edge > 7)
                    return;
                post("__nife_window:resize:" + edge);
            }
        }
    };
}
)JS";
constexpr wchar_t headersBase[] =
    L"Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
    L"Content-Security-Policy: default-src 'self'; script-src 'self'; style-src 'self'; "
    L"img-src 'self' data:; connect-src 'none'; object-src 'none'; frame-src 'none'; "
    L"base-uri 'none'; form-action 'none'; worker-src 'none'\r\nContent-Type: ";
constexpr wchar_t headersFrames[] =
    L"Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
    L"Content-Security-Policy: default-src 'self'; script-src 'self'; style-src 'self'; "
    L"img-src 'self' data:; connect-src 'none'; object-src 'none'; frame-src 'self' https: http:; "
    L"base-uri 'none'; form-action 'none'; worker-src 'none'\r\nContent-Type: ";

void check(HRESULT hr) {
    if (FAILED(hr))
        throw std::runtime_error("WebView2 HRESULT " + std::to_string(hr));
}

struct Text {
    LPWSTR value = nullptr;
    ~Text() { CoTaskMemFree(value); }
    std::string utf8() const {
        if (!value || wcsnlen(value, NIFEWEB_MESSAGE_MAX_SIZE + 1) > NIFEWEB_MESSAGE_MAX_SIZE)
            return {};
        int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, nullptr, 0,
                                       nullptr, nullptr);
        if (size <= 1 || size > int(NIFEWEB_MESSAGE_MAX_SIZE) + 1)
            return {};
        std::string text(size, '\0');
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, text.data(), size,
                                 nullptr, nullptr))
            return {};
        text.pop_back();
        return text;
    }
};

std::wstring wide(std::string_view text) {
    if (text.empty())
        return {};
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                   int(text.size()), nullptr, 0);
    if (!size)
        throw std::runtime_error("Invalid UTF-8");
    std::wstring out(size, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()),
                        out.data(), size);
    return out;
}

int writeText(std::string_view text, char *out, int capacity) {
    if (!out || capacity < 0)
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    if (capacity > 0)
        out[0] = 0;
    if (text.size() >= size_t(capacity))
        return NIFEWEB_ERROR_BUFFER_TOO_SMALL;
    if (!text.empty())
        std::memcpy(out, text.data(), text.size());
    out[text.size()] = 0;
    return int(text.size());
}

template <class Ready> int pump(int timeout, Ready ready) {
    auto deadline = GetTickCount64() + timeout;
    for (;;) {
        if (ready())
            return 1;
        MSG msg;
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                PostQuitMessage(int(msg.wParam));
                return NIFEWEB_ERROR_INTERNAL;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (ready())
                return 1;
        }
        auto now = GetTickCount64();
        if (now >= deadline)
            return 0;
        if (MsgWaitForMultipleObjectsEx(0, nullptr, DWORD(deadline - now), QS_ALLINPUT,
                                        MWMO_INPUTAVAILABLE) == WAIT_FAILED)
            return NIFEWEB_ERROR_INTERNAL;
    }
}

template <class Interface, class Handler, class Start>
ComPtr<Interface> awaitResult(Start start) {
    struct Result {
        bool done = false;
        HRESULT hr = E_FAIL;
        ComPtr<Interface> value;
    };
    auto result = std::make_shared<Result>();
    auto handler = callback<Handler>([result](HRESULT hr, auto value) {
        result->hr = hr;
        if constexpr (!std::is_same_v<Interface, IUnknown>)
            result->value = value;
        result->done = true;
    });
    check(start(handler.Get()));
    if (pump(30000, [&] { return result->done; }) != 1)
        throw std::runtime_error("WebView2 startup interrupted or timed out");
    check(result->hr);
    if constexpr (!std::is_same_v<Interface, IUnknown>) {
        if (!result->value)
            throw std::runtime_error("WebView2 unavailable");
    }
    return result->value;
}

HMODULE module() {
    HMODULE dll = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            bridge, &dll))
        throw std::runtime_error("Cannot locate nifeweb.dll");
    return dll;
}

auto loader() {
    static auto create = [] {
        std::wstring path(32768, 0);
        DWORD length = GetModuleFileNameW(module(), path.data(), DWORD(path.size()));
        if (!length || length >= path.size())
            throw std::runtime_error("Cannot resolve nifeweb.dll");
        path.resize(length);
        path.resize(path.rfind(L'\\') + 1);
        path += L"WebView2Loader.dll";
        HMODULE dll =
            LoadLibraryExW(path.c_str(), nullptr,
                           LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto proc =
            dll ? GetProcAddress(dll, "CreateCoreWebView2EnvironmentWithOptions") : nullptr;
        if (!proc)
            throw std::runtime_error(
                "WebView2Loader.dll missing or invalid beside nifeweb.dll");
        return reinterpret_cast<decltype(&CreateCoreWebView2EnvironmentWithOptions)>(
            reinterpret_cast<void *>(proc));
    }();
    return create;
}

struct Apartment {
    Apartment() { check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)); }
    ~Apartment() { CoUninitialize(); }
};

struct Host : std::enable_shared_from_this<Host> {
    Apartment apartment;
    Clock::time_point created = Clock::now();
    std::vector<uint8_t> bytes;
    PackView pack;
    HWND window = nullptr;
    ComPtr<ICoreWebView2Environment> environment;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> view;
    bool closed = false, loaded = false, loading = false, allowRemoteFrames = false;
    bool decorations = true;
    UINT64 navigation = 0;
    std::string path, error;
    std::deque<std::string> events, messages;
    size_t incoming = 0, outgoing = 0, sends = 0;
    uint64_t queued = 0, dropped = 0, requests = 0, served = 0, rejects = 0, copies = 0;
    uint64_t opened = 0, started = 0, finished = 0;

    ~Host() {
        if (controller)
            controller->Close();
        if (window) {
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            DestroyWindow(window);
        }
    }

    uint64_t elapsed() const {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - created)
            .count();
    }

    void event(uint16_t kind, std::string_view payload = {}) {
        if (events.size() == 64) {
            ++dropped;
            if (kind != NIFEWEB_EVENT_CLOSE_REQUESTED)
                return;
            events.pop_back();
        }
        std::string frame(NIFEWEB_EVENT_HEADER_SIZE, 0);
        if (kind == NIFEWEB_EVENT_LOAD_FAILED) {
            int32_t code = NIFEWEB_ERROR_INTERNAL;
            frame.append(reinterpret_cast<char *>(&code), sizeof(code));
        }
        frame.append(payload.substr(0, NIFEWEB_EVENT_MAX_SIZE - frame.size()));
        uint32_t size = uint32_t(frame.size());
        std::memcpy(frame.data(), &size, sizeof(size));
        std::memcpy(frame.data() + 4, &kind, sizeof(kind));
        events.push_back(std::move(frame));
        ++queued;
    }

    void close() {
        if (closed)
            return;
        closed = true;
        loaded = false;
        ShowWindow(window, SW_HIDE);
        event(NIFEWEB_EVENT_CLOSE_REQUESTED);
    }

    void resize() {
        RECT bounds{};
        if (controller && GetClientRect(window, &bounds))
            controller->put_Bounds(bounds);
    }

    void setDecorations(int value) {
        decorations = value != 0;
        LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
        if (decorations)
            style |= WS_OVERLAPPEDWINDOW;
        else
            style = (style & ~WS_CAPTION) | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
        SetWindowLongPtrW(window, GWL_STYLE, style);
        SetWindowPos(window, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        resize();
    }

    void minimize() {
        if (window)
            ShowWindow(window, SW_MINIMIZE);
    }

    void toggleMaximize() {
        if (window)
            ShowWindow(window, IsZoomed(window) ? SW_RESTORE : SW_MAXIMIZE);
    }

    void maximize() {
        if (window)
            ShowWindow(window, SW_MAXIMIZE);
    }

    void restore() {
        if (window)
            ShowWindow(window, SW_RESTORE);
    }

    void beginMove() {
        if (!window)
            return;
        ReleaseCapture();
        SendMessageW(window, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    }

    void beginResize(int edge) {
        if (!window)
            return;
        int hit = 0;
        switch (edge) {
        case 0: hit = HTLEFT; break;
        case 1: hit = HTRIGHT; break;
        case 2: hit = HTTOP; break;
        case 3: hit = HTBOTTOM; break;
        case 4: hit = HTTOPLEFT; break;
        case 5: hit = HTTOPRIGHT; break;
        case 6: hit = HTBOTTOMLEFT; break;
        case 7: hit = HTBOTTOMRIGHT; break;
        default: return;
        }
        ReleaseCapture();
        POINT point{};
        GetCursorPos(&point);
        SendMessageW(window, WM_NCLBUTTONDOWN, WPARAM(hit),
                     MAKELPARAM(point.x, point.y));
    }

    void windowMessage(std::string_view action) {
        if (closed)
            return;
        try {
            if (action == "minimize")
                minimize();
            else if (action == "maximize")
                maximize();
            else if (action == "toggleMaximize")
                toggleMaximize();
            else if (action == "restore")
                restore();
            else if (action == "close")
                close();
            else if (action == "drag")
                beginMove();
            else if (action.size() == 8 && action.rfind("resize:", 0) == 0 &&
                     action[7] >= '0' && action[7] <= '7')
                beginResize(action[7] - '0');
        } catch (...) {
        }
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
        auto *host = reinterpret_cast<Host *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (host) {
            if (msg == WM_NCCALCSIZE && w && !host->decorations)
                return 0;
            if (msg == WM_SIZE)
                host->resize();
            if (msg == WM_MOVE && host->controller)
                host->controller->NotifyParentWindowPositionChanged();
            if (msg == WM_CLOSE) {
                try {
                    host->close();
                } catch (...) {
                }
                return 0;
            }
        }
        return DefWindowProcW(hwnd, msg, w, l);
    }

    void openPack(const wchar_t *file) {
        HANDLE handle =
            CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            throw PackError("Cannot open pack");
        struct Guard {
            HANDLE file;
            ~Guard() { CloseHandle(file); }
        } guard{handle};
        BY_HANDLE_FILE_INFORMATION info{};
        if (GetFileType(handle) != FILE_TYPE_DISK ||
            !GetFileInformationByHandle(handle, &info) ||
            (info.dwFileAttributes &
             (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            info.nFileSizeHigh || info.nFileSizeLow > kPackMaxFileSize)
            throw PackError("Invalid pack file or size");
        bytes.resize(info.nFileSizeLow);
        DWORD read = 0;
        if (!ReadFile(handle, bytes.data(), info.nFileSizeLow, &read, nullptr) ||
            read != bytes.size())
            throw PackError("Cannot read pack");
        pack = parsePack(bytes);
        allowRemoteFrames = pack.find("neat-frames.json") != nullptr;
        opened = elapsed();
    }

    const PackEntry *asset(const Text &uri) const {
        constexpr std::string_view prefix = "nife://app/";
        auto url = uri.utf8();
        if (!url.starts_with(prefix))
            return nullptr;
        auto name = std::string_view(url).substr(prefix.size());
        return isValidAssetPath(name) ? pack.find(name) : nullptr;
    }

    void respond(ICoreWebView2WebResourceRequestedEventArgs *args) {
        ++requests;
        ComPtr<ICoreWebView2WebResourceRequest> request;
        check(args->get_Request(&request));
        Text uri, method;
        check(request->get_Uri(&uri.value));
        check(request->get_Method(&method.value));
        const std::string url = uri.utf8();
        auto entry = asset(uri);
        if (!entry) {
            if (allowRemoteFrames &&
                (url.starts_with("http://") || url.starts_with("https://"))) {
                // Remote subframes/webpages are allowed by the frame CSP and use
                // WebView2's normal network stack (forms/APIs included); parent
                // connect/script/img CSP still blocks direct app-origin fetches.
                return;
            }
            ++rejects;
            ComPtr<ICoreWebView2WebResourceResponse> blocked;
            check(environment->CreateWebResourceResponse(nullptr, 403, L"Forbidden",
                                                         L"Cache-Control: no-store", &blocked));
            check(args->put_Response(blocked.Get()));
            return;
        }
        ComPtr<ICoreWebView2WebResourceResponse> response;
        if (method.utf8() != "GET") {
            ++rejects;
            check(environment->CreateWebResourceResponse(nullptr, 403, L"Forbidden",
                                                         L"Cache-Control: no-store", &response));
            check(args->put_Response(response.Get()));
            return;
        }
        auto data = pack.entryBytes(*entry);
        ComPtr<IStream> stream;
        stream.Attach(SHCreateMemStream(data.data(), UINT(data.size())));
        if (!stream)
            throw std::bad_alloc();
        auto metadata = std::wstring(allowRemoteFrames ? headersFrames : headersBase) +
                        wide(mimeType(entry->mime)) + L"\r\n";
        response.Reset();
        check(environment->CreateWebResourceResponse(stream.Get(), 200, L"OK",
                                                     metadata.c_str(), &response));
        check(args->put_Response(response.Get()));
        served += data.size();
        ++copies;
    }

    template <class View, class Handler, class F>
    void listen(HRESULT (STDMETHODCALLTYPE View::*add)(Handler *, EventRegistrationToken *),
                F fn) {
        EventRegistrationToken token{};
        ComPtr<View> source;
        check(view.As(&source));
        auto handler = callback<Handler>([weak = weak_from_this(), fn](auto *, auto *args) {
            if (auto host = weak.lock())
                fn(*host, args);
        });
        check((source.Get()->*add)(handler.Get(), &token));
    }

    void configure() {
        ComPtr<ICoreWebView2Settings> settings;
        check(view->get_Settings(&settings));
        check(settings->put_AreDevToolsEnabled(FALSE));
        check(settings->put_AreDefaultContextMenusEnabled(FALSE));
        check(settings->put_AreDefaultScriptDialogsEnabled(FALSE));
        check(settings->put_AreHostObjectsAllowed(FALSE));
        check(settings->put_IsBuiltInErrorPageEnabled(FALSE));
        ComPtr<ICoreWebView2Settings3> keys;
        check(settings.As(&keys));
        check(keys->put_AreBrowserAcceleratorKeysEnabled(FALSE));
        ComPtr<ICoreWebView2Controller4> drag;
        check(controller.As(&drag));
        check(drag->put_AllowExternalDrop(FALSE));
        ComPtr<ICoreWebView2_22> resources;
        check(view.As(&resources));
        check(resources->AddWebResourceRequestedFilterWithRequestSourceKinds(
            L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL,
            COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL));
        listen(&ICoreWebView2_18::add_LaunchingExternalUriScheme,
               [](Host &, auto *args) { check(args->put_Cancel(TRUE)); });
        listen(&ICoreWebView2_4::add_DownloadStarting,
               [](Host &, auto *args) { check(args->put_Cancel(TRUE)); });
        listen(&ICoreWebView2::add_WebResourceRequested,
               [](Host &h, auto *args) { h.respond(args); });
        listen(&ICoreWebView2::add_PermissionRequested, [](Host &, auto *args) {
            check(args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY));
        });
        listen(&ICoreWebView2::add_NewWindowRequested,
               [](Host &, auto *args) { check(args->put_Handled(TRUE)); });
        listen(&ICoreWebView2::add_FrameNavigationStarting,
               [](Host &h, auto *args) {
                   Text uri;
                   check(args->get_Uri(&uri.value));
                   const std::string url = uri.utf8();
                   const bool allowed =
                       (h.allowRemoteFrames &&
                        (url.starts_with("http://") || url.starts_with("https://") ||
                         url.starts_with("data:"))) ||
                       h.asset(uri) != nullptr;
                   check(args->put_Cancel(allowed ? FALSE : TRUE));
               });
        listen(&ICoreWebView2::add_WindowCloseRequested, [](Host &h, auto *) { h.close(); });
        listen(&ICoreWebView2::add_NavigationStarting, [](Host &h, auto *args) {
            check(args->put_Cancel(TRUE));
            Text uri;
            check(args->get_Uri(&uri.value));
            auto entry = h.asset(uri);
            if (h.closed || !entry)
                return;
            check(args->get_NavigationId(&h.navigation));
            h.path = entry->path;
            h.loading = true;
            h.loaded = false;
            h.started = h.elapsed();
            h.finished = 0;
            h.event(NIFEWEB_EVENT_LOAD_STARTED, h.path);
            check(args->put_Cancel(FALSE));
        });
        listen(&ICoreWebView2::add_NavigationCompleted, [](Host &h, auto *args) {
            UINT64 id;
            check(args->get_NavigationId(&id));
            if (h.closed || !h.loading || id != h.navigation)
                return;
            BOOL ok = FALSE;
            check(args->get_IsSuccess(&ok));
            h.loading = false;
            h.loaded = ok;
            h.finished = h.elapsed();
            if (ok)
                h.event(NIFEWEB_EVENT_LOAD_FINISHED, h.path);
            else
                h.event(NIFEWEB_EVENT_LOAD_FAILED, h.error = "WebView2 load failed");
        });
        listen(&ICoreWebView2::add_ProcessFailed, [](Host &h, auto *) {
            h.loaded = false;
            h.event(NIFEWEB_EVENT_HOST_ERROR, h.error = "WebView2 process failed");
            if (h.loading)
                h.event(NIFEWEB_EVENT_LOAD_FAILED, h.error);
            h.loading = false;
        });
        listen(&ICoreWebView2::add_WebMessageReceived, [](Host &h, auto *args) {
            if (h.closed)
                return;
            Text source, message;
            if (FAILED(args->get_Source(&source.value)) || !h.asset(source) ||
                FAILED(args->TryGetWebMessageAsString(&message.value)))
                return;
            auto text = message.utf8();
            if (text.empty())
                return;
            constexpr std::string_view prefix = "__nife_window:";
            if (text.size() >= prefix.size() &&
                std::string_view(text).compare(0, prefix.size(), prefix) == 0) {
                h.windowMessage(std::string_view(text).substr(prefix.size()));
                return;
            }
            if (h.messages.size() >= 64 || h.incoming + text.size() > queueBytes)
                return;
            h.messages.push_back(std::move(text));
            h.incoming += h.messages.back().size();
        });
        awaitResult<IUnknown,
                    ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
            [&](auto *handler) {
                return view->AddScriptToExecuteOnDocumentCreated(bridge, handler);
            });
    }

    void create(const wchar_t *title, int width, int height) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = dispatch;
        cls.hInstance = module();
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.lpszClassName = L"Nife.WebFrame.2";
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Cannot register WebFrame window");
        window = CreateWindowExW(0, cls.lpszClassName, title, WS_OVERLAPPEDWINDOW,
                                 CW_USEDEFAULT, CW_USEDEFAULT, width, height, nullptr,
                                 nullptr, cls.hInstance, nullptr);
        if (!window)
            throw std::runtime_error("Cannot create WebFrame window");
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        Text local;
        check(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local.value));
        auto folder = std::wstring(local.value) + L"\\Nife.WebFrame";
        ComPtr<ICoreWebView2EnvironmentOptions> options;
        options.Attach(new Options);
        auto createEnvironment = loader();
        try {
            environment =
                awaitResult<ICoreWebView2Environment,
                            ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                    [&](auto *handler) {
                        return createEnvironment(nullptr, folder.c_str(), options.Get(),
                                                 handler);
                    });
        } catch (const std::exception &e) {
            throw std::runtime_error(std::string("Cannot start WebView2; install or update "
                                                 "Microsoft Edge WebView2 Runtime: ") +
                                     e.what());
        }
        ComPtr<ICoreWebView2Environment10> env;
        check(environment.As(&env));
        ComPtr<ICoreWebView2ControllerOptions> config;
        check(env->CreateCoreWebView2ControllerOptions(&config));
        check(config->put_IsInPrivateModeEnabled(TRUE));
        controller = awaitResult<ICoreWebView2Controller,
                                 ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [&](auto *handler) {
                return env->CreateCoreWebView2ControllerWithOptions(window, config.Get(),
                                                                    handler);
            });
        check(controller->get_CoreWebView2(&view));
        configure();
        if (closed)
            throw std::runtime_error("WebFrame closed during startup");
        resize();
        check(controller->put_IsVisible(TRUE));
        ShowWindow(window, SW_SHOW);
    }
};

std::atomic<uint64_t> nextId{1};
thread_local std::unordered_map<uint64_t, std::shared_ptr<Host>> hosts;
thread_local char startupError[1001]{};

std::shared_ptr<Host> lookup(uint64_t id) {
    auto it = hosts.find(id);
    return it == hosts.end() ? nullptr : it->second;
}

int failure(const std::shared_ptr<Host> &host, int code, const char *reason) {
    host->error = reason;
    return code;
}
}

int32_t nifeweb_abi_version() { return NIFEWEB_ABI_VERSION; }

uint64_t nifeweb_host_create(const char *title, int32_t width, int32_t height,
                             const char *pack_path) {
    try {
        if (!title || std::strlen(title) > 4096 || width < 1 || height < 1 || width > 16384 ||
            height > 16384 || !pack_path || !*pack_path || std::strlen(pack_path) > 131072)
            throw std::runtime_error("Invalid title, dimensions or pack path");
        auto host = std::make_shared<Host>();
        host->openPack(wide(pack_path).c_str());
        host->create(wide(title).c_str(), width, height);
        auto id = nextId++;
        hosts.emplace(id, std::move(host));
        startupError[0] = 0;
        return id;
    } catch (const std::exception &e) {
        std::snprintf(startupError, sizeof(startupError), "%s", e.what());
    } catch (...) {
        std::strcpy(startupError, "WebView2 startup failed");
    }
    return 0;
}

int32_t nifeweb_host_load(uint64_t id, const char *asset_path) try {
    auto host = lookup(id);
    if (!host || !asset_path)
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    if (host->closed)
        return failure(host, NIFEWEB_ERROR_INTERNAL, "Host closed");
    if (!isValidAssetPath(asset_path))
        return failure(host, NIFEWEB_ERROR_POLICY, "Invalid asset path");
    if (!host->pack.find(asset_path))
        return failure(host, NIFEWEB_ERROR_PACK, "Asset not found in pack");
    host->loaded = false;
    auto uri = L"nife://app/" + wide(asset_path);
    if (FAILED(host->view->Navigate(uri.c_str())))
        return failure(host, NIFEWEB_ERROR_INTERNAL, "WebView2 navigation failed");
    return NIFEWEB_OK;
} catch (...) {
    return NIFEWEB_ERROR_INTERNAL;
}

int32_t nifeweb_host_wait(uint64_t id, int32_t timeout_ms) try {
    auto host = lookup(id);
    if (!host || timeout_ms < 0)
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    return pump(timeout_ms, [&] { return !host->events.empty() || !host->messages.empty(); });
} catch (...) {
    return NIFEWEB_ERROR_INTERNAL;
}

int32_t nifeweb_poll_event(uint64_t id, void *out, int32_t capacity) {
    auto host = lookup(id);
    if (!host || !out || capacity < 0)
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    if (host->events.empty())
        return 0;
    auto &frame = host->events.front();
    int size = int(frame.size());
    if (capacity < size)
        return NIFEWEB_ERROR_BUFFER_TOO_SMALL;
    std::memcpy(out, frame.data(), size);
    host->events.pop_front();
    return size;
}

int32_t nifeweb_last_error(uint64_t id, char *out, int32_t capacity) {
    if (!id)
        return writeText(startupError, out, capacity);
    auto host = lookup(id);
    if (out && capacity > 0)
        out[0] = 0;
    if (!host)
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    return writeText(host->error, out, capacity);
}

int32_t nifeweb_metrics(uint64_t id, char *out, int32_t capacity) try {
    if (out && capacity > 0)
        out[0] = 0;
    auto h = lookup(id);
    if (!h)
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    using std::to_string;
    return writeText("{\"abi_version\":3,\"asset_requests\":" + to_string(h->requests) +
                         ",\"asset_bytes\":" + to_string(h->served) + ",\"asset_rejects\":" +
                         to_string(h->rejects) + ",\"asset_copies\":" + to_string(h->copies) +
                         ",\"events_queued\":" + to_string(h->queued) +
                         ",\"events_dropped\":" + to_string(h->dropped) +
                         ",\"pack_entries\":" + to_string(h->pack.entryCount) +
                         ",\"pack_bytes\":" + to_string(h->bytes.size()) +
                         ",\"pack_open_ns\":" + to_string(h->opened) +
                         ",\"load_start_ns\":" + to_string(h->started) +
                         ",\"load_finish_ns\":" + to_string(h->finished) + "}",
                     out, capacity);
} catch (...) {
    return NIFEWEB_ERROR_INTERNAL;
}

int32_t nifeweb_host_poll_message(uint64_t id, char *out, int32_t capacity) {
    auto h = lookup(id);
    if (!h || !out || capacity < 0)
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    if (capacity > 0)
        out[0] = 0;
    if (h->messages.empty())
        return 0;
    auto size = writeText(h->messages.front(), out, capacity);
    if (size > 0) {
        h->incoming -= size;
        h->messages.pop_front();
    }
    return size;
}

int32_t nifeweb_host_send_buffer(uint64_t id, const void *data, int32_t length) try {
    auto h = lookup(id);
    if (!h || !data || length < 0 || length > int(NIFEWEB_MESSAGE_MAX_SIZE))
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    if (!isValidUtf8NoNul({static_cast<const uint8_t *>(data), size_t(length)}))
        return failure(h, NIFEWEB_ERROR_INVALID_ARGUMENT, "Invalid UTF-8 message");
    if (!h->loaded || h->closed)
        return failure(h, NIFEWEB_ERROR_INTERNAL, "No loaded page is available");
    if (h->sends >= 64 || h->outgoing + length > queueBytes)
        return failure(h, NIFEWEB_ERROR_INTERNAL, "Send queue full");
    std::wstring script =
        L"if(typeof window.nife?.onmessage==='function')window.nife.onmessage(\"";
    constexpr wchar_t hex[] = L"0123456789abcdef";
    for (wchar_t c : wide({static_cast<const char *>(data), size_t(length)})) {
        if (c < 32 || c == L'"' || c == L'\\' || c == 0x2028 || c == 0x2029) {
            script += L"\\u";
            for (int shift = 12; shift >= 0; shift -= 4)
                script += hex[(c >> shift) & 15];
        } else
            script += c;
    }
    script += L"\");";
    auto done = callback<ICoreWebView2ExecuteScriptCompletedHandler>(
        [weak = h->weak_from_this(), length](HRESULT, LPCWSTR) {
            if (auto host = weak.lock()) {
                --host->sends;
                host->outgoing -= length;
            }
        });
    if (FAILED(h->view->ExecuteScript(script.c_str(), done.Get())))
        return failure(h, NIFEWEB_ERROR_INTERNAL, "WebView2 send failed");
    ++h->sends;
    h->outgoing += length;
    return NIFEWEB_OK;
} catch (...) {
    return NIFEWEB_ERROR_INTERNAL;
}

bool hostWindow(const std::shared_ptr<Host> &host) {
    return host && !host->closed && host->window;
}

int32_t nifeweb_window_set_decorations(uint64_t id, int32_t decorations) try {
    auto host = lookup(id);
    if (!hostWindow(host) || (decorations != 0 && decorations != 1))
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    host->setDecorations(decorations);
    return NIFEWEB_OK;
} catch (...) {
    return NIFEWEB_ERROR_INTERNAL;
}

int32_t nifeweb_window_set_title(uint64_t id, const char *title) try {
    auto host = lookup(id);
    if (!hostWindow(host) || !title)
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    const size_t length = std::strlen(title);
    if (length > 4096)
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    std::wstring value;
    if (length > 0) {
        const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, title,
                                             int(length), nullptr, 0);
        if (!size)
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        value.resize(size_t(size));
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, title, int(length),
                                 value.data(), size))
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    if (!SetWindowTextW(host->window, value.c_str()))
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    return NIFEWEB_OK;
} catch (...) {
    return NIFEWEB_ERROR_INTERNAL;
}

int32_t nifeweb_window_minimize(uint64_t id) try {
    auto host = lookup(id);
    if (!hostWindow(host))
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    host->minimize();
    return NIFEWEB_OK;
} catch (...) {
    return NIFEWEB_ERROR_INTERNAL;
}

int32_t nifeweb_window_toggle_maximize(uint64_t id) try {
    auto host = lookup(id);
    if (!hostWindow(host))
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    host->toggleMaximize();
    return NIFEWEB_OK;
} catch (...) {
    return NIFEWEB_ERROR_INTERNAL;
}

int32_t nifeweb_window_begin_move(uint64_t id) try {
    auto host = lookup(id);
    if (!hostWindow(host))
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    host->beginMove();
    return NIFEWEB_OK;
} catch (...) {
    return NIFEWEB_ERROR_INTERNAL;
}

int32_t nifeweb_window_request_close(uint64_t id) try {
    auto host = lookup(id);
    if (!host || !host->window)
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    if (!host->closed)
        host->close();
    return NIFEWEB_OK;
} catch (...) {
    return NIFEWEB_ERROR_INTERNAL;
}

int32_t nifeweb_window_begin_resize(uint64_t id, int32_t edge) try {
    auto host = lookup(id);
    if (!hostWindow(host) || edge < 0 || edge > 7)
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    host->beginResize(edge);
    return NIFEWEB_OK;
} catch (...) {
    return NIFEWEB_ERROR_INTERNAL;
}

void nifeweb_host_destroy(uint64_t id) { auto node = hosts.extract(id); }
