#!/usr/bin/env bash
# Publish built files to the mods-latest branch, where the co-op app's
# "Install / update mods" button and the download links in the README get them:
#   https://raw.githubusercontent.com/<repo>/mods-latest/<file>
# Usage: publish_mod.sh <name>=<path to built file> [<name>=<path> ...]
# Needs GH_TOKEN (contents: write) and GITHUB_REPOSITORY / GITHUB_SHA / GITHUB_REF_NAME.
#
# The branch keeps only one commit (the current files), replaced each time,
# so storing builds there doesn't make the repository grow with every push.
set -euo pipefail
url="${PUBLISH_URL:-https://x-access-token:${GH_TOKEN:-}@github.com/${GITHUB_REPOSITORY:-}.git}"  # PUBLISH_URL: for testing
work="$(mktemp -d)"
declare -a pairs=()
for arg in "$@"; do pairs+=("${arg%%=*}=$(realpath "${arg#*=}")"); done

for attempt in 1 2 3 4 5; do  # several builds publish at about the same time
  rm -rf "$work/pub"
  git init -q "$work/pub"
  cd "$work/pub"
  git config user.name "github-actions[bot]"
  git config user.email "41898299+github-actions[bot]@users.noreply.github.com"
  git remote add origin "$url"
  lease=""
  if git fetch -q --depth 1 origin mods-latest 2>/dev/null; then
    lease="$(git rev-parse FETCH_HEAD)"
    git checkout -q FETCH_HEAD -- . 2>/dev/null || true  # keep the other builds' files
  fi
  names=()
  for pair in "${pairs[@]}"; do
    name="${pair%%=*}"; src="${pair#*=}"
    cp "$src" "$name"
    names+=("$name")
  done
  NAMES="${names[*]}" python3 - <<'PY'
import json, os, datetime
path = "manifest.json"
try:
    man = json.load(open(path))
except Exception:
    man = {}
when = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
for name in os.environ["NAMES"].split():
    man.setdefault("files", {})[name] = {
        "commit": os.environ["GITHUB_SHA"],
        "branch": os.environ["GITHUB_REF_NAME"],
        "built": when,
    }
json.dump(man, open(path, "w"), indent=2, sort_keys=True)
PY
  cat > README.md <<'MD'
Built files for Pokemon Co-op, made automatically by GitHub Actions from `feature/coop-server` / `main`.
- `PokemonCoop-Windows.zip`, `PokemonCoop-Mac-AppleSilicon.zip`, `PokemonCoop-Mac-Intel.zip`: the app.
- `subsdk2` (Mega) and `subsdk3` (co-op): the game mods, installed by the app's **Install / update mods** button.

manifest.json says which commit built each file. This branch only ever holds the newest files.
MD
  git add -A
  git commit -qm "Built files: ${names[*]} from ${GITHUB_SHA:0:7} (${GITHUB_REF_NAME})"
  if [ -n "$lease" ]; then
    push=(git push -q --force-with-lease="mods-latest:$lease" origin HEAD:mods-latest)
  else
    push=(git push -q origin HEAD:mods-latest)
  fi
  if "${push[@]}"; then echo "published ${names[*]}"; exit 0; fi
  cd /; sleep $((attempt * 5))
done
echo "couldn't publish ${names[*]}" >&2
exit 1
