#!/usr/bin/env bash
# Publish one built mod file to the mods-latest branch, where the co-op app's
# "Install / update mods" button downloads it from:
#   https://raw.githubusercontent.com/<repo>/mods-latest/<file>
# Usage: publish_mod.sh <file name in the branch> <path to the built file>
# Needs GH_TOKEN (contents: write) and GITHUB_REPOSITORY / GITHUB_SHA / GITHUB_REF_NAME.
set -euo pipefail
name="$1"
src="$(realpath "$2")"
url="${PUBLISH_URL:-https://x-access-token:${GH_TOKEN:-}@github.com/${GITHUB_REPOSITORY:-}.git}"  # PUBLISH_URL: for testing
work="$(mktemp -d)"
git config --global user.name "github-actions[bot]"
git config --global user.email "41898299+github-actions[bot]@users.noreply.github.com"

for attempt in 1 2 3 4 5; do  # the Mega and co-op builds publish at about the same time
  rm -rf "$work/pub"
  git init -q "$work/pub"
  cd "$work/pub"
  git remote add origin "$url"
  if git fetch -q --depth 1 origin mods-latest 2>/dev/null; then
    git checkout -q -b mods-latest FETCH_HEAD
  else
    git checkout -q --orphan mods-latest
  fi
  cp "$src" "$name"
  NAME="$name" python3 - <<'PY'
import json, os, datetime
path = "manifest.json"
try:
    man = json.load(open(path))
except Exception:
    man = {}
man.setdefault("files", {})[os.environ["NAME"]] = {
    "commit": os.environ["GITHUB_SHA"],
    "branch": os.environ["GITHUB_REF_NAME"],
    "built": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d %H:%M UTC"),
}
json.dump(man, open(path, "w"), indent=2, sort_keys=True)
PY
  cat > README.md <<'MD'
Built mod files for the Pokemon Co-op app's **Install / update mods** button.
Made automatically by GitHub Actions from `feature/coop-server` / `main`; see manifest.json for which commit built each file.
MD
  git add -A
  if git diff --cached --quiet; then echo "nothing new to publish"; exit 0; fi
  git commit -qm "${name} from ${GITHUB_SHA:0:7} (${GITHUB_REF_NAME})"
  if git push -q origin HEAD:mods-latest; then echo "published ${name}"; exit 0; fi
  cd /; sleep $((attempt * 5))
done
echo "couldn't publish ${name}" >&2
exit 1
