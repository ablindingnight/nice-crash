#!/bin/sh
# Builds build/NiceCrash.exe (the launcher, plus the phase-0 viewer behind --viewer) and build/import.exe (dump
# importer), 64-bit Windows, zig c++.
# Only Windows system libraries are linked: nothing to download.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
B="${NICECRASH_OUT:-$HERE/build}"  # NICECRASH_OUT: another output folder (tools/package)
L="$HERE/lib"
# zig: ZIG, else on PATH, else where "winget install zig.zig" puts it (this user's %LOCALAPPDATA%).
WG="$([ -n "$LOCALAPPDATA" ] && cygpath -u "$LOCALAPPDATA")/Microsoft/WinGet/Packages"
Z=${ZIG:-$(command -v zig || find "$WG"/zig.zig* -name zig.exe 2>/dev/null | head -1)}
[ -x "$Z" ] || { echo "zig not found (set ZIG=...)"; exit 1; }
# A Git Bash path (/c/Users/...) in a zig cache variable would become C:\c\Users\...: give zig a Windows path.
for v in ZIG_GLOBAL_CACHE_DIR ZIG_LOCAL_CACHE_DIR; do case "${!v}" in /?/*) export "$v=$(cygpath -m "${!v}")";; esac; done
mkdir -p "$B"
cxx() {
  "$Z" c++ -target x86_64-windows-gnu -std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -Werror=return-type -fno-strict-aliasing \
    -I "$L" "$@" "$L/crc.cpp" "$L/res.cpp" "$L/texture.cpp" "$L/dumpcheck.cpp" "$L/portconfig.cpp" "$L/settings.cpp" -lbcrypt
}
V=$(sed -n 's/^#define LAUNCHER_VERSION "\(.*\)".*/\1/p' "$L/project.h")
# The program icon, manifest (assets/icon: UTF-8 code page for non-Latin user names) and version resource: every exe
# embeds one, made for it (nicecrash.rc: NC_EXE says which program it is; NC_VER is the version as numbers).
NV=$(echo "$V" | sed 's/[^0-9.].*//' | awk -F. '{printf "%d,%d,%d,0", $1, $2, $3}')
res() {  # res <NC_EXE> <name>: $B/<name>.res
  (cd "$HERE/assets/icon" && MSYS_NO_PATHCONV=1 "$Z" rc /d NC_EXE="$1" /d NC_VER="$NV" /fo "$(cygpath -w "$B/$2.res")" nicecrash.rc)
}
res 1 nicecrash-launcher; res 2 nicecrash-start; res 3 nicecrash-import; res 4 nicecrash-enhance
cxx -o "$B/import.exe" "$HERE/tools/import/import.cpp" "$B/nicecrash-import.res"
echo "built $B/import.exe"
# "Enhance my game" movie encoder (tools/enhance): Windows components only (WIC, Media Foundation).
"$Z" c++ -target x86_64-windows-gnu -std=c++17 -O2 -o "$B/enhance.exe" "$HERE/tools/enhance/enhance.cpp" "$B/nicecrash-enhance.res"   -lmfplat -lmfreadwrite -lole32 -lwindowscodecs
echo "built $B/enhance.exe"
H="$HERE/host/src"
# A build made after its version's release tag (a test build) shows its commit in the launcher's title bar.
# Release tags are vX.Y.Z (from 0.4.2) or vX.Y-preview (up to 0.4.1).
T=$(git -C "$HERE" rev-parse -q --verify "v$V^{commit}" 2>/dev/null || git -C "$HERE" rev-parse -q --verify "v$V-preview^{commit}" 2>/dev/null || true)
TAG=""
if [ -n "$T" ] && [ "$T" != "$(git -C "$HERE" rev-parse HEAD)" ]; then TAG="+$(git -C "$HERE" rev-parse --short HEAD)"; fi
cxx -DLAUNCHER_BUILD_TAG="\"$TAG\"" -o "$B/NiceCrash.exe" "$H/main.cpp" "$H/viewer.cpp" "$H/launcher/launcher.cpp" "$H/launcher/ui.cpp" \
  "$H/launcher/tasks.cpp" "$H/launcher/browse.cpp" "$H/launcher/truckrun.cpp" "$H/launcher/update.cpp" "$H/launcher/selfupdate.cpp" "$H/launcher/uisound.cpp" "$H/launcher/wiistatus.cpp" "$H/launcher/wiipair_win.cpp" "$B/nicecrash-launcher.res" -lwinhttp -lopengl32 -lgdi32 -luser32 -lgdiplus -lole32 -lshell32 -lwinmm \
  -Wl,--subsystem,windows
echo "built $B/NiceCrash.exe"
# "NiceCrash.exe" for the top of the release folder: starts build\NiceCrash.exe (host/src/starter.cpp).
"$Z" c++ -target x86_64-windows-gnu -std=c++17 -O2 -municode -o "$B/NiceCrashStart.exe" "$H/starter.cpp" "$B/nicecrash-start.res" \
  -Wl,--subsystem,windows
echo "built $B/NiceCrashStart.exe"
