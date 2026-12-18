# Homebrew tap for Nife

```sh
brew tap DauphinDM/nife
brew trust --formula dauphindm/nife/nife
brew install nife
```

Homebrew 4.6+ requires trusting third-party tap formulae before loading them.

The tap repository is `DauphinDM/homebrew-nife`; the formula builds the release
source tarball with CMake and installs `nifec`, the Nife libraries, examples,
shaders, and documentation. License metadata is `LicenseRef-Nife` because no
repository LICENSE has been selected yet.
