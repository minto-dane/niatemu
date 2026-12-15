#!/bin/bash
# build-apt-repo.sh — build a signed APT repository tree from niatemu .deb files
# usage: tools/build-apt-repo.sh <deb>... <output-dir> <gnupg-home>
# The output directory is a complete APT repo suitable for static hosting
# (GitHub Pages, nginx, S3, ...). Sign with the key in <gnupg-home>.
set -euo pipefail

if [ "$#" -lt 3 ]; then
    echo "usage: $0 <deb>... <output-dir> <gnupg-home>" >&2
    exit 1
fi
DEBS=()
while [ "$#" -gt 2 ]; do DEBS+=("$1"); shift; done
OUT="$1"; GNUPGHOME="$2"
export GNUPGHOME

rm -rf "$OUT"
mkdir -p "$OUT/pool/main/n/niatemu" "$OUT/dists/stable/main/binary-amd64" "$OUT/dists/stable/main/binary-arm64"

for deb in "${DEBS[@]}"; do
    cp "$deb" "$OUT/pool/main/n/niatemu/"
done

cd "$OUT"
# per-architecture package indices: apt-ftparchive selects by the
# Architecture field inside each deb, so a single pool scan cannot produce
# both indices — filter the pool per arch instead
for arch in amd64 arm64; do
    mkdir -p "/tmp/apt-repo-$arch"
    rm -rf "/tmp/apt-repo-$arch"
    mkdir -p "/tmp/apt-repo-$arch"
    for deb in pool/main/n/niatemu/*_"$arch".deb; do
        [ -e "$deb" ] && cp "$deb" "/tmp/apt-repo-$arch/"
    done
    if ls "/tmp/apt-repo-$arch"/*.deb >/dev/null 2>&1; then
        (cd "/tmp/apt-repo-$arch" && apt-ftparchive packages .) > "dists/stable/main/binary-$arch/Packages"
        # paths in the index must point into the pool, not the temp dir
        sed -i "s|Filename: \./\(.*\)|Filename: pool/main/n/niatemu/\1|" "dists/stable/main/binary-$arch/Packages"
        gzip -9kf "dists/stable/main/binary-$arch/Packages"
    fi
    rm -rf "/tmp/apt-repo-$arch"
done

cat > /tmp/apt-release.conf <<'CONF'
APT::FTPArchive::Release::Origin "niatemu";
APT::FTPArchive::Release::Label "niatemu";
APT::FTPArchive::Release::Suite "stable";
APT::FTPArchive::Release::Codename "stable";
APT::FTPArchive::Release::Architectures "amd64 arm64";
APT::FTPArchive::Release::Components "main";
APT::FTPArchive::Release::Description "niatemu terminal emulator APT repository";
CONF
apt-ftparchive -c /tmp/apt-release.conf release dists/stable > dists/stable/Release

gpg --batch --yes -abs -o dists/stable/Release.gpg dists/stable/Release
gpg --batch --yes --clearsign -o dists/stable/InRelease dists/stable/Release
gpg --export --armor > niatemu-archive-key.asc

cat > index.html <<'HTML'
<!doctype html><meta charset=utf-8><title>niatemu APT repository</title>
<body style="font-family:sans-serif;max-width:44em;margin:3em auto;line-height:1.6">
<h1>niatemu APT repository</h1>
<p>Debian 13 / Ubuntu (amd64). One-time setup:</p>
<pre style="background:#222;color:#eee;padding:1em;border-radius:6px">curl -fsSL https://minto-dane.github.io/niatemu/niatemu-archive-key.asc \
  | sudo gpg --batch --yes --dearmor -o /usr/share/keyrings/niatemu-archive-keyring.gpg
echo "deb [arch=amd64,arm64 signed-by=/usr/share/keyrings/niatemu-archive-keyring.gpg] https://minto-dane.github.io/niatemu/ stable main" \
  | sudo tee /etc/apt/sources.list.d/niatemu.list</pre>
<p>Then:</p>
<pre style="background:#222;color:#eee;padding:1em;border-radius:6px">sudo apt update
sudo apt install niatemu</pre>
<p>Updates arrive through <code>apt upgrade</code> like any other package.</p>
HTML
echo "apt repository tree built in $OUT"
