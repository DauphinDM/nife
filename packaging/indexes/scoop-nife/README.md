# Scoop bucket for Nife

```powershell
scoop bucket add nife https://github.com/DauphinDM/scoop-nife
scoop install nife
```

The manifest installs the portable Windows x64 ZIP and exposes `nifec` on
`PATH`. The engine host component in the ZIP is framework-dependent and needs
the .NET 10 Windows runtime; the compiler and libraries do not.
