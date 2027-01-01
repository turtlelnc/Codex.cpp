#!/bin/sh
set -eu

usage() {
    cat <<'HELP'
Usage: ./build.sh [--release|--debug] [--static] [--sqlite] [--minimal]
                  [--test|--clean] [--offline] [--jobs N]

Builds locally using the compiler and installed development libraries.
Outputs go under build-native/<configuration>. --minimal keeps the full
application and runs only smoke checks with --test.
HELP
}

config=release
static=0
sqlite=0
minimal=0
target=all
jobs=
while [ "$#" -gt 0 ]; do
    case "$1" in
        --release) config=release ;;
        --debug) config=debug ;;
        --static) static=1 ;;
        --sqlite) sqlite=1 ;;
        --minimal) minimal=1 ;;
        --test) target=test ;;
        --clean) target=clean ;;
        --offline) ;; # The build always uses local dependencies.
        --jobs|-j)
            shift
            case "${1:-}" in
                ""|*[!0-9]*|0*) echo 'Expected a positive integer after --jobs.' >&2; exit 2 ;;
            esac
            jobs=$1
            ;;
        --help|-h) usage; exit ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

cd "$(dirname "$0")"
set -- "$target" "CONFIG=$config" "STATIC=$static" "SQLITE=$sqlite" "MINIMAL=$minimal"
if [ -n "$jobs" ]; then
    set -- "-j$jobs" "$@"
fi
exec "${MAKE:-make}" "$@"
