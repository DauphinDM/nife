(function () {
  "use strict";
  const version = 1;
  const send = (message) => {
    const text = JSON.stringify(message);
    if (window.nife && typeof window.nife.send === "function") {
      try { window.nife.send(text); } catch (error) {}
    }
    return text;
  };
  const byId = (id) => {
    if (!id) return null;
    const all = document.querySelectorAll("[data-neat-id]");
    for (const node of all) if (node.getAttribute("data-neat-id") === id) return node;
    return null;
  };
  const hostOf = (node) => (node && node.closest ? node.closest(".neat-check") || node : node);
  const validId = /^[A-Za-z_][A-Za-z0-9_-]*$/;
  const validClass = /^[A-Za-z_][A-Za-z0-9_-]*$/;
  const targetsOf = (message) => {
    const requested = [];
    if (typeof message.id === "string") requested.push(message.id);
    if (Array.isArray(message.ids)) for (const id of message.ids) requested.push(id);
    const seen = new Set();
    const nodes = [];
    for (const id of requested) {
      if (typeof id !== "string" || !validId.test(id) || seen.has(id)) continue;
      seen.add(id);
      const node = byId(id);
      if (node && !nodes.includes(node)) nodes.push(node);
    }
    return nodes;
  };
  const valueOf = (node) => {
    if (!node) return "";
    if (node.type === "checkbox") return Boolean(node.checked);
    if (node.tagName === "SELECT" || node.tagName === "INPUT" || node.tagName === "TEXTAREA") return String(node.value);
    return String(node.textContent || "");
  };
  const optionValue = (option) => {
    const attr = option.getAttribute ? option.getAttribute("value") : null;
    if (attr !== null && attr !== undefined) return String(attr);
    if (option.value !== undefined && option.value !== null) return String(option.value);
    return String(option.textContent || "");
  };
  const applySelectValue = (node, wanted) => {
    const options = node.options || (node.querySelectorAll ? node.querySelectorAll("option") : []);
    for (let index = 0; index < options.length; index++) {
      if (optionValue(options[index]) !== wanted) continue;
      node.value = wanted;
      return;
    }
  };
  const emit = (node, event) => {
    if (!node) return;
    send({
      neat: "event",
      event,
      id: node.getAttribute("data-neat-id") || node.getAttribute("id") || "",
      action: node.getAttribute("data-neat-action") || "",
      name: node.getAttribute("data-neat-name") || node.getAttribute("name") || "",
      value: valueOf(node),
    });
  };
  const init = () => {
    const root = document.getElementById("neat-root") || document.body;
    root.querySelectorAll("[data-neat-label-width]").forEach((node) => {
      const width = Number.parseInt(node.getAttribute("data-neat-label-width") || "", 10);
      if (Number.isFinite(width) && width > 0) node.style.minWidth = `${width}px`;
    });
    root.addEventListener("click", (event) => {
      const origin = event.target;
      const reload = origin && origin.closest ? origin.closest("[data-neat-webview-reload]") : null;
      if (reload && root.contains(reload)) {
        if (reload.hasAttribute("disabled")) return;
        const frame = reload.closest(".neat-webview")?.querySelector("iframe");
        if (frame) { const src = frame.getAttribute("src") || "about:blank"; frame.setAttribute("src", src); }
        return;
      }
      const target = origin && origin.closest ? origin.closest("[data-neat-event]") : null;
      if (!target || !root.contains(target)) return;
      if (target.hasAttribute("disabled")) return;
      if ((target.getAttribute("data-neat-event") || "").split(/\s+/).includes("click")) {
        emit(target, "click");
        if (target.getAttribute("data-neat-action") === "close") {
          try { window.close(); } catch (error) {}
        }
      }
    });
    root.addEventListener("input", (event) => {
      const target = event.target;
      if (target && (target.getAttribute("data-neat-event") || "").split(/\s+/).includes("input")) emit(target, "input");
    });
    root.addEventListener("change", (event) => {
      const target = event.target;
      if (target && (target.getAttribute("data-neat-event") || "").split(/\s+/).includes("change")) emit(target, "change");
    });
    const previous = window.nife && typeof window.nife.onmessage === "function" ? window.nife.onmessage : null;
    const onMessage = (text) => {
      let message;
      try { message = JSON.parse(String(text)); } catch (error) { if (previous) previous(text); return; }
      if (!message || typeof message !== "object") return;
      const node = byId(message.id);
      if (message.neat === "update") {
        if (node) {
          const host = hostOf(node);
          if (Object.prototype.hasOwnProperty.call(message, "text")) {
            const label = host.querySelector ? host.querySelector(".neat-label-text") : null;
            if (label) label.textContent = message.text == null ? "" : String(message.text);
            else host.textContent = message.text == null ? "" : String(message.text);
          }
          if (Object.prototype.hasOwnProperty.call(message, "detail")) {
            const detailText = message.detail == null ? "" : String(message.detail);
            let detail = host.querySelector ? host.querySelector(".neat-detail") : null;
            if (!detail && detailText && host.appendChild) {
              detail = document.createElement("small");
              detail.className = "neat-detail";
              host.appendChild(detail);
            }
            if (detail) {
              detail.textContent = detailText;
              detail.hidden = !detailText;
            }
          }
        }
      } else if (message.neat === "value") {
        if (node) {
          if (typeof message.checked === "boolean" && "checked" in node) node.checked = message.checked;
          if (typeof message.disabled === "boolean") {
            if (node.tagName === "PROGRESS") {
              if (message.disabled) node.setAttribute("disabled", "");
              else node.removeAttribute("disabled");
            } else {
              node.disabled = message.disabled;
            }
          }
          if (message.value !== undefined) {
            if (node.tagName === "SELECT") applySelectValue(node, String(message.value));
            else node.value = String(message.value);
          }
        }
      } else if (message.neat === "class") {
        for (const target of targetsOf(message)) {
          const host = hostOf(target);
          if (!host || !host.classList) continue;
          for (const name of Array.isArray(message.remove) ? message.remove : []) {
            if (validClass.test(String(name))) host.classList.remove(String(name));
          }
          for (const name of Array.isArray(message.add) ? message.add : []) {
            if (validClass.test(String(name))) host.classList.add(String(name));
          }
        }
      } else if (message.neat === "visible") {
        for (const target of targetsOf(message)) {
          const host = hostOf(target);
          if (message.visible === false) host.setAttribute("hidden", "");
          else host.removeAttribute("hidden");
        }
      } else if (message.neat === "navigate") {
        const target = node && node.tagName === "IFRAME"
          ? node
          : (node && typeof node.querySelector === "function" ? node.querySelector("iframe") : null);
        if (target && typeof message.src === "string" && /^(https?:|data:|[A-Za-z0-9._/-]+$)/.test(message.src)) {
          target.setAttribute("src", message.src);
        }
      } else if (previous) {
        previous(text);
      }
    };
    if (window.nife) window.nife.onmessage = onMessage;
    document.querySelectorAll(".neat-webview-frame").forEach((frame) => {
      frame.addEventListener("load", () => {
        const shell = frame.closest(".neat-webview");
        send({
          neat: "webview",
          event: "loaded",
          id: shell ? (shell.getAttribute("data-neat-id") || "") : "",
          src: frame.getAttribute("src") || "",
        });
      });
    });
    send({ neat: "ready", version: 1 });
  };
  window.neat = { version, send, emit: (type, id, value) => send({ neat: "event", event: type, id, action: "", name: "", value }) };
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init);
  else init();
})();
