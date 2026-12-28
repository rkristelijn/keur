#!/usr/bin/env bash
# test_npmrc_secret_rules.sh — e2e: proves a token-free .npmrc/.pypirc is not
# blocked by filename, while a committed token is still caught by content.
#
# Regression: KEUR-SECRET-010 used to block .npmrc and .pypirc by name, so a
# config-only .npmrc (catalogMode, registry) blocked every unrelated commit.
#
# @proves KEUR-SECRET-010 @proves SCA-055 @proves SCA-056
source "$(dirname "$0")/helpers.sh"
set +o errexit
BINARY="$(resolve_binary "${1:-}")"
[[ -n "$BINARY" ]] || { echo "FAIL: keur binary not found"; exit 1; }

ROOT="$(repo_root)"
RULES="$ROOT/rules/secrets:$ROOT/rules/supply-chain"

echo "==> test_npmrc_secret_rules ($BINARY)"

has_rule() { echo "$1" | grep -q "\"rule\":\"$2\""; }

# --- clean fixture: config-only .npmrc / .pypirc must not fire ---------------
GOOD="$(mktemp -d)" || { fail "clean fixture: mktemp failed"; summary; exit 1; }
printf 'catalogMode=strict\nsave-exact=true\n' > "$GOOD/.npmrc"
printf '[distutils]\nindex-servers = pypi\n' > "$GOOD/.pypirc"

OUT_GOOD="$(KEUR_RULES_DIRS="$RULES" "$BINARY" scan "$GOOD" 2>/dev/null)"
SCAN_RC=$?
# A failed scan must not pass as "no findings": an empty result only counts when the scan succeeded.
if [[ $SCAN_RC -ne 0 ]]; then
  fail "clean-fixture scan exited $SCAN_RC" "$OUT_GOOD"
else
  for id in KEUR-SECRET-010 SCA-055 SCA-056; do
    if has_rule "$OUT_GOOD" "$id"; then
      fail "$id false-positive on token-free config" "$(echo "$OUT_GOOD" | grep "$id")"
    else
      ok "$id silent on token-free .npmrc/.pypirc"
    fi
  done
fi

# --- violating fixture: tokens are caught by content, key files by name ------
BAD="$(mktemp -d)" || { fail "violating fixture: mktemp failed"; summary; exit 1; }
printf '//registry.npmjs.org/:_authToken=fake-token-for-test\n' > "$BAD/.npmrc"
printf '[pypi]\npassword = fake-password-for-test\n' > "$BAD/.pypirc"
: > "$BAD/id_rsa"

OUT_BAD="$(KEUR_RULES_DIRS="$RULES" "$BINARY" scan "$BAD" 2>/dev/null)"
for id in SCA-055 SCA-056 KEUR-SECRET-010; do
  if has_rule "$OUT_BAD" "$id"; then
    ok "$id fires on violating fixture"
  else
    fail "$id did NOT fire on violating fixture"
  fi
done

rm -rf "$GOOD" "$BAD"
summary
