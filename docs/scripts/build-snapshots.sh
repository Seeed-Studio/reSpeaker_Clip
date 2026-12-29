#!/usr/bin/env bash
# Build an archived copy of the documentation for every firmware release that
# can be archived: a release whose site configuration knows DOCS_SNAPSHOT
# (1.0.0 on). Earlier releases predate the site's current layout and are not
# archived.
#
#   bash docs/scripts/build-snapshots.sh                 # every release tag
#   SNAPSHOT_TAGS="v1.0.0" bash docs/scripts/build-snapshots.sh
#
# Each tag gets <dist>/v<version>/: docs/ as it was at that release, built by
# that release's own copy of the site with DOCS_SNAPSHOT set (see
# docs/.vitepress/config.mts). docs/scripts/build.sh runs this for the whole
# site; the version switcher in the navigation links to the results, and the
# list of versions that were built successfully is left in
# docs/.vitepress/cache/snapshots-built.txt for the current site to read.
#
# A release whose pages cannot be built is skipped with a warning rather than
# failing the deployment. Only release tags on the current line are used
# (vX.Y.Z, reachable from HEAD) — no variants such as v0.0.3-ncs3.2.1.
set -uo pipefail

docs=$(cd "$(dirname "$0")/.." && pwd)
root=$(cd "$docs/.." && pwd)
dist=${1:-$docs/.vitepress/dist.staging}
vitepress="$docs/node_modules/.bin/vitepress"
site_base=${SITE_BASE:-/reSpeaker_Clip}
built_list="$docs/.vitepress/cache/snapshots-built.txt"
repo='github\.com/Seeed-Studio/reSpeaker_Clip'

# The site of the release has to know how to archive itself.
archiveable() { git -C "$root" show "$1:docs/.vitepress/config.mts" 2>/dev/null | grep -q DOCS_SNAPSHOT; }

all_tags=$(git -C "$root" tag --merged HEAD --list 'v[0-9]*' --sort=-v:refname \
           | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | while read -r tag; do
               archiveable "$tag" && echo "$tag"
             done)
tags=${SNAPSHOT_TAGS:-$all_tags}
all_versions=$(echo "$all_tags" | sed 's/^v//')
[ -x "$vitepress" ] || { echo "vitepress is not installed: run 'npm ci' in docs/" >&2; exit 1; }

built=()
for tag in $tags; do
  version=${tag#v}
  work="$docs/.vitepress/cache/snapshots/$tag"
  rm -rf "$work"
  mkdir -p "$work"
  if ! git -C "$root" archive "$tag" docs | tar -x -C "$work" 2>/dev/null; then
    echo "::warning::documentation snapshot $tag: could not be prepared"
    rm -rf "$work"
    continue
  fi
  copy="$work/docs"
  rm -rf "$copy/.vitepress/cache"
  if ! archiveable "$tag"; then
    echo "::warning::documentation snapshot $tag: the release predates the archived copies; skipped"
    rm -rf "$work"
    continue
  fi
  # The v1.0.0 home cards used domain-root URLs. Keep them inside the snapshot.
  if [ "$tag" = v1.0.0 ]; then
    sed -i 's|<a href="/|<a href="./|g' "$copy/index.md"
  fi
  # A page that links into the source refers to the release, not to main.
  grep -rlZ --include='*.md' "$repo/blob/main/" "$copy" \
    | xargs -0 -r sed -i "s#$repo/\(blob\|tree\)/main/#$repo/\1/$tag/#g"
  rm -rf "$dist/v$version"
  if (cd "$docs" && DOCS_SNAPSHOT="$version" SITE_BASE="$site_base/v$version/" SITE_VERSIONS="$all_versions" \
       "$vitepress" build "$copy" --outDir "$dist/v$version" >"$work/build.log" 2>&1); then
    built+=("$version")
    echo "snapshot v$version built"
  else
    echo "::warning::documentation snapshot $tag: the pages at this tag do not build; skipped"
    echo "--- build log of $tag ---"
    grep -v '^$' "$work/build.log" | grep -viE '^\s+at |transforming|rendering|building client|✓' | head -15
    rm -rf "$dist/v$version"
  fi
  rm -rf "$work"
done

# The current site reads this list for its version switcher. It is only
# rewritten by a full run, so a trial with SNAPSHOT_TAGS does not hide versions.
if [ -z "${SNAPSHOT_TAGS:-}" ]; then
  mkdir -p "$(dirname "$built_list")"
  printf '%s\n' "${built[@]:-}" | sed '/^$/d' >"$built_list"
fi
echo "documentation snapshots: ${built[*]:-none}"
