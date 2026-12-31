"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const vm = require("node:vm");

const runtimePath = process.argv[2];
assert.ok(runtimePath, "runtime.js path argument required");

class FakeNode {
  constructor(tagName, id, className) {
    this.tagName = String(tagName || "").toUpperCase();
    this.attrs = {};
    this.children = [];
    this.className = className || "";
    this.style = {};
    this._text = "";
    this._listeners = {};
    if (id) this.attrs["data-neat-id"] = id;
  }
  get hidden() {
    return this.hasAttribute("hidden");
  }
  set hidden(value) {
    if (value) this.setAttribute("hidden", "");
    else this.removeAttribute("hidden");
  }
  get classList() {
    const node = this;
    const parts = () => String(node.className || "").split(/\s+/).filter(Boolean);
    return {
      add(name) {
        const list = parts();
        if (!list.includes(name)) list.push(name);
        node.className = list.join(" ");
      },
      remove(name) {
        node.className = parts().filter((item) => item !== name).join(" ");
      },
      contains(name) {
        return parts().includes(name);
      },
    };
  }
  get textContent() {
    return this._text + this.children.map((child) => child.textContent).join("");
  }
  set textContent(value) {
    this._text = String(value == null ? "" : value);
    this.children = [];
  }
  setAttribute(name, value) {
    this.attrs[name] = String(value);
  }
  removeAttribute(name) {
    delete this.attrs[name];
  }
  getAttribute(name) {
    return Object.prototype.hasOwnProperty.call(this.attrs, name) ? this.attrs[name] : null;
  }
  hasAttribute(name) {
    return Object.prototype.hasOwnProperty.call(this.attrs, name);
  }
  appendChild(child) {
    this.children.push(child);
    return child;
  }
  addEventListener(type, listener) {
    if (!this._listeners[type]) this._listeners[type] = [];
    this._listeners[type].push(listener);
  }
  contains(node) {
    if (node === this) return true;
    return this.children.some((child) => child.contains && child.contains(node));
  }
  matches(selector) {
    if (selector.startsWith(".")) return String(this.className || "").split(/\s+/).includes(selector.slice(1));
    if (selector.startsWith("[") && selector.endsWith("]")) return this.hasAttribute(selector.slice(1, -1));
    return this.tagName === selector.toUpperCase();
  }
  closest(selector) {
    let current = this;
    while (current) {
      if (current.matches && current.matches(selector)) return current;
      current = current.parentNode || null;
    }
    return null;
  }
  querySelector(selector) {
    for (const child of this.children) {
      if (child.matches && child.matches(selector)) return child;
      const nested = child.querySelector ? child.querySelector(selector) : null;
      if (nested) return nested;
    }
    return null;
  }
}

function makeNode(tagName, id, className, text) {
  const node = new FakeNode(tagName, id, className);
  node._text = text || "";
  return node;
}

const root = makeNode("div", "neat-root", "neat-root");
const buttonLabel = makeNode("span", "", "neat-label-text", "Run");
const buttonDetail = makeNode("small", "", "neat-detail", "Primary");
const button = makeNode("button", "btn", "neat-button");
button.children = [buttonLabel, buttonDetail];
const checkboxInput = makeNode("input", "check", "neat-input");
const checkboxLabelSpan = makeNode("span", "", "neat-label-text", "Enabled");
const checkboxDetail = makeNode("small", "", "neat-detail", "Setting");
const checkbox = makeNode("label", "", "neat-check");
checkboxLabelSpan.attrs["data-neat-label-width"] = "160";
checkbox.children = [checkboxInput, checkboxLabelSpan, checkboxDetail];
for (const child of checkbox.children) child.parentNode = checkbox;
const plain = makeNode("span", "plain", "neat-text", "Initial");
const batchPlain = makeNode("span", "batch-plain", "neat-text", "Batch plain");
const batchCheckInput = makeNode("input", "batch-check", "neat-input");
const batchCheck = makeNode("label", "", "neat-check");
batchCheck.children = [batchCheckInput];
batchCheckInput.parentNode = batchCheck;
const plainButton = makeNode("button", "plain-button", "neat-button");
plainButton.children = [makeNode("span", "", "neat-label-text", "Add detail")];
const progress = makeNode("progress", "progress", "neat-progress", "");
progress.attrs.value = "0";
progress.attrs.max = "100";
const selectFirst = makeNode("option", "", "", "First");
selectFirst.attrs.value = "first";
const selectSecond = makeNode("option", "", "", "Second");
selectSecond.attrs.value = "second";
const selectTextOnly = makeNode("option", "", "", "Text Only");
const select = makeNode("select", "select", "neat-select");
select.options = [selectFirst, selectSecond, selectTextOnly];
select.value = "second";
const all = [button, checkbox, checkboxInput, checkboxLabelSpan, plain, batchPlain, batchCheck, batchCheckInput, plainButton, progress, select];
const sent = [];

const document = {
  readyState: "complete",
  getElementById(id) {
    return id === "neat-root" ? root : null;
  },
  querySelectorAll(selector) {
    if (selector === "[data-neat-id]") return all.filter((node) => node.hasAttribute("data-neat-id"));
    if (selector === "[data-neat-label-width]") {
      return all.filter((node) => node.hasAttribute("data-neat-label-width"));
    }
    if (selector === ".neat-webview-frame") return [];
    return [];
  },
  createElement(tagName) {
    return new FakeNode(tagName);
  },
  addEventListener() {},
};
root.querySelectorAll = function (selector) {
  if (selector === "[data-neat-label-width]") {
    return all.filter((node) => node.hasAttribute("data-neat-label-width"));
  }
  if (selector === ".neat-webview-frame") return [];
  return [];
};
function click(node) {
  for (const listener of root._listeners.click || []) listener({ target: node });
}

const window = {
  nife: {
    send(message) {
      sent.push(JSON.parse(message));
    },
  },
};

vm.runInNewContext(fs.readFileSync(runtimePath, "utf8"), {
  window,
  document,
  console,
  JSON,
  Object,
  Number,
  String,
  Array,
  Math,
  Boolean,
});

function receive(message) {
  assert.equal(typeof window.nife.onmessage, "function", "runtime must install message handler");
  window.nife.onmessage(JSON.stringify(message));
}

assert.ok(sent.some((message) => message.neat === "ready"), "runtime must emit ready");
assert.equal(checkboxLabelSpan.style.minWidth, "160px", "label-width must set min-width");

receive({ neat: "update", id: "btn", text: "Go", detail: "Primary action" });
assert.equal(buttonLabel.textContent, "Go");
assert.equal(buttonDetail.textContent, "Primary action");
assert.equal(buttonDetail.hidden, false);
assert.equal(button.children.length, 2, "button update must preserve label and detail nodes");

receive({ neat: "update", id: "btn", text: "Run" });
assert.equal(buttonLabel.textContent, "Run");
assert.equal(buttonDetail.textContent, "Primary action", "omitted detail must not clear existing detail");
assert.equal(button.children.length, 2);

receive({ neat: "update", id: "btn", detail: "" });
assert.equal(buttonDetail.textContent, "");
assert.equal(buttonDetail.hidden, true);
assert.equal(buttonLabel.textContent, "Run", "omitted text must not clear existing label");

receive({ neat: "update", id: "check", text: "Disabled", detail: "New detail" });
assert.equal(checkbox.children.length, 3, "checkbox update must preserve input/label/detail children");
assert.equal(checkbox.children[0], checkboxInput, "checkbox input must survive update");
assert.equal(checkboxLabelSpan.textContent, "Disabled");
assert.equal(checkboxDetail.textContent, "New detail");
assert.equal(checkboxDetail.hidden, false);

receive({ neat: "visible", id: "check", visible: false });
assert.equal(checkbox.hidden, true, "checkbox visible:false must hide wrapper");
assert.equal(checkbox.getAttribute("hidden"), "", "checkbox wrapper must carry hidden attribute");
assert.equal(checkboxInput.hasAttribute("hidden"), false, "checkbox visible:false must not hide input");
assert.equal(checkbox.children.length, 3, "checkbox visible:false must preserve children");
assert.equal(checkbox.children[0], checkboxInput, "checkbox input must survive hide");
receive({ neat: "visible", id: "check", visible: true });
assert.equal(checkbox.hidden, false, "checkbox visible:true must clear wrapper hidden");
assert.equal(checkbox.hasAttribute("hidden"), false);
assert.equal(checkboxInput.hasAttribute("hidden"), false);

receive({ neat: "class", id: "check", add: ["is-active"] });
assert.equal(checkbox.className, "neat-check is-active", "checkbox class add must target wrapper");
assert.equal(checkboxInput.className, "neat-input", "checkbox class add must not target input");
receive({ neat: "class", id: "check", remove: ["is-active"] });
assert.equal(checkbox.className, "neat-check", "checkbox class remove must target wrapper");
assert.equal(checkboxInput.className, "neat-input", "checkbox class remove must not target input");

checkboxInput.checked = false;
checkboxInput.disabled = false;
checkboxInput.value = "on";
receive({ neat: "value", id: "check", checked: true, disabled: true, value: "custom" });
assert.equal(checkboxInput.checked, true, "checkbox checked must target input");
assert.equal(checkboxInput.disabled, true, "checkbox disabled must target input");
assert.equal(checkboxInput.value, "custom", "checkbox value must target input");
assert.equal(checkbox.hidden, false, "checkbox value must not alter wrapper visibility");
assert.equal(checkbox.hasAttribute("disabled"), false, "checkbox value must not disable wrapper");
assert.equal(checkbox.className, "neat-check", "checkbox value must not alter wrapper class");

receive({ neat: "update", id: "plain-button", text: "Hello", detail: "Created detail" });
assert.equal(plainButton.children.length, 2, "update must create detail node when absent");
assert.equal(plainButton.children[0].textContent, "Hello");
assert.equal(plainButton.children[1].className, "neat-detail");
assert.equal(plainButton.children[1].textContent, "Created detail");
assert.equal(plainButton.children[1].hidden, false);

receive({ neat: "update", id: "plain", text: "Changed" });
assert.equal(plain.textContent, "Changed");

receive({ neat: "value", id: "progress", value: "42", disabled: true });
assert.equal(progress.value, "42");
assert.equal(progress.getAttribute("disabled"), "");
receive({ neat: "value", id: "progress", disabled: false });
assert.equal(progress.hasAttribute("disabled"), false);

receive({ neat: "value", id: "select", value: "first" });
assert.equal(select.value, "first", "matching option value must update select");
receive({ neat: "value", id: "select", value: "missing" });
assert.equal(select.value, "first", "unmatched option value must leave select selection unchanged");
receive({ neat: "value", id: "select", value: "Text Only" });
assert.equal(select.value, "Text Only", "option text must act as fallback value");
receive({ neat: "value", id: "select", value: "missing", disabled: true });
assert.equal(select.value, "Text Only", "unmatched value must not clear select selection when disabling");
assert.equal(select.disabled, true, "disabled update must still apply to select");
receive({ neat: "value", id: "select", disabled: false });
assert.equal(select.value, "Text Only", "disabled-only update must preserve select selection");
assert.equal(select.disabled, false, "disabled false must still apply to select");

receive({ neat: "visible", visible: false, ids: ["batch-plain", "batch-check", "1bad", "", "bad id", 7, null, "batch-plain", "missing-node"] });
assert.equal(batchPlain.hidden, true, "batched visible:false must hide plain target and ignore invalid ids");
assert.equal(batchCheck.hidden, true, "batched visible:false must hide checkbox wrapper");
assert.equal(batchCheckInput.hasAttribute("hidden"), false, "batched visible:false must not hide checkbox input");
receive({ neat: "visible", visible: true, ids: ["batch-plain", "batch-check"] });
assert.equal(batchPlain.hidden, false, "batched visible:true must show plain target");
assert.equal(batchCheck.hidden, false, "batched visible:true must show checkbox wrapper");

receive({ neat: "visible", visible: false, id: "batch-plain", ids: ["batch-plain", "batch-check", "batch-plain"] });
assert.equal(batchPlain.hidden, true, "combined id and ids must hide plain target");
assert.equal(batchCheck.hidden, true, "combined id and ids must hide checkbox wrapper");
assert.equal(batchCheckInput.hasAttribute("hidden"), false, "combined id and ids must keep checkbox wrapper semantics");
receive({ neat: "visible", visible: true, ids: ["batch-plain", "batch-check"] });

receive({ neat: "class", ids: ["batch-plain", "batch-check"], add: ["is-batch"] });
assert.equal(batchPlain.className, "neat-text is-batch", "batched class add must target plain node");
assert.equal(batchCheck.className, "neat-check is-batch", "batched class add must target checkbox wrapper");
assert.equal(batchCheckInput.className, "neat-input", "batched class add must not target checkbox input");
receive({ neat: "class", id: "batch-plain", ids: ["batch-plain", "batch-check", "batch-plain"], remove: ["is-batch"], add: ["is-batch", "is-new"] });
assert.equal(batchPlain.className, "neat-text is-batch is-new", "remove-then-add must leave shared class present on plain target");
assert.equal(batchCheck.className, "neat-check is-batch is-new", "remove-then-add must leave shared class present on checkbox wrapper");
assert.equal(batchCheckInput.className, "neat-input", "batched class remove must not target checkbox input");
receive({ neat: "class", id: "batch-plain", remove: ["is-batch", "is-new"] });
assert.equal(batchPlain.className, "neat-text", "batched class remove must restore plain target");
receive({ neat: "class", ids: ["batch-check"], remove: ["is-batch", "is-new"] });
assert.equal(batchCheck.className, "neat-check", "batched class remove must restore checkbox wrapper");

receive({ neat: "visible", visible: false, ids: ["1bad", "", "bad id", 7, null, "-bad"] });
receive({ neat: "class", ids: ["1bad", "", "bad id", 7, null, "-bad"], add: ["should-not-apply"], remove: ["neat-text"] });
assert.equal(batchPlain.hidden, false, "invalid batched visible ids must leave plain target visible");
assert.equal(batchCheck.hidden, false, "invalid batched visible ids must leave checkbox wrapper visible");
assert.equal(batchPlain.className, "neat-text", "invalid batched class ids must leave plain target unchanged");
assert.equal(batchCheck.className, "neat-check", "invalid batched class ids must leave checkbox wrapper unchanged");

const webview = makeNode("div", "", "neat-webview");
const reloadButton = makeNode("button", "", "neat-webview-reload");
reloadButton.attrs["data-neat-webview-reload"] = "";
reloadButton._text = "Reload";
const webviewFrame = makeNode("iframe", "", "neat-webview-frame");
webviewFrame.attrs.src = "https://example.com/";
webview.children = [reloadButton, webviewFrame];
reloadButton.parentNode = webview;
webviewFrame.parentNode = webview;
webview.parentNode = root;
const clickButton = makeNode("button", "click-button", "neat-button");
clickButton.attrs["data-neat-event"] = "click";
clickButton.parentNode = root;
const disabledButton = makeNode("button", "disabled-button", "neat-button");
disabledButton.attrs["data-neat-event"] = "click";
disabledButton.attrs.disabled = "";
disabledButton.parentNode = root;
root.children.push(webview, clickButton, disabledButton);

const frameSrcWrites = [];
const setFrameAttribute = webviewFrame.setAttribute.bind(webviewFrame);
webviewFrame.setAttribute = (name, value) => {
  if (name === "src") frameSrcWrites.push(String(value));
  setFrameAttribute(name, value);
};

const eventsBeforeReload = sent.filter((message) => message.neat === "event").length;
click(reloadButton);
assert.deepEqual(frameSrcWrites, ["https://example.com/"], "reload must reset iframe src to its current attribute");
assert.equal(webviewFrame.getAttribute("src"), "https://example.com/");
assert.equal(sent.filter((message) => message.neat === "event").length, eventsBeforeReload, "reload must not emit click event");
reloadButton.attrs["data-neat-event"] = "click";
click(reloadButton);
assert.deepEqual(frameSrcWrites, ["https://example.com/", "https://example.com/"], "reload must win over data-neat-event");
assert.equal(sent.filter((message) => message.neat === "event").length, eventsBeforeReload, "reload with data-neat-event must not emit click event");

click(clickButton);
const clickEvents = sent.filter((message) => message.neat === "event" && message.event === "click" && message.id === "click-button");
assert.equal(clickEvents.length, 1, "ordinary data-neat-event button must emit click event");

const sentBeforeDisabled = sent.length;
click(disabledButton);
assert.equal(sent.length, sentBeforeDisabled, "disabled click must not emit event");

console.log("neat preview runtime: update/detail/label-width/visible/class/value/progress/batched-id/webview-reload checks passed");
