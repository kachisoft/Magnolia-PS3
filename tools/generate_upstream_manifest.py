import hashlib
import subprocess
from pathlib import Path

base = Path("work/upstream")
expected = "0d6fece1a3f2bbc028694bdf50f56cb2ca690c71"
head = subprocess.check_output(["git", "-C", str(base), "rev-parse", "HEAD"], text=True).strip()
if head != expected:
    raise SystemExit(f"Unexpected upstream commit: {head}")
subprocess.run(["git", "-C", str(base), "diff", "--quiet"], check=True)
subprocess.run(["git", "-C", str(base), "diff", "--cached", "--quiet"], check=True)
files = subprocess.check_output(["git", "-C", str(base), "ls-files", "-z"]).decode().split("\0")
replace = {
    "ICON0.PNG", "sfo.xml", "source/audio/ui_sfx.cpp",
    "source/gfx/satoshi_bold.h", "source/gfx/satoshi_regular.h",
    "source/gfx/fonts/Satoshi-Bold.otf", "source/gfx/fonts/Satoshi-Regular.otf",
    "source/gfx/fonts/LICENSES.md", "source/gfx/jfmark_png.h",
    "source/gfx/jfmark_hd_png.h", "source/gfx/notosansjp.h",
    "source/ui/render/jf_logo_geom.h", "source/ui/fonts/ps_buttons_png.h",
    "Makefile", "tools/verify_pkg.py", "source/ui/render/ui_text.cpp",
    "source/ui/render/ui_widgets.cpp", "source/ui/render/boot_anim.cpp",
    "source/ui/render/ui_about.cpp", "source/main.cpp",
    "source/util/jf_paths.cpp", "source/api/login_store.cpp",
    "source/util/plog.cpp",
    "source/net/update_check.cpp",
    "source/video/display_24p.cpp", "source/video/avconf_capture.cpp",
    "source/ui/theme.cpp",
}
root = {"LICENSE", "NOTICE", "CREDITS.md", "Makefile", "AGENTS.md", ".clinerules"}
tools = {"tools/verify_pkg.py", "tools/i18n.py", "tools/make_subtitle_fonts.py"}
rows = []
for path in filter(None, files):
    data = (base / path).read_bytes()
    if path.startswith(("source/offline/", "source/music/", "third_party/mohasi_fs/")):
        status = "DISABLE"
    elif path in replace:
        status = "DISABLE" if path == "source/audio/ui_sfx.cpp" else "REPLACE"
    elif path.startswith("source/gfx/") and path.endswith((".fpo", ".fp", ".fpo.dump")):
        status = "DISABLE"
    elif path.startswith(("source/", "third_party/", "subtitle-fonts/", "themes/")) or path in root or path in tools:
        status = "RETAIN"
    elif path.startswith("tests/") and not path.startswith("tests/fixtures/"):
        status = "RETAIN"
    else:
        status = "DISABLE"
    rows.append(f"{status}\t{hashlib.sha256(data).hexdigest()}\t{path}\n")
Path("docs/UPSTREAM_FILE_MANIFEST.tsv").write_text("decision\tupstream_sha256\tupstream_path\n" + "".join(rows))
print(f"Inventoried {len(rows)} upstream tracked files")
