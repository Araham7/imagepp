#!/usr/bin/env bash
# Upgrade imagepp to the newest image and compose files. Keys, settings (.env) and data stay.
#   sudo /opt/imagepp/update.sh            (same as running install.sh again)
#   sudo /opt/imagepp/update.sh --ref v0.14.0 --image ghcr.io/araham7/imagepp:0.14.0
set -Eeuo pipefail
DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
[[ -f "$DIR/.env" ]] || DIR=/opt/imagepp
REF=main
for ((i = 1; i <= $#; i++)); do [[ "${!i}" == --ref ]] && { j=$((i + 1)); REF=${!j}; }; done
# always the newest installer, so fixes to the install steps arrive too
curl -fsSL "https://raw.githubusercontent.com/Araham7/imagepp/$REF/deploy/install.sh" \
    | bash -s -- --update --dir "$DIR" "$@"
