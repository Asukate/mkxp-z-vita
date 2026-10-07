#!/usr/bin/env bash
# Download a pinned archive atomically, accepting only the expected SHA-256.
set -euo pipefail
[[ $# -ge 3 ]] || { echo "usage: $0 OUTPUT SHA256 URL [URL...]" >&2; exit 2; }
OUTPUT="$1"; EXPECTED="$2"; shift 2
[[ "$EXPECTED" =~ ^[a-f0-9]{64}$ ]] || { echo 'invalid source SHA-256' >&2; exit 2; }
mkdir -p "$(dirname "$OUTPUT")"
TEMP="$(mktemp "${OUTPUT}.partial.XXXXXX")"
trap 'rm -f -- "$TEMP"' EXIT
for URL in "$@"; do
    printf 'Downloading pinned source: %s\n' "$URL" >&2
    if wget --no-verbose --timeout=30 --tries=3 --retry-connrefused -O "$TEMP" "$URL"; then
        ACTUAL="$(sha256sum "$TEMP")"; ACTUAL="${ACTUAL%% *}"
        if [[ "$ACTUAL" == "$EXPECTED" ]]; then
            mv -f -- "$TEMP" "$OUTPUT"
            exit 0
        fi
        printf 'Source checksum mismatch from %s: expected %s, received %s\n' "$URL" "$EXPECTED" "$ACTUAL" >&2
    else
        RESULT=$?
        printf 'Source download failed from %s (wget exit %s)\n' "$URL" "$RESULT" >&2
    fi
done
echo 'No source endpoint provided the pinned archive.' >&2
exit 1
