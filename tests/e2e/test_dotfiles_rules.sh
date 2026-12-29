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
# keur scan exits 0 with or without findings, so a non-zero exit is a broken scan: print ERR
# then, so neither "fire" nor "silent" can pass on a crash.
hits() {
  rm -rf "${WORK:?}"/*
  printf '%s\n' "$3" > "$WORK/$2"
  local out rc
  out="$("$BINARY" scan "$WORK" 2>"$WORK.err")"; rc=$?
  if [[ $rc -ne 0 ]]; then echo ERR; cat "$WORK.err" >&2; return; fi
  printf '%s\n' "$out" | grep -c "\"rule\":\"$1\"" || true
}
expect() {  # expect <fire|silent> <rule> <label> <file name> <content>
  local n; n="$(hits "$2" "$4" "$5")"
  if [[ "$n" == ERR ]]; then fail "$2 scan failed: $3"; return; fi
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
expect silent DOT-001 "commented line in zshrc"    zshrc     '# export PATH="/home/someone/bin:$PATH"'
expect silent DOT-001 "CI script with runner home" build.sh  'cd /home/runner/work/project'
expect silent DOT-001 "CI script in .bash"         build.bash 'cd /home/runner/work/project'
expect fire   DOT-001 "zsh config fragment"        aliases.zsh 'alias nb="cd /Users/someone/notes"'
expect silent DOT-001 "inline comment in zshrc"    zshrc     'echo ok # export PATH="/home/someone/bin"'
expect fire   DOT-001 "comment after the path"     zshrc     'export PATH="/home/someone/bin:$PATH" # personal bin'
expect silent DOT-001 "comment right after ;"      zshrc     'echo ok;# export PATH="/home/alice/bin"'
expect fire   DOT-001 "home path also in comment"  zshrc     'export PATH="/home/alice/bin" # previously /home/bob/bin'
expect fire   DOT-001 "# inside quotes is text"    zshrc     'echo "#1" && cd /home/alice/work'
expect silent DOT-001 "escaped quote then comment" zshrc     'echo "a\"b"; # /home/bob/bin'
expect fire   DOT-001 "# inside a word is text"    zshrc     'echo tag#1; export PATH="/home/alice/bin"'

# DOT-002: literal secret exported from an rc file.
expect fire   DOT-002 "literal token"              zshrc     'export GITHUB_TOKEN=abcd1234efgh5678'
expect fire   DOT-002 "quoted literal with @ and :" zshrc    'export DB_PASSWORD="s3cr@t:pass word"'
expect fire   DOT-002 "single-quoted literal"      zshrc     "export API_KEY='abc\$def-123456'"
expect silent DOT-002 "token read from keychain"   zshrc     'export GITHUB_TOKEN="$(security find-generic-password -s gh -w)"'
expect silent DOT-002 "quoted variable reference"  zshrc     'export GITHUB_TOKEN="${GH_TOKEN_FROM_VAULT}"'
expect silent DOT-002 "non-secret export"          zshrc     'export EDITOR=nvim'
expect silent DOT-002 "commented line in zshrc"    zshrc     '# export GITHUB_TOKEN=abcd1234efgh5678'
expect silent DOT-002 "inline comment in zshrc"    zshrc     'echo ok # export GITHUB_TOKEN=abcd1234efgh5678'
expect silent DOT-002 "comment right after ;"      zshrc     'echo ok;# export GITHUB_TOKEN=abcd1234efgh5678'
expect fire   DOT-002 "# inside a quoted secret"   zshrc     'export DB_PASSWORD="pa#ss-word-123"'
expect fire   DOT-002 "semicolon after the value"  zshrc     'export API_KEY="s3cr3t-value-123";'
expect fire   DOT-002 "command after the value"    zshrc     'export API_KEY=abcd1234efgh5678 && echo set'
expect silent DOT-002 "command substitution"       zshrc     'export API_KEY=abcd1234$(pass show api)'

# DOT-003: machine state dumps.
expect fire   DOT-003 "dconf dump"                 dconf-dump.ini '[org/gnome]'
expect silent DOT-003 "ordinary config"            tmux.conf      'set -g mouse on'

# DOT-004: forced symlink in an installer.
expect fire   DOT-004 "ln -sf in install.sh"       install.sh 'ln -sf "$SRC" "$DST"'
expect fire   DOT-004 "ln -s -f in install.sh"     install.sh 'ln -s -f "$SRC" "$DST"'
expect silent DOT-004 "ln -s with backup first"    install.sh 'ln -s "$SRC" "$DST"'
expect silent DOT-004 "ln -sfb --backup"           install.sh 'ln -sfb --backup=numbered "$SRC" "$DST"'
expect fire   DOT-004 "--backup=none is no backup" install.sh 'ln -sf --backup=none "$SRC" "$DST"'
expect silent DOT-004 "--backup without a mode"    install.sh 'ln -sf --backup "$SRC" "$DST"'
expect silent DOT-004 "ln -sf in an app script"    deploy.sh  'ln -sf a b'
expect silent DOT-004 "commented line in install"  install    '# ln -sf "$SRC" "$DST"'
expect silent DOT-004 "ln -sfb without --backup"   install.sh 'ln -sfb "$SRC" "$DST"'
expect silent DOT-004 "inline comment in install"  install    'echo link # ln -sf "$SRC" "$DST"'
expect silent DOT-004 "comment right after ;"      install.sh 'true;# ln -sf "$SRC" "$DST"'

# DOT-005: hook written into .git/hooks.
expect fire   DOT-005 "install into .git/hooks"    install.sh 'cp pre-commit .git/hooks/pre-commit'
expect fire   DOT-005 "redirect into .git/hooks"   install.sh 'printf "%s\n" "#!/bin/sh" > .git/hooks/pre-push'
expect silent DOT-005 "no hook path"               install.sh 'echo done'
expect silent DOT-005 "only inspects the dir"      install.sh 'test -d .git/hooks/ && echo hooks-found'
expect silent DOT-005 "hook only as the source"    install.sh 'cp .git/hooks/pre-commit /tmp/pre-commit.bak'
expect fire   DOT-005 "cp -t into .git/hooks"      install.sh 'cp -t .git/hooks/ pre-commit pre-push'
expect fire   DOT-005 "ln -s into .git/hooks"      install.sh 'ln -s ../../hooks/pre-commit .git/hooks/pre-commit'
expect silent DOT-005 "commented line in Makefile" Makefile   '# cp pre-commit .git/hooks/pre-commit'
expect silent DOT-005 "inline comment in Makefile" Makefile   '	echo hooks # cp pre-commit .git/hooks/pre-commit'
expect silent DOT-005 "comment right after ;"      install.sh 'true;# cp pre-commit .git/hooks/pre-commit'

rm -f "$WORK.err"
summary
