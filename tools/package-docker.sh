#!/usr/bin/env bash
# The crew server for Docker, for one release: the docker folder with that release's build, version and fingerprint in it.
#   tools/package-docker.sh <LobbyTapesServer-...-linux-x64.tar.gz> <out folder>
set -euo pipefail
TAR="$1" OUT="$2" ROOT="$(cd "$(dirname "$0")/.." && pwd)"
NAME="$(basename "$TAR" -linux-x64.tar.gz)"                 # LobbyTapesServer-0.2.0-build289
[[ "$NAME" =~ ^LobbyTapesServer-([0-9.]+)-build([0-9]+)$ ]] || { echo "$TAR isn't a release's Linux server"; exit 1; }
VERSION="${BASH_REMATCH[1]}" BUILD="${BASH_REMATCH[2]}" SHA="$(sha256sum "$TAR" | cut -d' ' -f1)"
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
D="$W/$NAME-docker"; mkdir "$D"
cp "$ROOT"/docker/{Dockerfile,compose.yaml,gl_server.sh,.dockerignore} "$D/"
cp "$ROOT/docs/DOCKER.md" "$D/README.md"
sed -i "s/BUILD=[0-9][0-9]*/BUILD=$BUILD/; s/VERSION=[0-9][0-9.]*/VERSION=$VERSION/; s/^ARG SHA256=.*/ARG SHA256=$SHA/" "$D/Dockerfile"
sed -i "s/server:build-[0-9]*/server:build-$BUILD/" "$D/compose.yaml"
[ "$(grep -c "^ARG BUILD=$BUILD$" "$D/Dockerfile")" = 2 ] && grep -q "^ARG SHA256=$SHA$" "$D/Dockerfile" && grep -q "^ARG VERSION=$VERSION$" "$D/Dockerfile" && grep -q "server:build-$BUILD$" "$D/compose.yaml" ||
  { echo "docker/Dockerfile or compose.yaml looks different from what this expects"; exit 1; }
(cd "$W" && zip -qr "$OUT/$NAME-docker.zip" "$NAME-docker")
echo "$OUT/$NAME-docker.zip"
