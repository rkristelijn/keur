# ADR-080 — Vault homes: each PII vault is allowed in its own paths and enforced everywhere else

@id ADR-080

## Status

Accepted · 2026-12-20 · Coverage: code (`config/disabled.cpp` `parse_vault_homes`,
`vault_home_disabled`, `vault_home_clashes`) + tests (`@proves KEUR-VAULT-HOME`)
· Extends: ADR-043 (path-scoped config) · Relates to: ADR-042 (PII vault scanner)

## Context

The PII vault rules (`VAULT-WORK`, `VAULT-PERSONAL`, ...) carry terms that must not
reach the wrong repository: work terms stay out of personal repos, personal terms stay
out of work repos, and one client's terms stay out of another client's repos.

ADR-043 can switch a rule off for a path class (`[scopes."<glob>".rules] disabled`).
That works, but it is written from the wrong side for vaults:

- The user thinks "where do these terms belong", the config says "where is this rule off".
- With several clients every vault needs its own scope block, and nothing relates them.
- Nothing notices when the blocks are wrong. A machine ran for weeks with a scope that
  disabled `VAULT-WORK_OLD`, an id that no longer existed, while `VAULT-WORK` kept blocking.
- The default for the personal vault was "on everywhere", so it fired in nearly every
  personal repo (33 of 40 repos under the personal tree), which trained people to bypass the gate.

## Decision

A vault gets a **home**: the paths where its own terms are allowed. Outside every home
the vault is enforced.

```toml
# ~/.config/keur/keur.toml (global, one machine)
[vaults.work]                    # rule VAULT-WORK
home = ["~/git/lab/org-a/**"]

[vaults.client-b]                # rule VAULT-CLIENT-B
home = ["~/git/lab/client-b/**"]

[vaults.personal]                # rule VAULT-PERSONAL
home = ["~/git/hub/**"]
```

- The rule id is `VAULT-` plus the upper-cased vault name.
- A repo whose root matches a home glob (same matcher as ADR-043) has that vault's rule
  disabled. A repo in no home keeps every vault on. This is fail-safe: a new or unlisted
  path is fully protected, and a home is the only opt-out.
- Any number of vaults, each with any number of home globs. One vault per client.
- It is read from every config layer like `[rules]` and `[scopes]`, so a repo can add a home
  in its own `.config/keur.toml`.
- `[scopes]` stays for non-vault rules.

### Overlapping homes are reported

If the homes of two different vaults overlap (same path, or one inside the other), both
vaults' terms are allowed in the overlap and they stop keeping each other out. keur prints
`keur: warning: vault homes overlap: ...` on stderr for each pair. It does not guess a winner and
it does not change the result, so the effect of the configuration stays visible and predictable.

### Intended nesting: `inside`

A client's repositories often live inside the employer's work tree. There the employer's terms
are fine, but the client's terms must not leak into the employer's other repositories. A vault
declares that nesting explicitly:

```toml
[vaults.work]
home = ["~/git/lab/**"]

[vaults.client-a]                # rule VAULT-CLIENT-A
inside = "work"
home = ["~/git/lab/clients/client-a/**"]
```

A home of `client-a` that lies strictly within a home of `work` is then not reported. In that
subtree both vaults are off; everywhere else in `work` the client vault stays on. An equal home,
nesting the other way round, or `inside` naming a different vault still warns. Use code names for
client vaults (`client-a`): the vault name appears in config, rule ids and warnings.

A vault with a home but no loaded rule `VAULT-<NAME>` also warns, which catches a renamed
vault or a typo.

## Consequences

- The work and personal split is two lines instead of per-rule opt-outs, and a third client is one
  more block.
- The noisy default is removed at its source: the personal vault is simply not enforced in the
  personal tree.
- A repo that legitimately holds both kinds of terms (for example a dotfiles repo with work and
  personal profiles) keeps a narrow repo-level `[rules] disabled` for that one vault.
- Splitting an existing vault rule file per client (one `VAULT-<CLIENT>.rule` each) is data work
  on the machine that owns the terms and is not part of this change.
- Out of scope: per-file allowlists (roadmap T-208) and making `keur scan <path>` resolve its
  config from the scanned path instead of the current directory.
