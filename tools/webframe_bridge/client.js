(function install(register) {
"use strict";
const commands = {}, events = {};
window.bridge = { commands, events };
const pending = new Map(), listeners = new Map();
let next = 0;

function encode(code, id, type, value) {
    if (type === 1 && typeof value !== "boolean") throw new TypeError("expected boolean");
    if (type === 2 && (value | 0) !== value) throw new TypeError("expected i32");
    if (type === 3 && !(value instanceof Uint8Array)) throw new TypeError("expected Uint8Array");
    const size = type === 1 ? 1 : type === 2 ? 4 : value.length;
    if (size > 32761) throw new RangeError("message too large");
    const frame = new Uint8Array(7 + size);
    const view = new DataView(frame.buffer);
    frame[0] = 1;
    frame[1] = code;
    view.setInt32(2, id, true);
    frame[6] = type;
    if (type === 1) frame[7] = Number(value);
    if (type === 2) view.setInt32(7, value, true);
    if (type === 3) frame.set(value, 7);
    return Array.from(frame, byte => byte.toString(16).padStart(2, "0")).join("");
}

function call(code, type, result, value) {
    return new Promise((resolve, reject) => {
        if (pending.size >= 256 || next === 2147483647) throw new RangeError("request limit");
        const id = ++next;
        const text = encode(code, id, type, value);
        const timer = setTimeout(() => {
            pending.delete(id);
            reject(new Error("WebFrame request timed out"));
        }, 30000);
        pending.set(id, { code, type: result, resolve, timer });
        try {
            window.nife.send(text);
        } catch (error) {
            clearTimeout(timer);
            pending.delete(id);
            reject(error);
        }
    });
}

function listen(code, type, resolve) {
    if (typeof resolve !== "function") throw new TypeError("expected callback");
    const entry = { code, type, resolve };
    listeners.set(code, entry);
    return () => {
        if (listeners.get(code) === entry) listeners.delete(code);
    };
}

window.nife.onmessage = text => {
    if (typeof text !== "string" || text.length < 14 || text.length > 65536 ||
        text.length % 2 || /[^a-f0-9]/i.test(text)) return;
    const frame = Uint8Array.from(text.match(/../g), pair => parseInt(pair, 16));
    const view = new DataView(frame.buffer);
    const id = view.getInt32(2, true), type = frame[6];
    const entry = frame[0] === 2 && id > 0 ? pending.get(id) :
        frame[0] === 3 && id === 0 ? listeners.get(frame[1]) : null;
    if (!entry || entry.code !== frame[1] || entry.type !== type) return;
    if (type === 1 && (frame.length !== 8 || frame[7] > 1)) return;
    if (type === 2 && frame.length !== 11) return;
    if (id) {
        clearTimeout(entry.timer);
        pending.delete(id);
    }
    entry.resolve(type === 1 ? Boolean(frame[7]) : type === 2 ? view.getInt32(7, true) : frame.slice(7));
};
register(commands, events, call, listen);
})
