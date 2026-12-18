# Chocolatey package

The nuspec and tools scripts package the portable Windows ZIP as `nife` and
expose `nifec` on `PATH`. Publishing requires a Chocolatey community account and
API key (`choco apikey` + `choco push`); no API key is available here, so the
package is prepared but not pushed. `chocolateyinstall.ps1` uses the same pinned
ZIP and SHA-256 as the Scoop and winget manifests.
