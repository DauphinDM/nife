/*
 * Nife.WebFrame Linux helper: WebKitGTK 4.1 + GTK 3 backend (ABI version 3).
 *
 * Serves a validated NWPK v1 asset pack read-only over a private nife://
 * scheme handler, exposes the frozen nifeweb_* C ABI, pumps events through a
 * bounded queue driven by a manual GLib main-context iteration
 * (prepare/query/poll/check/dispatch) with no sleep polling, and provides the
 * minimal JS <-> host message bridge over WebKit script message handlers.
 */
#ifndef NIFEWEB_BUILDING_LIBRARY
#define NIFEWEB_BUILDING_LIBRARY 1
#endif

#include "nifeweb.h"
#include "nifeweb_pack.h"

#include <gtk/gtk.h>
#include <glib.h>
#include <libsoup/soup.h>
#include <webkit2/webkit2.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

constexpr std::int32_t kMaxDimension = 16384;
constexpr std::size_t kMaxTitleBytes = 4096;
constexpr std::size_t kMaxErrorBytes = 1000;
constexpr std::size_t kEventHeaderBytes = NIFEWEB_EVENT_HEADER_SIZE;
constexpr std::size_t kEventMaxBytes = NIFEWEB_EVENT_MAX_SIZE;
constexpr std::size_t kMaxQueuedEvents = 64;
constexpr std::size_t kMaxQueuedBytes = 64 * 1024;
constexpr std::size_t kMaxMessageBytes = NIFEWEB_MESSAGE_MAX_SIZE;
constexpr std::size_t kMaxQueuedMessages = 64;
constexpr std::size_t kMaxQueuedMessageBytes = 2u * 1024u * 1024u;
constexpr const char *kBridgeScript =
    "(function(){"
    "var nife=window.nife;"
    "if(nife===null||typeof nife!==\"object\"){nife={};}"
    "var post=function(message){"
    "if(typeof message!==\"string\"){message=String(message);}"
    "if(!message.length||message.length>65536){return;}"
    "window.webkit.messageHandlers.nife.postMessage(message);"
    "};"
    "nife.send=function(message){post(message);};"
    "nife.window={"
    "minimize:function(){post(\"__nife_window:minimize\");},"
    "maximize:function(){post(\"__nife_window:maximize\");},"
    "toggleMaximize:function(){post(\"__nife_window:toggleMaximize\");},"
    "restore:function(){post(\"__nife_window:restore\");},"
    "close:function(){post(\"__nife_window:close\");},"
    "drag:function(){post(\"__nife_window:drag\");},"
    "resize:function(edge){if(typeof edge!==\"number\"||edge!==Math.floor(edge)||"
    "edge<0||edge>7){return;}post(\"__nife_window:resize:\"+edge);}"
    "};"
    "window.nife=nife;"
    "window.__nifeReceive=function(message){"
    "if(window.nife&&typeof window.nife.onmessage===\"function\"){"
    "window.nife.onmessage(message);"
    "}"
    "};"
    "})();";

constexpr const char *kContentSecurityPolicy =
    "default-src 'self'; script-src 'self'; style-src 'self'; "
    "img-src 'self' data:; connect-src 'none'; object-src 'none'; "
    "frame-src 'none'; base-uri 'none'; form-action 'none'";
constexpr const char *kFrameContentSecurityPolicy =
    "default-src 'self'; script-src 'self'; style-src 'self'; "
    "img-src 'self' data:; connect-src 'none'; object-src 'none'; "
    "frame-src 'self' https: http:; base-uri 'none'; form-action 'none'";

thread_local std::string g_last_startup_error;

std::int64_t monotonicNs() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void setTlsError(std::string_view message) noexcept {
    try {
        g_last_startup_error.assign(message.substr(
            0, std::min(message.size(), kMaxErrorBytes)));
    } catch (...) {
    }
}

void putLe16(std::uint8_t *p, std::uint16_t value) noexcept {
    p[0] = static_cast<std::uint8_t>(value & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

void putLe32(std::uint8_t *p, std::uint32_t value) noexcept {
    p[0] = static_cast<std::uint8_t>(value & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

void putLe64(std::uint8_t *p, std::uint64_t value) noexcept {
    putLe32(p, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
    putLe32(p + 4, static_cast<std::uint32_t>(value >> 32));
}

/* Largest prefix of |text| of at most |maxBytes| that ends on a UTF-8 boundary. */
std::size_t utf8PrefixLength(std::string_view text,
                             std::size_t maxBytes) noexcept {
    if (text.size() <= maxBytes) {
        return text.size();
    }
    std::size_t length = maxBytes;
    while (length > 0 &&
           (static_cast<unsigned char>(text[length]) & 0xC0) == 0x80) {
        --length;
    }
    return length;
}

std::int32_t writeText(std::string_view text, char *out,
                       std::int32_t capacity) noexcept {
    if (out == nullptr || capacity < 0) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    if (capacity == 0) {
        return NIFEWEB_ERROR_BUFFER_TOO_SMALL;
    }
    out[0] = '\0';
    if (text.size() + 1 > static_cast<std::size_t>(capacity)) {
        return NIFEWEB_ERROR_BUFFER_TOO_SMALL;
    }
    if (!text.empty()) {
        std::memcpy(out, text.data(), text.size());
    }
    out[text.size()] = '\0';
    return static_cast<std::int32_t>(text.size());
}

std::vector<std::uint8_t> makeEvent(std::uint16_t kind, const void *payload,
                                    std::size_t payloadLength,
                                    std::uint64_t requestId = 0) {
    const std::size_t total = kEventHeaderBytes + payloadLength;
    std::vector<std::uint8_t> frame(total);
    putLe32(frame.data(), static_cast<std::uint32_t>(total));
    putLe16(frame.data() + 4, kind);
    putLe16(frame.data() + 6, 0);
    putLe64(frame.data() + 8, requestId);
    if (payloadLength > 0 && payload != nullptr) {
        std::memcpy(frame.data() + kEventHeaderBytes, payload, payloadLength);
    }
    return frame;
}

std::vector<std::uint8_t> makePathEvent(std::uint16_t kind,
                                        std::string_view path) {
    const std::size_t length =
        std::min(path.size(), kEventMaxBytes - kEventHeaderBytes);
    return makeEvent(kind, path.data(), length);
}

std::vector<std::uint8_t> makeMessageEvent(std::uint16_t kind,
                                           std::string_view message) {
    const std::size_t length =
        utf8PrefixLength(message, kEventMaxBytes - kEventHeaderBytes);
    return makeEvent(kind, message.data(), length);
}

std::vector<std::uint8_t> makeLoadFailedEvent(std::int32_t code,
                                              std::string_view message) {
    const std::size_t maxMessage =
        kEventMaxBytes - kEventHeaderBytes - sizeof(std::uint32_t);
    const std::size_t messageLength = utf8PrefixLength(message, maxMessage);
    std::vector<std::uint8_t> payload(sizeof(std::uint32_t) + messageLength);
    putLe32(payload.data(), static_cast<std::uint32_t>(code));
    if (messageLength > 0) {
        std::memcpy(payload.data() + sizeof(std::uint32_t), message.data(),
                    messageLength);
    }
    return makeEvent(NIFEWEB_EVENT_LOAD_FAILED, payload.data(), payload.size());
}

struct EventQueue {
    std::deque<std::vector<std::uint8_t>> frames;
    std::size_t bytes = 0;
    std::uint64_t queued = 0;
    std::uint64_t dropped = 0;

    bool push(std::vector<std::uint8_t> frame) {
        if (frame.size() > kEventMaxBytes ||
            frames.size() >= kMaxQueuedEvents ||
            bytes + frame.size() > kMaxQueuedBytes) {
            ++dropped;
            return false;
        }
        bytes += frame.size();
        ++queued;
        frames.push_back(std::move(frame));
        return true;
    }

    bool empty() const noexcept { return frames.empty(); }

    const std::vector<std::uint8_t> &front() const noexcept {
        return frames.front();
    }

    void pop() noexcept {
        bytes -= frames.front().size();
        frames.pop_front();
    }

    void clear() noexcept {
        frames.clear();
        bytes = 0;
    }
};

struct MessageQueue {
    std::deque<std::string> messages;
    std::size_t bytes = 0;
    void push(std::string_view message) {
        if (message.empty() || message.size() > kMaxMessageBytes ||
            messages.size() >= kMaxQueuedMessages ||
            bytes + message.size() > kMaxQueuedMessageBytes) {
            return;
        }
        messages.emplace_back(message);
        bytes += message.size();
    }

    bool empty() const noexcept { return messages.empty(); }

    const std::string &front() const noexcept { return messages.front(); }

    void pop() noexcept {
        bytes -= messages.front().size();
        messages.pop_front();
    }

    void clear() noexcept {
        messages.clear();
        bytes = 0;
    }
};

/* Safely quote |text| as a JavaScript string literal for evaluate_javascript. */
std::string jsStringLiteral(std::string_view text) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (std::size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (c < 0x20) {
                out += "\\u00";
                out.push_back(hex[c >> 4]);
                out.push_back(hex[c & 0x0F]);
            } else if (c == 0xE2 && i + 2 < text.size() &&
                       static_cast<unsigned char>(text[i + 1]) == 0x80 &&
                       (static_cast<unsigned char>(text[i + 2]) == 0xA8 ||
                        static_cast<unsigned char>(text[i + 2]) == 0xA9)) {
                out += static_cast<unsigned char>(text[i + 2]) == 0xA8
                           ? "\\u2028"
                           : "\\u2029";
                i += 2;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

struct PackMapping {
    void *base = MAP_FAILED;
    std::size_t size = 0;
    int fd = -1;
    nifeweb::PackView view;

    PackMapping() = default;
    PackMapping(const PackMapping &) = delete;
    PackMapping &operator=(const PackMapping &) = delete;

    ~PackMapping() { reset(); }

    void reset() noexcept {
        view = nifeweb::PackView{};
        if (base != MAP_FAILED && base != nullptr) {
            ::munmap(base, size);
        }
        base = MAP_FAILED;
        size = 0;
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }
};

void openPackMapping(const char *path, PackMapping &mapping) {
    if (path == nullptr || path[0] == '\0') {
        throw std::runtime_error("pack path is empty");
    }
    int fd = ::open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (errno == ELOOP) {
            throw std::runtime_error("pack path is a symlink");
        }
        throw std::runtime_error(std::string("cannot open pack: ") +
                                 std::strerror(errno));
    }
    struct FdGuard {
        int fd;
        ~FdGuard() {
            if (fd >= 0) {
                ::close(fd);
            }
        }
    } guard{fd};

    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        throw std::runtime_error(std::string("cannot stat pack: ") +
                                 std::strerror(errno));
    }
    if (!S_ISREG(st.st_mode)) {
        throw std::runtime_error("pack path is not a regular file");
    }
    if (st.st_size <= 0) {
        throw std::runtime_error("pack file is empty");
    }
    if (static_cast<std::uint64_t>(st.st_size) > nifeweb::kPackMaxFileSize) {
        throw std::runtime_error("pack exceeds the 64 MiB file size cap");
    }
    const std::size_t size = static_cast<std::size_t>(st.st_size);
    void *base = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (base == MAP_FAILED) {
        throw std::runtime_error(std::string("cannot map pack: ") +
                                 std::strerror(errno));
    }
    struct MapGuard {
        void *base;
        std::size_t size;
        ~MapGuard() {
            if (base != MAP_FAILED && base != nullptr) {
                ::munmap(base, size);
            }
        }
    } mapGuard{base, size};

    struct stat st2 {};
    if (::fstat(fd, &st2) != 0 || st2.st_size != st.st_size ||
        st2.st_ino != st.st_ino || st2.st_dev != st.st_dev) {
        throw std::runtime_error("pack file changed while opening");
    }

    nifeweb::PackView view = nifeweb::parsePack(
        {static_cast<const std::uint8_t *>(base), size});

    mapping.base = base;
    mapping.size = size;
    mapping.fd = fd;
    mapping.view = std::move(view);
    mapGuard.base = MAP_FAILED;
    mapGuard.size = 0;
    guard.fd = -1;
}

bool hexDigit(char c, unsigned char &out) noexcept {
    if (c >= '0' && c <= '9') {
        out = static_cast<unsigned char>(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        out = static_cast<unsigned char>(c - 'a' + 10);
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        out = static_cast<unsigned char>(c - 'A' + 10);
        return true;
    }
    return false;
}

/*
 * Strict URI validation for nife://app/<path>:
 * - exact lowercase scheme and host "app", no credentials/port/userinfo
 * - no query, fragment, backslash, controls, or non-ASCII bytes
 * - path segments percent-decoded exactly once; malformed escapes, encoded
 *   slashes, "." / "..", empty segments and non-canonical bytes rejected
 * - result must be a valid canonical asset path present in the pack.
 */
bool parseNifeAssetUri(std::string_view uri, std::string &pathOut) {
    constexpr std::string_view prefix = "nife://app/";
    if (uri.size() <= prefix.size() ||
        uri.substr(0, prefix.size()) != prefix) {
        return false;
    }
    const std::string_view raw = uri.substr(prefix.size());
    for (unsigned char c : raw) {
        if (c < 0x21 || c >= 0x7F || c == '\\' || c == '?' || c == '#' ||
            c == '@' || c == ':') {
            return false;
        }
    }
    pathOut.clear();
    pathOut.reserve(raw.size());
    std::size_t start = 0;
    bool first = true;
    while (true) {
        const std::size_t slash = raw.find('/', start);
        const std::string_view segment =
            raw.substr(start, slash == std::string_view::npos
                                   ? std::string_view::npos
                                   : slash - start);
        if (segment.empty()) {
            return false;
        }
        std::string decoded;
        decoded.reserve(segment.size());
        for (std::size_t i = 0; i < segment.size();) {
            const unsigned char ch = static_cast<unsigned char>(segment[i]);
            if (ch == '%') {
                if (i + 2 >= segment.size()) {
                    return false;
                }
                unsigned char hi = 0;
                unsigned char lo = 0;
                if (!hexDigit(segment[i + 1], hi) ||
                    !hexDigit(segment[i + 2], lo)) {
                    return false;
                }
                decoded.push_back(
                    static_cast<char>(static_cast<unsigned char>((hi << 4) | lo)));
                i += 3;
            } else {
                decoded.push_back(static_cast<char>(ch));
                i += 1;
            }
        }
        if (decoded.empty() || decoded == "." || decoded == "..") {
            return false;
        }
        for (char c : decoded) {
            const unsigned char byte = static_cast<unsigned char>(c);
            if (!nifeweb::isValidPathByte(byte) || c == '/') {
                return false;
            }
        }
        if (!first) {
            pathOut.push_back('/');
        }
        first = false;
        pathOut.append(decoded);
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }
    if (!nifeweb::isValidAssetPath(pathOut)) {
        return false;
    }
    return pathOut != nifeweb::kManifestFileName;
}

struct Host;
struct SchemeData {
    Host *host = nullptr;
};

struct Host {
    std::shared_ptr<PackMapping> pack;
    EventQueue queue;
    MessageQueue messages;
    std::size_t pending_sends = 0;
    std::size_t pending_send_bytes = 0;
    std::string last_error;
    std::uint64_t asset_requests = 0;
    std::uint64_t asset_bytes = 0;
    std::uint64_t asset_rejects = 0;
    std::uint64_t asset_copies = 0;
    std::uint64_t pack_open_ns = 0;
    std::uint64_t load_start_ns = 0;
    std::uint64_t load_finish_ns = 0;
    std::int64_t created_mono_ns = 0;

    GtkWidget *window = nullptr;
    WebKitWebView *view = nullptr;
    WebKitWebContext *context = nullptr;
    SchemeData *scheme_data = nullptr;

    bool load_active = false;
    bool page_loaded = false;
    bool bridge_registered = false;
    bool allow_remote_frames = false;
    bool close_requested = false;
    bool shutting_down = false;
    std::string pending_load_path;
    std::string active_load_path;

    ~Host() { shutdown(); }

    std::uint64_t offsetNowNs() const noexcept {
        const std::int64_t delta = monotonicNs() - created_mono_ns;
        return delta > 0 ? static_cast<std::uint64_t>(delta) : 0;
    }

    void setError(std::string_view message) noexcept {
        try {
            last_error.assign(
                message.substr(0, std::min(message.size(), kMaxErrorBytes)));
        } catch (...) {
        }
    }

    void shutdown() noexcept;
};

void Host::shutdown() noexcept {
    if (shutting_down) {
        return;
    }
    shutting_down = true;
    page_loaded = false;
    if (scheme_data != nullptr) {
        scheme_data->host = nullptr;
        scheme_data = nullptr;
    }
    if (view != nullptr) {
        WebKitUserContentManager *manager =
            webkit_web_view_get_user_content_manager(view);
        if (manager != nullptr) {
            g_signal_handlers_disconnect_by_data(manager, this);
            if (bridge_registered) {
                webkit_user_content_manager_unregister_script_message_handler(
                    manager, "nife");
            }
        }
        bridge_registered = false;
    }
    GtkWidget *windowToDestroy = window;
    GtkWidget *viewToDestroy =
        view != nullptr ? GTK_WIDGET(view) : nullptr;
    window = nullptr;
    view = nullptr;
    if (windowToDestroy != nullptr) {
        gtk_widget_destroy(windowToDestroy);
    } else if (viewToDestroy != nullptr) {
        gtk_widget_destroy(viewToDestroy);
    }
    GMainContext *contextMain = g_main_context_default();
    for (int pass = 0; pass < 64; ++pass) {
        if (!g_main_context_pending(contextMain)) {
            break;
        }
        g_main_context_iteration(contextMain, FALSE);
    }
    if (context != nullptr) {
        g_object_unref(context);
        context = nullptr;
    }
    for (int pass = 0; pass < 16; ++pass) {
        if (!g_main_context_pending(contextMain)) {
            break;
        }
        g_main_context_iteration(contextMain, FALSE);
    }
    queue.clear();
    queue.bytes = 0;
    messages.clear();
    pack.reset();
    active_load_path.clear();
    pending_load_path.clear();
    load_active = false;
    page_loaded = false;
}

void destroySchemeData(gpointer data) {
    delete static_cast<SchemeData *>(data);
}

bool windowAvailable(const Host &host) noexcept {
    return !host.shutting_down && !host.close_requested &&
           host.window != nullptr && host.view != nullptr;
}

void rootPointerPosition(GtkWidget *widget, gint &x, gint &y) noexcept {
    x = 0;
    y = 0;
    if (widget == nullptr) {
        return;
    }
    GdkDisplay *display = gtk_widget_get_display(widget);
    GdkSeat *seat = display != nullptr ? gdk_display_get_default_seat(display)
                                       : nullptr;
    GdkDevice *pointer = seat != nullptr ? gdk_seat_get_pointer(seat) : nullptr;
    if (pointer != nullptr) {
        gdk_device_get_position(pointer, nullptr, &x, &y);
    }
}

GdkWindowEdge gdkEdgeFor(std::int32_t edge) noexcept {
    switch (edge) {
    case 0:
        return GDK_WINDOW_EDGE_WEST;
    case 1:
        return GDK_WINDOW_EDGE_EAST;
    case 2:
        return GDK_WINDOW_EDGE_NORTH;
    case 3:
        return GDK_WINDOW_EDGE_SOUTH;
    case 4:
        return GDK_WINDOW_EDGE_NORTH_WEST;
    case 5:
        return GDK_WINDOW_EDGE_NORTH_EAST;
    case 6:
        return GDK_WINDOW_EDGE_SOUTH_WEST;
    case 7:
        return GDK_WINDOW_EDGE_SOUTH_EAST;
    default:
        return GDK_WINDOW_EDGE_NORTH;
    }
}

void requestWindowClose(Host &host) noexcept {
    host.page_loaded = false;
    try {
        if (!host.close_requested) {
            host.close_requested = true;
            host.queue.push(
                makeEvent(NIFEWEB_EVENT_CLOSE_REQUESTED, nullptr, 0));
        }
    } catch (...) {
    }
    if (host.window != nullptr) {
        gtk_widget_hide(host.window);
    }
}

std::int32_t windowSetTitle(Host &host, const char *title) {
    if (!windowAvailable(host) || title == nullptr) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    const std::size_t length = std::strlen(title);
    if (length > kMaxTitleBytes ||
        !nifeweb::isValidUtf8NoNul(
            {reinterpret_cast<const std::uint8_t *>(title), length})) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    gtk_window_set_title(GTK_WINDOW(host.window), title);
    return NIFEWEB_OK;
}

std::int32_t windowSetDecorations(Host &host, std::int32_t decorations) {
    if (!windowAvailable(host) || (decorations != 0 && decorations != 1)) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    gtk_window_set_decorated(GTK_WINDOW(host.window),
                             decorations != 0 ? TRUE : FALSE);
    return NIFEWEB_OK;
}

std::int32_t windowMinimize(Host &host) {
    if (!windowAvailable(host)) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    gtk_window_iconify(GTK_WINDOW(host.window));
    return NIFEWEB_OK;
}

std::int32_t windowMaximize(Host &host) {
    if (!windowAvailable(host)) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    gtk_window_deiconify(GTK_WINDOW(host.window));
    if (!gtk_window_is_maximized(GTK_WINDOW(host.window))) {
        gtk_window_maximize(GTK_WINDOW(host.window));
    }
    return NIFEWEB_OK;
}

std::int32_t windowToggleMaximize(Host &host) {
    if (!windowAvailable(host)) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    gtk_window_deiconify(GTK_WINDOW(host.window));
    if (gtk_window_is_maximized(GTK_WINDOW(host.window))) {
        gtk_window_unmaximize(GTK_WINDOW(host.window));
    } else {
        gtk_window_maximize(GTK_WINDOW(host.window));
    }
    return NIFEWEB_OK;
}

std::int32_t windowRestore(Host &host) {
    if (!windowAvailable(host)) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    gtk_window_deiconify(GTK_WINDOW(host.window));
    if (gtk_window_is_maximized(GTK_WINDOW(host.window))) {
        gtk_window_unmaximize(GTK_WINDOW(host.window));
    }
    return NIFEWEB_OK;
}

std::int32_t windowBeginMove(Host &host) {
    if (!windowAvailable(host)) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    gtk_window_deiconify(GTK_WINDOW(host.window));
    gint x = 0;
    gint y = 0;
    rootPointerPosition(host.window, x, y);
    gtk_window_begin_move_drag(GTK_WINDOW(host.window), 1, x, y,
                               gtk_get_current_event_time());
    return NIFEWEB_OK;
}

std::int32_t windowBeginResize(Host &host, std::int32_t edge) {
    if (!windowAvailable(host) || edge < 0 || edge > 7) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    gtk_window_deiconify(GTK_WINDOW(host.window));
    gint x = 0;
    gint y = 0;
    rootPointerPosition(host.window, x, y);
    gtk_window_begin_resize_drag(GTK_WINDOW(host.window), gdkEdgeFor(edge), 1,
                                 x, y, gtk_get_current_event_time());
    return NIFEWEB_OK;
}

std::int32_t windowRequestClose(Host &host) {
    if (host.shutting_down || host.window == nullptr || host.view == nullptr) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    requestWindowClose(host);
    return NIFEWEB_OK;
}

bool handleWindowMessage(Host &host, const char *data,
                         std::size_t size) noexcept {
    constexpr std::string_view prefix = "__nife_window:";
    if (size < prefix.size() ||
        std::memcmp(data, prefix.data(), prefix.size()) != 0) {
        return false;
    }
    const std::string_view action(data + prefix.size(), size - prefix.size());
    try {
        if (action == "minimize") {
            (void)windowMinimize(host);
        } else if (action == "maximize") {
            (void)windowMaximize(host);
        } else if (action == "toggleMaximize") {
            (void)windowToggleMaximize(host);
        } else if (action == "restore") {
            (void)windowRestore(host);
        } else if (action == "close") {
            (void)windowRequestClose(host);
        } else if (action == "drag") {
            (void)windowBeginMove(host);
        } else if (action.size() == 8 && action.rfind("resize:", 0) == 0 &&
                   action[7] >= '0' && action[7] <= '7') {
            (void)windowBeginResize(host, action[7] - '0');
        }
    } catch (...) {
    }
    return true;
}

void releaseSharedMapping(gpointer data) {
    delete static_cast<std::shared_ptr<PackMapping> *>(data);
}

SoupMessageHeaders *createResponseHeaders(std::size_t length,
                                          const char *contentType,
                                          bool allowRemoteFrames) {
    SoupMessageHeaders *headers =
        soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
    if (headers == nullptr) {
        return nullptr;
    }
    if (contentType != nullptr) {
        soup_message_headers_replace(headers, "Content-Type", contentType);
    }
    soup_message_headers_replace(headers, "Content-Security-Policy",
                                 allowRemoteFrames ? kFrameContentSecurityPolicy
                                                   : kContentSecurityPolicy);
    soup_message_headers_replace(headers, "X-Content-Type-Options", "nosniff");
    soup_message_headers_replace(headers, "Cache-Control", "no-store");
    const std::string lengthText = std::to_string(length);
    soup_message_headers_replace(headers, "Content-Length", lengthText.c_str());
    return headers;
}

void finishSchemeError(WebKitURISchemeRequest *request, guint status,
                       const char *reason) noexcept {
    try {
        const char empty[] = "";
        GInputStream *stream =
            g_memory_input_stream_new_from_data(empty, 0, nullptr);
        WebKitURISchemeResponse *response =
            stream != nullptr ? webkit_uri_scheme_response_new(stream, 0)
                              : nullptr;
        if (stream != nullptr) {
            g_object_unref(stream);
        }
        if (response != nullptr) {
            webkit_uri_scheme_response_set_status(
                response, status, reason != nullptr ? reason : "Error");
            webkit_uri_scheme_response_set_content_type(
                response, "text/plain; charset=utf-8");
            SoupMessageHeaders *headers = createResponseHeaders(
                0, "text/plain; charset=utf-8", false);
            if (headers != nullptr) {
                /* set_http_headers takes ownership of headers. */
                webkit_uri_scheme_response_set_http_headers(response, headers);
            }
            webkit_uri_scheme_request_finish_with_response(request, response);
            g_object_unref(response);
            return;
        }
    } catch (...) {
    }
    GError *error = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED,
                                        reason != nullptr ? reason
                                                          : "request rejected");
    webkit_uri_scheme_request_finish_error(request, error);
    g_error_free(error);
}

void onSchemeRequest(WebKitURISchemeRequest *request, gpointer user_data) {
    SchemeData *data = static_cast<SchemeData *>(user_data);
    Host *host = data != nullptr ? data->host : nullptr;
    if (host == nullptr || host->shutting_down || host->pack == nullptr) {
        finishSchemeError(request, 503, "Service Unavailable");
        return;
    }
    try {
        ++host->asset_requests;
        const auto reject = [&](guint status, const char *reason) {
            ++host->asset_rejects;
            finishSchemeError(request, status, reason);
        };

        const char *method =
            webkit_uri_scheme_request_get_http_method(request);
        if (method == nullptr || std::strcmp(method, "GET") != 0) {
            reject(405, "Method Not Allowed");
            return;
        }
        GInputStream *body =
            webkit_uri_scheme_request_get_http_body(request);
        if (body != nullptr) {
            g_object_unref(body);
            reject(400, "Bad Request");
            return;
        }
        const char *uri = webkit_uri_scheme_request_get_uri(request);
        std::string path;
        if (uri == nullptr || !parseNifeAssetUri(uri, path)) {
            reject(403, "Forbidden");
            return;
        }
        const nifeweb::PackEntry *entry = host->pack->view.find(path);
        if (entry == nullptr) {
            reject(404, "Not Found");
            return;
        }
        const auto bytes = host->pack->view.entryBytes(*entry);
        GInputStream *stream = nullptr;
        if (bytes.empty()) {
            const char empty[] = "";
            stream = g_memory_input_stream_new_from_data(empty, 0, nullptr);
        } else {
            /* Read-only mapped bytes, no per-asset copy. Keep the mapping
               alive until WebKit finalizes the stream. */
            stream = g_memory_input_stream_new_from_data(
                bytes.data(), static_cast<gssize>(bytes.size()), nullptr);
            if (stream != nullptr) {
                auto *hold = new std::shared_ptr<PackMapping>(host->pack);
                g_object_set_data_full(G_OBJECT(stream), "nifeweb-pack-hold",
                                       hold, releaseSharedMapping);
            }
        }
        if (stream == nullptr) {
            reject(500, "Internal Server Error");
            return;
        }
        WebKitURISchemeResponse *response = webkit_uri_scheme_response_new(
            stream, static_cast<gint64>(bytes.size()));
        if (response == nullptr) {
            g_object_unref(stream);
            reject(500, "Internal Server Error");
            return;
        }
        g_object_unref(stream);
        webkit_uri_scheme_response_set_status(response, 200, "OK");
        const char *contentType = nifeweb::mimeType(entry->mime);
        webkit_uri_scheme_response_set_content_type(response, contentType);
        SoupMessageHeaders *headers =
            createResponseHeaders(bytes.size(), contentType, host->allow_remote_frames);
        if (headers == nullptr) {
            g_object_unref(response);
            reject(500, "Internal Server Error");
            return;
        }
        /* Ownership of headers transfers to the response. */
        webkit_uri_scheme_response_set_http_headers(response, headers);
        webkit_uri_scheme_request_finish_with_response(request, response);
        g_object_unref(response);
        host->asset_bytes += bytes.size();
    } catch (...) {
        ++host->asset_rejects;
        finishSchemeError(request, 500, "Internal Server Error");
    }
}

void onScriptMessage(WebKitUserContentManager *manager,
                     WebKitJavascriptResult *result, gpointer user_data) {
    (void)manager;
    Host *host = static_cast<Host *>(user_data);
    if (host == nullptr || host->shutting_down || host->close_requested ||
        result == nullptr) {
        return;
    }
    try {
        JSCValue *value = webkit_javascript_result_get_js_value(result);
        if (value == nullptr || !jsc_value_is_string(value)) {
            return;
        }
        GBytes *bytes = jsc_value_to_string_as_bytes(value);
        if (bytes == nullptr) {
            return;
        }
        struct BytesGuard {
            GBytes *bytes;
            ~BytesGuard() { g_bytes_unref(bytes); }
        } guard{bytes};
        gsize size = 0;
        const void *data = g_bytes_get_data(bytes, &size);
        if (data != nullptr && size > 0 && size <= kMaxMessageBytes &&
            nifeweb::isValidUtf8NoNul(
                {static_cast<const std::uint8_t *>(data),
                 static_cast<std::size_t>(size)})) {
            const char *text = static_cast<const char *>(data);
            if (handleWindowMessage(*host, text, size)) {
                return;
            }
            host->messages.push({text, size});
        }
    } catch (...) {
        host->setError("failed to queue WebFrame message");
    }
}

gboolean onWindowDelete(GtkWidget *widget, GdkEvent *event,
                        gpointer user_data) {
    (void)widget;
    (void)event;
    Host *host = static_cast<Host *>(user_data);
    if (host != nullptr) {
        requestWindowClose(*host);
    }
    return FALSE;
}

void onWindowDestroy(GtkWidget *widget, gpointer user_data) {
    Host *host = static_cast<Host *>(user_data);
    if (host == nullptr) {
        return;
    }
    if (host->window == widget) {
        host->window = nullptr;
        host->view = nullptr;
        host->page_loaded = false;
    }
}

void onLoadChanged(WebKitWebView *view, WebKitLoadEvent loadEvent,
                   gpointer user_data) {
    Host *host = static_cast<Host *>(user_data);
    if (host == nullptr) {
        return;
    }
    try {
        if (loadEvent == WEBKIT_LOAD_STARTED) {
            host->page_loaded = false;
            std::string path = host->pending_load_path;
            host->pending_load_path.clear();
            if (path.empty()) {
                const char *uri = webkit_web_view_get_uri(view);
                if (uri == nullptr || !parseNifeAssetUri(uri, path)) {
                    path.clear();
                }
            }
            if (path.empty()) {
                path = host->active_load_path;
            }
            host->active_load_path = path;
            host->load_active = true;
            host->load_start_ns = host->offsetNowNs();
            host->load_finish_ns = 0;
            host->queue.push(makePathEvent(NIFEWEB_EVENT_LOAD_STARTED, path));
        } else if (loadEvent == WEBKIT_LOAD_FINISHED) {
            if (host->load_active) {
                host->load_active = false;
                host->load_finish_ns = host->offsetNowNs();
                host->page_loaded = !host->shutting_down &&
                                    !host->active_load_path.empty();
                host->queue.push(makePathEvent(
                    NIFEWEB_EVENT_LOAD_FINISHED, host->active_load_path));
            }
        }
    } catch (...) {
        host->setError("event allocation failed");
    }
}

gboolean onLoadFailed(WebKitWebView *view, WebKitLoadEvent loadEvent,
                      const gchar *failingUri, GError *error,
                      gpointer user_data) {
    (void)view;
    (void)loadEvent;
    (void)failingUri;
    Host *host = static_cast<Host *>(user_data);
    if (host != nullptr) {
        try {
            if (host->load_active) {
                host->load_active = false;
                host->page_loaded = false;
                host->load_finish_ns = host->offsetNowNs();
                std::string message = "load failed";
                if (error != nullptr && error->message != nullptr) {
                    message = error->message;
                }
                host->setError(message);
                host->queue.push(
                    makeLoadFailedEvent(NIFEWEB_ERROR_INTERNAL, message));
            }
        } catch (...) {
        }
    }
    /* Suppress WebKit's stock error page. */
    return TRUE;
}

gboolean onDecidePolicy(WebKitWebView *view, WebKitPolicyDecision *decision,
                        WebKitPolicyDecisionType type, gpointer user_data) {
    (void)view;
    Host *host = static_cast<Host *>(user_data);
    if (host == nullptr || host->shutting_down) {
        return FALSE;
    }
    try {
        if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) {
            WebKitNavigationAction *action =
                webkit_navigation_policy_decision_get_navigation_action(
                    WEBKIT_NAVIGATION_POLICY_DECISION(decision));
            WebKitURIRequest *request =
                action != nullptr
                    ? webkit_navigation_action_get_request(action)
                    : nullptr;
            const char *uri =
                request != nullptr ? webkit_uri_request_get_uri(request)
                                   : nullptr;
            std::string path;
            const std::string_view uriView(uri != nullptr ? uri : "");
            const bool remoteHttp =
                uriView.rfind("http://", 0) == 0 || uriView.rfind("https://", 0) == 0;
            if (uri != nullptr && host->pack != nullptr &&
                parseNifeAssetUri(uri, path) &&
                host->pack->view.find(path) != nullptr) {
                host->pending_load_path = path;
                webkit_policy_decision_use(decision);
            } else if (remoteHttp && host->allow_remote_frames) {
                webkit_policy_decision_use(decision);
            } else {
                webkit_policy_decision_ignore(decision);
            }
            return TRUE;
        }
        if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
            webkit_policy_decision_ignore(decision);
            return TRUE;
        }
        if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
            WebKitURIRequest *request = webkit_response_policy_decision_get_request(
                WEBKIT_RESPONSE_POLICY_DECISION(decision));
            const char *uri =
                request != nullptr ? webkit_uri_request_get_uri(request)
                                   : nullptr;
            if (uri == nullptr) {
                webkit_policy_decision_ignore(decision);
                return TRUE;
            }
            const std::string_view uriView(uri);
            if (uriView.rfind("data:", 0) == 0) {
                webkit_policy_decision_use(decision);
                return TRUE;
            }
            std::string path;
            if (host->pack != nullptr && parseNifeAssetUri(uriView, path) &&
                host->pack->view.find(path) != nullptr) {
                webkit_policy_decision_use(decision);
            } else if (host->allow_remote_frames &&
                       (uriView.rfind("http://", 0) == 0 ||
                        uriView.rfind("https://", 0) == 0) &&
                       !webkit_response_policy_decision_is_main_frame_main_resource(
                           WEBKIT_RESPONSE_POLICY_DECISION(decision))) {
                webkit_policy_decision_use(decision);
            } else {
                webkit_policy_decision_ignore(decision);
            }
            return TRUE;
        }
    } catch (...) {
        webkit_policy_decision_ignore(decision);
        return TRUE;
    }
    return FALSE;
}

GtkWidget *onCreateWindow(WebKitWebView *view, WebKitNavigationAction *action,
                          gpointer user_data) {
    (void)view;
    (void)action;
    (void)user_data;
    return nullptr;
}

void onViewClose(WebKitWebView *view, gpointer user_data) {
    (void)view;
    Host *host = static_cast<Host *>(user_data);
    if (host == nullptr) {
        return;
    }
    requestWindowClose(*host);
}

void onWebProcessTerminated(WebKitWebView *view,
                            WebKitWebProcessTerminationReason reason,
                            gpointer user_data) {
    (void)view;
    Host *host = static_cast<Host *>(user_data);
    if (host == nullptr) {
        return;
    }
    host->page_loaded = false;
    try {
        const char *message = "web process crashed";
        if (reason == WEBKIT_WEB_PROCESS_EXCEEDED_MEMORY_LIMIT) {
            message = "web process exceeded memory limit";
        } else if (reason == WEBKIT_WEB_PROCESS_TERMINATED_BY_API) {
            message = "web process terminated by API";
        }
        host->setError(message);
        host->queue.push(makeMessageEvent(NIFEWEB_EVENT_HOST_ERROR, message));
        if (host->load_active) {
            host->load_active = false;
            host->load_finish_ns = host->offsetNowNs();
            host->queue.push(makeLoadFailedEvent(NIFEWEB_ERROR_INTERNAL, message));
        }
    } catch (...) {
    }
}

gboolean onPermissionRequest(WebKitWebView *view,
                             WebKitPermissionRequest *request,
                             gpointer user_data) {
    (void)view;
    (void)user_data;
    if (request != nullptr) {
        webkit_permission_request_deny(request);
        return TRUE;
    }
    return FALSE;
}

std::mutex g_registryMutex;
std::unordered_map<std::uint64_t, std::shared_ptr<Host>> g_hosts;
std::uint64_t g_nextHandle = 1;

std::shared_ptr<Host> lookupHost(std::uint64_t handle) {
    if (handle == 0) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(g_registryMutex);
    const auto it = g_hosts.find(handle);
    if (it == g_hosts.end()) {
        return nullptr;
    }
    return it->second;
}

bool hasPendingActivity(const Host &host) noexcept {
    return !host.queue.empty() || !host.messages.empty();
}

std::int32_t waitForActivity(Host &host, std::int32_t timeoutMs) {
    if (timeoutMs < 0) {
        return NIFEWEB_ERROR_INVALID_ARGUMENT;
    }
    if (hasPendingActivity(host)) {
        return 1;
    }
    GMainContext *context = g_main_context_default();
    if (!g_main_context_acquire(context)) {
        return NIFEWEB_ERROR_INTERNAL;
    }
    struct ContextGuard {
        GMainContext *context;
        ~ContextGuard() { g_main_context_release(context); }
    } guard{context};

    const std::int64_t deadline =
        g_get_monotonic_time() +
        static_cast<std::int64_t>(timeoutMs) * 1000;
    std::vector<GPollFD> fds(16);

    for (;;) {
        if (hasPendingActivity(host)) {
            return 1;
        }
        const std::int64_t now = g_get_monotonic_time();
        const std::int64_t remaining = deadline - now;
        /* timeout_ms == 0 still gets one non-blocking
           prepare/query/poll/check/dispatch pass below. */
        if (remaining <= 0 && timeoutMs != 0) {
            return 0;
        }

        gint priority = 0;
        (void)g_main_context_prepare(context, &priority);
        gint queryTimeout = -1;
        gint nFds = g_main_context_query(context, priority, &queryTimeout,
                                         fds.data(),
                                         static_cast<gint>(fds.size()));
        if (nFds > static_cast<gint>(fds.size())) {
            fds.resize(static_cast<std::size_t>(nFds));
            nFds = g_main_context_query(context, priority, &queryTimeout,
                                        fds.data(),
                                        static_cast<gint>(fds.size()));
        }

        std::int64_t waitUs = remaining > 0 ? remaining : 0;
        if (queryTimeout >= 0) {
            const std::int64_t contextUs =
                static_cast<std::int64_t>(queryTimeout) * 1000;
            if (contextUs < waitUs) {
                waitUs = contextUs;
            }
        }
        if (timeoutMs == 0) {
            waitUs = 0;
        }
        std::int64_t pollMs = (waitUs + 999) / 1000;
        if (pollMs > G_MAXINT) {
            pollMs = G_MAXINT;
        }
        const gint rc = g_poll(fds.data(), static_cast<guint>(nFds),
                               static_cast<gint>(pollMs));
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return NIFEWEB_ERROR_INTERNAL;
        }
        const gboolean ready = g_main_context_check(
            context, priority, fds.data(), nFds);
        if (ready) {
            g_main_context_dispatch(context);
        }
        if (hasPendingActivity(host)) {
            return 1;
        }
        if (timeoutMs == 0) {
            return 0;
        }
        if (g_get_monotonic_time() >= deadline) {
            return 0;
        }
    }
}

} // namespace

extern "C" NIFEWEB_API std::int32_t nifeweb_abi_version(void) {
    return static_cast<std::int32_t>(NIFEWEB_ABI_VERSION);
}

extern "C" NIFEWEB_API std::uint64_t
nifeweb_host_create(const char *title, std::int32_t width, std::int32_t height,
                    const char *pack_path) {
    try {
        if (title == nullptr || pack_path == nullptr) {
            setTlsError("nifeweb_host_create: title and pack_path are required");
            return 0;
        }
        if (width < 1 || width > kMaxDimension || height < 1 ||
            height > kMaxDimension) {
            setTlsError("nifeweb_host_create: width and height must be 1..16384");
            return 0;
        }
        const std::size_t titleLength = std::strlen(title);
        if (titleLength > kMaxTitleBytes ||
            !nifeweb::isValidUtf8NoNul(
                {reinterpret_cast<const std::uint8_t *>(title), titleLength})) {
            setTlsError("nifeweb_host_create: title must be valid UTF-8 up to 4096 bytes");
            return 0;
        }
        if (pack_path[0] == '\0') {
            setTlsError("nifeweb_host_create: pack_path is empty");
            return 0;
        }

        auto host = std::make_shared<Host>();
        host->created_mono_ns = monotonicNs();

        const std::int64_t openStart = monotonicNs();
        try {
            auto mapping = std::make_shared<PackMapping>();
            openPackMapping(pack_path, *mapping);
            host->pack = std::move(mapping);
            host->allow_remote_frames =
                host->pack != nullptr &&
                host->pack->view.find("neat-frames.json") != nullptr;
        } catch (const std::exception &error) {
            host->pack_open_ns = static_cast<std::uint64_t>(
                std::max<std::int64_t>(0, monotonicNs() - openStart));
            setTlsError(std::string("pack error: ") + error.what());
            return 0;
        }
        host->pack_open_ns = static_cast<std::uint64_t>(
            std::max<std::int64_t>(0, monotonicNs() - openStart));

        if (!gtk_init_check(nullptr, nullptr)) {
            setTlsError(
                "GTK display unavailable (set DISPLAY or WAYLAND_DISPLAY)");
            return 0;
        }

        WebKitWebContext *context = webkit_web_context_new_ephemeral();
        if (context == nullptr) {
            setTlsError("failed to create ephemeral WebKit context");
            return 0;
        }
        host->context = context;
        webkit_web_context_set_cache_model(context,
                                           WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);
        WebKitSecurityManager *security =
            webkit_web_context_get_security_manager(context);
        if (security != nullptr) {
            webkit_security_manager_register_uri_scheme_as_secure(security,
                                                                  "nife");
            webkit_security_manager_register_uri_scheme_as_local(security,
                                                                 "nife");
        }
        auto *schemeData = new SchemeData{host.get()};
        host->scheme_data = schemeData;
        webkit_web_context_register_uri_scheme(context, "nife", onSchemeRequest,
                                               schemeData, destroySchemeData);

        GtkWidget *viewWidget = webkit_web_view_new_with_context(context);
        if (viewWidget == nullptr) {
            setTlsError("failed to create WebKit web view");
            return 0;
        }
        WebKitWebView *view = WEBKIT_WEB_VIEW(viewWidget);
        host->view = view;
        WebKitSettings *settings = webkit_web_view_get_settings(view);
        if (settings != nullptr) {
            webkit_settings_set_enable_developer_extras(settings, FALSE);
            webkit_settings_set_enable_write_console_messages_to_stdout(
                settings, FALSE);
            webkit_settings_set_enable_page_cache(settings, FALSE);
            webkit_settings_set_hardware_acceleration_policy(
                settings, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
        }
        WebKitUserContentManager *contentManager =
            webkit_web_view_get_user_content_manager(view);
        if (contentManager == nullptr) {
            setTlsError("failed to get WebKit user content manager");
            return 0;
        }
        g_signal_connect(contentManager, "script-message-received::nife",
                         G_CALLBACK(onScriptMessage), host.get());
        if (!webkit_user_content_manager_register_script_message_handler(
                contentManager, "nife")) {
            setTlsError("failed to register WebKit script message handler");
            return 0;
        }
        host->bridge_registered = true;
        WebKitUserScript *bridgeScript = webkit_user_script_new(
            kBridgeScript, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, nullptr, nullptr);
        if (bridgeScript == nullptr) {
            setTlsError("failed to create WebFrame bridge user script");
            return 0;
        }
        webkit_user_content_manager_add_script(contentManager, bridgeScript);
        webkit_user_script_unref(bridgeScript);
        g_signal_connect(view, "load-changed", G_CALLBACK(onLoadChanged),
                         host.get());
        g_signal_connect(view, "load-failed", G_CALLBACK(onLoadFailed),
                         host.get());
        g_signal_connect(view, "decide-policy", G_CALLBACK(onDecidePolicy),
                         host.get());
        g_signal_connect(view, "create", G_CALLBACK(onCreateWindow),
                         host.get());
        g_signal_connect(view, "close", G_CALLBACK(onViewClose), host.get());
        g_signal_connect(view, "web-process-terminated",
                         G_CALLBACK(onWebProcessTerminated), host.get());
        g_signal_connect(view, "permission-request",
                         G_CALLBACK(onPermissionRequest), host.get());

        GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        if (window == nullptr) {
            setTlsError("failed to create GTK window");
            return 0;
        }
        host->window = window;
        gtk_window_set_title(GTK_WINDOW(window), title);
        gtk_window_set_default_size(GTK_WINDOW(window), width, height);
        gtk_container_add(GTK_CONTAINER(window), viewWidget);
        g_signal_connect(window, "delete-event", G_CALLBACK(onWindowDelete),
                         host.get());
        g_signal_connect(window, "destroy", G_CALLBACK(onWindowDestroy),
                         host.get());
        gtk_widget_show_all(window);

        std::uint64_t handle = 0;
        {
            std::lock_guard<std::mutex> lock(g_registryMutex);
            do {
                handle = g_nextHandle++;
                if (handle == 0) {
                    handle = g_nextHandle++;
                }
            } while (g_hosts.find(handle) != g_hosts.end());
            g_hosts.emplace(handle, host);
        }
        g_last_startup_error.clear();
        return handle;
    } catch (const std::exception &error) {
        setTlsError(std::string("nifeweb_host_create: ") + error.what());
        return 0;
    } catch (...) {
        setTlsError("nifeweb_host_create: unknown internal error");
        return 0;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_host_load(std::uint64_t handle, const char *asset_path) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr || asset_path == nullptr) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        if (host->shutting_down || host->pack == nullptr ||
            host->view == nullptr || host->window == nullptr) {
            host->setError("host window is not available");
            return NIFEWEB_ERROR_INTERNAL;
        }
        const std::string_view asset(asset_path);
        if (asset.empty() || !nifeweb::isValidAssetPath(asset)) {
            host->setError("invalid asset path (must be canonical pack path)");
            return NIFEWEB_ERROR_POLICY;
        }
        if (host->pack->view.find(asset) == nullptr) {
            host->setError("asset not found in pack: " + std::string(asset));
            return NIFEWEB_ERROR_PACK;
        }
        host->pending_load_path.assign(asset);
        host->load_finish_ns = 0;
        host->page_loaded = false;
        std::string uri = "nife://app/";
        uri.append(asset);
        webkit_web_view_load_uri(host->view, uri.c_str());
        return NIFEWEB_OK;
    } catch (const std::exception &error) {
        setTlsError(std::string("nifeweb_host_load: ") + error.what());
        return NIFEWEB_ERROR_INTERNAL;
    } catch (...) {
        setTlsError("nifeweb_host_load: unknown internal error");
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_host_wait(std::uint64_t handle, std::int32_t timeout_ms) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr || timeout_ms < 0) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        return waitForActivity(*host, timeout_ms);
    } catch (...) {
        setTlsError("nifeweb_host_wait: internal error");
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_poll_event(std::uint64_t handle, void *out, std::int32_t capacity) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr || out == nullptr || capacity < 0) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        if (host->queue.empty()) {
            return 0;
        }
        const auto &frame = host->queue.front();
        if (frame.size() > static_cast<std::size_t>(capacity)) {
            return NIFEWEB_ERROR_BUFFER_TOO_SMALL;
        }
        std::memcpy(out, frame.data(), frame.size());
        const std::int32_t written = static_cast<std::int32_t>(frame.size());
        host->queue.pop();
        return written;
    } catch (...) {
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_last_error(std::uint64_t handle, char *out, std::int32_t capacity) {
    try {
        if (handle == 0) {
            return writeText(g_last_startup_error, out, capacity);
        }
        const auto host = lookupHost(handle);
        if (host == nullptr) {
            if (out != nullptr && capacity > 0) {
                out[0] = '\0';
            }
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        return writeText(host->last_error, out, capacity);
    } catch (...) {
        if (out != nullptr && capacity > 0) {
            out[0] = '\0';
        }
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_metrics(std::uint64_t handle, char *out, std::int32_t capacity) {
    try {
        if (out == nullptr || capacity < 0) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        const auto host = lookupHost(handle);
        if (host == nullptr) {
            if (capacity > 0) {
                out[0] = '\0';
            }
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        const std::uint64_t packEntries =
            host->pack != nullptr ? host->pack->view.entryCount : 0;
        const std::uint64_t packBytes =
            host->pack != nullptr ? host->pack->size : 0;
        const std::string json =
            "{\"abi_version\":3,\"asset_requests\":" +
            std::to_string(host->asset_requests) +
            ",\"asset_bytes\":" + std::to_string(host->asset_bytes) +
            ",\"asset_rejects\":" + std::to_string(host->asset_rejects) +
            ",\"asset_copies\":" + std::to_string(host->asset_copies) +
            ",\"events_queued\":" + std::to_string(host->queue.queued) +
            ",\"events_dropped\":" + std::to_string(host->queue.dropped) +
            ",\"pack_entries\":" + std::to_string(packEntries) +
            ",\"pack_bytes\":" + std::to_string(packBytes) +
            ",\"pack_open_ns\":" + std::to_string(host->pack_open_ns) +
            ",\"load_start_ns\":" + std::to_string(host->load_start_ns) +
            ",\"load_finish_ns\":" + std::to_string(host->load_finish_ns) +
            "}";
        return writeText(json, out, capacity);
    } catch (...) {
        if (out != nullptr && capacity > 0) {
            out[0] = '\0';
        }
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_host_poll_message(std::uint64_t handle, char *out,
                          std::int32_t capacity) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr || out == nullptr || capacity < 0) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        if (capacity > 0) {
            out[0] = '\0';
        }
        if (host->messages.empty()) {
            return 0;
        }
        const auto written = writeText(host->messages.front(), out, capacity);
        if (written > 0) {
            host->messages.pop();
        }
        return written;
    } catch (...) {
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_host_send_buffer(std::uint64_t handle, const void *data,
                         std::int32_t length) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr || data == nullptr || length < 0 ||
            static_cast<std::uint32_t>(length) > NIFEWEB_MESSAGE_MAX_SIZE) {
            if (host != nullptr) {
                host->setError(
                    "nifeweb_host_send_buffer: invalid data or length");
            }
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        const std::string_view message(static_cast<const char *>(data),
                                       static_cast<std::size_t>(length));
        if (length > 0 &&
            !nifeweb::isValidUtf8NoNul(
                {reinterpret_cast<const std::uint8_t *>(data),
                 static_cast<std::size_t>(length)})) {
            host->setError(
                "nifeweb_host_send_buffer: message is not valid UTF-8 without NUL");
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        if (host->shutting_down || host->close_requested || host->view == nullptr ||
            host->window == nullptr || !host->page_loaded) {
            host->setError(
                "nifeweb_host_send_buffer: no loaded page is available");
            return NIFEWEB_ERROR_INTERNAL;
        }
        if (host->pending_sends >= kMaxQueuedMessages ||
            host->pending_send_bytes + message.size() > kMaxQueuedMessageBytes) {
            host->setError("nifeweb_host_send_buffer: send queue full");
            return NIFEWEB_ERROR_INTERNAL;
        }
        std::string script =
            "(function(){if(typeof window.__nifeReceive===\"function\")"
            "{window.__nifeReceive(";
        script += jsStringLiteral(message);
        script += ");}})();";
        struct PendingSend {
            std::weak_ptr<Host> owner;
            std::size_t bytes;
        };
        auto *pending = new PendingSend{host, message.size()};
        ++host->pending_sends;
        host->pending_send_bytes += message.size();
        webkit_web_view_evaluate_javascript(
            host->view, script.c_str(), static_cast<gssize>(script.size()),
            nullptr, nullptr, nullptr,
            [](GObject *, GAsyncResult *, gpointer user_data) {
                std::unique_ptr<PendingSend> send(static_cast<PendingSend *>(user_data));
                if (auto owner = send->owner.lock()) {
                    --owner->pending_sends;
                    owner->pending_send_bytes -= send->bytes;
                }
            }, pending);
        return NIFEWEB_OK;
    } catch (const std::exception &error) {
        setTlsError(std::string("nifeweb_host_send_buffer: ") + error.what());
        return NIFEWEB_ERROR_INTERNAL;
    } catch (...) {
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_set_decorations(std::uint64_t handle,
                               std::int32_t decorations) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        return windowSetDecorations(*host, decorations);
    } catch (...) {
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_set_title(std::uint64_t handle, const char *title) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        return windowSetTitle(*host, title);
    } catch (...) {
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_minimize(std::uint64_t handle) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        return windowMinimize(*host);
    } catch (...) {
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_toggle_maximize(std::uint64_t handle) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        return windowToggleMaximize(*host);
    } catch (...) {
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_begin_move(std::uint64_t handle) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        return windowBeginMove(*host);
    } catch (...) {
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_request_close(std::uint64_t handle) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        return windowRequestClose(*host);
    } catch (...) {
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API std::int32_t
nifeweb_window_begin_resize(std::uint64_t handle, std::int32_t edge) {
    try {
        const auto host = lookupHost(handle);
        if (host == nullptr) {
            return NIFEWEB_ERROR_INVALID_ARGUMENT;
        }
        return windowBeginResize(*host, edge);
    } catch (...) {
        return NIFEWEB_ERROR_INTERNAL;
    }
}

extern "C" NIFEWEB_API void nifeweb_host_destroy(std::uint64_t handle) {
    try {
        if (handle == 0) {
            return;
        }
        std::shared_ptr<Host> host;
        {
            std::lock_guard<std::mutex> lock(g_registryMutex);
            const auto it = g_hosts.find(handle);
            if (it == g_hosts.end()) {
                return;
            }
            host = std::move(it->second);
            g_hosts.erase(it);
        }
        if (host != nullptr) {
            host->shutdown();
        }
    } catch (...) {
    }
}
