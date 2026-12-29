# ADR-081 — Refute: counter-evidence as a second stage against false positives

@id ADR-081
**Status**: accepted · **Date**: 2026-12-29 · **Coverage**: code · **Relates to**: ADR-009 (rules are data, facts guard), ADR-052 (file-level scope in the hook), ADR-014 (engine dispatch)

## Context

A keur rule decides on one line, one window or one block: the pattern matches and the
`exclude` does not. Many false positives are not visible at that scale. They are refuted by
something elsewhere: in the same file, or in another file of the project.

Measured on 2026-12-29 with the mestjs catalogue fixtures and 122 real JS/TS repositories:

| False positive | Counter-evidence | Where |
|---|---|---|
| "Express without helmet" on `app.ts` | `app.use(helmet())` | `server.ts` |
| "ESLint config without a security plugin" on a nested config | `eslint-plugin-security` | the root config |
| "X-Powered-By left on" | `app.disable('x-powered-by')` | another bootstrap file |
| A loose request schema | `.strict()` applied to the same schema later | the same file, out of window |

Rules worked around this with tight regexes and accepted false negatives, or they were made
advisory. The facts guard (`requires:`, ADR-009) only knows dependencies and languages, not
source text.

## Decision

A rule may name counter-evidence:

```yaml
refute: \bhelmet\s*\(
refute_scope: project      # file (default) | project
```

- **file**: after the engines ran on a file, the rule's findings in that file are dropped when
  the file matches `refute`.
- **project**: before the scan, the rule is dropped when any file it targets (same
  `extensions`, `filenames` and `exclude_paths`) matches `refute`. The fileset is the
  repo-wide one when the caller passes it (the hook does, ADR-052), so a commit that touches
  only `app.ts` still sees `helmet()` in `server.ts`.
- `refute` is matched on the rule's own view of the text: with `skip_comments` or
  `skip_strings` set, a mention in a comment (or string) is not counter-evidence.
- One regex per rule, data only; the engine stays dumb (ADR-009). An unknown scope warns
  and is treated as file.
- Named filters: a filter is a generic rule (`generic: true`, ADR-059) with its own `refute`,
  `refute_scope`, `target` and skip flags. A detection rule names it with
  `refute_ref: FLT-HELMET` (several ids allowed), so the link is visible in the rule and one
  filter serves many rules. An unknown id warns and is ignored; the rule still runs.
- Suppressed findings stay measurable: by default they are dropped; with
  `keur-rules --show-suppressed` they are returned with `suppressed_by` (the rule or filter
  id) and a per-filter count goes to stderr. Suppressed findings never feed composites. The
  hook never shows them. In mestjs, a filter that hides a `bad/` fixture shows up as a false
  negative, so a filter cannot eat real findings unnoticed.

This is the deterministic second stage. A probabilistic third stage (an AI triage of advisory
findings, measured against the mestjs fixtures) can sit outside keur and may only downgrade.

## Consequences

- Rules can drop workarounds and become more precise without losing recall where the
  evidence is absent.
- Project scope reads every targeted file once per refuting rule; keep `refute` for rules that
  need it. The cost is bounded by the target filter.
- A project-scope refute can hide a real finding when the counter-evidence is in an unrelated
  part of a monorepo (helmet in one app, none in another). Rules state this in their header and
  prefer file scope where it is enough.
- `@proves ADR-081` in the integration suite covers both scopes, the comment case and the
  no-evidence case.
