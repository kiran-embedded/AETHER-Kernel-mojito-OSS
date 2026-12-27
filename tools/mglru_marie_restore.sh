#!/usr/bin/env bash
# Quick rollback script for AETHER MGLRU-Marie enhancements.
# Restores include/linux/mmzone.h and mm/vmscan.c from the pre-patch backup
# (or from git HEAD if --git is passed).
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BACKUP_DIR="${REPO_ROOT}/backups/mglru_pre_marie"
FILES=("include/linux/mmzone.h" "mm/vmscan.c")

if [[ "${1:-}" == "--git" ]]; then
    echo "[restore] Restoring from git HEAD..."
    git -C "${REPO_ROOT}" checkout HEAD -- "${FILES[@]}"
else
    if [[ ! -f "${BACKUP_DIR}/SHA256SUMS" ]]; then
        echo "[restore] ERROR: backup missing in ${BACKUP_DIR}. Re-run with --git." >&2
        exit 1
    fi
    echo "[restore] Restoring from ${BACKUP_DIR}..."
    cp -p "${BACKUP_DIR}/mmzone.h" "${REPO_ROOT}/include/linux/mmzone.h"
    cp -p "${BACKUP_DIR}/vmscan.c" "${REPO_ROOT}/mm/vmscan.c"
    (cd "${REPO_ROOT}" && sha256sum -c <(sed 's|  |  |' "${BACKUP_DIR}/SHA256SUMS"))
fi

echo "[restore] Done. Verify with: git diff --stat include/linux/mmzone.h mm/vmscan.c"
