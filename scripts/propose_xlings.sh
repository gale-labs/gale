#!/usr/bin/env bash
# Run after bump_xlings.py. No index hooks, tests or downloaded binaries run
# with the cross-repository credential. Candidate installs run in fork CI.
set -euo pipefail
tag=$1
assets=$(realpath "$2")
owner=$4
[[ $tag =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ && $owner =~ ^[A-Za-z0-9-]+$ ]]
version=${tag#v}
upstream=openxlings/xim-pkgindex
fork="$owner/xim-pkgindex"
branch="feat/gale-$version"
base="ci-base-gale-$version"
title="feat(gale): bump to $version"
cd "$3"
[[ $(gh repo view "$fork" --json parent --jq '.parent | .owner.login + "/" + .name') == "$upstream" ]]
existing=$(gh pr list -R "$upstream" --state all --head "$branch" --json headRepositoryOwner,url \
  --jq ".[] | select(.headRepositoryOwner.login == \"$owner\") | .url")
if [[ -n $existing ]]; then echo "Already proposed: $existing"; exit 0; fi

git diff --check
git add -- pkgs/g/gale.lua tests/g/test_gale.py
[[ $(git diff --cached --name-only) == $'pkgs/g/gale.lua\ntests/g/test_gale.py' ]]
git -c user.name='github-actions[bot]' -c user.email='41898282+github-actions[bot]@users.noreply.github.com' \
  commit -m "$title"
remote="https://github.com/$fork.git"
if git remote | grep -qx gale-fork; then
  [[ $(git remote get-url --push gale-fork) == "$remote" ]]
else
  git remote add gale-fork "$remote"
fi
head=$(git rev-parse HEAD)
if git ls-remote --exit-code --heads gale-fork "refs/heads/$branch" >/dev/null; then
  # Recover a timed-out run only if the fork still contains exactly our tree.
  git fetch gale-fork "refs/heads/$branch:refs/remotes/gale-fork/$branch" "refs/heads/$base:refs/remotes/gale-fork/$base"
  remote_head="refs/remotes/gale-fork/$branch"
  [[ $(git diff --name-only "$remote_head^" "$remote_head") == $'pkgs/g/gale.lua\ntests/g/test_gale.py' ]]
  git diff --exit-code --quiet HEAD "$remote_head" -- pkgs/g/gale.lua tests/g/test_gale.py
  [[ $(git rev-parse "$remote_head^") == "$(git rev-parse "refs/remotes/gale-fork/$base")" ]]
  head=$(git rev-parse "$remote_head")
else
  git push --atomic gale-fork "HEAD^:refs/heads/$base" "HEAD:refs/heads/$branch"
fi
body=$(mktemp)
trap 'rm -f "$body"' EXIT
description() {
  cat > "$body" <<EOF
## What

Bump xim:gale and latest to $version on Linux x86_64, macOS aarch64 and Windows x86_64.
Only the Gale recipe and its tests change. All previously published entries are retained.

## Fork CI

$1

## Resources

Tier 1 upstream: https://github.com/gale-labs/gale/releases/tag/$tag
Producer: gale-labs, Apache-2.0. GLOBAL only; no mirror.
Recomputed SHA-256 values match the signed SHA256SUMS:

$(grep -F "  gale-$tag-" "$assets/SHA256SUMS" | grep -E '(linux-x86_64.tar.gz|macos-arm64.tar.gz|windows-x86_64.zip)$' | sed 's/^/    /')

## Environment

No changes to dependencies, install, config, uninstall, profiles, PATH or user settings.

## Verification

Verified the signature, archive hashes and CLI/desktop paths on all three platforms.
Installation and runtime behavior are checked by the fork CI jobs, not by the PR generator.
Unsupported architectures are not covered.

## Authorship

Authorship: ai-and-human
EOF
}
description "This is the fork validation PR. Head SHA: $head"
pr=$(gh pr list -R "$fork" --head "$branch" --base "$base" --json url --jq '.[0].url // empty')
if [[ -z $pr ]]; then
  pr=$(gh pr create -R "$fork" --head "$branch" --base "$base" --title "$title" --body-file "$body")
fi
echo "Fork CI: $pr"
for ((i=0; i<150; i++)); do
  info=$(gh pr view "$pr" --json headRefOid,state,statusCheckRollup)
  [[ $(jq -r .headRefOid <<<"$info") == "$head" && $(jq -r .state <<<"$info") == OPEN ]]
  verdict=$(jq -r '[.statusCheckRollup[] | select(.name=="required" and .workflowName=="CI")][0].conclusion // ""' <<<"$info")
  if [[ $verdict == SUCCESS ]]; then
    gh pr checks "$pr" --watch --interval 20 --fail-fast
    break
  fi
  if [[ -n $verdict ]]; then echo "Fork CI: $verdict" >&2; exit 1; fi
  sleep 20
done
[[ $verdict == SUCCESS ]]
run=$(jq -r '.statusCheckRollup[] | select(.name=="required" and .workflowName=="CI" and .conclusion=="SUCCESS") | .detailsUrl' <<<"$info")
[[ $run == "https://github.com/$fork/actions/runs/"* ]]
[[ $(gh pr view "$pr" --json headRefOid --jq .headRefOid) == "$head" ]]
description "- Fork PR: $pr
- Run: ${run%/job/*}
- Head SHA: $head
- Result: required passed; no failing checks."
gh pr create -R "$upstream" --base main --head "$owner:$branch" --title "$title" --body-file "$body"
