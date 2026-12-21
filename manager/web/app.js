"use strict";

(function () {
  const STANDARD_ORDER = ["compiler", "examples", "engine", "docs"];
  const OPERATIONS = new Set(["install", "repair", "uninstall", "set_default"]);

  let bridge = null;
  let partialReply = "";

  const state = {
    releases: [],
    installed: [],
    snapshotLoaded: false,
    root: "",
    defaultVersion: "",
    selected: "",
    catalogs: new Map(),
    catalogErrors: new Map(),
    selection: new Set(),
    pending: new Map(),
    nextId: 1,
    banner: null,
    uninstallArmed: false,
    uninstallTimer: 0,
    toastTimer: 0,
    statusMessage: "Starting…",
  };

  const el = {};

  function init() {
    cacheElements();
    bindEvents();
    renderAll();

    bridge = window.nife || null;
    if (!bridge || typeof bridge.send !== "function") {
      showBanner(
        "bridge",
        "Native bridge unavailable. Open this page inside Nife.WebFrame.",
        "error",
        "Dismiss",
        () => clearBanner()
      );
      setStatus("Native bridge unavailable");
      return;
    }
    bridge.onmessage = handleRawMessage;

    request("snapshot", {}, { status: "Checking installed versions…" });
    request("refresh", {}, { status: "Loading releases…" });
  }

  function cacheElements() {
    const ids = {
      app: "app",
      releaseList: "release-list",
      sidebarRoot: "sidebar-root",
      refreshReleases: "refresh-releases",
      releaseTitle: "release-title",
      releaseBadges: "release-badges",
      releaseMeta: "release-meta",
      releaseNotes: "release-notes",
      banner: "banner",
      bannerText: "banner-text",
      bannerAction: "banner-action",
      componentList: "component-list",
      selectAll: "select-all",
      openFolder: "open-folder",
      refreshRoot: "refresh-root",
      rootPath: "root-path",
      rootHint: "root-hint",
      statusText: "status-text",
      progress: "progress",
      setDefault: "set-default",
      uninstall: "uninstall",
      repair: "repair",
      install: "install",
      toast: "toast",
    };
    for (const [key, id] of Object.entries(ids)) {
      el[key] = document.getElementById(id);
    }
  }

  function bindEvents() {
    el.refreshReleases.addEventListener("click", refreshReleases);
    el.refreshRoot.addEventListener("click", refreshRoot);
    el.openFolder.addEventListener("click", openFolder);
    el.install.addEventListener("click", doInstall);
    el.repair.addEventListener("click", doRepair);
    el.uninstall.addEventListener("click", doUninstall);
    el.setDefault.addEventListener("click", doSetDefault);
    el.selectAll.addEventListener("click", toggleAll);

    el.releaseList.addEventListener("click", (event) => {
      const item = event.target.closest(".release-item");
      if (!item || item.disabled) return;
      selectRelease(item.dataset.id);
    });

    el.bannerAction.addEventListener("click", () => {
      const action = state.banner && state.banner.action;
      if (typeof action === "function") action();
    });
  }

  // ---------------------------------------------------------------------
  // Messaging
  // ---------------------------------------------------------------------

  function request(command, payload, meta) {
    if (!bridge || typeof bridge.send !== "function") return 0;
    const options = meta || {};
    const id = state.nextId++;
    const message = Object.assign({ id, command }, payload || {});
    state.pending.set(id, Object.assign({ kind: command }, options));
    if (options.status) setStatus(options.status);
    if (OPERATIONS.has(command)) startProgress();
    renderBusy();
    try {
      bridge.send(JSON.stringify(message));
    } catch (error) {
      state.pending.delete(id);
      if (!hasPendingOperation()) stopProgress();
      showToast("Could not send the " + command + " request", "error");
      renderBusy();
      return 0;
    }
    return id;
  }

  function handleRawMessage(raw) {
    let message = raw;
    if (typeof raw === "string") {
      if (raw.startsWith("+")) {
        partialReply += raw.slice(1);
        return;
      }
      const reply = raw.startsWith(".") ? partialReply + raw.slice(1) : raw;
      partialReply = "";
      try {
        message = JSON.parse(reply);
      } catch (error) {
        showToast("Helper returned malformed JSON", "error");
        return;
      }
    }
    if (!message || typeof message !== "object") return;
    if (message.event === "progress") {
      handleProgress(message);
      return;
    }
    if (typeof message.id !== "number") return;
    const pending = state.pending.get(message.id);
    if (!pending) return;
    state.pending.delete(message.id);
    if (!isBusy()) stopProgress();
    if (message.ok === true) {
      handleSuccess(pending, message.data && typeof message.data === "object" ? message.data : {});
    } else {
      const text = typeof message.error === "string" && message.error ? message.error : "Unknown error";
      handleFailure(pending, text);
    }
    renderBusy();
  }

  function handleProgress(message) {
    const op = prettify(message.operation || "working");
    const phase = message.phase ? prettify(message.phase) : "";
    let text = op + "…";
    if (phase) text += " " + phase;
    if (typeof message.message === "string" && message.message) text += " — " + message.message;
    setStatus(text);

    const total = Number(message.total);
    const done = Number(message.done);
    el.progress.classList.remove("hidden");
    if (Number.isFinite(total) && total > 0) {
      const clamped = Math.min(Math.max(Number.isFinite(done) ? done : 0, 0), total);
      el.progress.max = total;
      el.progress.value = clamped;
    } else {
      el.progress.max = 1;
      el.progress.removeAttribute("value");
    }
  }

  function handleSuccess(pending, data) {
    switch (pending.kind) {
      case "snapshot":
        applySnapshot(data);
        if (pending.manual) showToast("Installed versions refreshed", "ok");
        setStatus(idleStatus());
        clearBannerKind("snapshot");
        break;
      case "refresh":
        applyReleases(data);
        if (pending.manual) showToast("Releases refreshed", "ok");
        setStatus(idleStatus());
        clearBannerKind("refresh");
        break;
      case "catalog":
        applyCatalog(pending.version, data);
        if (!hasPendingOperation()) setStatus(idleStatus());
        clearBannerKind("catalog");
        break;
      case "open_folder":
        showToast("Opened the install folder", "ok");
        setStatus(idleStatus());
        break;
      case "install":
      case "repair":
      case "uninstall":
      case "set_default":
        finishOperation(pending, data);
        break;
      default:
        break;
    }
  }

  function handleFailure(pending, message) {
    switch (pending.kind) {
      case "snapshot":
        showBanner(
          "snapshot",
          "Couldn't read installed versions: " + message,
          "error",
          "Retry",
          () => {
            clearBannerKind("snapshot");
            request("snapshot", {}, { manual: true, status: "Checking installed versions…" });
          }
        );
        setStatus("Could not read installed versions");
        renderAll();
        break;
      case "refresh":
        state.refreshFailed = true;
        showBanner(
          "refresh",
          "Couldn't load releases: " + message,
          "error",
          "Retry",
          () => {
            clearBannerKind("refresh");
            request("refresh", {}, { manual: true, status: "Loading releases…" });
          }
        );
        setStatus(
          state.releases.length || state.installed.length
            ? "Could not refresh releases — showing available data"
            : "Could not load releases"
        );
        renderAll();
        break;
      case "catalog":
        state.catalogErrors.set(pending.version, message);
        showBanner(
          "catalog",
          "Couldn't load components for Nife " + pending.version + ": " + message,
          "error",
          "Retry",
          () => {
            clearBannerKind("catalog");
            state.catalogErrors.delete(pending.version);
            request("catalog", { version: pending.version }, { version: pending.version });
            renderComponents();
          }
        );
        setStatus("Could not load components");
        renderAll();
        break;
      case "open_folder":
        showToast("Could not open the install folder: " + message, "error");
        setStatus("Could not open the install folder");
        renderAll();
        break;
      default: {
        const label = operationTitle(pending);
        showBanner("operation", label + " failed: " + message, "error", "Dismiss", () => clearBanner());
        showToast(label + " failed", "error");
        setStatus(label + " failed");
        renderAll();
        break;
      }
    }
  }

  function finishOperation(pending, data) {
    applySnapshot(data);
    clearBanner();
    const version = pending.version;
    if (pending.kind === "install") {
      const label = pending.mode === "modify" ? "Modified" : "Installed";
      showToast(label + " Nife " + version, "ok");
      setStatus(label + " Nife " + version);
    } else if (pending.kind === "repair") {
      showToast("Repaired Nife " + version, "ok");
      setStatus("Repaired Nife " + version);
    } else if (pending.kind === "uninstall") {
      showToast("Uninstalled Nife " + version, "ok");
      setStatus("Uninstalled Nife " + version);
    } else if (pending.kind === "set_default") {
      showToast("Nife " + version + " is now the default", "ok");
      setStatus("Nife " + version + " is now the default");
    }
  }

  function operationTitle(pending) {
    if (pending.kind === "install") return pending.mode === "modify" ? "Modify" : "Install";
    if (pending.kind === "repair") return "Repair";
    if (pending.kind === "uninstall") return "Uninstall";
    if (pending.kind === "set_default") return "Set default";
    return pending.kind;
  }

  // ---------------------------------------------------------------------
  // State helpers
  // ---------------------------------------------------------------------

  function normalizeRelease(raw) {
    const id = raw && raw.id != null ? String(raw.id) : "";
    const channel =
      raw && raw.channel != null
        ? String(raw.channel)
        : raw && (raw.prerelease || id === "nightly")
          ? "nightly"
          : "stable";
    return {
      id,
      version: raw && raw.version != null ? String(raw.version) : raw && raw.baseVersion != null ? String(raw.baseVersion) : id,
      channel,
      title: raw && raw.title != null ? String(raw.title) : "Nife " + id,
      publishedAt: raw && raw.publishedAt != null ? String(raw.publishedAt) : "",
      notes: raw && raw.notes != null ? String(raw.notes) : "",
      prerelease: Boolean(raw && raw.prerelease) || id === "nightly" || channel === "nightly",
      baseVersion: raw && raw.baseVersion != null ? String(raw.baseVersion) : "",
      meta: raw && raw.meta && typeof raw.meta === "object" ? raw.meta : {},
      installedOnly: false,
    };
  }

  function normalizeInstalled(raw) {
    return {
      id: raw && raw.id != null ? String(raw.id) : "",
      baseVersion: raw && raw.baseVersion != null ? String(raw.baseVersion) : "",
      channel: raw && raw.channel != null ? String(raw.channel) : "",
      components: Array.isArray(raw && raw.components) ? raw.components.map(String) : [],
      isDefault: Boolean(raw && raw.isDefault),
      meta: raw && raw.meta && typeof raw.meta === "object" ? raw.meta : {},
    };
  }

  function normalizeComponent(raw) {
    const id = raw && raw.id != null ? String(raw.id) : "";
    return {
      id,
      name: raw && raw.name != null ? String(raw.name) : id,
      description: raw && raw.description != null ? String(raw.description) : "",
      group: raw && raw.group != null ? String(raw.group) : "",
      requires: Array.isArray(raw && raw.requires) ? raw.requires.map(String) : [],
      installed: Boolean(raw && raw.installed),
    };
  }

  function isNightly(release) {
    return release.channel === "nightly" || release.prerelease || release.id === "nightly";
  }

  function compareSemver(a, b) {
    const pa = String(a).split(".");
    const pb = String(b).split(".");
    const count = Math.max(pa.length, pb.length);
    for (let i = 0; i < count; i += 1) {
      const na = parseFloat(pa[i] || "0");
      const nb = parseFloat(pb[i] || "0");
      const va = Number.isFinite(na) ? na : -1;
      const vb = Number.isFinite(nb) ? nb : -1;
      if (va !== vb) return va < vb ? -1 : 1;
    }
    return 0;
  }

  function compareReleases(a, b) {
    const an = isNightly(a);
    const bn = isNightly(b);
    if (an !== bn) return an ? -1 : 1;
    const cmp = compareSemver(a.id, b.id);
    if (cmp !== 0) return -cmp;
    return a.id.localeCompare(b.id);
  }

  function orderedReleases() {
    const byId = new Map();
    for (const raw of state.releases) {
      const release = normalizeRelease(raw);
      if (release.id) byId.set(release.id, release);
    }
    for (const inst of state.installed) {
      if (!inst.id || byId.has(inst.id)) continue;
      const meta = inst.meta || {};
      byId.set(inst.id, {
        id: inst.id,
        version: inst.baseVersion || inst.id,
        channel: inst.channel || (inst.id === "nightly" ? "nightly" : "stable"),
        title: typeof meta.title === "string" && meta.title ? meta.title : "Nife " + inst.id,
        publishedAt: typeof meta.publishedAt === "string" ? meta.publishedAt : "",
        notes: typeof meta.notes === "string" ? meta.notes : "",
        prerelease: inst.channel === "nightly" || inst.id === "nightly",
        baseVersion: inst.baseVersion || "",
        meta,
        installedOnly: true,
      });
    }
    return Array.from(byId.values()).sort(compareReleases);
  }

  function selectedRelease() {
    const id = state.selected;
    if (!id) return null;
    return orderedReleases().find((release) => release.id === id) || null;
  }

  function installedFor(id) {
    return state.installed.find((entry) => entry.id === id) || null;
  }

  function isDefaultVersion(id) {
    if (!id) return false;
    if (state.defaultVersion) return state.defaultVersion === id;
    return state.installed.some((entry) => entry.id === id && entry.isDefault);
  }

  function isBusy() {
    return state.pending.size > 0;
  }

  function hasPendingKind(kind) {
    for (const pending of state.pending.values()) {
      if (pending.kind === kind) return true;
    }
    return false;
  }

  function hasPendingOperation() {
    for (const pending of state.pending.values()) {
      if (OPERATIONS.has(pending.kind)) return true;
    }
    return false;
  }

  function findPendingKind(kind) {
    for (const pending of state.pending.values()) {
      if (pending.kind === kind) return pending;
    }
    return null;
  }

  function isCatalogPending(version) {
    for (const pending of state.pending.values()) {
      if (pending.kind === "catalog" && pending.version === version) return true;
    }
    return false;
  }

  function currentCatalog() {
    return state.catalogs.get(state.selected) || null;
  }

  function idleStatus() {
    if (hasPendingKind("catalog")) return "Loading components…";
    if (hasPendingKind("refresh")) return "Loading releases…";
    if (hasPendingKind("snapshot")) return "Checking installed versions…";
    if (hasPendingOperation()) return state.statusMessage;
    return "Ready";
  }

  // ---------------------------------------------------------------------
  // State application
  // ---------------------------------------------------------------------

  function applySnapshot(data) {
    const snapshot = data && typeof data === "object" ? data : {};
    state.snapshotLoaded = true;
    state.root = typeof snapshot.root === "string" ? snapshot.root : "";
    state.defaultVersion = typeof snapshot.defaultVersion === "string" ? snapshot.defaultVersion : "";
    state.installed = Array.isArray(snapshot.installed)
      ? snapshot.installed.map(normalizeInstalled).filter((entry) => entry.id)
      : [];
    state.catalogs.clear();
    state.catalogErrors.clear();
    disarmUninstall();
    reconcileSelection();
    renderAll();
    ensureCatalogForSelected();
  }

  function applyReleases(data) {
    const payload = data && typeof data === "object" ? data : {};
    state.releases = Array.isArray(payload.releases)
      ? payload.releases.map(normalizeRelease).filter((release) => release.id)
      : [];
    state.refreshFailed = false;
    state.catalogs.clear();
    state.catalogErrors.clear();
    reconcileSelection();
    renderAll();
    ensureCatalogForSelected();
  }

  function applyCatalog(version, data) {
    const raw = data && typeof data === "object" ? data : {};
    const catalog = {
      version,
      legacy: Boolean(raw.legacy),
      components: Array.isArray(raw.components)
        ? raw.components.map(normalizeComponent).filter((component) => component.id)
        : [],
      index: new Map(),
    };
    if (catalog.legacy && !catalog.components.some((component) => component.id === "libraries")) {
      const inst = installedFor(version);
      catalog.components.push({
        id: "libraries",
        name: "Standard libraries",
        description: "All standard libraries for this release",
        group: "Libraries",
        requires: [],
        installed: Boolean(inst && inst.components.includes("libraries")),
      });
    }
    catalog.index = buildIndex(catalog);
    state.catalogs.set(version, catalog);
    state.catalogErrors.delete(version);
    if (state.selected === version) {
      syncSelectionWithCatalog(catalog);
      renderComponents();
      updateActions();
    }
  }

  function reconcileSelection() {
    const ordered = orderedReleases();
    const ids = new Set(ordered.map((release) => release.id));
    if (state.selected && ids.has(state.selected)) {
      const inst = installedFor(state.selected);
      if (inst) state.selection = new Set(inst.components);
      return;
    }
    let next = "";
    if (state.defaultVersion && ids.has(state.defaultVersion)) next = state.defaultVersion;
    if (!next) {
      const firstInstalled = state.installed.find((entry) => ids.has(entry.id));
      if (firstInstalled) next = firstInstalled.id;
    }
    if (!next && ordered.length > 0) {
      const latestStable = ordered.find((release) => !isNightly(release));
      next = latestStable ? latestStable.id : ordered[0].id;
    }
    state.selected = next;
    state.selection = new Set();
    state.uninstallArmed = false;
    if (next) {
      const inst = installedFor(next);
      if (inst) state.selection = new Set(inst.components);
    }
  }

  function ensureCatalogForSelected() {
    const version = state.selected;
    if (!version) return;
    if (state.catalogs.has(version)) {
      syncSelectionWithCatalog(state.catalogs.get(version));
      renderComponents();
      updateActions();
      return;
    }
    if (isCatalogPending(version)) return;
    request("catalog", { version }, { version });
    renderComponents();
    updateActions();
  }

  // ---------------------------------------------------------------------
  // Component selection and dependencies
  // ---------------------------------------------------------------------

  function buildIndex(catalog) {
    const index = new Map();
    for (const component of catalog.components) index.set(component.id, component);
    return index;
  }

  function catalogIndex(catalog) {
    if (!catalog.index || catalog.index.size === 0) catalog.index = buildIndex(catalog);
    return catalog.index;
  }

  function resolveRequirement(index, requirement) {
    const raw = String(requirement);
    if (index.has(raw)) return raw;
    const lower = raw.toLowerCase();
    if (index.has("lib-" + lower)) return "lib-" + lower;
    for (const component of index.values()) {
      if (component.name.toLowerCase() === lower || component.id.toLowerCase() === lower) {
        return component.id;
      }
    }
    return "";
  }

  function addDependencies(componentId, index, visited) {
    const seen = visited || new Set();
    if (seen.has(componentId)) return;
    const component = index.get(componentId);
    if (!component) return;
    seen.add(componentId);
    state.selection.add(componentId);
    for (const requirement of component.requires) {
      const resolved = resolveRequirement(index, requirement);
      if (resolved) addDependencies(resolved, index, seen);
    }
  }

  function syncSelectionWithCatalog(catalog) {
    const index = catalogIndex(catalog);
    if (state.selection.size === 0) {
      const inst = installedFor(state.selected);
      let initial = [];
      if (inst && inst.components.length > 0) {
        initial = inst.components;
      } else {
        const flagged = catalog.components
          .filter((component) => component.installed)
          .map((component) => component.id);
        initial = flagged.length > 0 ? flagged : catalog.components.map((component) => component.id);
      }
      for (const id of initial) state.selection.add(id);
    }
    for (const id of Array.from(state.selection)) {
      addDependencies(id, index, new Set());
    }
  }

  function dependsOn(index, fromId, targetId, visited) {
    if (visited.has(fromId)) return false;
    visited.add(fromId);
    const component = index.get(fromId);
    if (!component) return false;
    for (const requirement of component.requires) {
      const resolved = resolveRequirement(index, requirement);
      if (!resolved) continue;
      if (resolved === targetId) return true;
      if (dependsOn(index, resolved, targetId, visited)) return true;
    }
    return false;
  }

  function requiredBy(componentId, index) {
    const names = [];
    const seen = new Set();
    for (const selectedId of state.selection) {
      if (selectedId === componentId) continue;
      if (!dependsOn(index, selectedId, componentId, new Set())) continue;
      const component = index.get(selectedId);
      const name = component ? component.name : selectedId;
      if (!seen.has(name)) {
        seen.add(name);
        names.push(name);
      }
    }
    return names;
  }

  function isLocked(componentId, index) {
    return requiredBy(componentId, index).length > 0;
  }

  function isLockedOutside(componentId, memberIds, index) {
    for (const selectedId of state.selection) {
      if (selectedId === componentId || memberIds.has(selectedId)) continue;
      if (dependsOn(index, selectedId, componentId, new Set())) return true;
    }
    return false;
  }

  function selectedComponentIds() {
    const catalog = currentCatalog();
    if (catalog) {
      const index = catalogIndex(catalog);
      for (const id of Array.from(state.selection)) addDependencies(id, index, new Set());
    }
    return Array.from(state.selection).sort();
  }

  function isLibraryComponent(component) {
    return component.id === "libraries" || component.id.startsWith("lib-");
  }

  // ---------------------------------------------------------------------
  // Rendering
  // ---------------------------------------------------------------------

  function span(className) {
    const node = document.createElement("span");
    if (className) node.className = className;
    return node;
  }

  function renderAll() {
    renderReleases();
    renderHeader();
    renderBanner();
    renderComponents();
    renderLocation();
    updateActions();
  }

  function renderBusy() {
    const busy = isBusy();
    document.body.classList.toggle("is-busy", busy);
    if (el.app) el.app.setAttribute("aria-busy", String(busy));
    if (el.releaseList) {
      el.releaseList.querySelectorAll(".release-item").forEach((item) => {
        item.disabled = busy;
      });
    }
    renderComponents();
    updateActions();
  }

  function renderReleases() {
    el.releaseList.replaceChildren();
    const releases = orderedReleases();
    const busy = isBusy();
    if (releases.length === 0) {
      if (hasPendingKind("refresh")) {
        for (let i = 0; i < 4; i += 1) {
          const skeleton = document.createElement("div");
          skeleton.className = "skeleton skeleton-release";
          el.releaseList.appendChild(skeleton);
        }
      } else {
        const empty = document.createElement("div");
        empty.className = "empty-state";
        empty.textContent = state.refreshFailed
          ? "Releases unavailable. Use Refresh to try again."
          : "No releases loaded.";
        el.releaseList.appendChild(empty);
      }
      return;
    }

    for (const release of releases) {
      const inst = installedFor(release.id);
      const button = document.createElement("button");
      button.type = "button";
      button.className = "release-item";
      button.dataset.id = release.id;
      button.setAttribute("role", "option");
      button.setAttribute("aria-selected", String(release.id === state.selected));
      button.disabled = busy;

      const top = span("release-top");
      const id = span("release-id");
      id.textContent = "Nife " + release.id;
      top.appendChild(id);
      if (isNightly(release)) {
        const pill = span("pill pill-nightly");
        pill.textContent = "nightly";
        top.appendChild(pill);
      }
      button.appendChild(top);

      const sub = span("release-sub");
      sub.appendChild(document.createTextNode(isNightly(release) ? "Rolling nightly" : "Stable"));
      if (release.publishedAt) {
        const sep = span("separator");
        sep.textContent = "•";
        sub.appendChild(sep);
        sub.appendChild(document.createTextNode(formatDate(release.publishedAt)));
      }
      if (inst) {
        const sep = span("separator");
        sep.textContent = "•";
        sub.appendChild(sep);
        const state_ = span("release-state" + (isDefaultVersion(release.id) ? " is-default" : ""));
        const dot = span("dot");
        state_.appendChild(dot);
        state_.appendChild(document.createTextNode(isDefaultVersion(release.id) ? "Default" : "Installed"));
        sub.appendChild(state_);
      }
      button.appendChild(sub);
      el.releaseList.appendChild(button);
    }
  }

  function renderHeader() {
    const release = selectedRelease();
    if (!release) {
      el.releaseTitle.textContent = "Nife Installation Manager";
      el.releaseMeta.textContent =
        state.snapshotLoaded && state.releases.length === 0 && state.installed.length === 0
          ? "No releases loaded"
          : "Choose a release to install or manage";
      el.releaseNotes.textContent = state.refreshFailed
        ? "Releases could not be loaded. Use Refresh to try again."
        : state.snapshotLoaded
          ? "No releases are available."
          : "Loading installed versions and releases…";
      el.releaseNotes.classList.add("is-empty");
      renderBadges(null);
      return;
    }

    el.releaseTitle.textContent = release.title || "Nife " + release.id;

    const meta = [];
    meta.push(isNightly(release) ? "Rolling nightly" : "Stable release");
    if (release.baseVersion && release.baseVersion !== release.id) {
      meta.push("Nife " + release.baseVersion);
    }
    if (release.publishedAt) meta.push(formatDate(release.publishedAt));
    el.releaseMeta.textContent = meta.join(" • ");

    const notes = release.notes && release.notes.trim() ? release.notes.trim() : "";
    if (notes) {
      el.releaseNotes.textContent = notes;
      el.releaseNotes.classList.remove("is-empty");
    } else {
      el.releaseNotes.textContent = release.installedOnly
        ? "Installed locally. Refresh releases to load the release notes."
        : "No release notes provided.";
      el.releaseNotes.classList.add("is-empty");
    }

    renderBadges(release);
  }

  function renderBadges(release) {
    el.releaseBadges.replaceChildren();
    if (!release) return;
    const add = (text, className) => {
      const pill = span("pill " + className);
      pill.textContent = text;
      el.releaseBadges.appendChild(pill);
    };
    if (isNightly(release)) add("Nightly", "pill-nightly");
    const inst = installedFor(release.id);
    if (inst) {
      if (isDefaultVersion(release.id)) add("Default", "pill-default");
      add("Installed", "pill-installed");
    } else {
      add("Not installed", "pill-uninstalled");
    }
  }

  function renderBanner() {
    const banner = state.banner;
    if (!banner) {
      el.banner.classList.add("hidden");
      el.banner.classList.remove("is-error", "is-info");
      el.bannerAction.classList.add("hidden");
      return;
    }
    el.banner.classList.remove("hidden", "is-error", "is-info");
    if (banner.tone === "error") el.banner.classList.add("is-error");
    else if (banner.tone === "info") el.banner.classList.add("is-info");
    el.bannerText.textContent = banner.text;
    if (banner.actionLabel && typeof banner.action === "function") {
      el.bannerAction.textContent = banner.actionLabel;
      el.bannerAction.classList.remove("hidden");
    } else {
      el.bannerAction.classList.add("hidden");
    }
  }

  function showBanner(kind, text, tone, actionLabel, action) {
    state.banner = { kind, text, tone: tone || "warn", actionLabel: actionLabel || "", action };
    renderBanner();
  }

  function clearBannerKind(kind) {
    if (!state.banner) return;
    if (kind && state.banner.kind !== kind) return;
    state.banner = null;
    renderBanner();
  }

  function clearBanner() {
    clearBannerKind();
  }

  function renderComponents() {
    el.componentList.replaceChildren();
    const release = selectedRelease();
    if (!release) {
      renderComponentPlaceholder("Choose a release to manage its components.");
      return;
    }
    const catalog = currentCatalog();
    if (!catalog) {
      const error = state.catalogErrors.get(release.id);
      const inst = installedFor(release.id);
      if (error && inst && inst.components.length > 0) {
        renderFallbackComponents(inst.components);
        return;
      }
      if (error) {
        renderComponentPlaceholder("Components could not be loaded. Use Retry above.");
        return;
      }
      renderComponentSkeleton();
      return;
    }

    const index = catalogIndex(catalog);
    if (catalog.components.length === 0) {
      renderComponentPlaceholder("This release has no components.");
      return;
    }

    const standards = [];
    const others = [];
    const libraries = [];

    for (const component of catalog.components) {
      if (STANDARD_ORDER.includes(component.id)) standards.push(component);
      else if (isLibraryComponent(component)) libraries.push(component);
      else others.push(component);
    }
    standards.sort((a, b) => STANDARD_ORDER.indexOf(a.id) - STANDARD_ORDER.indexOf(b.id));

    if (standards.length > 0) {
      addComponentGroup("Standard components", standards, index, catalog);
    }
    if (others.length > 0) {
      addComponentGroup("Other components", others, index, catalog);
    }
    if (libraries.length > 0) {
      if (catalog.legacy) {
        addComponentGroup("Libraries", libraries, index, catalog);
      } else {
        const heading = document.createElement("h3");
        heading.className = "library-heading";
        const label = span("group-title");
        label.textContent = "Libraries";
        heading.appendChild(label);
        el.componentList.appendChild(heading);
        const groups = new Map();
        for (const component of libraries) {
          const group = component.group || "Other";
          if (!groups.has(group)) groups.set(group, []);
          groups.get(group).push(component);
        }
        for (const [group, members] of groups.entries()) {
          addComponentGroup(group, members, index, catalog);
        }
      }
    }
  }

  function addComponentGroup(title, members, index, catalog) {
    const heading = document.createElement("h3");
    const label = span("group-title");
    const selected = members.filter((component) => state.selection.has(component.id)).length;
    label.appendChild(document.createTextNode(displayGroupName(title) + " "));
    const count = span("group-count");
    count.textContent = selected + " of " + members.length;
    label.appendChild(count);

    const allSelected = members.length > 0 && members.every((component) => state.selection.has(component.id));
    const toggle = document.createElement("button");
    toggle.type = "button";
    toggle.className = "text-btn";
    toggle.textContent = allSelected ? "Clear group" : "Select group";
    toggle.disabled = isBusy() || members.length === 0;
    toggle.addEventListener("click", () => toggleGroup(members, index, catalog));

    heading.appendChild(label);
    heading.appendChild(toggle);
    el.componentList.appendChild(heading);

    for (const component of members) {
      addComponentRow(component, index, catalog);
    }
  }

  function addComponentRow(component, index, catalog) {
    const inst = installedFor(catalog.version || state.selected);
    const installed = component.installed || Boolean(inst && inst.components.includes(component.id));
    const reasons = requiredBy(component.id, index);
    const locked = reasons.length > 0;
    const busy = isBusy();

    const row = document.createElement("label");
    row.className = "component-row" + (locked ? " is-locked" : "") + (installed ? " is-installed" : "");

    const checkbox = document.createElement("input");
    checkbox.type = "checkbox";
    checkbox.className = "component-check";
    checkbox.dataset.component = component.id;
    checkbox.checked = state.selection.has(component.id) || locked;
    checkbox.disabled = busy || locked;
    checkbox.addEventListener("change", () => {
      if (checkbox.checked) {
        addDependencies(component.id, index, new Set());
      } else if (isLocked(component.id, index)) {
        checkbox.checked = true;
        return;
      } else {
        state.selection.delete(component.id);
      }
      renderComponents();
      updateActions();
    });

    const body = span("component-body");
    const head = span("component-head");
    const name = span("component-name");
    name.textContent = component.name || component.id;
    head.appendChild(name);
    if (installed) {
      const pill = span("pill pill-installed pill-installed-mini");
      pill.textContent = "Installed";
      head.appendChild(pill);
    }
    if (locked) {
      const lock = span("component-locked");
      lock.textContent = "Required";
      head.appendChild(lock);
    }
    body.appendChild(head);

    if (component.description) {
      const desc = span("component-desc");
      desc.textContent = component.description;
      body.appendChild(desc);
    }

    const meta = span("component-meta");
    if (component.requires.length > 0) {
      const names = component.requires.map((requirement) => {
        const resolved = resolveRequirement(index, requirement);
        const target = resolved ? index.get(resolved) : null;
        return target ? target.name : String(requirement);
      });
      const requires = span("component-requires");
      requires.textContent = "Requires " + names.join(", ");
      meta.appendChild(requires);
    }
    if (locked) {
      const required = span("component-locked");
      required.textContent = "Required by " + reasons.join(", ");
      meta.appendChild(required);
    }
    if (meta.childNodes.length > 0) body.appendChild(meta);

    row.appendChild(checkbox);
    row.appendChild(body);
    el.componentList.appendChild(row);
  }

  function renderFallbackComponents(components) {
    for (const id of components) {
      const row = document.createElement("div");
      row.className = "component-row is-locked is-installed";
      const checkbox = document.createElement("input");
      checkbox.type = "checkbox";
      checkbox.className = "component-check";
      checkbox.checked = true;
      checkbox.disabled = true;
      const body = span("component-body");
      const head = span("component-head");
      const name = span("component-name");
      name.textContent = id;
      const pill = span("pill pill-installed pill-installed-mini");
      pill.textContent = "Installed";
      head.appendChild(name);
      head.appendChild(pill);
      body.appendChild(head);
      const desc = span("component-desc");
      desc.textContent = "Installed component. Refresh to load descriptions and dependencies.";
      body.appendChild(desc);
      row.appendChild(checkbox);
      row.appendChild(body);
      el.componentList.appendChild(row);
    }
    const note = document.createElement("div");
    note.className = "empty-state";
    note.textContent = "Component catalog unavailable. Repair, uninstall, and default changes still work.";
    el.componentList.appendChild(note);
  }

  function renderComponentPlaceholder(text) {
    const empty = document.createElement("div");
    empty.className = "empty-state";
    empty.textContent = text;
    el.componentList.appendChild(empty);
  }

  function renderComponentSkeleton() {
    for (let i = 0; i < 5; i += 1) {
      const skeleton = document.createElement("div");
      skeleton.className = "skeleton skeleton-component";
      el.componentList.appendChild(skeleton);
    }
  }

  function renderLocation() {
    const root = state.root || "";
    el.rootPath.textContent = root || (state.snapshotLoaded ? "Install root unavailable" : "Loading…");
    el.rootPath.title = root;
    el.sidebarRoot.textContent = root || (state.snapshotLoaded ? "Unavailable" : "Loading…");
    el.sidebarRoot.title = root;

    if (!state.snapshotLoaded) {
      el.rootHint.textContent = hasPendingKind("snapshot")
        ? "Checking installed versions…"
        : "Installed versions unavailable.";
    } else if (state.defaultVersion) {
      el.rootHint.textContent = "Default compiler: Nife " + state.defaultVersion;
    } else {
      el.rootHint.textContent = "No default compiler is set.";
    }
  }

  function updateActions() {
    const busy = isBusy();
    const release = selectedRelease();
    const inst = release ? installedFor(release.id) : null;
    const catalog = currentCatalog();
    const components = catalog ? catalog.components : [];
    const hasSelection = state.selection.size > 0;
    const installPending = findPendingKind("install");
    const repairPending = findPendingKind("repair");
    const uninstallPending = findPendingKind("uninstall");
    const setDefaultPending = findPendingKind("set_default");

    let installLabel = inst ? "Modify" : "Install";
    if (installPending) installLabel = installPending.mode === "modify" ? "Modifying…" : "Installing…";
    el.install.textContent = installLabel;
    el.install.disabled = busy || !release || !catalog || !hasSelection;

    el.repair.textContent = repairPending ? "Repairing…" : "Repair";
    el.repair.disabled = busy || !inst;

    el.uninstall.textContent = uninstallPending
      ? "Uninstalling…"
      : state.uninstallArmed
        ? "Confirm uninstall"
        : "Uninstall";
    el.uninstall.classList.toggle("is-armed", state.uninstallArmed && !busy);
    el.uninstall.disabled = busy || !inst;

    const isDefault = release ? isDefaultVersion(release.id) : false;
    el.setDefault.textContent = setDefaultPending ? "Setting…" : isDefault ? "Default" : "Set default";
    el.setDefault.disabled = busy || !inst || !inst.components.includes("compiler") || isDefault;

    const allSelected =
      Boolean(catalog) &&
      components.length > 0 &&
      components.every((component) => state.selection.has(component.id));
    el.selectAll.textContent = allSelected ? "Clear all" : "Select all";
    el.selectAll.disabled = busy || !catalog || components.length === 0;

    el.openFolder.disabled = busy || !state.root;
    el.refreshRoot.disabled = busy;
    el.refreshReleases.disabled = busy;
  }

  // ---------------------------------------------------------------------
  // Actions
  // ---------------------------------------------------------------------

  function selectRelease(id) {
    if (!id || isBusy()) return;
    const changed = state.selected !== id;
    state.selected = id;
    disarmUninstall();
    clearBannerKind("catalog");
    state.catalogErrors.delete(id);
    if (changed) {
      const inst = installedFor(id);
      state.selection = new Set(inst ? inst.components : []);
    }
    renderAll();
    ensureCatalogForSelected();
  }

  function refreshReleases() {
    if (isBusy()) return;
    clearBannerKind("refresh");
    request("refresh", {}, { manual: true, status: "Refreshing releases…" });
  }

  function refreshRoot() {
    if (isBusy()) return;
    clearBannerKind("snapshot");
    request("snapshot", {}, { manual: true, status: "Refreshing installed versions…" });
  }

  function openFolder() {
    if (isBusy() || !state.root) return;
    request("open_folder", {}, { status: "Opening install folder…" });
  }

  function doInstall() {
    const release = selectedRelease();
    const catalog = currentCatalog();
    if (isBusy() || !release || !catalog) return;
    const components = selectedComponentIds();
    if (components.length === 0) {
      showToast("Select at least one component", "warn");
      return;
    }
    disarmUninstall();
    const installed = Boolean(installedFor(release.id));
    request(
      "install",
      { version: release.id, components },
      {
        version: release.id,
        mode: installed ? "modify" : "install",
        status: installed ? "Modifying Nife " + release.id + "…" : "Installing Nife " + release.id + "…",
      }
    );
  }

  function doRepair() {
    const release = selectedRelease();
    if (isBusy() || !release || !installedFor(release.id)) return;
    disarmUninstall();
    request("repair", { version: release.id }, { version: release.id, status: "Repairing Nife " + release.id + "…" });
  }

  function doUninstall() {
    const release = selectedRelease();
    if (isBusy() || !release || !installedFor(release.id)) return;
    if (!state.uninstallArmed) {
      state.uninstallArmed = true;
      updateActions();
      showToast("Click Uninstall again to confirm", "warn");
      clearTimeout(state.uninstallTimer);
      state.uninstallTimer = setTimeout(() => {
        state.uninstallArmed = false;
        updateActions();
      }, 4000);
      return;
    }
    disarmUninstall();
    request("uninstall", { version: release.id }, { version: release.id, status: "Uninstalling Nife " + release.id + "…" });
  }

  function doSetDefault() {
    const release = selectedRelease();
    if (isBusy() || !release || !installedFor(release.id) || isDefaultVersion(release.id)) return;
    disarmUninstall();
    request("set_default", { version: release.id }, { version: release.id, status: "Setting Nife " + release.id + " as default…" });
  }

  function disarmUninstall() {
    clearTimeout(state.uninstallTimer);
    state.uninstallArmed = false;
  }

  function toggleAll() {
    const catalog = currentCatalog();
    if (isBusy() || !catalog) return;
    const index = catalogIndex(catalog);
    const allSelected = catalog.components.every((component) => state.selection.has(component.id));
    if (allSelected) {
      state.selection.clear();
    } else {
      for (const component of catalog.components) addDependencies(component.id, index, new Set());
    }
    renderComponents();
    updateActions();
  }

  function toggleGroup(members, index) {
    if (isBusy()) return;
    const allSelected = members.every((component) => state.selection.has(component.id));
    if (allSelected) {
      const memberIds = new Set(members.map((component) => component.id));
      for (const component of members) {
        if (!isLockedOutside(component.id, memberIds, index)) state.selection.delete(component.id);
      }
    } else {
      for (const component of members) addDependencies(component.id, index, new Set());
    }
    renderComponents();
    updateActions();
  }

  // ---------------------------------------------------------------------
  // Status, progress, banner, toast
  // ---------------------------------------------------------------------

  function setStatus(text) {
    state.statusMessage = text;
    if (el.statusText) el.statusText.textContent = text;
  }

  function startProgress() {
    el.progress.max = 1;
    el.progress.removeAttribute("value");
    el.progress.classList.remove("hidden");
  }

  function stopProgress() {
    el.progress.classList.add("hidden");
    el.progress.max = 1;
    el.progress.value = 0;
  }

  function showToast(message, tone) {
    el.toast.textContent = message;
    el.toast.className = "toast";
    if (tone === "error") el.toast.classList.add("is-error");
    else if (tone === "warn") el.toast.classList.add("is-warn");
    el.toast.classList.remove("hidden");
    clearTimeout(state.toastTimer);
    state.toastTimer = setTimeout(() => {
      el.toast.classList.add("hidden");
    }, 4200);
  }

  function prettify(value) {
    const text = String(value).replace(/_/g, " ");
    if (!text) return "";
    return text.charAt(0).toUpperCase() + text.slice(1);
  }

  function displayGroupName(name) {
    const value = String(name || "").trim();
    if (!value) return "Other";
    const lower = value.toLowerCase();
    if (lower === "core") return "Core";
    if (lower === "libraries") return "Libraries";
    return value.charAt(0).toUpperCase() + value.slice(1);
  }

  function formatDate(value) {
    const date = new Date(value);
    if (Number.isNaN(date.getTime())) return String(value);
    try {
      return date.toLocaleDateString(undefined, { year: "numeric", month: "short", day: "numeric" });
    } catch (error) {
      return date.toISOString().slice(0, 10);
    }
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", init);
  } else {
    init();
  }
})();
