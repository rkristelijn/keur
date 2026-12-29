#!/usr/bin/env bash
# test_k8s010_image_key.sh — e2e: K8S-010 (unpinned container image) fires on a real
# YAML `image:` key and stays silent on a GitLab CI extension name such as
# `.aws:image:docker`, where `image:` is only the tail of a name.
#
# Regression: the rule matched `image:docker` inside `.aws:image:docker` and BLOCKED
# every commit that staged a standard-components pipeline file.
#
# @proves K8S-010
source "$(dirname "$0")/helpers.sh"
set +o errexit
BINARY="$(resolve_binary "${1:-}")"
[[ -n "$BINARY" ]] || { echo "FAIL: keur binary not found"; exit 1; }

echo "==> test_k8s010_image_key ($BINARY)"

# Only this rule, so other rules cannot add or hide findings. KEUR_HOME points at the temp
# dir so the copied rule loads first (the first rule with an id wins, and built-in rules load
# before KEUR_RULES_DIRS); HOME and XDG_CONFIG_HOME are isolated so a user config cannot
# disable the rule or change the level.
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/rules" "$tmp/bad" "$tmp/good" "$tmp/home" "$tmp/xdg"
cp "$(repo_root)/rules/security/K8S-010-latest-tag.rule" "$tmp/rules/"

# --- true positives: each must fire -------------------------------------------
printf 'job:\n  image: nginx\n'          > "$tmp/bad/no-tag.yml"
printf 'job:\n  image: nginx:latest\n'   > "$tmp/bad/latest.yml"
printf 'services:\n  - image: redis\n'  > "$tmp/bad/list-item.yml"
printf 'spec:\n  containers: [{image: nginx:latest, name: web}]\n' > "$tmp/bad/flow-latest.yml"
printf 'spec:\n  containers: [{name: web, image: nginx}]\n'        > "$tmp/bad/flow-no-tag.yml"

# --- must stay silent ---------------------------------------------------------
printf 'job:\n  image: nginx:1.25.3\n  extensions:\n    - .aws:image:docker\n    - .aws:image:terragrunt\n' \
  > "$tmp/good/extension-names.yml"
printf '.x:\n  image:\n    name: foo:1.2\n' > "$tmp/good/nested-pinned.yml"
printf 'spec:\n  containers: [{image: nginx:1.25.3, name: web}]\n' > "$tmp/good/flow-pinned.yml"

scan_count() {
  # Run from the temp dir, made a git repo with no keur.toml, so neither the caller's repo
  # config nor the user's config can disable or filter K8S-010.
  (cd "$tmp" && HOME="$tmp/home" XDG_CONFIG_HOME="$tmp/xdg" KEUR_HOME="$tmp" KEUR_RULES_DIRS="$tmp/rules" \
    "$BINARY" scan "$1" 2>/dev/null) | grep -c 'K8S-010'
}
git -C "$tmp" init -q

for f in no-tag latest list-item flow-latest flow-no-tag; do
  n="$(scan_count "$tmp/bad/$f.yml")"
  [[ "$n" -ge 1 ]] && ok "K8S-010 fires on $f" || fail "K8S-010 did NOT fire on $f"
done

for f in extension-names nested-pinned flow-pinned; do
  n="$(scan_count "$tmp/good/$f.yml")"
  [[ "$n" -eq 0 ]] && ok "K8S-010 silent on $f" || fail "K8S-010 false positive on $f ($n)"
done

summary
