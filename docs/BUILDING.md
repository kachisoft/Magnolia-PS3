# Building Magnolia

Build on x86_64 Linux with Nix and flakes enabled. Run commands from the repository root. The first run downloads the pinned Nix inputs and PS3 SDK unless they are already cached.

## Compile for PS3

```sh
nix develop path:.
bash tools/prepare-ps3-sdk.sh
export PS3DEV="$PWD/work/ps3dev-pinned"
export PSL1GHT="$PS3DEV"
export PATH="$PS3DEV/bin:$PS3DEV/ppu/bin:$PS3DEV/spu/bin:$PATH"
make -j8 obj
```

The SDK setup verifies the archive checksum before extraction and prepares host tools for the pinned Nix environment. Run setup once per checkout and again if the SDK or host loader changes.

## Run host tests

From the same Nix shell:

```sh
make -C tests -f Makefile.host -j8 check
```

Tests use local fixtures, including synthetic streams generated with FFmpeg. Host tests do not establish physical console compatibility.

## Build and verify a package

Use the same Nix shell and SDK environment. The build refuses to overwrite an existing delivery file, so move any package you want to keep before building.

```sh
make -j8 pkg
python3 tools/verify_pkg.py
(cd outputs && sha256sum Magnolia-PS3-v1.0.0.pkg)
```

Version 1.0.0 produces `outputs/Magnolia-PS3-v1.0.0.pkg`. The verifier checks the executable, title identity, XMB category and packaged resources. Install from Package Manager and launch Magnolia under **TV/Video Services**.

Magnolia creates `/dev_hdd0/game/MGNL00001/USRDIR/data/` for credentials, settings, caches and logs. Keep its contents private. The PKG contains static resources and the executable.

The release distribution includes the package checksum and corresponding source materials required by the applicable licenses.
