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
    this.hidden = false;
    this._text = "";
    this._listeners = {};
    if (id) this.attrs["data-neat-id"] = id;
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
  addEventListener() {}
  contains(node) {
    if (node === this) return true;
    return this.children.some((child) => child.contains && child.contains(node));
  }
  matches(selector) {
    if (!selector.startsWith(".")) return false;
    return String(this.className || "").split(/\s+/).includes(selector.slice(1));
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
    if (!selector.startsWith(".")) return null;
    const className = selector.slice(1);
    for (const child of this.children) {
      if (String(child.className || "").split(/\s+/).includes(className)) return child;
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
const plainButton = makeNode("button", "plain-button", "neat-button");
plainButton.children = [makeNode("span", "", "neat-label-text", "Add detail")];
const progress = makeNode("progress", "progress", "neat-progress", "");
progress.attrs.value = "0";
progress.attrs.max = "100";
const all = [button, checkbox, checkboxInput, checkboxLabelSpan, plain, plainButton, progress];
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
root.addEventListener = function () {};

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

console.log("neat preview runtime: update/detail/label-width/progress checks passed");
