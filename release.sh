#!/usr/bin/env bash
# Builds ujapi.exe and ujapi.dll (build.sh) and publishes them, with
# ujapi.ini (the defaults), as a GitHub release of the next version
# (v0.0.N after the last tag; v0.0.1 first), tagged on HEAD (which must
# be pushed and clean).
set -euo pipefail
cd "$(dirname "$0")"
if [ -n "$(git status --porcelain)" ]; then
    echo "uncommitted changes: commit them first" >&2
    exit 1
fi
git fetch -q --tags
if [ "$(git rev-parse HEAD)" != "$(git rev-parse '@{u}')" ]; then
    echo "HEAD isn't pushed" >&2
    exit 1
fi
last=$(git tag -l 'v*' --sort=-v:refname | head -n1)
if [ -z "$last" ]; then
    TAG=v0.0.1
else
    TAG="${last%.*}.$((${last##*.} + 1))"
fi
./build.sh
git tag "$TAG"
git push -q origin "$TAG"
gh release create "$TAG" build/ujapi.exe build/ujapi.dll ujapi.ini --title "$TAG" --generate-notes
