#!/bin/bash
# release.sh — cut a niatemu release end to end:
#   build .deb -> sign & update APT repo (gh-pages) -> push -> GitHub release
# usage: tools/release.sh <version>   e.g. tools/release.sh 0.2.0
# prerequisites: gh CLI authenticated; apt-ftparchive; the signing key in the
# local gpg home $NIATEMU_GNUPGHOME (default ~/.niatemu-apt-key)
set -euo pipefail
cd "$(dirname "$0")/.."

VERSION="${1:?usage: tools/release.sh <version>}"
GNUPGHOME="${NIATEMU_GNUPGHOME:-$HOME/.niatemu-apt-key}"
TAG="v$VERSION"

[ -d "$GNUPGHOME" ] || { echo "signing key missing: $GNUPGHOME (restore it from the secret store first)" >&2; exit 1; }

echo "== building deb for $VERSION"
sed -i "s/^project('niatemu', 'c', version: '[^']*'/project('niatemu', 'c', version: '$VERSION'/" meson.build
rm -rf build-release
./install.sh  # reuses vendored deps; builds build-release
tools/build-deb.sh "$VERSION"
DEB="niatemu_${VERSION}_amd64.deb"
[ -f "$DEB" ] || DEB=$(ls niatemu_*_amd64.deb | tail -1)

echo "== updating apt repository"
WORK=$(mktemp -d)
if git ls-remote --heads origin gh-pages | grep -q gh-pages; then
    git clone -q --depth 1 --branch gh-pages "$(git remote get-url origin)" "$WORK/pages"
    REPO_DIR="$WORK/pages"
else
    mkdir -p "$WORK/pages"; REPO_DIR="$WORK/pages"
fi
# merge: keep existing pool, add new deb — rebuild indexes in place
mkdir -p "$WORK/newdebs"; cp "$DEB" "$WORK/newdebs/"
cp "$REPO_DIR"/pool/main/n/niatemu/*.deb "$WORK/newdebs/" 2>/dev/null || true
tools/build-apt-repo.sh "$WORK"/newdebs/*.deb "$WORK/out" "$GNUPGHOME"
rm -rf "$REPO_DIR"
mv "$WORK/out" "$REPO_DIR"
cd "$REPO_DIR"
[ -d .git ] || { git init -q .; git checkout -q --orphan gh-pages; git remote add origin "$(cd - >/dev/null; git remote get-url origin 2>/dev/null || echo https://github.com/minto-dane/niatemu.git)"; }
git add -A
git -c user.email='nia.developer123@gmail.com' -c user.name='nia' commit -qm "apt repository: add niatemu $VERSION"
git push -q -f origin gh-pages
cd - >/dev/null

echo "== tagging and creating github release"
git add meson.build
git commit -qm "version $VERSION" || true
git push -q
git tag -fa "$TAG" -m "niatemu $VERSION"
git push -qf origin "$TAG"
gh release delete "$TAG" --repo minto-dane/niatemu -y 2>/dev/null || true
gh release create "$TAG" --repo minto-dane/niatemu --title "niatemu $VERSION" --generate-notes "$DEB"

rm -rf "$WORK"
echo "release $VERSION complete"
