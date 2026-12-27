#!/usr/bin/env bash
# Model-checks every docs/specs/tla/*.cfg with TLC: a config named *MustFail must report a violation (it models the
# shipped bug, so a pass means the model went vacuous); every other config must pass. First, every file a spec names
# must exist: whoever changes that code finds its spec by the path.
# Usage: tools/tla-check.sh [Name...]. TLA2TOOLS overrides the jar path.
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd -P)
dir=$root/docs/specs/tla
jar=${TLA2TOOLS:-$HOME/.local/share/tla/tla2tools.jar}
fail=0
cfgs=()
if (($#)); then for n in "$@"; do cfgs+=("$dir/$n.cfg"); done; else cfgs=("$dir"/*.cfg); fi
for cfg in "${cfgs[@]}"; do
  name=$(basename "$cfg" .cfg)
  # The spec of a pair is read once, with its passing config.
  [[ $name != *MustFail && -f $dir/$name.tla ]] || continue
  while read -r file; do
    # link is a submodule, and a checkout can lack it.
    [[ -e $root/$file || ($file == link/* && ! -e $root/link/.git) ]] && continue
    echo "FAIL $name: it names $file, which does not exist"
    fail=1
  done < <(grep -oE '[A-Za-z0-9_-]+(/[A-Za-z0-9_-]+)+\.(c|cpp|h|py|rs|sh)\b' "$dir/$name.tla" | sort -u)
done
[[ -f $jar ]] || { echo "tla-check: no tla2tools.jar at $jar (set TLA2TOOLS)" >&2; exit 2; }
work=$(mktemp -d "${TMPDIR:-/var/tmp}/tla-check.XXXXXX")
trap 'rm -rf "$work"' EXIT
for cfg in "${cfgs[@]}"; do
  name=$(basename "$cfg" .cfg)
  module=${name%MustFail}
  [[ -f $dir/$module.tla ]] || { echo "FAIL $name: no $module.tla"; fail=1; continue; }
  # TLC writes trace specs beside the module it checks: run it on a copy, so nothing lands in the tree.
  mkdir -p "$work/$name/src" && cp "$dir"/*.tla "$cfg" "$work/$name/src/"
  out=$(cd "$work/$name/src" && java -XX:+UseParallelGC -cp "$jar" tlc2.TLC -deadlock -workers auto \
    -metadir "$work/$name/meta" -config "$name.cfg" "$module.tla" 2>&1)
  if grep -q "No error has been found" <<< "$out"; then got=pass
  elif grep -qE "Invariant .* is violated|Action property .* is violated" <<< "$out"; then got=violated
  else got=error; fi
  want=pass
  [[ $name == *MustFail ]] && want=violated
  if [[ $got == "$want" ]]; then
    echo "ok   $name ($got)"
  else
    echo "FAIL $name: want $want, got $got"
    tail -n 15 <<< "$out" | sed 's/^/     /'
    fail=1
  fi
done
exit $fail
