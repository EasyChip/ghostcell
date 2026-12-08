#!/usr/bin/env bash
# Build a relocatable Linux tree for the archive and AppImage.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
build=$(realpath "${1:-$root/build/native}")
release=$(realpath -m "${2:-$root/build/release}")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
app=$work/GhostCell
klayout=${KLAYOUT_DIR:-/usr/lib/klayout}
plugins=$(qmake -query QT_INSTALL_PLUGINS)
mkdir -p "$release" "$app/usr/"{bin,lib,plugins/platforms,plugins/imageformats,plugins/iconengines,share/tcltk}
cmake --install "$build" --prefix "$app/usr" --strip
version=$("$app/usr/bin/ghostcell" version --json | jq -r .version)
cp -L "$plugins/platforms/"{libqxcb.so,libqoffscreen.so} "$app/usr/plugins/platforms/"
cp -L "$plugins/imageformats/libqsvg.so" "$app/usr/plugins/imageformats/"
cp -L "$plugins/iconengines/libqsvgicon.so" "$app/usr/plugins/iconengines/"
tcl_library=$(echo 'puts [info library]' | tclsh)
cp -R "$tcl_library" "$app/usr/share/tcltk/tcl8.6"
rm -f "$app/usr/share/tcltk/tcl8.6/tclAppInit.c"
mkdir -p "$app/usr/lib/klayout/db_plugins"
cp -L "$klayout/strm2txt" "$app/usr/lib/klayout/"
cp -L "$klayout/db_plugins/"*.so "$app/usr/lib/klayout/db_plugins/"
ln -s klayout/db_plugins "$app/usr/lib/db_plugins"

# Include runtime libraries loaded explicitly by Qt and KLayout as well as ELF dependencies.
export LD_LIBRARY_PATH="$klayout${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
for elf in "$app/usr/bin/ghostcell" "$app/usr/lib/klayout/strm2txt" \
           "$app/usr/lib/klayout/db_plugins/"*.so "$app/usr/plugins/"*/*.so; do
  ldd "$elf" >> "$work/dependencies"
done
if grep -q 'not found' "$work/dependencies"; then
  cat "$work/dependencies" >&2
  exit 1
fi
while read -r soname path; do
  case "$soname" in
    libc.so.*|libm.so.*|libdl.so.*|librt.so.*|libpthread.so.*|libresolv.so.*|libutil.so.*|libGL*.so.*|libEGL.so.*) continue ;;
  esac
  cp -L "$path" "$app/usr/lib/$soname"
done < <(awk '$2=="=>" && $3 ~ /^\// {print $1, $3}' "$work/dependencies" | sort -u)
# Include notices for the runtime components that are redistributed here.
notices="$app/usr/share/doc/ghostcell/third-party"
mkdir -p "$notices"
mapfile -t libpaths < <(awk '$2=="=>" && $3 ~ /^\// {print $3}' "$work/dependencies" | sort -u | xargs -r realpath)
dpkg-query -S "${libpaths[@]}" 2>/dev/null | sed 's/: .*//' | sort -u > "$work/packages" || true
printf '%s\n' klayout tcl8.6 libyaml-cpp-dev >> "$work/packages"
while read -r package; do
  name=${package%%:*}
  for docdir in /usr/share/doc "${klayout%/lib/klayout}/share/doc"; do
    if [[ -f "$docdir/$name/copyright" ]]; then
      cp -L "$docdir/$name/copyright" "$notices/$name"
      break
    fi
  done
done < <(sort -u "$work/packages")
cp "$root/packaging/AppRun" "$app/AppRun"
chmod +x "$app/AppRun"
ln -s AppRun "$app/ghostcell"
cp "$root/packaging/ghostcell.desktop" "$app/ghostcell.desktop"
cp "$root/assets/logo.svg" "$app/ghostcell.svg"
ln -s ghostcell.svg "$app/.DirIcon"
tar -C "$work" -czf "$release/ghostcell-$version-linux-x86_64.tar.gz" GhostCell

runtime=${APPIMAGE_RUNTIME:-$work/runtime}
if [[ ! -f $runtime ]]; then
  curl --fail --location --retry 3 https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 -o "$runtime"
fi
echo "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d  $runtime" | sha256sum -c -
mksquashfs "$app" "$work/filesystem" -noappend -all-root -processors 2 -quiet
image="$release/GhostCell-$version-x86_64.AppImage"
cat "$runtime" "$work/filesystem" > "$image"
chmod +x "$image"
cpack --config "$build/CPackConfig.cmake" -G DEB -B "$release"
