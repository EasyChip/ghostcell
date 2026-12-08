#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ $# -ne 1 ]]; then
  echo "usage: $0 PATH_TO_GHOSTCELL" >&2
  exit 2
fi
engine="$(realpath -- "$1")"
if [[ ! -x "$engine" ]]; then
  echo "not executable: $engine" >&2
  exit 1
fi

smoke_root="$(mktemp -d)"
trap 'rm -rf -- "$smoke_root"' EXIT
work_dir="$smoke_root/work with spaces-µ"
home_dir="$smoke_root/empty-home"
mkdir -p "$work_dir" "$home_dir"

run_clean() {
  env -i HOME="$home_dir" PATH=/usr/bin:/bin LANG=C.UTF-8 "$engine" "$@"
}

identity="$(run_clean version --json)"
capabilities="$(run_clean capabilities --json)"
jq -e '.schema == "ghostcell-build-info-v1" and .build_kind != "source"' <<<"$identity" >/dev/null
jq -e '.bundled_profiles == ["gf180","sky130"]' <<<"$capabilities" >/dev/null

ref="$repo_root/tests/fixtures/compare/ref.lef"
same="$repo_root/tests/fixtures/compare/cmp_identical.lef"
different="$repo_root/tests/fixtures/compare/cmp_diff.lef"
run_clean compare lef "$ref" "$same" --out-dir "$work_dir/pass"
jq -e '.schema == "ghostcell-lef-compare-v1" and .status == "PASS"' "$work_dir/pass/compare_result.json" >/dev/null
run_clean compare lef "$ref" "$different" --out-dir "$work_dir/fail"
jq -e '.schema == "ghostcell-lef-compare-v1" and .status == "FAIL"' "$work_dir/fail/compare_result.json" >/dev/null

generate_args=(
  gen all
  --rtl "$repo_root/tests/fixtures/top.sv"
  --pdk sky130
  --tech-lef "$repo_root/techlibs/sky130/sky130_fd_sc_hd.tlef"
  --out-dir "$work_dir/generated"
  --with-klayout
)
run_clean "${generate_args[@]}"
test -s "$work_dir/generated/top.lef"
test -s "$work_dir/generated/top.lib.gz"

run_clean project init "$work_dir/project" --id smoke --track "$work_dir/generated/top.lef" >/dev/null
run_clean project status "$work_dir/project" | jq -e '.schema == "ghostcell-project-status-v1"' >/dev/null
document="$(run_clean lef read "$work_dir/generated/top.lef")"
sha="$(jq -r .sha256 <<<"$document")"
cp -- "$work_dir/generated/top.lef" "$work_dir/edited.lef"
run_clean lef write "$work_dir/generated/top.lef" --content-file "$work_dir/edited.lef" --expected-sha256 "$sha" >/dev/null
sed -E 's/(RECT [^ ]+ [^ ]+ [^ ]+) [^ ]+ ;/\1 ;/' "$work_dir/edited.lef" > "$work_dir/malformed.lef"
if run_clean lef write "$work_dir/generated/top.lef" --content-file "$work_dir/malformed.lef" --expected-sha256 "$sha" 2>"$work_dir/error"; then
  echo "malformed LEF write unexpectedly succeeded" >&2
  exit 1
fi
rg -q 'KLayout rejected' "$work_dir/error"
cmp -- "$work_dir/edited.lef" "$work_dir/generated/top.lef"
printf '\n# external change\n' >> "$work_dir/generated/top.lef"
if run_clean lef write "$work_dir/generated/top.lef" --content-file "$work_dir/edited.lef" --expected-sha256 "$sha" >/dev/null 2>&1; then
  echo "stale LEF write unexpectedly succeeded" >&2
  exit 1
fi

echo "Native CLI smoke test passed"
