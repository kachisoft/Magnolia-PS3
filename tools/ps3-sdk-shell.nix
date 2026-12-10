{ pkgs }:
let
  libs = with pkgs; [ stdenv.cc.cc.lib glibc gmp mpfr libmpc isl zlib openssl libxml2 elfutils ];
  sdk = pkgs.fetchurl {
    url = "https://github.com/ps3dev/ps3dev/releases/download/nightly-2026-07-26/ps3dev-linux-X64.tar.gz";
    sha256 = "dcbed747e094c6a382dae5b0aacc322a1d4390d9f2849a7d750a96ea398ee8ab";
  };
in pkgs.mkShell {
  packages = with pkgs; [ gnumake gcc python3 patchelf ffmpeg curl openssl ];
  shellHook = ''
    export LD_LIBRARY_PATH="${pkgs.lib.makeLibraryPath libs}:''${LD_LIBRARY_PATH:-}"
    export PS3_SDK_ARCHIVE="${sdk}"
    export PS3_SDK_LOADER="$(cat ${pkgs.stdenv.cc}/nix-support/dynamic-linker)"
  '';
}
