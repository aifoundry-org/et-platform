#!/usr/bin/env bash
#
# Stable CI entry point:
#   packaging/driver/build.sh VERSION OUTPUT_DIR
#
# Keep the implementation in build-deb.sh so local callers can use its
# self-documenting option-based interface as well.

set -Eeuo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"

if [[ $# -eq 2 && "$1" != -* ]]; then
    # Backward-compatible positional form.
    exec "${script_dir}/build-deb.sh" \
        --version "$1" \
        --output-dir "$2"
fi

exec "${script_dir}/build-deb.sh" "$@"
