#!/usr/bin/env bash
set -euo pipefail
source /etc/os-release
case "$ID" in
    ubuntu|debian)
        apt-get update
        DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
            cmake tar gzip coreutils ca-certificates
        rm -rf /var/lib/apt/lists/*
        ;;
    almalinux)
        dnf install -y cmake tar gzip coreutils ca-certificates
        dnf clean all
        ;;
    *) echo "Unsupported runtime image: $ID" >&2; exit 1 ;;
esac
