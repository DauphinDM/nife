const {contextBridge, ipcRenderer} = require("electron");
contextBridge.exposeInMainWorld("electronEcho", value => ipcRenderer.invoke("echo", value));
