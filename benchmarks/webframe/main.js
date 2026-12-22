const {app, BrowserWindow, ipcMain} = require("electron");
const path = require("node:path");

ipcMain.handle("echo", (_, value) => {
    if (value.startsWith("bench:")) console.log(value);
    return value;
});

let win;
app.whenReady().then(() => {
    win = new BrowserWindow({
        width: 800, height: 600, useContentSize: true,
        webPreferences: {preload: path.join(__dirname, "preload.js")}
    });
    win.loadFile(path.join(__dirname, "web/index.html"));
});
