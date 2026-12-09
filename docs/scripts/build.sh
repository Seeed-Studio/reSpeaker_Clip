#!/usr/bin/env bash
# Build the whole documentation site (what the Pages workflow deploys):
#
#   docs/.vitepress/dist/               the current documentation
#   docs/.vitepress/dist/v<version>/    an archived copy of every firmware release
#
#   bash docs/scripts/build.sh [dist directory]
#
# The archived copies are built first, into a staging directory, because the
# current site lists them in its version menu — and VitePress empties the
# output directory when it builds. CI runs this through `npm run build:all`.
set -uo pipefail

docs=$(cd "$(dirname "$0")/.." && pwd)
dist=${1:-$docs/.vitepress/dist}
stage="$dist.staging"
vitepress="$docs/node_modules/.bin/vitepress"
[ -x "$vitepress" ] || { echo "vitepress is not installed: run 'npm ci' in docs/" >&2; exit 1; }

rm -rf "$stage"
bash "$docs/scripts/build-snapshots.sh" "$stage"
versions=$(tr '\n' ' ' <"$docs/.vitepress/cache/snapshots-built.txt")

(cd "$docs" && SITE_VERSIONS="$versions" "$vitepress" build --outDir "$dist") || exit 1
for copy in "$stage"/v*/; do
  [ -d "$copy" ] || continue
  rm -rf "$dist/$(basename "$copy")"
  mv "$copy" "$dist/"
done
rm -rf "$stage"
echo "documentation site built: $dist (archived: ${versions:-none})"
