{ lib, stdenv, cmake, pkg-config, webkitgtk_4_1, gtk3 }:

stdenv.mkDerivation {
  pname = "nife";
  version = lib.removeSuffix "\n" (builtins.readFile ../VERSION);
  src = lib.cleanSource ../.;

  nativeBuildInputs = [ cmake pkg-config ];
  buildInputs = [ webkitgtk_4_1 gtk3 ];

  cmakeFlags = [ "-DBUILD_TESTING=OFF" "-DNIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON" ];

  meta = {
    description = "Compiler for the Nife programming language";
    homepage = "https://github.com/DauphinDM/nife";
    mainProgram = "nifec";
    platforms = lib.platforms.linux;
    # The repository does not select a license; no license metadata is claimed.
  };
}
