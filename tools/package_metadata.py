"""Read the application version and name delivery packages."""
from pathlib import Path
import argparse
import re

ROOT = Path(__file__).resolve().parents[1]


def application_version():
    header = (ROOT / "source/util/magnolia_paths.h").read_text()
    match = re.search(r'^#define MAGNOLIA_VERSION "([0-9]+\.[0-9]+\.[0-9]+)"$', header, re.M)
    if not match:
        raise ValueError("Expected a numeric MAJOR.MINOR.PATCH application version")
    return match[1]


def package_name():
    return f"Magnolia-PS3-v{application_version()}.pkg"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", action="store_true", help="print the application version")
    args = parser.parse_args()
    print(application_version() if args.version else package_name())
