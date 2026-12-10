{
  description = "PS3 baseline and host-test development environment";
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/2786a2a72088ecf32aea5b3ec52099e6a7cff78f";
  outputs = { nixpkgs, ... }: {
    devShells.x86_64-linux.default = import ./tools/ps3-sdk-shell.nix {
      pkgs = import nixpkgs { system = "x86_64-linux"; config = {}; overlays = []; };
    };
  };
}
