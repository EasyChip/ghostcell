# Native Linux distributions

The Debian package installs `/usr/bin/ghostcell`, a desktop entry and the compatibility link `/usr/bin/ghostcell-viewer`. APT replaces the former `ghost-cell` and `ghostcell-cli` packages. The AppImage and relocatable archive contain the same executable, Qt platform plugins, Tcl library and KLayout reader. Yosys is discovered on the host when requested.

## Build on Ubuntu 24.04 x86-64

Start with the dependencies and CMake build in the README, then run the following from the repository root.

```sh
sudo apt install squashfs-tools jq curl ripgrep dpkg-dev
scripts/package-linux.sh build/native build/release
scripts/make-release-metadata.sh build/release
```

The packager verifies the pinned AppImage runtime by SHA-256. An offline build can provide the same runtime with `APPIMAGE_RUNTIME=/path/to/runtime-x86_64`. `KLAYOUT_DIR` overrides the default `/usr/lib/klayout`. Each distribution targets the build host's Linux ABI.

## Manuals and branding

The packages install both PDFs in `share/doc/ghostcell`, where the desktop Help menu finds them. To rebuild the checked-in manuals, install WeasyPrint 68.1 and run `scripts/build-manuals.sh`. The editable HTML, shared print styles and desktop screenshot live in `docs/`. The official EasyChip wordmark comes from [easychip.org](https://easychip.org/brand/logo.svg). Archivo and IBM Plex Mono are distributed with their SIL Open Font Licenses in `assets/fonts/`.

## Install or run

```sh
sudo apt install ./build/release/ghostcell_*.deb
ghostcell gui

build/release/GhostCell-*-x86_64.AppImage gui
tar -xf build/release/ghostcell-*-linux-x86_64.tar.gz
./GhostCell/ghostcell capabilities --json
```

GitHub Actions builds and runs the headless CLI and live Qt tests on pull requests and main. A version tag or manual dispatch also packages the distributions, checks them for source files, and uploads checksums and the SPDX file inventory as workflow artifacts.
