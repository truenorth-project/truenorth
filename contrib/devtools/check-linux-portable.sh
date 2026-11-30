#!/usr/bin/env bash
# Copyright (c) 2026 The TrueNorth developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://opensource.org/license/mit/.
#
# Check that Linux release binaries run on any x86-64 system with the given
# glibc or newer and nothing else installed:
#
# - no symbol needs a glibc version newer than MAX_GLIBC;
# - every shared library they need is part of the base system. The list is
#   ELF_ALLOWED_LIBRARIES from contrib/guix/symbol-check.py; the GUI
#   libraries are allowed only with --gui, since truenorthd, truenorth-cli
#   and the miner must not need X11. libstdc++, libevent, SQLite and libnuma
#   are not on it: release builds link them statically.
#
# Uses readelf and objdump only, so it runs on a stock CI image without the
# lief module symbol-check.py needs.
#
# Usage: check-linux-portable.sh [--gui] MAX_GLIBC BINARY...

export LC_ALL=C
set -euo pipefail

GUI=0
if [ "${1:-}" = "--gui" ]; then
    GUI=1
    shift
fi
if [ $# -lt 2 ]; then
    echo "Usage: $0 [--gui] MAX_GLIBC BINARY..." >&2
    exit 2
fi
MAX_GLIBC="$1"
shift

ALLOWED=(
    libc.so.6 libm.so.6 libpthread.so.0 libgcc_s.so.1 libatomic.so.1
    ld-linux-x86-64.so.2
)
if [ "$GUI" = 1 ]; then
    ALLOWED+=(
        libdl.so.2 libfontconfig.so.1 libfreetype.so.6
        libxkbcommon.so.0 libxkbcommon-x11.so.0
        libxcb.so.1 libxcb-icccm.so.4 libxcb-image.so.0 libxcb-shm.so.0
        libxcb-keysyms.so.1 libxcb-randr.so.0 libxcb-render-util.so.0
        libxcb-render.so.0 libxcb-shape.so.0 libxcb-sync.so.1
        libxcb-xfixes.so.0 libxcb-xkb.so.1
    )
fi

fail=0
for bin in "$@"; do
    name="$(basename "$bin")"

    newest="$(objdump -T "$bin" | grep -oE 'GLIBC_[0-9]+(\.[0-9]+)+' \
              | sed 's/^GLIBC_//' | sort -Vu | tail -1 || true)"
    if [ -z "$newest" ]; then
        echo "FAIL: $name: no GLIBC symbol versions found; is it dynamically linked?"
        fail=1
    elif [ "$(printf '%s\n%s\n' "$newest" "$MAX_GLIBC" | sort -V | tail -1)" != "$MAX_GLIBC" ]; then
        echo "FAIL: $name needs glibc $newest, newer than $MAX_GLIBC. Symbols:"
        objdump -T "$bin" | grep -E "GLIBC_${newest//./\\.}[^0-9.]" | awk '{print "  " $NF}' | sort -u
        fail=1
    else
        echo "OK: $name needs glibc $newest (at most $MAX_GLIBC)"
    fi

    mapfile -t needed < <(readelf -d "$bin" | sed -n 's/.*(NEEDED).*\[\(.*\)\]$/\1/p')
    for lib in "${needed[@]}"; do
        ok=0
        for allowed in "${ALLOWED[@]}"; do
            if [ "$lib" = "$allowed" ]; then ok=1; break; fi
        done
        if [ "$ok" = 0 ]; then
            echo "FAIL: $name needs $lib, which is not part of the base system"
            fail=1
        fi
    done
    echo "    needs: ${needed[*]}"
done

exit "$fail"
