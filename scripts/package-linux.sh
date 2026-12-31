#!/usr/bin/env bash
# Turns a CMake build of Montage on Linux into a self-contained folder in the AppImage layout (AppRun, the desktop
# entry and icon, usr/), a tarball of it and, given an AppImage runtime, an AppImage. scripts/package-flatpak.sh makes
# the Flatpak bundle from the same folder.
#
#   scripts/package-linux.sh [build-dir]   -> dist/Montage/ and dist/Montage-<version>-linux-<arch>.tar.xz
#   MONTAGE_APPIMAGE_RUNTIME=<file> MONTAGE_APPIMAGE_RUNTIME_VERSION=<release> scripts/package-linux.sh [build-dir]
#                                          -> also dist/Montage-<version>-linux-<arch>.AppImage
#
# The AppImage runtime is the ELF program an AppImage starts with (CI fetches the AppImage project's type2-runtime,
# at a pinned release, and checks its SHA-256: .github/workflows/package.yml); its parts' licences and sources go into
# the licences folder like a bundled library's (packaging/linux/appimage-runtime). The folder follows it as a SquashFS image, compressed with
# MONTAGE_APPIMAGE_COMPRESSION (gzip unless set: the one every runtime reads). Before packing, the folder's desktop
# entry, the .montage file type and the icons are checked.
#
# Needs patchelf, and mksquashfs (squashfs-tools) for the AppImage. Everything Montage loads is put in the folder (Qt
# and its plug-ins, FFmpeg, OpenColorIO, ONNX Runtime...) except what must be the system's own: the C library and
# the C++ runtime, the libraries tied to its drivers, display server, fonts and sound server, and D-Bus (is_system
# below). So the folder runs on systems with the C library it was built against or a later one (built on Ubuntu
# 24.04: glibc 2.39, as in Debian 13, Fedora 40 and later). Qt's multimedia plug-ins are left out: Montage uses only
# its audio devices, which Qt reaches without them.
#
# The licences folder (Help › Licences…, usr/share/montage/licenses) has Montage's and its compiled-in parts'
# licences (package-licences.sh), then each bundled library's, by the Debian package it came from (or Qt's
# installation, FFmpeg's build or ONNX Runtime's release), in BUNDLED.txt with its version, licence and source. With
# MONTAGE_SOURCES_DIR set (a release), each package's source (fetch-ubuntu-source.sh, which wants deb-src in apt's sources),
# Qt's and ICU's source archives and the FFmpeg tarball are put there too.
set -euo pipefail

BUILD=${1:-build}
VERSION=$(sed -n 's/^project(Montage VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
ARCH=$(uname -m)
ID=com.simonlowes.montage
OUT=dist/Montage
USR=$OUT/usr
TAR="dist/Montage-$VERSION-linux-$ARCH.tar.xz"
APPIMAGE="dist/Montage-$VERSION-linux-$ARCH.AppImage"
PATCHELF=${PATCHELF:-patchelf}

command -v "$PATCHELF" > /dev/null || { echo "patchelf not found" >&2; exit 1; }
command -v readelf > /dev/null || { echo "readelf not found (binutils)" >&2; exit 1; }
[ -f "$BUILD/CMakeCache.txt" ] || { echo "No CMake build at $BUILD" >&2; exit 1; }
cache_value() { sed -n "s/^$1:[A-Z]*=//p" "$BUILD/CMakeCache.txt" | head -1; }
is_elf() { [ "$(head -c 4 "$1" 2> /dev/null | od -An -c | tr -d ' ')" = '177ELF' ]; }

# The libraries a file asks for itself (not those they ask for in turn), each with where the loader finds it: "<name>
# <path>", the path "not" when it finds none.
asks_for() {
  local own
  own=" $(readelf -d "$1" 2> /dev/null | sed -n 's/.*(NEEDED).*\[\(.*\)\].*/\1/p' | tr '\n' ' ' || true)"
  { ldd "$1" 2> /dev/null || true; } | awk -v own="$own" '$2 == "=>" && index(own, " " $1 " ") { print $1, $3 }'
}

# What comes from the system: the C library, the C++ and GCC runtime, GL, EGL, Vulkan, GBM and DRM (the drivers' own),
# X11's and Wayland's client libraries, fontconfig, FreeType and HarfBuzz (with the system's font settings), ALSA and
# JACK (with the system's sound plug-ins), D-Bus, udev and systemd, zlib, expat and libuuid. Everything else is
# bundled, including the xcb utility libraries Qt's xcb plug-in needs, which not every system installs.
is_system() {
  case "$1" in
    libxcb-icccm.so.* | libxcb-image.so.* | libxcb-keysyms.so.* | libxcb-render-util.so.* | libxcb-cursor.so.* | \
      libxcb-util.so.* | libxcb-ewmh.so.*) return 1 ;;
    ld-linux*.so.* | libc.so.* | libm.so.* | libdl.so.* | libpthread.so.* | librt.so.* | libresolv.so.* | libutil.so.* | \
      libmvec.so.* | libanl.so.* | libnss_*.so.* | libBrokenLocale.so.* | libthread_db.so.* | libcrypt.so.* | \
      libstdc++.so.* | libgcc_s.so.* | \
      libGL.so.* | libGLX.so.* | libEGL.so.* | libGLdispatch.so.* | libOpenGL.so.* | libGLESv1_CM.so.* | libGLESv2.so.* | \
      libgbm.so.* | libdrm.so.* | libdrm_*.so.* | libvulkan.so.* | \
      libX11.so.* | libX11-xcb.so.* | libxcb.so.* | libxcb-*.so.* | libXau.so.* | libXdmcp.so.* | libXext.so.* | \
      libXrender.so.* | libXfixes.so.* | libXi.so.* | libXrandr.so.* | libXcursor.so.* | libXinerama.so.* | libXss.so.* | \
      libXv.so.* | libXxf86vm.so.* | libXcomposite.so.* | libXdamage.so.* | libXtst.so.* | libxshmfence.so.* | \
      libICE.so.* | libSM.so.* | \
      libwayland-client.so.* | libwayland-cursor.so.* | libwayland-egl.so.* | libwayland-server.so.* | \
      libfontconfig.so.* | libfreetype.so.* | libharfbuzz.so.* | \
      libasound.so.* | libjack.so.* | libjackserver.so.* | \
      libdbus-1.so.* | libudev.so.* | libsystemd.so.* | libusb-1.0.so.* | libz.so.* | libexpat.so.* | libuuid.so.*) return 0 ;;
  esac
  return 1
}

rm -rf "$OUT" "$TAR" "$APPIMAGE"
mkdir -p dist

# The programs, desktop entry, metainfo, icons, file type and Montage's own licences, as CMake installs them, the
# programs stripped of their debugging information.
cmake --install "$BUILD" --prefix "$(pwd)/$USR" --strip > /dev/null
for p in montage montage-cli montage-plugin-probe montage-pluginhost; do
  [ -x "$USR/bin/$p" ] || { echo "No $p in the install: build with MONTAGE_BUILD_APP=ON" >&2; exit 1; }
done
# (only what Montage installs: the headers, static libraries and CMake files of libraries it fetches are not wanted)
rm -rf "$USR/include" "$USR/lib" "$USR/share/doc" "$USR/share/pkgconfig"
find "$USR/share" -mindepth 1 -maxdepth 1 ! -name applications ! -name metainfo ! -name icons ! -name mime ! -name montage \
  -exec rm -rf {} +
find "$USR/bin" -mindepth 1 ! -name montage ! -name montage-cli ! -name montage-plugin-probe ! -name montage-pluginhost \
  -exec rm -rf {} +
mkdir -p "$USR/lib" "$USR/plugins" "$USR/translations"

# Qt: its plug-ins for X11 (xcb, with GLX and EGL), Wayland, the headless "offscreen" platform montage-cli runs on, input
# methods, image formats, icons, TLS, network information and the desktop portal (file dialogs in the Flatpak);
# Qt's translations of its own dialogs; and qt.conf, which tells Qt they are here.
QT6_DIR=$(cache_value Qt6_DIR)
QTPATHS=""
for c in "${QT6_DIR%/lib/cmake/Qt6}/bin/qtpaths6" "${QT6_DIR%/lib/cmake/Qt6}/bin/qtpaths" "$(command -v qtpaths6 || true)"; do
  if [ -n "$c" ] && [ -x "$c" ]; then QTPATHS=$c; break; fi
done
[ -n "$QTPATHS" ] || { echo "qtpaths not found for the Qt at $QT6_DIR" >&2; exit 1; }
QT_PREFIX=$("$QTPATHS" --query QT_INSTALL_PREFIX)
QT_LIBS=$("$QTPATHS" --query QT_INSTALL_LIBS)
QT_PLUGINS=$("$QTPATHS" --query QT_INSTALL_PLUGINS)
QT_TRANSLATIONS=$("$QTPATHS" --query QT_INSTALL_TRANSLATIONS)
QT_VERSION=$("$QTPATHS" --query QT_VERSION)
for need in libqxcb.so libqoffscreen.so; do
  [ -f "$QT_PLUGINS/platforms/$need" ] || { echo "Qt's $need is not in $QT_PLUGINS/platforms" >&2; exit 1; }
done
# (Wayland's, whatever this Qt names it)
ls "$QT_PLUGINS"/platforms/libqwayland*.so > /dev/null 2>&1 || { echo "Qt's Wayland platform is not in $QT_PLUGINS/platforms" >&2; exit 1; }
mkdir -p "$USR/plugins/platforms"
cp "$QT_PLUGINS"/platforms/libqxcb.so "$QT_PLUGINS"/platforms/libqoffscreen.so "$QT_PLUGINS"/platforms/libqwayland*.so \
  "$USR/plugins/platforms/"
for d in xcbglintegrations wayland-graphics-integration-client wayland-shell-integration wayland-decoration-client \
         platforminputcontexts imageformats iconengines tls networkinformation; do
  if [ -d "$QT_PLUGINS/$d" ]; then cp -R "$QT_PLUGINS/$d" "$USR/plugins/"; fi
done
if [ -f "$QT_PLUGINS/platformthemes/libqxdgdesktopportal.so" ]; then
  mkdir -p "$USR/plugins/platformthemes"
  cp "$QT_PLUGINS/platformthemes/libqxdgdesktopportal.so" "$USR/plugins/platformthemes/"
fi
cp "$QT_TRANSLATIONS"/qtbase_*.qm "$USR/translations/" 2> /dev/null || echo "Qt's translations not found; its dialogs stay in English" >&2
cat > "$USR/bin/qt.conf" << 'EOF'
[Paths]
Prefix = ..
Plugins = plugins
Translations = translations
EOF

# Where each bundled library came from, for the licences below.
origins="$(mktemp)"
owners="$(mktemp)"
trap 'rm -f "$origins" "$owners"' EXIT

# ONNX Runtime's shared provider library, which it loads by name beside itself (not a link-time dependency).
ORT_LIB=$(cache_value ORT_LIBRARY)
ORT_DIR=""
if [ -n "$ORT_LIB" ] && [ -e "$ORT_LIB" ]; then
  ORT_DIR=$(dirname "$(readlink -f "$ORT_LIB")")
  if [ -e "$ORT_DIR/libonnxruntime_providers_shared.so" ]; then
    cp -L "$ORT_DIR/libonnxruntime_providers_shared.so" "$USR/lib/"
    echo "libonnxruntime_providers_shared.so $ORT_DIR/libonnxruntime_providers_shared.so" >> "$origins"
  fi
fi

# Every library the programs, the plug-ins and the bundled libraries themselves ask for, but the system's: those of
# each file, then of each library copied for it, until none is new. What the system's own libraries ask for in turn is
# the system's too (X11's libbsd, say): they find theirs, never ours. Qt's, FFmpeg's and ONNX Runtime's folders are
# searched first, so a plug-in's Qt libraries are those of the Qt it came with, not a Qt the system also has.
avcodec=$(cache_value pkgcfg_lib_FFMPEG_avcodec)
FFPREFIX=$(dirname "$(dirname "$avcodec")")
# (FFmpeg's first: the FFmpeg Montage was built against, whatever FFmpeg Qt's own folder carries)
export LD_LIBRARY_PATH="$FFPREFIX/lib:$QT_LIBS${ORT_DIR:+:$ORT_DIR}"
todo=$(find "$USR/bin" "$USR/lib" "$USR/plugins" -type f)
while [ -n "$todo" ]; do
  copied=""
  while read -r name path; do
    is_system "$name" && continue
    [ -e "$USR/lib/$name" ] && continue
    cp -L "$path" "$USR/lib/$name"
    chmod u+w "$USR/lib/$name"
    echo "$name $path" >> "$origins"
    copied+="$USR/lib/$name"$'\n'
  done < <(while read -r f; do
             if [ -n "$f" ] && is_elf "$f"; then asks_for "$f"; fi
           done <<< "$todo" | awk '$2 ~ /^\//' | sort -u)
  todo=$copied
done
unset LD_LIBRARY_PATH

# Run paths: the programs look in ../lib, the libraries beside themselves, the plug-ins two folders up.
find "$USR/bin" -type f | while read -r f; do if is_elf "$f"; then "$PATCHELF" --set-rpath '$ORIGIN/../lib' "$f"; fi; done
find "$USR/lib" -maxdepth 1 -type f | while read -r f; do if is_elf "$f"; then "$PATCHELF" --set-rpath '$ORIGIN' "$f"; fi; done
find "$USR/plugins" -type f -name '*.so' | while read -r f; do "$PATCHELF" --set-rpath '$ORIGIN/../../lib' "$f"; done

# Every library a file here asks for must now be in the folder or be one of the system's own (or the folder only works
# on this machine), and nothing may be missing.
problems=$(find "$USR" -type f | while read -r f; do
  is_elf "$f" || continue
  asks_for "$f" | while read -r name path; do
    case "$path" in
      not) echo "$f -> $name (not found)" ;;
      "$(pwd)/$USR"/* | "$USR"/*) ;;
      *) is_system "$name" || echo "$f -> $name ($path, outside the folder)" ;;
    esac
  done
done)
if [ -n "$problems" ]; then
  echo "Libraries in the folder do not resolve inside it:" >&2
  echo "$problems" | sort -u >&2
  exit 1
fi

# The C library the folder needs at least: the newest version any file in it asks for (AppRun says so on an older one).
glibc=$(find "$USR" -type f | while read -r f; do
  if is_elf "$f"; then readelf -V --wide "$f" 2> /dev/null | sed -n 's/.*Name: GLIBC_\([0-9]*\.[0-9]*\).*/\1/p'; fi
done | sort -Vu | tail -1)
[ -n "$glibc" ] || { echo "No glibc version found in the folder's programs" >&2; exit 1; }
mkdir -p "$USR/share/montage"
echo "$glibc" > "$USR/share/montage/glibc"
echo "Needs glibc $glibc"

# The AppImage's own files: AppRun, the desktop entry and the icon at the top of the folder.
cp packaging/linux/AppRun "$OUT/AppRun"
chmod +x "$OUT/AppRun"
cp "$USR/share/applications/$ID.desktop" "$OUT/"
cp "$USR/share/icons/hicolor/256x256/apps/$ID.png" "$OUT/$ID.png"
ln -s "$ID.png" "$OUT/.DirIcon"

# What the desktop sees of Montage: the entry starts it, offers it for .montage projects (and the media it opens), and
# names an icon there is at every size; the file type gives .montage projects their name. A desktop entry that does
# not pass desktop-file-validate, where it is installed, is refused too.
desktop="$OUT/$ID.desktop"
grep -qx "Exec=montage %F" "$desktop" || { echo "$desktop does not start montage with the files given" >&2; exit 1; }
grep -qx "Icon=$ID" "$desktop" || { echo "$desktop does not name the icon $ID" >&2; exit 1; }
grep -q "^MimeType=.*application/x-montage-project;" "$desktop" || { echo "$desktop does not open .montage projects" >&2; exit 1; }
if command -v desktop-file-validate > /dev/null; then desktop-file-validate "$desktop"; fi
mime="$USR/share/mime/packages/$ID.xml"
grep -q '<mime-type type="application/x-montage-project">' "$mime" && grep -q '<glob pattern="\*.montage"/>' "$mime" ||
  { echo "$mime does not describe .montage projects" >&2; exit 1; }
for size in 16 24 32 48 64 128 256 512; do
  icon="$USR/share/icons/hicolor/${size}x${size}/apps/$ID.png"
  [ "$(head -c 8 "$icon" 2> /dev/null | od -An -tx1 | tr -d ' \n')" = 89504e470d0a1a0a ] ||
    { echo "No $size x $size icon (a PNG) at $icon" >&2; exit 1; }
done

# The licences folder.
LIC="$USR/share/montage/licenses"
FFSHARE="$FFPREFIX/share/montage-ffmpeg"
[ -d "$FFSHARE" ] || FFSHARE=""
scripts/package-licences.sh "$LIC" "$BUILD" "$(cache_value C2PA_ROOT)" "$FFSHARE" "$(cache_value SVTJPEGXS_ROOT)"
SOURCES=${MONTAGE_SOURCES_DIR:-}
[ -z "$SOURCES" ] || mkdir -p "$SOURCES"
index="$LIC/BUNDLED.txt"
{
  echo "Libraries bundled in Montage $VERSION for Linux ($ARCH), with their licences (the folder of the same name"
  echo "here) and where their source comes from. Montage itself: GPL-3.0-or-later, see montage/LICENSE. Built on"
  echo "$(. /etc/os-release && echo "$PRETTY_NAME"); the system's own libraries are not bundled (scripts/package-linux.sh)."
  echo
} > "$index"
# Each bundled file, by where it came from: "<group> <file>", the group a Debian package, qt-<module>, icu, ffmpeg,
# onnxruntime or unknown.
qt_system=0
case "$QT_PREFIX" in /usr | /usr/*) qt_system=1 ;; esac
# (dpkg knows a file by the path its package installed it at: under /usr/lib where /lib is a link to it)
dpkg_owner() {
  local p out
  for p in "$1" "$(readlink -f "$1")" "${1/#\/lib\//\/usr\/lib\/}" "$(readlink -f "$1" | sed 's|^/lib/|/usr/lib/|')"; do
    out=$(dpkg -S "$p" 2> /dev/null) || continue
    out=$(echo "$out" | head -1)
    echo "${out%%: *}"
    return 0
  done
  return 1
}
{
  while read -r name path; do
    group=""
    if [ "$qt_system" = 0 ] && [[ "$path" == "$QT_LIBS"/* ]]; then
      case "$name" in
        libicu*) group=icu ;;
        libQt6Wayland*) group=qt-qtwayland ;;
        libQt6Multimedia*) group=qt-qtmultimedia ;;
        libQt6ShaderTools*) group=qt-qtshadertools ;;
        libQt6Svg*) group=qt-qtsvg ;;
        *) group=qt-qtbase ;;
      esac
    elif [ -n "$FFSHARE" ] && [[ "$path" == "$FFPREFIX"/* ]]; then
      group=ffmpeg
    elif [ -n "$ORT_DIR" ] && [[ "$(readlink -f "$path")" == "$ORT_DIR"/* ]]; then
      group=onnxruntime
    else
      group=$(dpkg_owner "$path" || echo unknown)
    fi
    echo "$group $name"
  done < "$origins"
  # Qt's plug-ins, by the module they come from.
  (cd "$USR/plugins" && find . -name '*.so' | sed 's|^\./||') | while read -r rel; do
    if [ "$qt_system" = 1 ]; then
      echo "$(dpkg_owner "$QT_PLUGINS/$rel" || echo unknown) plugins/$rel"
    else
      case "$rel" in
        platforms/libqwayland* | wayland-*) echo "qt-qtwayland plugins/$rel" ;;
        iconengines/libqsvg* | imageformats/libqsvg*) echo "qt-qtsvg plugins/$rel" ;;
        *) echo "qt-qtbase plugins/$rel" ;;
      esac
    fi
  done
} | sort > "$owners"
groups=$(cut -d' ' -f1 "$owners" | sort -u)
for group in $groups; do
  files=$(awk -v g="$group" '$1 == g { printf "%s ", $2 }' "$owners")
  case "$group" in
    ffmpeg)
      ffversion=$(sed -n 's/^FFmpeg \([^:]*\):.*/\1/p' "$FFSHARE/configure.txt")
      {
        echo "ffmpeg $ffversion: GPL-2.0-or-later (this build; its configure line is ffmpeg/configure.txt)"
        echo "  source: https://ffmpeg.org/releases/ffmpeg-$ffversion.tar.xz, built by scripts/build-ffmpeg.sh"
        echo "  with x265 linked in (GPL-2.0-or-later, ffmpeg/x265-COPYING.txt): x265_*.tar.gz among the release's sources, as"
        echo "  released, and what is changed in it is cmake/PatchX265.cmake in Montage's source"
        echo "  files: $files"
      } >> "$index"
      [ -z "$SOURCES" ] || cp "$FFSHARE"/ffmpeg-*.tar.xz "$FFSHARE"/x265_*.tar.gz "$SOURCES/"
      ;;
    onnxruntime)
      ortversion=$(cat "$ORT_DIR/../VERSION_NUMBER" 2> /dev/null || echo unknown)
      mkdir -p "$LIC/onnxruntime"
      for f in LICENSE ThirdPartyNotices.txt; do
        if [ -f "$ORT_DIR/../$f" ]; then cp "$ORT_DIR/../$f" "$LIC/onnxruntime/"; fi
      done
      {
        echo "onnxruntime $ortversion: MIT (its third-party notices: onnxruntime/ThirdPartyNotices.txt)"
        echo "  source: https://github.com/microsoft/onnxruntime/releases/tag/v$ortversion (Microsoft's NuGet package, as scripts/setup-deps.sh installs it)"
        echo "  files: $files"
      } >> "$index"
      if [ -n "$SOURCES" ]; then
        curl -fsSL --retry 8 --retry-all-errors --max-time 900 -o "$SOURCES/onnxruntime-$ortversion.tar.gz" \
          "https://github.com/microsoft/onnxruntime/archive/refs/tags/v$ortversion.tar.gz"
      fi
      ;;
    qt-*)
      module=${group#qt-}
      mkdir -p "$LIC/qt"
      cp LICENSES/LGPL-3.0.txt LICENSE "$LIC/qt/"
      # (Qt 6.8 and later install a software bill of materials for each module: its third-party parts and their
      # licences)
      if [ -d "$QT_PREFIX/sbom" ]; then cp -R "$QT_PREFIX/sbom" "$LIC/qt/"; fi
      url="https://download.qt.io/official_releases/qt/${QT_VERSION%.*}/$QT_VERSION/submodules/$module-everywhere-src-$QT_VERSION.tar.xz"
      {
        echo "$module $QT_VERSION (Qt): LGPL-3.0-only or GPL-2.0-only or GPL-3.0-only, here under the LGPL (qt/; its parts' licences in qt/sbom)"
        echo "  source: $url (Qt's binary release, as aqtinstall installs it)"
        echo "  files: $files"
      } >> "$index"
      if [ -n "$SOURCES" ] && [ ! -e "$SOURCES/$(basename "$url")" ]; then
        curl -fsSL --retry 8 --retry-all-errors --max-time 1800 -o "$SOURCES/$(basename "$url")" "$url"
      fi
      ;;
    icu)
      # The ICU Qt's binary release is built with; its version is asked of the library itself.
      major=$(ls "$QT_LIBS"/libicuuc.so.* | sed -n 's/.*libicuuc\.so\.\([0-9]*\)$/\1/p' | head -1)
      icuversion=$(python3 -I -c 'import ctypes, sys
lib = ctypes.CDLL(sys.argv[1]); v = (ctypes.c_uint8 * 4)()
getattr(lib, "u_getVersion_" + sys.argv[2])(v); print("%d.%d" % (v[0], v[1]))' "$QT_LIBS/libicuuc.so.$major" "$major")
      tag="release-${icuversion/./-}"
      mkdir -p "$LIC/icu"
      curl -fsSL --retry 8 --retry-all-errors --max-time 120 -o "$LIC/icu/LICENSE" "https://raw.githubusercontent.com/unicode-org/icu/$tag/LICENSE"
      {
        echo "icu $icuversion: Unicode-3.0 / ICU (icu/LICENSE), as Qt's binary release ships it"
        echo "  source: https://github.com/unicode-org/icu/releases/tag/$tag"
        echo "  files: $files"
      } >> "$index"
      if [ -n "$SOURCES" ]; then
        curl -fsSL --retry 8 --retry-all-errors --max-time 900 -o "$SOURCES/icu4c-${icuversion/./_}-src.tgz" \
          "https://github.com/unicode-org/icu/releases/download/$tag/icu4c-${icuversion/./_}-src.tgz"
      fi
      ;;
    unknown)
      echo "not from a package (built with Montage): $files" >> "$index"
      ;;
    *)
      pkg=${group%%:*}
      version=$(dpkg-query -W -f='${Version}' "$group")
      src=$(dpkg-query -W -f='${source:Package}' "$group")
      srcversion=$(dpkg-query -W -f='${source:Version}' "$group")
      mkdir -p "$LIC/$pkg"
      if [ -f "/usr/share/doc/$pkg/copyright" ]; then cp -L "/usr/share/doc/$pkg/copyright" "$LIC/$pkg/"; fi
      # (Debian packages name their licences in their copyright file, one License: line each in its machine-readable
      # form)
      licences=$(sed -n 's/^License: *\([^ ].*\)$/\1/p' "$LIC/$pkg/copyright" 2> /dev/null | sort -u | paste -sd ';' - | sed 's/;/; /g')
      {
        echo "$pkg $version: ${licences:-see its copyright file}$([ -f "$LIC/$pkg/copyright" ] || echo ' (no copyright file in the package)')"
        echo "  source: https://launchpad.net/ubuntu/+source/$src/$srcversion (Debian source package $src)"
        echo "  files: $files"
      } >> "$index"
      if [ -n "$SOURCES" ] && [ ! -e "$SOURCES/$src-$srcversion.done" ]; then
        scripts/fetch-ubuntu-source.sh "$src" "$srcversion" "$SOURCES"
        touch "$SOURCES/$src-$srcversion.done"
      fi
      ;;
  esac
done
[ -z "$SOURCES" ] || rm -f "$SOURCES"/*.done

# The AppImage's runtime, with what is linked into it. libfuse's licence, the LGPL, asks for its source and a way to
# link the runtime with a changed one: the runtime's own source has its change to libfuse and its build scripts.
if [ -n "${MONTAGE_APPIMAGE_RUNTIME:-}" ]; then
  rtversion=${MONTAGE_APPIMAGE_RUNTIME_VERSION:?the release MONTAGE_APPIMAGE_RUNTIME is of}
  mkdir -p "$LIC/appimage-runtime"
  cp packaging/linux/appimage-runtime/* "$LIC/appimage-runtime/"
  rtsource="https://github.com/AppImage/type2-runtime/archive/refs/tags/$rtversion.tar.gz"
  fusesource=https://github.com/libfuse/libfuse/releases/download/fuse-3.15.0/fuse-3.15.0.tar.xz
  squashfusesource=https://github.com/vasi/squashfuse/archive/refs/tags/0.5.2.tar.gz
  {
    echo "appimage-runtime $rtversion (the program the AppImage starts with; not in the .tar.xz): MIT (appimage-runtime/LICENSE)"
    echo "  linked into it: libfuse 3.15.0 with the runtime's change to it (LGPL-2.1), squashfuse 0.5.2 (BSD-2-Clause),"
    echo "  Zstandard (BSD-3-Clause), zlib (Zlib), mimalloc (MIT) and musl (MIT)"
    echo "  source: $rtsource (its scripts build it, with your own libfuse if you like),"
    echo "  $fusesource, $squashfusesource"
  } >> "$index"
  if [ -n "$SOURCES" ]; then
    curl -fsSL --retry 8 --retry-all-errors --max-time 900 -o "$SOURCES/type2-runtime-$rtversion.tar.gz" "$rtsource"
    curl -fsSL --retry 8 --retry-all-errors --max-time 900 -o "$SOURCES/fuse-3.15.0.tar.xz" "$fusesource"
    curl -fsSL --retry 8 --retry-all-errors --max-time 900 -o "$SOURCES/squashfuse-0.5.2.tar.gz" "$squashfusesource"
  fi
fi

# Every bundled library is named in the index.
for f in "$USR/lib"/*; do
  n=$(basename "$f")
  grep -qF " $n " "$index" || { echo "$n is not in BUNDLED.txt" >&2; exit 1; }
done

# Smoke test: the bundled tool runs with nothing of this machine's environment.
env -i HOME="$(mktemp -d)" PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen "$OUT/AppRun" montage-cli presets > /dev/null

tar -C dist -cf - Montage | xz -T0 -6 > "$TAR"
echo "Wrote $TAR ($(du -h "$TAR" | cut -f1))"

if [ -n "${MONTAGE_APPIMAGE_RUNTIME:-}" ]; then
  command -v mksquashfs > /dev/null || { echo "mksquashfs not found (squashfs-tools)" >&2; exit 1; }
  # (an AppImage runtime: an ELF program for this processor, marked as a type 2 AppImage's at byte 8)
  is_elf "$MONTAGE_APPIMAGE_RUNTIME" || { echo "$MONTAGE_APPIMAGE_RUNTIME is not an ELF program" >&2; exit 1; }
  [ "$(dd if="$MONTAGE_APPIMAGE_RUNTIME" bs=1 skip=8 count=3 2> /dev/null | od -An -tx1 | tr -d ' \n')" = 414902 ] ||
    { echo "$MONTAGE_APPIMAGE_RUNTIME is not a type 2 AppImage runtime" >&2; exit 1; }
  fs="$(mktemp -u).squashfs"
  mksquashfs "$OUT" "$fs" -all-root -noappend -comp "${MONTAGE_APPIMAGE_COMPRESSION:-gzip}" -quiet
  cat "$MONTAGE_APPIMAGE_RUNTIME" "$fs" > "$APPIMAGE"
  chmod +x "$APPIMAGE"
  rm -f "$fs"
  echo "Wrote $APPIMAGE ($(du -h "$APPIMAGE" | cut -f1))"
fi
