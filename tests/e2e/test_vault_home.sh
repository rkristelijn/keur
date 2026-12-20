#!/usr/bin/env bash
# test_vault_home.sh — e2e: a PII vault is switched off inside its own home path and
# stays enforced everywhere else; overlapping homes of different vaults are reported.
# @proves KEUR-VAULT-HOME
# Runs in throwaway git repos with a throwaway rule dir, so no real config or vault is touched.
source "$(dirname "$0")/helpers.sh"
set +o errexit
BINARY="$(resolve_binary "${1:-}")"
[[ -n "$BINARY" ]] || { echo "FAIL: keur binary not found"; exit 1; }

echo "==> test_vault_home ($BINARY)"

tmp="$(cd "$(mktemp -d)" && pwd -P)"; trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/rules" "$tmp/org-a/app" "$tmp/hub/app"
cat > "$tmp/rules/VAULT-T.rule" <<'RULE'
id: VAULT-ACME
title: vault term (acme)
category: pii
severity: critical
engine: pattern
patterns:
  - regex: \bacme-internal-term\b
    message: forbidden vault term
RULE
for d in org-a/app hub/app; do
  git -C "$tmp/$d" init -q
  printf 'see acme-internal-term here\n' > "$tmp/$d/notes.txt"
done

# scan <repo> <keur.toml body>: findings of VAULT-ACME and stderr, run from inside the repo
# (keur resolves scopes from the current repo).
run() {
  printf '%s' "$2" > "$1/keur.toml"
  (cd "$1" && KEUR_RULES_DIRS="$tmp/rules" "$BINARY" scan . 2>"$tmp/err") | grep -c '"rule":"VAULT-ACME"'
}

# the vault's home is the org-a tree; the hub tree is not in any home
toml="[vaults.acme]
home = [\"$tmp/org-a/**\"]
"
[[ "$(run "$tmp/org-a/app" "$toml")" -eq 0 ]] && ok "vault is off inside its home" || fail "vault still fires inside its home"
[[ "$(run "$tmp/hub/app" "$toml")" -ge 1 ]] && ok "vault stays enforced outside its home" || fail "vault did not fire outside its home"

# no [vaults] section at all: fail-safe, the vault fires everywhere
[[ "$(run "$tmp/org-a/app" "")" -ge 1 ]] && ok "no home configured keeps the vault on" || fail "vault silent without a home"

# overlapping homes of two different vaults warn
toml="[vaults.acme]
home = [\"$tmp/org-a/**\"]
[vaults.other]
home = [\"$tmp/org-a/app\"]
"
run "$tmp/org-a/app" "$toml" >/dev/null
grep -q "vault homes overlap" "$tmp/err" && ok "overlapping vault homes warn on stderr" || fail "no overlap warning"

# disjoint homes stay quiet
toml="[vaults.acme]
home = [\"$tmp/org-a/**\"]
[vaults.other]
home = [\"$tmp/hub/**\"]
"
run "$tmp/org-a/app" "$toml" >/dev/null
grep -q "overlap" "$tmp/err" && fail "disjoint homes warned" || ok "disjoint vault homes stay quiet"

# a vault declared inside another (client inside work) nests without a warning
toml="[vaults.acme]
home = [\"$tmp/org-a/**\"]
[vaults.other]
inside = \"acme\"
home = [\"$tmp/org-a/app\"]
"
run "$tmp/org-a/app" "$toml" >/dev/null
grep -q "overlap" "$tmp/err" && fail "declared nesting warned" || ok "declared nesting (inside) stays quiet"

summary
