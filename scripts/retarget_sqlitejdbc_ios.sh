#!/bin/bash
# Produce an iOS arm64 libsqlitejdbc.dylib from the official sqlite-jdbc jar.
#
# Why: sqlite-jdbc (used by mods such as Bingout) extracts its native library into the data
# container and dlopen()s it there. iOS refuses that file ("code signature invalid"). The
# launcher passes -Dorg.sqlite.lib.path=<app>/Frameworks -Dorg.sqlite.lib.name=libsqlitejdbc.dylib
# so sqlite-jdbc loads a copy shipped (and signed) inside the app instead.
#
# The upstream Mac/aarch64 build links only libSystem, and every symbol it imports exists in the
# iOS libSystem, so the Mach-O only needs its platform rewritten (same technique as
# METHOD_CHANGE_PLAT in the Makefile). Using the upstream binary keeps the JNI surface identical
# to the Java half of the same sqlite-jdbc release.
#
# Usage: scripts/retarget_sqlitejdbc_ios.sh [sqlite-jdbc.jar] [output.dylib]
# Env:   SQLITE_JDBC_VERSION (default 3.53.1.0, used when no jar is given)
set -euo pipefail

VER="${SQLITE_JDBC_VERSION:-3.53.1.0}"
JAR="${1:-}"
OUT="${2:-$PWD/Natives/resources/Frameworks/libsqlitejdbc.dylib}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

if [ -z "$JAR" ]; then
  JAR="$WORK/sqlite-jdbc-$VER.jar"
  curl -fsSL -o "$JAR" "https://repo1.maven.org/maven2/org/xerial/sqlite-jdbc/$VER/sqlite-jdbc-$VER.jar"
fi

unzip -q -o "$JAR" 'org/sqlite/native/Mac/aarch64/libsqlitejdbc.dylib' -d "$WORK"
SRC="$WORK/org/sqlite/native/Mac/aarch64/libsqlitejdbc.dylib"

# Refuse binaries that pull in anything beyond libSystem.
if otool -L "$SRC" | tail -n +2 | grep -v '/usr/lib/libSystem.B.dylib' | grep -v 'libsqlitejdbc.dylib' | grep -q .; then
  echo "unexpected dependencies:" >&2; otool -L "$SRC" >&2; exit 1
fi

vtool -arch arm64 -set-build-version ios 14.0 26.2 -replace -output "$WORK/out.dylib" "$SRC"
install_name_tool -id @rpath/libsqlitejdbc.dylib "$WORK/out.dylib" 2>/dev/null
codesign -f -s - "$WORK/out.dylib"
mkdir -p "$(dirname "$OUT")"
cp "$WORK/out.dylib" "$OUT"
vtool -show-build "$OUT" | grep -E 'platform|minos'
echo "[sqlitejdbc] wrote $OUT"
