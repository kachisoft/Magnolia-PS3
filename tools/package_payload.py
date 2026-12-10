"""Allowlist of static Magnolia package inputs and the SDK-generated files."""
import argparse
from pathlib import Path
from shutil import copyfile

from package_metadata import ROOT

NOTICES = (
    "Apache-2.0.txt",
    "FAAD2-2.7-COPYING.txt",
    "GCC-7.2.0-COPYING.RUNTIME.txt",
    "LGPL-2.1.txt",
    "MPL-2.0.txt",
    "MbedTLS-2.28.10-LICENSE.txt",
    "Michroma-OFL-1.1.txt",
    "Monocypher-LICENCE.txt",
    "PSL1GHT-MIT.txt",
    "Tabler-Icons-MIT.txt",
    "curl-7.64.1-COPYING.txt",
    "newlib-1.20.0-COPYING.NEWLIB.txt",
    "zlib-1.2.13-LICENSE.txt",
)
FONTS = (
    "JFSub-Arabic.ttf", "JFSub-CJK.otf", "JFSub-Hebrew.ttf",
    "OFL-NotoSans.txt", "OFL-NotoSansCJK.txt",
)
FILES = {
    "USRDIR/certs/cacert.pem": "assets/certs/cacert.pem",
    "USRDIR/magnolia-ui.png": "assets/branding/magnolia-ui.png",
    "USRDIR/licenses/OpenSans-OFL.txt": "assets/fonts/opensans/OFL.txt",
    **{f"USRDIR/licenses/{name}": name for name in ("LICENSE", "NOTICE", "CREDITS.md")},
    **{f"USRDIR/licenses/{name}": f"licenses/third-party/{name}" for name in NOTICES},
    **{f"USRDIR/fonts/{name}": f"subtitle-fonts/{name}" for name in FONTS},
}
SDK_FILES = {"PARAM.SFO", "ICON0.PNG", "USRDIR/EBOOT.BIN"}


def verify_payload(directory, sdk=False):
    expected = FILES.keys() | (SDK_FILES if sdk else set())
    directories = {parent.as_posix() for name in expected for parent in Path(name).parents}
    if not directory.is_dir() or directory.is_symlink():
        raise RuntimeError("Package staging must be a real directory")
    actual = set()
    for path in directory.rglob("*"):
        relative = path.relative_to(directory).as_posix()
        if path.is_symlink():
            raise RuntimeError("Symlinks are forbidden in package staging")
        if path.is_dir() and relative in directories:
            continue
        if not path.is_file() or relative not in expected:
            raise RuntimeError("Unexpected entry in package staging")
        actual.add(relative)
    if actual != expected:
        raise RuntimeError(f"Missing package inputs: {', '.join(sorted(expected - actual))}")


def stage_payload(directory):
    directory.mkdir()
    for name, relative in FILES.items():
        source = ROOT / relative
        if not source.is_file() or source.resolve() != source:
            raise RuntimeError(f"Expected a regular package input: {relative}")
        target = directory / name
        target.parent.mkdir(parents=True, exist_ok=True)
        copyfile(source, target)
    verify_payload(directory)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("stage", "check"))
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    (stage_payload if args.operation == "stage" else verify_payload)(args.directory)
