Name:           nife
Version:        0.9.0
Release:        1
Summary:        Compiler for the Nife programming language
License:        LicenseRef-Nife
URL:            https://github.com/DauphinDM/nife
Source0:        https://github.com/DauphinDM/nife/releases/download/v%{version}/nife-%{version}.tar.gz

BuildRequires:  cmake
BuildRequires:  gcc-c++
BuildRequires:  libstdc++-static
BuildRequires:  make
BuildRequires:  pkgconfig(webkit2gtk-4.1)
BuildRequires:  pkgconfig(gtk+-3.0)

Requires:       webkit2gtk4.1
Requires:       gtk3

%description
Nife is a small ahead-of-time compiler for the Nife programming language.
It emits standalone x86_64 executables for Linux and Windows.
The Linux WebFrame helper links against the system WebKitGTK 4.1 and GTK 3
runtime; no web engine is bundled.

%prep
%setup -q -n nife-%{version}

%build
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DBUILD_TESTING=OFF -DNIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON
cmake --build build --parallel

%install
DESTDIR=%{buildroot} cmake --install build

%files
%{_bindir}/nifec
%{_bindir}/nifeweb-pack
%{_datadir}/nife
%{_datadir}/doc/nife

%changelog
* Wed Dec 30 2026 Nife Maintainers <noreply@users.noreply.github.com> - 0.9.0-1
- Add Copy delegate conditional expressions, expanded inline const generic expressions, interface/impl const generic method parameters, and local view aliases, field/generic/index views.

* Wed Dec 30 2026 Nife Maintainers <noreply@users.noreply.github.com> - 0.8.4-1
- Add inline const generic expressions, structural equality for Copy aggregates and fixed arrays, user-defined equality operators for array elements, conditional expressions for Copy aggregates, and README rewrite.

* Tue Dec 29 2026 Nife Maintainers <noreply@users.noreply.github.com> - 0.8.3-1
- Add WebFrame phase 1 and Neat native UI updates, split out the Installation Manager, add const generics, local constants, range patterns, rvalue receivers, and compound field/index assignments.

* Sun Dec 20 2026 Nife Maintainers <noreply@users.noreply.github.com> - 0.8.1-1
- Add pass 73 vector/fast-return optimizations, payload enums with binding patterns and match expressions, the Arena library with 43 modules in 8 groups, and curated release notes.

* Sun Dec 20 2026 Nife Maintainers <noreply@users.noreply.github.com> - 0.8.0-1
- Add C-like enums with match, struct methods/this, numeric-only C ABI struct interop, SSE2 loop/buffer vectorization, non-loop register placement, and Sort radix cleanup.

* Sun Dec 20 2026 Nife Maintainers <noreply@users.noreply.github.com> - 0.7.0-1
- Add value structs M1, iterative branch relaxation with static-linked nifec, and review fixes.

* Sat Dec 19 2026 Nife Maintainers <noreply@users.noreply.github.com> - 0.6.2-1
- Add allocator, codegen bounds, JSON, math/float, string, Endian and CSV optimizations plus Rust parity harness.

* Sat Dec 19 2026 Nife Maintainers <noreply@users.noreply.github.com> - 0.6.1-1
- Add compact JSON paths, codegen and library optimizations, and console fast paths.

* Fri Dec 18 2026 Nife Maintainers <noreply@users.noreply.github.com> - 0.6.0-1
- Include the expanded library catalog and automatic library discovery.

* Fri Dec 18 2026 Nife Maintainers <noreply@users.noreply.github.com> - 0.5.0-1
- Release 0.5.0.
