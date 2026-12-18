# SPDX-License-Identifier: Apache-2.0
"""Fetch and extract pinned Azure Linux boot components without installation."""

import argparse
from http.client import HTTPException
from pathlib import Path
import shutil
import subprocess
from rig import packages
from rig.artifacts import sha256  # noqa: F401
from rig.formats import validate_pe
from .boot import ESP_COMPONENTS

PACKAGE_URL = "https://packages.microsoft.com/azurelinux/3.0/prod/"
PACKAGES = {
    "base/x86_64/Packages/s/shim-16.1-2.azl3.x86_64.rpm":
        "51721cfc553def546ec48ea24526da493f199accc105e7d84d27d8bd41c2c775",
    "base/x86_64/Packages/g/grub2-efi-binary-2.06-28.azl3.x86_64.rpm":
        "6bcc1bb2ea0a12c1d095935159242ca353fe9f9ce3a087056d9b02d7ce16d731",
    "base/x86_64/Packages/h/hvloader-1.0.1-5.azl3.x86_64.rpm":
        "5363ff63b0774db99fa8ddf1a5ab4f5387fbe628e6f23a8ba713d104748e7400",
    "ms-non-oss/x86_64/Packages/m/mshv-26100.10068.2611102249.2-1.azl3.x86_64.rpm":
        "26361fba0553ef7cb22632484f637ce41b76ca17d7f689cd2836b420a9b08492",
    "ms-non-oss/x86_64/Packages/m/"
    "mshv-bootloader-lx-26100.10068.2611102249.2-1.azl3.x86_64.rpm":
        "b61931455f47fe37ecc37be76c789cca2c7a456b148dca6ab760c16c885dba9e",
}
FILES = (
    *ESP_COMPONENTS.values(),
    "licenses/hvloader/LICENSE",
    "licenses/mshv/EULA.txt",
    "licenses/mshv-bootloader-lx/EULA.txt",
)


def download(name, expected, cache, *, url=None):
    return packages.download(
        name, expected, cache, url=PACKAGE_URL + name if url is None else url)


def _populate(root):
    prepared = root / "boot/efi"
    for name in ESP_COMPONENTS.values():
        path = prepared / name
        with path.open("rb") as stream:
            validate_pe(stream, path.stat().st_size)
    shutil.copytree(root / "usr/share/licenses", prepared / "licenses")
    return prepared


def fetch(output):
    return packages.prepare(
        output, "esp", PACKAGES, FILES, download=download, populate=_populate,
        required=ESP_COMPONENTS.values(), cache_name="rpms")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True,
                        help="Directory containing cached RPMs and extracted ESP files")
    args = parser.parse_args(argv)
    print("MSHV use requires an active Microsoft Azure agreement. Review the package EULAs.",
          flush=True)
    try:
        esp = fetch(args.output)
    except (OSError, RuntimeError, ValueError, HTTPException, subprocess.SubprocessError) as error:
        parser.exit(2, f"Boot component preparation failed: {error}\n")
    print(f"Boot components: {esp}")


if __name__ == "__main__":
    main()
