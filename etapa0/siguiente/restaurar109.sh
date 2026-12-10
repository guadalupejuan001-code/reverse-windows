#!/usr/bin/env bash
set -euo pipefail
test "$(find laplace-v11-source.parts -maxdepth 1 -name '*.bin' -type f | wc -l)" -eq "$SOURCE_PARTS"
LC_ALL=C cat laplace-v11-source.parts/*.bin > "$RUNNER_TEMP/laplace-v11-source.zip"
echo "$SOURCE_ZIP_SHA256  laplace-v11-source.zip" | (cd "$RUNNER_TEMP" && sha256sum -c -)
root="$RUNNER_TEMP/laplace-v11"
mkdir -p "$root"
unzip -q "$RUNNER_TEMP/laplace-v11-source.zip" -d "$root"
cd "$root"
for repo in Fuentes/Prime Fuentes/Prime/deps/mundo-X Fuentes/Prime/deps/GPU-VIRTUAL Fuentes/Prime/deps/Virtual-qSSD- Fuentes/Prime/deps/REVERSE-PC; do
  git -C "$repo" -c advice.detachedHead=false checkout -q --detach --force HEAD
  git -C "$repo" rev-parse HEAD
  test -z "$(git -C "$repo" status --porcelain --untracked-files=normal)"
done
git -C Fuentes/Prime/deps/mundo-X fetch --no-tags "$GITHUB_WORKSPACE/laplace-v12/mundo-x.bundle" refs/heads/compositor/v2-crypto
git -C Fuentes/Prime/deps/mundo-X fetch --no-tags "$GITHUB_WORKSPACE/laplace-rsa/mundo-runtime.bundle" refs/heads/compositor/v2-rsa-runtime
git -C Fuentes/Prime/deps/mundo-X checkout --detach --quiet ee797b84ec3f7dcadf3ba0f6af4f32b2c55f0718
git -C Fuentes/Prime/deps/mundo-X -c user.name=Codex -c user.email=codex@openai.com am --committer-date-is-author-date "$GITHUB_WORKSPACE/laplace-only/mundo.patch"
git -C Fuentes/Prime/deps/mundo-X -c user.name=Codex -c user.email=codex@openai.com am --committer-date-is-author-date "$GITHUB_WORKSPACE/etapa0/mundo-tax.patch"
test "$(git -C Fuentes/Prime/deps/mundo-X rev-parse HEAD)" = 6e00b11b865b91a66d5809efae83959c0e400801
git -C Fuentes/Prime/deps/mundo-X -c user.name=Codex -c user.email=codex@openai.com am --committer-date-is-author-date "$GITHUB_WORKSPACE/etapa0/mundo-108.patch"
test "$(git -C Fuentes/Prime/deps/mundo-X rev-parse HEAD)" = "$MUNDO_X_108_SHA"
git -C Fuentes/Prime fetch --no-tags "$GITHUB_WORKSPACE/laplace-v12/prime.bundle" refs/heads/laplace/v12-crypto
git -C Fuentes/Prime fetch --no-tags "$GITHUB_WORKSPACE/laplace-rsa/rsa.bundle" refs/heads/laplace/v12-rsa1
git -C Fuentes/Prime fetch --no-tags "$GITHUB_WORKSPACE/laplace-rsa/prime-runtime.bundle" refs/heads/laplace/v12-rsa-runtime
git -C Fuentes/Prime checkout --detach --quiet 19a256f27821a5f0f4b6ec710ad6f5b30d13ba74
git -C Fuentes/Prime -c user.name=Codex -c user.email=codex@openai.com am --committer-date-is-author-date "$GITHUB_WORKSPACE/laplace-only/prime.patch"
git -C Fuentes/Prime -c user.name=Codex -c user.email=codex@openai.com am --committer-date-is-author-date "$GITHUB_WORKSPACE/etapa0/etapa0.patch"
git -C Fuentes/Prime -c user.name=Codex -c user.email=codex@openai.com am --committer-date-is-author-date "$GITHUB_WORKSPACE/etapa0/compat.patch"
git -C Fuentes/Prime -c user.name=Codex -c user.email=codex@openai.com am --committer-date-is-author-date "$GITHUB_WORKSPACE/etapa0/prime-tax.patch"
test "$(git -C Fuentes/Prime rev-parse HEAD)" = eb32e0689fcbc72ded4e4c1b487a842e9835bb3b
git -C Fuentes/Prime -c user.name=Codex -c user.email=codex@openai.com am --committer-date-is-author-date "$GITHUB_WORKSPACE/etapa0/ci-dispatch-fields.patch"
test "$(git -C Fuentes/Prime rev-parse HEAD)" = 267af981ca4bb937758a5571f15b5ce55f9fe648
git -C Fuentes/Prime -c user.name=Codex -c user.email=codex@openai.com am --committer-date-is-author-date "$GITHUB_WORKSPACE/etapa0/prime-108.patch"
test "$(git -C Fuentes/Prime rev-parse HEAD)" = "$PRIME_108_SHA"
test "$(git -C Fuentes/Prime/deps/mundo-X rev-parse HEAD)" = "$MUNDO_X_108_SHA"
test "$(git -C Fuentes/Prime/deps/GPU-VIRTUAL rev-parse HEAD)" = d97b64a838113480898bde75b423c0e7ff3916c4
test "$(git -C Fuentes/Prime/deps/Virtual-qSSD- rev-parse HEAD)" = de67569bf1cbb37bff3eb283a417c09f61e1a854
test "$(git -C Fuentes/Prime/deps/REVERSE-PC rev-parse HEAD)" = d1f510eaa8d1122f5374c9a7cbbce2e62d5dbcb7
python3 Fuentes/Prime/scripts/verify_deps.py

git -C Fuentes/Prime/deps/mundo-X -c user.name=Codex -c user.email=codex@openai.com am --committer-date-is-author-date "$GITHUB_WORKSPACE/etapa0/mundo-109.patch"
git -C Fuentes/Prime -c user.name=Codex -c user.email=codex@openai.com am --committer-date-is-author-date "$GITHUB_WORKSPACE/etapa0/prime-109.patch"
test "$(git -C Fuentes/Prime/deps/mundo-X rev-parse HEAD)" = "$MUNDO_X_SHA"
test "$(git -C Fuentes/Prime rev-parse HEAD)" = "$PRIME_SHA"
test -z "$(git -C Fuentes/Prime status --porcelain --untracked-files=normal)"
test -z "$(git -C Fuentes/Prime/deps/mundo-X status --porcelain --untracked-files=normal)"
python3 Fuentes/Prime/scripts/verify_deps.py
printf '%s\n' "LAPLACE109_SOURCES_VERIFIED prime=$PRIME_SHA mundo_x=$MUNDO_X_SHA"
