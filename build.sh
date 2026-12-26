#!/bin/sh
# build.sh - build the hxcc daemon and its self-tests, and run them, on
# Linux, macOS, BSD, or Windows under MSYS2 (MinGW gcc). The command panel
# is built by the Makefile (make test).
#
#   ./build.sh                 cc into build/posix (build/mingw under MSYS2)
#   CC=clang OUT=/tmp/hx ./build.sh
#   ./build.sh --no-test       build only
#
# The tests use hxci's harness: hxtests.h from the sibling checkout
# ../hxci (or HXCI=path). Exit code 0 when everything built and passed.
set -e

root=$(cd "$(dirname "$0")" && pwd)
HXCI=${HXCI:-$root/../hxci}
case "$(uname -s)" in
    MINGW*|MSYS*) plat=src/plat_win32.c; libs=; exe=.exe; def=mingw; CC=${CC:-gcc} ;;
    *) plat=src/plat_posix.c; libs=-pthread; exe=; def=posix; CC=${CC:-cc} ;;
esac
OUT=${OUT:-$root/build/$def}
flags="-std=c99 -Wall -Wextra -Wpedantic -Werror -g -Isrc"
core="src/node.c src/nodeconf.c src/nfedit.c src/conf.c src/vcs.c src/util.c src/json.c src/glob.c $plat"

mkdir -p "$OUT"
cd "$root"
echo "== $CC: $($CC --version | head -n 1)"
$CC $flags -o "$OUT/hxcc$exe" src/main.c $core $libs
if [ ! -f "$HXCI/include/hxtests.h" ]; then
    echo "hxtests.h not found under $HXCI/include: clone hxci beside hxcc, or set HXCI" >&2
    exit 1
fi
$CC $flags -I"$HXCI/include" -o "$OUT/run_tests_hxcc$exe" tests/t_hxcc.c $core $libs

if [ "$1" = "--no-test" ]; then
    exit 0
fi
"$OUT/hxcc$exe" version
cd "$OUT"    # the tests' folders go in hxci_temp/ here
rm -rf hxci_temp
./run_tests_hxcc$exe
