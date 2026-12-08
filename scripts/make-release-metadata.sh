#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
release_dir="${1:-$repo_root/build/release}"
mkdir -p "$release_dir"
mapfile -t artifacts < <(find "$release_dir" -maxdepth 1 -type f ! -name 'SHA256SUMS*' ! -name 'ghostcell.spdx.json' ! -name 'THIRD_PARTY_NOTICES.md' -printf '%f\n' | sort)
if [[ "${#artifacts[@]}" -eq 0 ]]; then
  echo "no release artifacts found in $release_dir" >&2
  exit 1
fi
(
  cd "$release_dir"
  sha256sum "${artifacts[@]}"
) > "$release_dir/SHA256SUMS"

jq -Rn \
  --arg created "$(date -u +%Y-%m-%dT%H:%M:%SZ)" \
  --argjson files "$(jq -Rn '[inputs | capture("^(?<sha>[0-9a-f]+)  (?<name>.*)$") | {SPDXID: ("SPDXRef-File-" + (.name | gsub("[^A-Za-z0-9.-]"; "-"))), fileName: .name, checksums: [{algorithm: "SHA256", checksumValue: .sha}]}]' < "$release_dir/SHA256SUMS")" \
  '{spdxVersion:"SPDX-2.3",dataLicense:"CC0-1.0",SPDXID:"SPDXRef-DOCUMENT",name:"GhostCell release",documentNamespace:("https://easychip.org/spdx/ghostcell/"+$created),creationInfo:{created:$created,creators:["Tool: scripts/make-release-metadata.sh"]},files:$files}' \
  > "$release_dir/ghostcell.spdx.json"

printf '# GhostCell third-party notices\n\nRuntime components include slang, Qt 5, Tcl, yaml-cpp, zlib, KLayout, and their transitive dependencies. The desktop embeds Archivo and IBM Plex Mono. Font licenses and bundled dependency notices are installed under share/doc/ghostcell.\n' > "$release_dir/THIRD_PARTY_NOTICES.md"

if [[ -n "${GHOSTCELL_SIGNING_KEY:-}" ]]; then
  gpg --batch --yes --local-user "$GHOSTCELL_SIGNING_KEY" --armor --detach-sign "$release_dir/SHA256SUMS"
else
  echo "GHOSTCELL_SIGNING_KEY is unset; checksums were not signed" >&2
fi
printf '%s\n' "$release_dir/SHA256SUMS" "$release_dir/ghostcell.spdx.json" "$release_dir/THIRD_PARTY_NOTICES.md"
