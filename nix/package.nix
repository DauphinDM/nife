{ lib, stdenv, cmake }:

stdenv.mkDerivation {
  pname = "nife";
  version = lib.removeSuffix "\n" (builtins.readFile ../VERSION);
  src = lib.cleanSource ../.;

  nativeBuildInputs = [ cmake ];

  cmakeFlags = [ "-DBUILD_TESTING=OFF" ];

  meta = {
    description = "Compiler for the Nife programming language";
    homepage = "https://github.com/DauphinDM/nife";
    mainProgram = "nifec";
    platforms = lib.platforms.linux;
    # The repository does not select a license; no license metadata is claimed.
  };
}
