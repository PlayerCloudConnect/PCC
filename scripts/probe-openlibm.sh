#!/usr/bin/env bash
set -uo pipefail
cd ~/pacbrew-repo 2>/dev/null || { echo "no pacbrew-repo clone"; exit 0; }
echo "=== openlibm recipe present? ==="
ls -d *openlibm* 2>/dev/null || echo "  none named openlibm"
echo
echo "=== any recipe providing libm / math ==="
grep -rln "openlibm\|libm\.a\|-lm" */PKGBUILD 2>/dev/null | head
echo
echo "=== openlibm PKGBUILD (if any) ==="
for d in *openlibm*; do
  [ -f "$d/PKGBUILD" ] && { echo "--- $d/PKGBUILD ---"; cat "$d/PKGBUILD"; }
done
echo "=== DONE ==="
