#!/usr/bin/env bash
# test_dotfiles_rules.sh — e2e: the DOT-* advisory rules recognise a dotfiles repository
# by its file names, fire on real problems and stay silent on the safe form.
# @proves DOT-001 DOT-002 DOT-003 DOT-004 DOT-005
# A rule works per file, so "this is a dotfiles repo" is expressed as targets on the file
# names a dotfiles repo has (zshrc, gitconfig, install.sh, ...). Other repos stay silent.
source "$(dirname "$0")/helpers.sh"
set +o errexit
BINARY="$(resolve_binary "${1:-}")"
[[ -n "$BINARY" ]] || { echo "FAIL: keur binary not found"; exit 1; }

echo "==> test_dotfiles_rules ($BINARY)"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
# keur loads rules from KEUR_HOME (KEUR_RULES_DIRS only ADDS dirs), so pin this checkout.
unset KEUR_RULES_DIRS
export KEUR_HOME="$(repo_root)"

# hits <rule-id> <file name> <content>: findings of that rule for a one-file directory.
hits() {
  rm -rf "${WORK:?}"/*
  printf '%s\n' "$3" > "$WORK/$2"
  "$BINARY" scan "$WORK" 2>/dev/null | grep -c "\"rule\":\"$1\""
}
expect() {  # expect <fire|silent> <rule> <label> <file name> <content>
  local n; n="$(hits "$2" "$4" "$5")"
  if [[ "$1" == fire ]]; then
    [[ "$n" -ge 1 ]] && ok "$2 fires: $3" || fail "$2 should fire: $3"
  else
    [[ "$n" -eq 0 ]] && ok "$2 silent: $3" || fail "$2 false positive: $3 (count=$n)"
  fi
}

# DOT-001: absolute home path in a shell or git config file.
expect fire   DOT-001 "linux home in zshrc"        zshrc     'export PATH="/home/someone/.local/bin:$PATH"'
expect fire   DOT-001 "macOS home in gitconfig"    gitconfig '	hooksPath = /Users/someone/.config/git/hooks'
expect silent DOT-001 "\$HOME in zshrc"            zshrc     'export PATH="$HOME/.local/bin:$PATH"'
expect silent DOT-001 "tilde in gitconfig"         gitconfig '	hooksPath = ~/.config/git/hooks'
expect silent DOT-001 "same text in a source file" main.py   'p = "/home/someone/x"'

# DOT-002: literal secret exported from an rc file.
expect fire   DOT-002 "literal token"              zshrc     'export GITHUB_TOKEN=abcd1234efgh5678'
expect silent DOT-002 "token read from keychain"   zshrc     'export GITHUB_TOKEN="$(security find-generic-password -s gh -w)"'
expect silent DOT-002 "non-secret export"          zshrc     'export EDITOR=nvim'

# DOT-003: machine state dumps.
expect fire   DOT-003 "dconf dump"                 dconf-dump.ini '[org/gnome]'
expect silent DOT-003 "ordinary config"            tmux.conf      'set -g mouse on'

# DOT-004: forced symlink in an installer.
expect fire   DOT-004 "ln -sf in install.sh"       install.sh 'ln -sf "$SRC" "$DST"'
expect silent DOT-004 "ln -s with backup first"    install.sh 'ln -s "$SRC" "$DST"'
expect silent DOT-004 "ln -sf in an app script"    deploy.sh  'ln -sf a b'

# DOT-005: hook written into .git/hooks.
expect fire   DOT-005 "install into .git/hooks"    install.sh 'cp pre-commit .git/hooks/pre-commit'
expect silent DOT-005 "no hook path"               install.sh 'echo done'

summary
