"use strict";

function echo(value) {
    if (window.nife) {
        return new Promise(resolve => {
            window.nife.onmessage = resolve;
            window.nife.send(value);
        });
    }
    if (window.__TAURI__) return window.__TAURI__.core.invoke("echo", {value});
    return window.electronEcho(value);
}

window.addEventListener("load", async () => {
    await new Promise(resolve => requestAnimationFrame(resolve));
    echo("bench:ready");
    await new Promise(resolve => setTimeout(resolve, 1500));
    const value = "x".repeat(64);
    for (let i = 0; i < 20; i++) await echo(value);
    const start = performance.now();
    for (let i = 0; i < 1000; i++) {
        if (await echo(value) !== value) throw Error("Echo mismatch");
    }
    await echo("bench:" + (performance.now() - start));
});
