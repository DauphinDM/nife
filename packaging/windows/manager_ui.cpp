#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <windowsx.h>

#include "manager_core.h"

#include <algorithm>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
constexpr UINT WM_MANAGER_DONE = WM_APP + 11;
constexpr UINT WM_MANAGER_PROGRESS = WM_APP + 12;
constexpr int ID_ROOT = 1001;
constexpr int ID_RELEASE = 1002;
constexpr int ID_COMPONENTS = 1003;
constexpr int ID_REFRESH = 1004;
constexpr int ID_INSTALL = 1005;
constexpr int ID_REPAIR = 1006;
constexpr int ID_UNINSTALL = 1007;
constexpr int ID_DEFAULT = 1008;
constexpr int ID_OPEN = 1009;
constexpr int ID_STATUS = 1010;
constexpr int ID_NOTES = 1011;
constexpr int ID_PROGRESS = 1012;

const COLORREF background = RGB(31, 34, 42);
const COLORREF panel = RGB(38, 42, 51);
const COLORREF foreground = RGB(244, 241, 234);
const COLORREF muted = RGB(190, 196, 209);
const COLORREF accent = RGB(255, 138, 76);

struct Result {
    enum class Kind { Refresh, Catalog, Action } kind = Kind::Refresh;
    bool ok = false;
    std::wstring error;
    std::wstring action;
    std::vector<nife_manager::Release> releases;
    std::vector<nife_manager::InstalledVersion> installed;
    nife_manager::Catalog catalog;
    bool hasCatalog = false;
    bool hasInstalled = false;
};

struct State {
    HWND window = nullptr;
    HWND root = nullptr;
    HWND releases = nullptr;
    HWND components = nullptr;
    HWND status = nullptr;
    HWND notes = nullptr;
    HWND progress = nullptr;
    HWND install = nullptr;
    HWND repair = nullptr;
    HWND uninstall = nullptr;
    HWND makeDefault = nullptr;
    HWND refresh = nullptr;
    HWND open = nullptr;
    HWND title = nullptr;
    HWND subtitle = nullptr;
    HWND rootLabel = nullptr;
    HWND releaseLabel = nullptr;
    HWND componentsLabel = nullptr;
    HWND notesLabel = nullptr;
    HFONT font = nullptr;
    std::thread worker;
    std::vector<nife_manager::Release> releaseData;
    std::vector<nife_manager::InstalledVersion> installedData;
    nife_manager::Catalog catalog;
    std::vector<bool> selected;
    bool busy = false;
    bool closing = false;
    bool hasCatalog = false;
};

std::wstring controlText(HWND control) {
    const int size = GetWindowTextLengthW(control);
    std::wstring value(static_cast<size_t>(size) + 1, L'\0');
    GetWindowTextW(control, value.data(), size + 1);
    value.resize(size);
    return value;
}

std::wstring releaseLabel(const nife_manager::Release& release) {
    std::wstring label = release.id == L"nightly" ? L"Nightly preview" : L"Nife " + release.id;
    if (release.isNightly()) label += L"  •  NIGHTLY";
    else label += L"  •  STABLE";
    return label;
}

int selectedReleaseIndex(const State& state) {
    return static_cast<int>(SendMessageW(state.releases, CB_GETCURSEL, 0, 0));
}

const nife_manager::Release* selectedRelease(const State& state) {
    const int index = selectedReleaseIndex(state);
    if (index < 0 || static_cast<size_t>(index) >= state.releaseData.size()) return nullptr;
    return &state.releaseData[static_cast<size_t>(index)];
}

bool isInstalled(const State& state, const std::wstring& id) {
    return std::any_of(state.installedData.begin(), state.installedData.end(),
                       [&](const auto& item) { return item.id == id; });
}

bool isDefault(const State& state, const std::wstring& id) {
    return std::any_of(state.installedData.begin(), state.installedData.end(),
                       [&](const auto& item) { return item.id == id && item.isDefault; });
}

void setStatus(State& state, const std::wstring& text) {
    SetWindowTextW(state.status, text.c_str());
}

void setBusy(State& state, bool busy) {
    state.busy = busy;
    EnableWindow(state.refresh, !busy);
    EnableWindow(state.root, !busy);
    EnableWindow(state.install, !busy && selectedRelease(state) != nullptr && state.hasCatalog);
    EnableWindow(state.repair, !busy && selectedRelease(state) != nullptr &&
                               isInstalled(state, selectedRelease(state)->id));
    EnableWindow(state.uninstall, !busy && selectedRelease(state) != nullptr &&
                                 isInstalled(state, selectedRelease(state)->id));
    EnableWindow(state.makeDefault, !busy && selectedRelease(state) != nullptr &&
                                   isInstalled(state, selectedRelease(state)->id));
    EnableWindow(state.open, !busy);
    EnableWindow(state.releases, !busy);
    EnableWindow(state.components, !busy && state.hasCatalog);
}

void updateComponentRows(State& state);

void setComponentSelected(State& state, size_t index, bool selected) {
    if (index >= state.selected.size()) return;
    if (selected) {
        state.selected[index] = true;
        for (const auto& dependency : state.catalog.components[index].dependencies) {
            const auto found = std::find_if(state.catalog.components.begin(), state.catalog.components.end(),
                [&](const auto& item) { return item.id == dependency; });
            if (found != state.catalog.components.end())
                setComponentSelected(state, static_cast<size_t>(found - state.catalog.components.begin()), true);
        }
        return;
    }
    for (size_t i = 0; i < state.catalog.components.size(); ++i) {
        if (!state.selected[i] || i == index) continue;
        const auto& dependencies = state.catalog.components[i].dependencies;
        if (std::find(dependencies.begin(), dependencies.end(), state.catalog.components[index].id) != dependencies.end())
            return;
    }
    state.selected[index] = false;
}

void toggleComponent(State& state, size_t index) {
    if (index >= state.selected.size()) return;
    setComponentSelected(state, index, !state.selected[index]);
    updateComponentRows(state);
    SendMessageW(state.components, LB_SETCURSEL, index, 0);
}

void updateComponentRows(State& state) {
    SendMessageW(state.components, LB_RESETCONTENT, 0, 0);
    if (!state.hasCatalog) return;
    state.selected.resize(state.catalog.components.size());
    int horizontalExtent = 0;
    for (size_t i = 0; i < state.catalog.components.size(); ++i) {
        const auto& component = state.catalog.components[i];
        std::wstring row = state.selected[i] ? L"[✓] " : L"[ ] ";
        row += component.name;
        if (!component.group.empty()) row += L"  ·  " + component.group;
        if (!component.description.empty()) row += L"   —   " + component.description;
        horizontalExtent = std::max(horizontalExtent, std::min(4096, static_cast<int>(row.size() * 8)));
        SendMessageW(state.components, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.c_str()));
    }
    SendMessageW(state.components, LB_SETHORIZONTALEXTENT, horizontalExtent + 24, 0);
}

void updateSelectionForInstalled(State& state) {
    state.selected.assign(state.catalog.components.size(), false);
    const auto* release = selectedRelease(state);
    if (release == nullptr) return;
    for (const auto& installed : state.installedData) {
        if (installed.id != release->id) continue;
        for (size_t i = 0; i < state.catalog.components.size(); ++i) {
            const auto& c = state.catalog.components[i];
            state.selected[i] = std::find(installed.components.begin(), installed.components.end(), c.id) != installed.components.end();
        }
        break;
    }
}

void postResult(HWND window, Result* result) {
    if (!PostMessageW(window, WM_MANAGER_DONE, 0, reinterpret_cast<LPARAM>(result))) delete result;
}

void postProgress(HWND window, const nife_manager::Progress& progress) {
    auto* copy = new std::wstring(progress.message);
    if (!PostMessageW(window, WM_MANAGER_PROGRESS, 0, reinterpret_cast<LPARAM>(copy))) delete copy;
}

template <class Work>
void startWorker(State& state, Work work) {
    if (state.busy) return;
    if (state.worker.joinable()) state.worker.join();
    setBusy(state, true);
    SendMessageW(state.progress, PBM_SETPOS, 0, 0);
    try {
        const HWND window = state.window;
        state.worker = std::thread([window, work = std::move(work)]() mutable {
            auto result = std::make_unique<Result>();
            try {
                work(*result);
            } catch (...) {
                result->ok = false;
                result->error = L"Unexpected manager error.";
            }
            postResult(window, result.release());
        });
    } catch (...) {
        setBusy(state, false);
        setStatus(state, L"Could not start background operation.");
    }
}

void startRefresh(State& state) {
    const auto root = controlText(state.root);
    setStatus(state, L"Checking GitHub Releases…");
    startWorker(state, [root](Result& result) {
        result.kind = Result::Kind::Refresh;
        nife_manager::Manager manager;
        std::wstring error;
        if (!manager.loadConfig(error) || !manager.setRoot(root, error) || !manager.saveConfig(error) ||
            !manager.fetchReleases(result.releases, error) || !manager.scanInstalled(result.installed, error)) {
            result.error = std::move(error);
            return;
        }
        result.ok = true;
        result.hasInstalled = true;
    });
}

void startCatalog(State& state) {
    const auto* selected = selectedRelease(state);
    if (selected == nullptr) return;
    const auto release = *selected;
    const auto root = controlText(state.root);
    state.hasCatalog = false;
    state.catalog = {};
    state.selected.clear();
    updateComponentRows(state);
    setBusy(state, state.busy);
    setStatus(state, L"Loading component catalog…");
    startWorker(state, [release, root](Result& result) {
        result.kind = Result::Kind::Catalog;
        nife_manager::Manager manager;
        std::wstring error;
        if (!manager.setRoot(root, error) || !manager.fetchCatalog(release, result.catalog, error) ||
            !manager.scanInstalled(result.installed, error)) {
            result.error = std::move(error);
            return;
        }
        result.ok = true;
        result.hasCatalog = true;
        result.hasInstalled = true;
    });
}

void startAction(State& state, const std::wstring& action) {
    const auto* current = selectedRelease(state);
    if (current == nullptr) return;
    const auto release = *current;
    const auto root = controlText(state.root);
    const HWND window = state.window;
    std::vector<std::wstring> desired;
    if (action == L"install") {
        for (size_t i = 0; i < state.catalog.components.size(); ++i)
            if (i < state.selected.size() && state.selected[i]) desired.push_back(state.catalog.components[i].id);
    }
    setStatus(state, action == L"install" ? L"Preparing installation…" : L"Working…");
    startWorker(state, [release, root, action, desired, window](Result& result) {
        result.kind = Result::Kind::Action;
        result.action = action;
        nife_manager::Manager manager;
        std::wstring error;
        if (!manager.setRoot(root, error)) {
            result.error = std::move(error);
            return;
        }
        bool ok = false;
        if (action == L"install") {
            std::vector<nife_manager::Release> releases;
            if (!manager.fetchReleases(releases, error)) {
                result.error = std::move(error);
                return;
            }
            const auto it = std::find_if(releases.begin(), releases.end(), [&](const auto& item) { return item.id == release.id; });
            if (it == releases.end()) {
                result.error = L"Selected release is no longer available. Refresh and retry.";
                return;
            }
            ok = manager.install(*it, desired, [&](const auto& p) { postProgress(window, p); }, error);
        } else if (action == L"repair") {
            ok = manager.repair(release, [&](const auto& p) { postProgress(window, p); }, error);
        } else if (action == L"uninstall") {
            ok = manager.uninstall(release.id, error);
        } else if (action == L"default") {
            ok = manager.setDefault(release.id, error);
        } else if (action == L"open") {
            ok = manager.openRoot(error);
        }
        result.ok = ok;
        result.error = std::move(error);
        if (ok && action != L"open") {
            std::wstring ignored;
            if (manager.scanInstalled(result.installed, ignored)) result.hasInstalled = true;
            result.hasCatalog = manager.fetchCatalog(release, result.catalog, ignored);
        }
    });
}

void updateButtons(State& state) {
    setBusy(state, state.busy);
    if (!state.busy) {
        EnableWindow(state.install, selectedRelease(state) != nullptr && state.hasCatalog);
        EnableWindow(state.repair, selectedRelease(state) != nullptr && isInstalled(state, selectedRelease(state)->id));
        EnableWindow(state.uninstall, selectedRelease(state) != nullptr && isInstalled(state, selectedRelease(state)->id));
        EnableWindow(state.makeDefault, selectedRelease(state) != nullptr && isInstalled(state, selectedRelease(state)->id));
    }
}

void populateReleases(State& state) {
    SendMessageW(state.releases, CB_RESETCONTENT, 0, 0);
    for (const auto& release : state.releaseData) {
        const auto label = releaseLabel(release);
        SendMessageW(state.releases, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    int choice = 0;
    for (size_t i = 0; i < state.releaseData.size(); ++i) {
        if (!state.releaseData[i].isNightly()) { choice = static_cast<int>(i); break; }
    }
    if (!state.releaseData.empty()) SendMessageW(state.releases, CB_SETCURSEL, choice, 0);
}

HWND addLabel(HWND parent, HINSTANCE instance, const wchar_t* text, int x, int y, int w, int h, int id = 0) {
    HWND label = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE, x, y, w, h,
                                 parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    return label;
}

void layoutControls(State& state, int width, int height) {
    constexpr int margin = 24;
    constexpr int gap = 8;
    const int content = std::max(320, width - margin * 2);
    const int buttonY = std::max(250, height - 42);
    const int statusY = buttonY - 42;
    const bool compact = height < 560;
    const int notesHeight = compact ? 0 : 64;
    const int notesLabelY = statusY - 22 - notesHeight - (compact ? 0 : 22);
    const int notesY = notesLabelY + 22;
    const int listBottom = compact ? statusY - 10 : notesLabelY - 8;
    const int right = width - margin;
    MoveWindow(state.title, margin, 14, content, 30, TRUE);
    MoveWindow(state.subtitle, margin + 2, 44, content, 20, TRUE);
    MoveWindow(state.rootLabel, margin, 74, content, 18, TRUE);
    MoveWindow(state.root, margin, 94, std::max(160, content - 120), 28, TRUE);
    MoveWindow(state.open, right - 112, 94, 112, 28, TRUE);
    MoveWindow(state.releaseLabel, margin, 132, content, 18, TRUE);
    MoveWindow(state.releases, margin, 153, std::max(200, content - 230), 28, TRUE);
    MoveWindow(state.refresh, right - 102, 153, 102, 28, TRUE);
    MoveWindow(state.componentsLabel, margin, 190, content, 18, TRUE);
    MoveWindow(state.components, margin, 212, content, std::max(36, listBottom - 212), TRUE);
    ShowWindow(state.notesLabel, compact ? SW_HIDE : SW_SHOW);
    ShowWindow(state.notes, compact ? SW_HIDE : SW_SHOW);
    if (!compact) {
        MoveWindow(state.notesLabel, margin, notesLabelY, content, 18, TRUE);
        MoveWindow(state.notes, margin, notesY, content, notesHeight, TRUE);
    }
    MoveWindow(state.status, margin, statusY, content, 18, TRUE);
    MoveWindow(state.progress, margin, buttonY - 19, content, 10, TRUE);
    const int totalButtons = 150 + 86 + 142 + 118 + gap * 3;
    const int extra = std::max(0, content - totalButtons);
    int x = margin;
    MoveWindow(state.install, x, buttonY, 150, 34, TRUE); x += 150 + gap;
    MoveWindow(state.repair, x, buttonY, 86, 34, TRUE); x += 86 + gap;
    MoveWindow(state.uninstall, x, buttonY, 142, 34, TRUE); x += 142 + gap;
    MoveWindow(state.makeDefault, x, buttonY, 118 + extra, 34, TRUE);
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    State* state = reinterpret_cast<State*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = static_cast<State*>(create->lpCreateParams);
        state->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    }
    if (state == nullptr) return DefWindowProcW(window, message, wParam, lParam);

    switch (message) {
    case WM_CREATE: {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        HINSTANCE instance = create->hInstance;
        state->title = addLabel(window, instance, L"Nife Installation Manager", 28, 20, 650, 38);
        state->subtitle = addLabel(window, instance, L"Stable and nightly toolchains · choose only components you need", 30, 58, 700, 24);
        state->rootLabel = addLabel(window, instance, L"Install location", 30, 104, 120, 22);
        nife_manager::Manager configured;
        std::wstring configError;
        if (!configured.loadConfig(configError)) configError.clear();
        const auto initialRoot = configured.root().empty() ? nife_manager::defaultRootPath() : configured.root();
        state->root = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", initialRoot.c_str(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 30, 128, 690, 30,
            window, reinterpret_cast<HMENU>(ID_ROOT), instance, nullptr);
        state->open = CreateWindowExW(0, L"BUTTON", L"Open folder", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
            732, 128, 128, 30, window, reinterpret_cast<HMENU>(ID_OPEN), instance, nullptr);
        state->releaseLabel = addLabel(window, instance, L"Available releases", 30, 178, 210, 24);
        state->releases = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
            30, 205, 470, 240, window, reinterpret_cast<HMENU>(ID_RELEASE), instance, nullptr);
        state->refresh = CreateWindowExW(0, L"BUTTON", L"Refresh", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
            520, 205, 110, 30, window, reinterpret_cast<HMENU>(ID_REFRESH), instance, nullptr);
        state->makeDefault = CreateWindowExW(0, L"BUTTON", L"Set default", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
            645, 205, 130, 30, window, reinterpret_cast<HMENU>(ID_DEFAULT), instance, nullptr);
        state->componentsLabel = addLabel(window, instance, L"Components and standard libraries", 30, 258, 380, 24);
        state->components = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
            30, 286, 830, 230, window, reinterpret_cast<HMENU>(ID_COMPONENTS), instance, nullptr);
        state->notesLabel = addLabel(window, instance, L"Release notes", 30, 532, 190, 24);
        state->notes = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
            30, 558, 830, 72, window, reinterpret_cast<HMENU>(ID_NOTES), instance, nullptr);
        state->status = CreateWindowExW(0, L"STATIC", L"Checking releases…", WS_CHILD | WS_VISIBLE,
            30, 642, 560, 24, window, reinterpret_cast<HMENU>(ID_STATUS), instance, nullptr);
        state->progress = CreateWindowExW(0, PROGRESS_CLASSW, L"", WS_CHILD | WS_VISIBLE,
            30, 669, 830, 14, window, reinterpret_cast<HMENU>(ID_PROGRESS), instance, nullptr);
        state->install = CreateWindowExW(0, L"BUTTON", L"Install / Modify", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
            30, 700, 170, 38, window, reinterpret_cast<HMENU>(ID_INSTALL), instance, nullptr);
        state->repair = CreateWindowExW(0, L"BUTTON", L"Repair", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
            212, 700, 112, 38, window, reinterpret_cast<HMENU>(ID_REPAIR), instance, nullptr);
        state->uninstall = CreateWindowExW(0, L"BUTTON", L"Uninstall version", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
            336, 700, 160, 38, window, reinterpret_cast<HMENU>(ID_UNINSTALL), instance, nullptr);
        state->font = CreateFontW(-19, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        for (HWND child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(state->font), TRUE);
        SendMessageW(state->progress, PBM_SETRANGE32, 0, 100);
        RECT client{};
        GetClientRect(window, &client);
        layoutControls(*state, client.right, client.bottom);
        startRefresh(*state);
        return 0;
    }
    case WM_SIZE:
        if (state->title != nullptr)
            layoutControls(*state, LOWORD(lParam), HIWORD(lParam));
        return 0;
    case WM_MANAGER_PROGRESS: {
        std::unique_ptr<std::wstring> text(reinterpret_cast<std::wstring*>(lParam));
        setStatus(*state, *text);
        SendMessageW(state->progress, PBM_STEPIT, 0, 0);
        return 0;
    }
    case WM_MANAGER_DONE: {
        std::unique_ptr<Result> result(reinterpret_cast<Result*>(lParam));
        if (state->worker.joinable()) state->worker.join();
        setBusy(*state, false);
        if (!result->ok) {
            setStatus(*state, result->error.empty() ? L"Operation failed." : result->error);
            updateButtons(*state);
            return 0;
        }
        if (result->kind == Result::Kind::Refresh) {
            state->releaseData = std::move(result->releases);
            state->installedData = std::move(result->installed);
            populateReleases(*state);
            SetWindowTextW(state->notes, L"Select a release to review its notes and components.\r\nStable releases are immutable; Nightly tracks development.");
            if (!state->releaseData.empty()) startCatalog(*state);
            else setStatus(*state, L"No stable or nightly releases found.");
        } else if (result->kind == Result::Kind::Catalog || result->hasCatalog) {
            state->catalog = std::move(result->catalog);
            state->hasCatalog = true;
            state->installedData = std::move(result->installed);
            updateSelectionForInstalled(*state);
            updateComponentRows(*state);
            const auto* release = selectedRelease(*state);
            if (release != nullptr) SetWindowTextW(state->notes, release->notes.c_str());
            setStatus(*state, isInstalled(*state, selectedRelease(*state)->id) ? L"Version is installed. Change components or choose an action." : L"Choose components, then select Install / Modify.");
            updateButtons(*state);
        } else {
            if (result->hasInstalled) state->installedData = std::move(result->installed);
            if (result->hasCatalog) {
                state->catalog = std::move(result->catalog);
                state->hasCatalog = true;
                updateSelectionForInstalled(*state);
                updateComponentRows(*state);
            }
            setStatus(*state, result->action == L"open" ? L"Opened installation folder." : L"Operation completed.");
            updateButtons(*state);
        }
        return 0;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        if (id == ID_REFRESH && HIWORD(wParam) == BN_CLICKED) {
            startRefresh(*state);
        } else if (id == ID_RELEASE && HIWORD(wParam) == CBN_SELCHANGE) {
            const auto* release = selectedRelease(*state);
            if (release != nullptr) SetWindowTextW(state->notes, release->notes.c_str());
            startCatalog(*state);
        } else if (id == ID_COMPONENTS && HIWORD(wParam) == LBN_DBLCLK) {
            const int item = static_cast<int>(SendMessageW(state->components, LB_GETCURSEL, 0, 0));
            if (item >= 0) toggleComponent(*state, static_cast<size_t>(item));
        } else if (id == ID_INSTALL && HIWORD(wParam) == BN_CLICKED) {
            startAction(*state, L"install");
        } else if (id == ID_REPAIR && HIWORD(wParam) == BN_CLICKED) {
            startAction(*state, L"repair");
        } else if (id == ID_UNINSTALL && HIWORD(wParam) == BN_CLICKED) {
            if (MessageBoxW(window, L"Remove this Nife version and its selected components?", L"Nife Installation Manager", MB_YESNO | MB_ICONWARNING) == IDYES)
                startAction(*state, L"uninstall");
        } else if (id == ID_DEFAULT && HIWORD(wParam) == BN_CLICKED) {
            startAction(*state, L"default");
        } else if (id == ID_OPEN && HIWORD(wParam) == BN_CLICKED) {
            startAction(*state, L"open");
        } else if (id == ID_ROOT && HIWORD(wParam) == EN_KILLFOCUS) {
            if (!state->busy) startRefresh(*state);
        }
        return 0;
    }
    case WM_CLOSE:
        state->closing = true;
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        state->closing = true;
        if (state->worker.joinable()) state->worker.join();
        if (state->font) DeleteObject(state->font);
        PostQuitMessage(0);
        return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, foreground);
        SetBkColor(dc, message == WM_CTLCOLORSTATIC ? background : panel);
        static HBRUSH bg = CreateSolidBrush(background);
        static HBRUSH card = CreateSolidBrush(panel);
        return reinterpret_cast<LRESULT>(message == WM_CTLCOLORSTATIC ? bg : card);
    }
    case WM_DRAWITEM: {
        auto* draw = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (draw->CtlID != ID_COMPONENTS || draw->itemID == static_cast<UINT>(-1)) break;
        const size_t index = draw->itemID;
        FillRect(draw->hDC, &draw->rcItem, GetSysColorBrush((draw->itemState & ODS_SELECTED) ? COLOR_HIGHLIGHT : COLOR_WINDOW));
        SetBkMode(draw->hDC, TRANSPARENT);
        SetTextColor(draw->hDC, (draw->itemState & ODS_SELECTED) ? GetSysColor(COLOR_HIGHLIGHTTEXT) : foreground);
        wchar_t text[2048]{};
        SendMessageW(draw->hwndItem, LB_GETTEXT, draw->itemID, reinterpret_cast<LPARAM>(text));
        TextOutW(draw->hDC, draw->rcItem.left + 8, draw->rcItem.top + 4, text, lstrlenW(text));
        if (draw->itemState & ODS_FOCUS) DrawFocusRect(draw->hDC, &draw->rcItem);
        return TRUE;
    }
    case WM_KEYDOWN:
        if (wParam == VK_SPACE && GetFocus() == state->components) {
            const int item = static_cast<int>(SendMessageW(state->components, LB_GETCURSEL, 0, 0));
            if (item >= 0) toggleComponent(*state, static_cast<size_t>(item));
            return 0;
        }
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}
}

int runManagerGui(HINSTANCE instance, int show) {
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_PROGRESS_CLASS};
    InitCommonControlsEx(&controls);
    State state;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = instance;
    wc.lpfnWndProc = windowProc;
    wc.lpszClassName = L"NifeInstallationManagerWindow";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(background);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    if (!RegisterClassExW(&wc)) return 1;
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"Nife Installation Manager",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 910, 790,
        nullptr, nullptr, instance, &state);
    if (!window) return 1;
    ShowWindow(window, show);
    UpdateWindow(window);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}
