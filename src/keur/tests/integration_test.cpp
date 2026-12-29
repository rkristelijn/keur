// keur:ignore-file SEC-041 — test source: contains patterns it checks for
/**
 * @file tests/integration_test.cpp
 * @brief Integration tests — the real rule engine over real fixture files
 *        (doctest suite "integration"). Split out of keur_test.cpp (ADR-002).
 *
 * No doctest main here (that is in test_main.cpp); this TU only registers its
 * scenarios. Shared helpers come from test_helpers.h; this file keeps them
 * unqualified via `using`.
 */
#include <algorithm>
#include <sys/stat.h>

#include <algorithm>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "../../../vendor/doctest.h"
#include "rules/rule_engine.h"
#include "rule/internal.h"
#include "cmd/check.h"
#include "cmd/hook.h"
#include "cmd/scan.h"
#include "cmd/policy.h"
#include "adapters/git.h"
#include "test_helpers.h"

using keur::test::create_temp_dir;
using keur::test::write_file;
using keur::test::read_file;
using keur::test::cleanup_dir;
using keur::test::file_exists_at;
using keur::test::repo_root;
using keur::test::fixtures_dir;
using keur::test::keur_rules_dir;
using keur::test::has_rule;
using keur::test::stage_fixture;
using keur::test::scan_fixture;
using keur::test::scan_inline;
using keur::test::FakeFsState;
using keur::test::make_fake_fs;

// ============================================================================
// TEST_SUITE: integration — real rule engine + real fixture files
// ============================================================================

TEST_SUITE("integration") {

SCENARIO("[feature:generic-rules] a generic rule never fires standalone (ADR-059)") {
    // Two identical pattern rules except for `generic`. The non-generic one
    // fires on the fixture; the generic one must NOT (it feeds an engine).
    std::string dir = create_temp_dir();
    std::string path = dir + "/sample.txt";
    write_file(path, "the quick brown fox\n");

    auto make = [](const std::string& id, bool generic) {
        keur::Rule r;
        r.id = id;
        r.category = "quality";
        r.engine = "pattern";
        r.action = "warn";
        r.generic = generic;
        keur::RulePattern p;
        p.regex_str = "quick";
        p.message = "found quick";
        r.patterns.push_back(p);
        return r;
    };

    SUBCASE("non-generic fires") {
        std::vector<keur::Rule> rules = { make("PLAIN-FIRE", false) };
        auto fs = keur::rules_scan_files(rules, {path});
        CHECK(has_rule(fs, "PLAIN-FIRE"));
    }
    SUBCASE("generic does not fire") {
        std::vector<keur::Rule> rules = { make("GENERIC-INERT", true) };
        auto fs = keur::rules_scan_files(rules, {path});
        CHECK(!has_rule(fs, "GENERIC-INERT"));
        CHECK(fs.empty());
    }
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] RSA private key triggers KEUR-SEC-001") {
    auto rules = keur::rules_load(keur_rules_dir());
    REQUIRE(!rules.empty());
    auto fs = scan_fixture(rules, "secrets/rsa_key.pem", "id_rsa.pem");
    CHECK(!fs.empty());
    CHECK(has_rule(fs, "KEUR-SEC-001"));
    for (auto& f : fs)
        if (f.rule_id == "KEUR-SEC-001") CHECK(f.action == "block");
}

SCENARIO("[feature:rule-engine] EC private key triggers KEUR-SEC-001") {
    auto rules = keur::rules_load(keur_rules_dir());
    REQUIRE(!rules.empty());
    CHECK(has_rule(scan_fixture(rules, "secrets/ec_key.pem", "id_ec.pem"), "KEUR-SEC-001"));
}

SCENARIO("[feature:rule-engine] OPENSSH private key triggers KEUR-SEC-001") {
    auto rules = keur::rules_load(keur_rules_dir());
    REQUIRE(!rules.empty());
    CHECK(has_rule(scan_fixture(rules, "secrets/openssh_key.key", "id_ed25519.key"), "KEUR-SEC-001"));
}

SCENARIO("[feature:rule-engine] clean file produces zero KEUR-SEC-001 findings") {
    auto rules = keur::rules_load(keur_rules_dir());
    REQUIRE(!rules.empty());
    CHECK(!has_rule(scan_fixture(rules, "clean/clean.yml", "config.yml"), "KEUR-SEC-001"));
}

SCENARIO("[feature:suppress] keur:ignore suppresses KEUR-SEC-001") {
    auto rules = keur::rules_load(keur_rules_dir());
    REQUIRE(!rules.empty());
    CHECK(!has_rule(scan_fixture(rules, "secrets/suppressed_key.pem", "sup.pem"), "KEUR-SEC-001"));
}

SCENARIO("[feature:rule-engine] custom pattern rule fires on trigger file") {  // @proves engine-pattern
    auto rules = keur::rules_load(fixtures_dir() + "/rules");
    REQUIRE(!rules.empty());
    std::string dir;
    auto path = stage_fixture("rules/trigger.txt", "src.c", dir);
    auto fs = keur::rules_scan_files(rules, {path});
    CHECK(has_rule(fs, "TEST-PAT-001"));
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] looks_binary flags NUL-bearing content, not text") {  // @proves KEUR-BINARY-SKIP
    using keur::detail::looks_binary;
    // Text: source, prose, UTF-8 — no NUL → not binary.
    CHECK(!looks_binary("const x = 42;\nfunction f() {}\n"));
    CHECK(!looks_binary("Beste collega,\n\ntot ziens.\n"));   // UTF-8 prose
    CHECK(!looks_binary(""));                                  // empty is not binary
    // Binary: a NUL byte anywhere in the inspected prefix → binary.
    std::string pdfish = "%PDF-1.7\n";
    pdfish.push_back('\0');
    pdfish += "stream....";
    CHECK(looks_binary(pdfish));
    // A NUL beyond the inspect window is NOT seen (bounded scan).
    std::string late(10000, 'a');
    late.push_back('\0');
    CHECK(!looks_binary(late, 8192));   // NUL at 10000 > window
    CHECK(looks_binary(late, 10001));   // widen window → seen
}

SCENARIO("[feature:rule-engine] skip_binary opts a pattern rule out of binary content, file-presence still fires") {  // @proves KEUR-BINARY-SKIP
    using keur::test::TempDir;
    using keur::test::write_file;
    // Arrange: a crafted rules dir with two rules targeting .dat files —
    //  (a) a pattern rule WITH skip_binary (should NOT fire on NUL content)
    //  (b) a pattern rule WITHOUT it (control: SHOULD fire)
    //  (c) a file-presence rule (should fire regardless — it ignores content)
    TempDir rulesdir;
    REQUIRE(rulesdir.valid());
    write_file(rulesdir / "skip.rule",
               "id: TEST-SKIPBIN\ntitle: skip-binary pattern\ncategory: pii\nseverity: warning\n"
               "engine: pattern\nskip_binary: true\ntarget:\n  extensions: .dat\n"
               "patterns:\n  - regex: SECRETTERM\n    message: hit\n");
    write_file(rulesdir / "noskip.rule",
               "id: TEST-NOSKIP\ntitle: control pattern\ncategory: pii\nseverity: warning\n"
               "engine: pattern\ntarget:\n  extensions: .dat\n"
               "patterns:\n  - regex: SECRETTERM\n    message: hit\n");
    write_file(rulesdir / "present.rule",
               "id: TEST-PRESENT\ntitle: file present\ncategory: supply-chain\nseverity: warning\n"
               "engine: file-presence\ntarget:\n  extensions: .dat\n"
               "message: a .dat file exists\n");
    auto rules = keur::rules_load(rulesdir.path());
    REQUIRE(rules.size() == 3);

    // A binary .dat file: contains the term AND a NUL byte (→ looks_binary true).
    TempDir work;
    REQUIRE(work.valid());
    std::string bin = "SECRETTERM";
    bin.push_back('\0');
    bin += "more\n";
    write_file(work / "blob.dat", bin);

    auto fs = keur::rules_scan_files(rules, {work / "blob.dat"});
    CHECK(!has_rule(fs, "TEST-SKIPBIN"));  // opted out of binary → no per-line hit
    CHECK(has_rule(fs, "TEST-NOSKIP"));    // control still matches the term
    CHECK(has_rule(fs, "TEST-PRESENT"));   // file-presence ignores content → fires

    // Sanity: on a TEXT .dat (no NUL) the skip_binary rule DOES fire.
    write_file(work / "plain.dat", "SECRETTERM here\n");
    auto fs2 = keur::rules_scan_files(rules, {work / "plain.dat"});
    CHECK(has_rule(fs2, "TEST-SKIPBIN"));  // text content → not skipped
}

SCENARIO("[feature:rule-engine] KEUR-QUAL-014 fires on a bash script without strict mode") {  // @proves KEUR-QUAL-014
    auto rules = keur::rules_load(keur_rules_dir() + "/quality");
    REQUIRE(!rules.empty());
    // No `set -euo pipefail` → absence rule fires; present → no finding.
    CHECK(has_rule(scan_inline(rules, "no_strict.sh", "#!/usr/bin/env bash\necho hi\n"), "KEUR-QUAL-014"));
    CHECK(!has_rule(scan_inline(rules, "has_strict.sh", "#!/usr/bin/env bash\nset -euo pipefail\necho hi\n"), "KEUR-QUAL-014"));
}

SCENARIO("[feature:rule-engine] KEUR-QUAL-012 fires on curl without a timeout") {  // @proves KEUR-QUAL-012
    auto rules = keur::rules_load(keur_rules_dir() + "/quality");
    REQUIRE(!rules.empty());
    // No timeout → fires; a --max-time flag on the same line suppresses via exclude:.
    CHECK(has_rule(scan_inline(rules, "no_timeout.sh", "#!/usr/bin/env bash\ncurl https://example.com/x\n"), "KEUR-QUAL-012"));
    CHECK(!has_rule(scan_inline(rules, "has_timeout.sh", "#!/usr/bin/env bash\ncurl --max-time 30 https://example.com/x\n"), "KEUR-QUAL-012"));
}

// --- path-derived engine (ADR-020) ------------------------------------------
// The expected string (namespace keur::<dir>) is COMPUTED from the file path,
// so ONE rule covers every layer. We exercise the real KEUR-ARCH-002 rule from
// rules/keur-internal against staged files whose path implies a layer.

SCENARIO("[feature:rule-engine] path-derived fires when namespace does not match its dir") {  // @proves ADR-020 engine-path-derived
    auto rules = keur::rules_load(keur_rules_dir() + "/keur-internal");
    REQUIRE(!rules.empty());
    std::string base = create_temp_dir();
    // A file in an adapters/ dir declaring the WRONG namespace must fire.
    std::string layer = base + "/adapters";
    mkdir(layer.c_str(), 0700);
    std::string bad = layer + "/thing.cpp";
    write_file(bad, "namespace keur::wrong {\n}\n");
    auto fs = keur::rules_scan_files(rules, {bad});
    CHECK(has_rule(fs, "KEUR-ARCH-002"));
    cleanup_dir(base);
}

SCENARIO("[feature:rule-engine] path-derived passes when namespace matches its dir") {  // @proves ADR-020 engine-path-derived
    auto rules = keur::rules_load(keur_rules_dir() + "/keur-internal");
    REQUIRE(!rules.empty());
    std::string base = create_temp_dir();
    // A file in a cmd/ dir declaring the derived namespace keur::cmd passes —
    // and this holds for ANY layer name, which is the whole point (dynamic).
    std::string layer = base + "/cmd";
    mkdir(layer.c_str(), 0700);
    std::string good = layer + "/thing.cpp";
    write_file(good, "namespace keur::cmd {\n}\n");
    auto fs = keur::rules_scan_files(rules, {good});
    CHECK(!has_rule(fs, "KEUR-ARCH-002"));
    cleanup_dir(base);
}

SCENARIO("[feature:rule-engine] path-derived is self-scaling: a brand-new layer name is checked") {  // @proves ADR-020
    auto rules = keur::rules_load(keur_rules_dir() + "/keur-internal");
    REQUIRE(!rules.empty());
    std::string base = create_temp_dir();
    // A layer that no rule ever named ("widget") is still checked: matching
    // namespace passes, mismatching fires — proving no per-layer rule edit.
    std::string layer = base + "/widget";
    mkdir(layer.c_str(), 0700);
    std::string ok = layer + "/a.cpp";
    std::string bad = layer + "/b.cpp";
    write_file(ok, "namespace keur::widget {\n}\n");
    write_file(bad, "namespace keur::something_else {\n}\n");
    auto fs_ok = keur::rules_scan_files(rules, {ok});
    auto fs_bad = keur::rules_scan_files(rules, {bad});
    CHECK(!has_rule(fs_ok, "KEUR-ARCH-002"));
    CHECK(has_rule(fs_bad, "KEUR-ARCH-002"));
    cleanup_dir(base);
}

// --- base64-unwrap engine (ADR-049) -----------------------------------------
// The engine decodes ONE base64 layer and re-runs the rule's OWN patterns over
// the decoded text. Detection lives in the rule (data); the engine only does the
// decode transform (ADR-009). The finding points at the ENCODED line and never
// echoes the decoded secret.

namespace {
// A base64-unwrap rule whose inner patterns look for credential shapes in the
// DECODED text. Written to `dir` and loaded; returns the loaded rule set.
std::vector<keur::Rule> load_b64_unwrap_rule(const std::string& dir) {
    write_file(dir + "/B64.rule",
        "id: TEST-B64-001\n"
        "title: secret hidden in base64\n"
        "category: secret\n"
        "severity: error\n"
        "engine: base64-unwrap\n"
        "min_count: 16\n"
        "patterns:\n"
        "  - regex: (?i)[\"']?(password|secret|token|api[_-]?key)[\"']?\\s*:\\s*[\"'][^\"']{8,}[\"']\n"
        "    message: credential-shaped value one base64 layer deep\n"
        "  - regex: AKIA[0-9A-Z]{16}\n"
        "    message: AWS key revealed after decode\n");
    return keur::rules_load(dir);
}
}  // namespace

SCENARIO("[feature:rule-engine] base64-unwrap fires on a secret hidden one base64 layer deep") {  // @proves ADR-049 engine-base64-unwrap
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    auto rules = load_b64_unwrap_rule(dir);
    REQUIRE(!rules.empty());
    // base64 of {"token":"supersecretvalue"} — the inner shape matches, the
    // encoded blob does not. (Precomputed so the test needs no base64 tool.)
    // echo -n '{"token":"supersecretvalue"}' | base64
    std::string blob = "eyJ0b2tlbiI6InN1cGVyc2VjcmV0dmFsdWUifQ==";
    std::string src = dir + "/userdata.sh";
    write_file(src, "setup --config " + blob + "\n");
    auto fs = keur::rules_scan_files(rules, {src});
    CHECK(has_rule(fs, "TEST-B64-001"));
    // The finding points at the encoded line (line 1), never the decoded value.
    for (const auto& f : fs)
        if (f.rule_id == "TEST-B64-001") {
            CHECK(f.line == 1);
            CHECK(f.message.find("supersecretvalue") == std::string::npos);
        }
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] base64-unwrap surfaces an AWS key after decode") {  // @proves ADR-049
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    auto rules = load_b64_unwrap_rule(dir);
    REQUIRE(!rules.empty());
    // echo -n '{"aws_access_key_id":"AKIA...EXAMPLE"}' | base64  (example key id; keur:ignore SEC-010)
    std::string blob = "eyJhd3NfYWNjZXNzX2tleV9pZCI6IkFLSUFJT1NGT0ROTjdFWEFNUExFIn0=";
    std::string src = dir + "/config.ts";
    write_file(src, "const c = \"" + blob + "\";\n");
    auto fs = keur::rules_scan_files(rules, {src});
    CHECK(has_rule(fs, "TEST-B64-001"));
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] base64-unwrap does NOT fire on a harmless base64 blob") {  // @proves ADR-049 (filter)
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    auto rules = load_b64_unwrap_rule(dir);
    REQUIRE(!rules.empty());
    // echo -n 'this is a long but entirely harmless sentence' | base64
    std::string blob = "dGhpcyBpcyBhIGxvbmcgYnV0IGVudGlyZWx5IGhhcm1sZXNzIHNlbnRlbmNl";
    std::string src = dir + "/note.txt";
    write_file(src, "note = \"" + blob + "\"\n");
    auto fs = keur::rules_scan_files(rules, {src});
    CHECK(!has_rule(fs, "TEST-B64-001"));
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] base64-unwrap ignores short runs below the length floor") {  // @proves ADR-049 (min_count floor)
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    auto rules = load_b64_unwrap_rule(dir);
    REQUIRE(!rules.empty());
    // "eyJ4Ijox" decodes to {"x":1 but is only 8 chars — below the min_count:16
    // floor, so the engine never decodes it. No finding.
    std::string src = dir + "/tiny.txt";
    write_file(src, "v = eyJ4Ijox\n");
    auto fs = keur::rules_scan_files(rules, {src});
    CHECK(!has_rule(fs, "TEST-B64-001"));
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] urldecode-unwrap fires on a percent-encoded secret") {  // @proves ADR-049 engine-urldecode-unwrap
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/URL.rule",
        "id: TEST-URL-001\n"
        "title: secret hidden in percent-encoding\n"
        "category: secret\n"
        "severity: error\n"
        "engine: urldecode-unwrap\n"
        "min_count: 8\n"
        "patterns:\n"
        "  - regex: (?i)(password|secret|token)=[^&]{6,}\n"
        "    message: credential-shaped value one url-encode layer deep\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    // "token=supersecret" percent-encoded as token%3Dsupersecret
    std::string src = dir + "/callback.txt";
    write_file(src, "redirect = /cb?token%3Dsupersecret%26ok\n");
    auto fs = keur::rules_scan_files(rules, {src});
    CHECK(has_rule(fs, "TEST-URL-001"));
    // Plain text with no percent-escape must not fire (nothing to unwrap).
    std::string plain = dir + "/plain.txt";
    write_file(plain, "note = just a normal sentence here\n");
    auto fs2 = keur::rules_scan_files(rules, {plain});
    CHECK(!has_rule(fs2, "TEST-URL-001"));
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] hex-unwrap fires on a hex-encoded secret blob") {  // @proves ADR-049 engine-hex-unwrap
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/HEX.rule",
        "id: TEST-HEX-001\n"
        "title: secret hidden in hex\n"
        "category: secret\n"
        "severity: error\n"
        "engine: hex-unwrap\n"
        "min_count: 10\n"
        "patterns:\n"
        "  - regex: (?i)(password|secret|token)=[^;]{4,}\n"
        "    message: credential-shaped value hex-encoded\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    // hex of "token=hunter2secret"
    // printf 'token=hunter2secret' | od -An -tx1 | tr -d ' '
    std::string hex = "746f6b656e3d68756e74657232736563726574";
    std::string src = dir + "/blob.txt";
    write_file(src, "data = " + hex + "\n");
    auto fs = keur::rules_scan_files(rules, {src});
    CHECK(has_rule(fs, "TEST-HEX-001"));
    // A random hex hash that decodes to binary must not fire (UTF-8 filter).
    std::string noise = dir + "/hash.txt";
    write_file(noise, "sha = 9f8e7d6c5b4a3f2e1d0c9b8a7766554433221100\n");
    auto fs2 = keur::rules_scan_files(rules, {noise});
    CHECK(!has_rule(fs2, "TEST-HEX-001"));
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] absence rule fires on file missing header") {
    auto rules = keur::rules_load(fixtures_dir() + "/rules");
    REQUIRE(!rules.empty());
    std::string dir;
    auto path = stage_fixture("rules/no_header.txt", "doc.txt", dir);
    auto fs = keur::rules_scan_files(rules, {path});
    CHECK(has_rule(fs, "TEST-ABS-001"));
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] absence rule does NOT fire when header present") {
    auto rules = keur::rules_load(fixtures_dir() + "/rules");
    REQUIRE(!rules.empty());
    std::string dir;
    auto path = stage_fixture("rules/has_header.txt", "doc.txt", dir);
    auto fs = keur::rules_scan_files(rules, {path});
    CHECK(!has_rule(fs, "TEST-ABS-001"));
    cleanup_dir(dir);
}

// The Chrome rules apply to browser extensions only: gated on the derived
// chrome-extension fact (manifest.json with manifest_version), so a plain JS
// repo with DOM-HTML sinks / remote-script patterns is not reviewed as an extension.
// @proves CHROME-SEC-001 CHROME-SEC-002
SCENARIO("[feature:rule-engine] Chrome rules fire in an extension repo, not in a plain JS repo") {
    auto rules = keur::rules_load(repo_root() + "/rules/security/chrome");
    REQUIRE(!rules.empty());
    const std::string js =
        "document.getElementById('x').inner" "HTML = userInput;\n"  // split: the literal is a fixture
        "const s = document.createElement('script'); s.src = 'https://cdn.example.invalid/x.js';\n"
        "document.head.appendChild(s);\n"
        "eval(code);\n";
    std::string plain = create_temp_dir();
    write_file(plain + "/app.js", js);
    write_file(plain + "/package.json", "{\"name\": \"web\"}\n");
    auto f1 = keur::rules_scan_dir(rules, plain);
    for (const char* id : {"CHROME-SEC-001", "CHROME-SEC-002"}) CHECK_MESSAGE(!has_rule(f1, id), id);
    std::string ext = create_temp_dir();
    write_file(ext + "/app.js", js);
    write_file(ext + "/manifest.json", "{\n  \"manifest_version\": 3,\n  \"name\": \"ext\"\n}\n");
    auto f2 = keur::rules_scan_dir(rules, ext);
    CHECK(has_rule(f2, "CHROME-SEC-001"));
    CHECK(has_rule(f2, "CHROME-SEC-002"));
    cleanup_dir(plain);
    cleanup_dir(ext);
}

// CHROME-SEC-002/003/005 precision: reads are not assignments, a wildcard host
// permission matches, 'wasm-unsafe-eval' and the documented sandbox CSP are clean.
// @proves CHROME-SEC-002 CHROME-SEC-003 CHROME-SEC-005
SCENARIO("[feature:rule-engine] Chrome rules: comparisons, wildcard hosts and CSP context") {
    auto rules = keur::rules_load(repo_root() + "/rules/security/chrome");
    REQUIRE(!rules.empty());
    auto ids_at = [&](const std::string& path, const char* id) {
        std::vector<int> v;
        for (auto& x : keur::rules_scan_files(rules, {path})) if (x.rule_id == id) v.push_back(x.line);
        return v;
    };
    std::string dir = create_temp_dir();
    write_file(dir + "/manifest.json", "{\n  \"manifest_version\": 3\n}\n");  // the chrome-extension fact
    std::string js = dir + "/a.js";
    write_file(js,
        "if (el.inner" "HTML === \"\") {}\n"     // 1: comparison, quiet
        "if (el.outer" "HTML == x) {}\n"          // 2: comparison, quiet
        "el.inner" "HTML = html;\n"               // 3: assignment, flag
        "el.inner" "HTML =\n");                   // 4: assignment at line end, flag
    std::string man = dir + "/sub/manifest.json";
    REQUIRE(::mkdir((dir + "/sub").c_str(), 0755) == 0);
    write_file(man,
        "{\n"
        "  \"manifest_version\": 3,\n"
        "  \"host_permissions\": [\"*://*/*\"],\n"                                                          // 3: wildcard, flag 003
        "  \"content_security_policy\": {\n"
        "    \"extension_pages\": \"script-src 'self' 'wasm-unsafe-eval'; object-src 'self'\",\n"            // 5: wasm, quiet
        "    \"sandbox\": \"sandbox allow-scripts; script-src 'self' 'unsafe-inline' 'unsafe-eval'\"\n"     // 6: sandbox, quiet
        "  }\n"
        "}\n");
    std::string bad = dir + "/bad/manifest.json";
    REQUIRE(::mkdir((dir + "/bad").c_str(), 0755) == 0);
    write_file(bad, "{\n  \"manifest_version\": 3,\n  \"content_security_policy\": {\n    \"extension_pages\": \"script-src 'self' 'unsafe-eval'\"\n  }\n}\n");
    CHECK(ids_at(js, "CHROME-SEC-002") == std::vector<int>{3, 4});
    CHECK(ids_at(man, "CHROME-SEC-003") == std::vector<int>{3});
    CHECK(ids_at(man, "CHROME-SEC-005").empty());
    CHECK(ids_at(bad, "CHROME-SEC-005") == std::vector<int>{4});
    cleanup_dir(dir);
}

// KEUR-SEC-006: a non-literal command into keur's shell sinks, also through a
// pointer (proc->run) and not hidden by an unqualified import of platform::run.
// @proves KEUR-SEC-006
SCENARIO("[feature:rule-engine] KEUR-SEC-006 sees pointer calls and imported platform sinks") {
    auto rules = keur::rules_load(repo_root() + "/rules/security");
    REQUIRE(!rules.empty());
    std::string dir = create_temp_dir();
    REQUIRE(::mkdir((dir + "/cmd").c_str(), 0755) == 0);
    std::string f = dir + "/cmd/x.cpp";
    write_file(f,
        "void a(Proc* proc, const std::string& cmd) { proc->run(cmd); }\n"         // 1: pointer, flag
        "void b(Proc* proc) { proc->run(\"git --version\"); }\n"                   // 2: literal, ok
        "using platform::run;\n"                                                   // 3: import, flag
        "using namespace platform;\n"                                              // 4: import, flag
        "void c(const std::string& cmd) { platform::capture(cmd); }\n"             // 5: qualified, flag
        "int d(const std::string& u) { return fetch::run(u); }\n"                  // 6: other run(), ok
        "void e(Git* git, const std::string& a) { git->run(a); }\n"                // 7: git adapter, ok
        "void g(Proc& proc, const std::string& cmd) { proc.capture(cmd); }\n");    // 8: dot, flag
    auto fs = keur::rules_scan_files(rules, {f});
    std::vector<int> lines;
    for (auto& x : fs) if (x.rule_id == "KEUR-SEC-006") lines.push_back(x.line);
    std::sort(lines.begin(), lines.end());  // findings arrive per pattern
    CHECK(lines == std::vector<int>{1, 3, 4, 5, 8});
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] rules_scan_dir flags multiple key files") {
    // Stage 3 key fixtures into a neutral tempdir, then scan the dir.
    auto rules = keur::rules_load(keur_rules_dir());
    REQUIRE(!rules.empty());
    std::string base = create_temp_dir();
    REQUIRE(!base.empty());
    write_file(base + "/id_rsa.pem",     read_file(fixtures_dir() + "/secrets/rsa_key.pem"));
    write_file(base + "/id_ec.pem",      read_file(fixtures_dir() + "/secrets/ec_key.pem"));
    write_file(base + "/id_ed25519.key", read_file(fixtures_dir() + "/secrets/openssh_key.key"));
    auto fs = keur::rules_scan_dir(rules, base);
    int count = 0;
    for (auto& f : fs) if (f.rule_id == "KEUR-SEC-001") ++count;
    CHECK(count == 3);
    cleanup_dir(base);
}

SCENARIO("[feature:check] cmd_check BLOCKs on staged private key") {
    setenv("KEUR_RULES_DIRS", keur_rules_dir().c_str(), 1);
    unsetenv("KEUR_HOME");
    std::string dir;
    auto path = stage_fixture("secrets/rsa_key.pem", "id_rsa.pem", dir);
    keur::cmd::CheckOptions opts;
    auto rc = keur::cmd::check(opts, [&path]() {
        return std::vector<std::string>{path};
    });
    CHECK(rc == 1);
    cleanup_dir(dir);
    unsetenv("KEUR_RULES_DIRS");
}

SCENARIO("[feature:check] cmd_check PASSes on staged clean file") {
    setenv("KEUR_RULES_DIRS", keur_rules_dir().c_str(), 1);
    unsetenv("KEUR_HOME");
    std::string dir;
    auto path = stage_fixture("clean/clean.yml", "config.yml", dir);
    keur::cmd::CheckOptions opts;
    auto rc = keur::cmd::check(opts, [&path]() {
        return std::vector<std::string>{path};
    });
    CHECK(rc == 0);
    cleanup_dir(dir);
    unsetenv("KEUR_RULES_DIRS");
}

// --- orchestrator coverage: cmd_scan output loop -----------------------------

SCENARIO("[feature:scan] cmd_scan emits findings and returns 0 on a key dir") {
    // Stage keys in a neutral tempdir so exclude_paths does not filter them.
    std::string base = create_temp_dir();
    REQUIRE(!base.empty());
    write_file(base + "/id_rsa.pem", read_file(fixtures_dir() + "/secrets/rsa_key.pem"));

    setenv("KEUR_RULES_DIRS", keur_rules_dir().c_str(), 1);
    unsetenv("KEUR_HOME");

    keur::cmd::ScanOptions o;
    o.target = base;
    auto rc = keur::cmd::scan(o);   // exercises the JSONL output loop
    CHECK(rc == 0);

    unsetenv("KEUR_RULES_DIRS");
    cleanup_dir(base);
}

SCENARIO("[feature:scan] cmd_scan on clean dir returns 0") {
    std::string base = create_temp_dir();
    REQUIRE(!base.empty());
    write_file(base + "/config.yml", read_file(fixtures_dir() + "/clean/clean.yml"));

    setenv("KEUR_RULES_DIRS", keur_rules_dir().c_str(), 1);
    unsetenv("KEUR_HOME");

    keur::cmd::ScanOptions o;
    o.target = base;
    CHECK(keur::cmd::scan(o) == 0);

    unsetenv("KEUR_RULES_DIRS");
    cleanup_dir(base);
}

// --- orchestrator coverage: cmd_hook with an INJECTED fake Git ---------------
// No real git, no chdir, no global-config side effects. The fake Git points the
// --- orchestrator coverage: cmd_hook with FULLY SPOOFED adapters -------------
// git + fs + proc are all injected fakes. No real repo, no real files, no
// process spawns. Every branch — including --global — is exercised safely.

SCENARIO("[feature:hook] cmd_hook install writes stubs via the fake fs") {
    FakeFsState st;
    keur::cmd::HookDeps deps;
    deps.git.run = [](const std::string& args) -> std::string {
        return args == "rev-parse --git-dir" ? "/repo/.git" : "";
    };
    deps.fs = make_fake_fs(st);

    keur::cmd::HookOptions install; install.action = keur::cmd::HookAction::Install;
    CHECK(keur::cmd::hook(install, deps) == 0);
    REQUIRE(st.written.size() == 2);
    CHECK(st.written[0] == "/repo/.git/hooks/pre-commit");
    CHECK(st.written[1] == "/repo/.git/hooks/pre-push");
}

SCENARIO("[feature:hook] cmd_hook status queries fs.exists via the fake") {
    FakeFsState st;
    keur::cmd::HookDeps deps;
    deps.git.run = [](const std::string& args) -> std::string {
        return args == "rev-parse --git-dir" ? "/repo/.git" : "";
    };
    deps.fs = make_fake_fs(st);
    keur::cmd::HookOptions status; status.action = keur::cmd::HookAction::Status;
    CHECK(keur::cmd::hook(status, deps) == 0);
}

SCENARIO("[feature:hook] cmd_hook remove deletes via the fake fs") {
    FakeFsState st;
    // Pretend the stubs already exist so remove() is called.
    st.written = {"/repo/.git/hooks/pre-commit", "/repo/.git/hooks/pre-push"};
    keur::cmd::HookDeps deps;
    deps.git.run = [](const std::string& args) -> std::string {
        return args == "rev-parse --git-dir" ? "/repo/.git" : "";
    };
    deps.fs = make_fake_fs(st);
    keur::cmd::HookOptions remove; remove.action = keur::cmd::HookAction::Remove;
    CHECK(keur::cmd::hook(remove, deps) == 0);
    REQUIRE(st.removed.size() == 2);
}

SCENARIO("[feature:hook] cmd_hook --global installs and sets hooksPath via fake proc") {
    FakeFsState st;
    std::vector<std::vector<std::string>> proc_calls;
    keur::cmd::HookDeps deps;
    deps.git.run = [](const std::string&) -> std::string {
        return "";  // no existing core.hooksPath
    };
    deps.fs = make_fake_fs(st);
    deps.proc.run_argv = [&proc_calls](
        const std::vector<std::string>& argv,
        const std::vector<std::pair<std::string, std::string>>&) {
        proc_calls.push_back(argv);  // capture instead of executing
        return 0;
    };

    keur::cmd::HookOptions g; g.action = keur::cmd::HookAction::Global;
    CHECK(keur::cmd::hook(g, deps) == 0);
    // Stubs written to the global dir + git config invoked shell-free via
    // run_argv (not run): argv carries the literal git subcommand + path.
    REQUIRE(st.written.size() == 2);
    REQUIRE(proc_calls.size() == 1);
    bool has_hookspath = false;
    for (const auto& a : proc_calls[0])
        if (a.find("core.hooksPath") != std::string::npos) has_hookspath = true;
    CHECK(has_hookspath);
}

SCENARIO("[feature:hook] cmd_hook --global leaves an existing hooksPath alone") {
    FakeFsState st;
    std::vector<std::vector<std::string>> proc_calls;
    keur::cmd::HookDeps deps;
    deps.git.run = [](const std::string&) -> std::string {
        return "/some/other/hooks";  // already set to a different dir
    };
    deps.fs = make_fake_fs(st);
    deps.proc.run_argv = [&proc_calls](
        const std::vector<std::string>& argv,
        const std::vector<std::pair<std::string, std::string>>&) {
        proc_calls.push_back(argv);
        return 0;
    };
    keur::cmd::HookOptions g; g.action = keur::cmd::HookAction::Global;
    CHECK(keur::cmd::hook(g, deps) == 0);
    // Must NOT reconfigure git when a different hooksPath is already set.
    CHECK(proc_calls.empty());
}

SCENARIO("[feature:hook] cmd_hook install returns 1 when fake git reports no repo") {
    keur::cmd::HookDeps deps;
    deps.git.run = [](const std::string&) -> std::string { return ""; };
    keur::cmd::HookOptions install; install.action = keur::cmd::HookAction::Install;
    CHECK(keur::cmd::hook(install, deps) == 1);
}

SCENARIO("[feature:hook] cmd_hook remove returns 1 when fake git reports no repo") {
    keur::cmd::HookDeps deps;
    deps.git.run = [](const std::string&) -> std::string { return ""; };
    keur::cmd::HookOptions remove; remove.action = keur::cmd::HookAction::Remove;
    CHECK(keur::cmd::hook(remove, deps) == 1);
}

SCENARIO("[feature:hook] hooks_install returns false when fake fs mkdir fails") {
    keur::adapters::Fs fs;
    fs.mkdir_p = [](const std::string&) { return false; };  // simulate failure
    CHECK(!keur::cmd::hooks_install("/whatever", fs));
}

SCENARIO("[feature:check] staged_files uses the injected fake git") {
    keur::adapters::Git fake;
    fake.staged_files = []() {
        return std::vector<std::string>{"a.txt", "b.txt"};
    };
    auto files = keur::cmd::staged_files(fake);
    REQUIRE(files.size() == 2);
    CHECK(files[0] == "a.txt");
    CHECK(files[1] == "b.txt");
}

// skip_comments end-to-end: a rule that opts in must not fire on a match inside
// a comment, but must still fire on real code. This is the KEUR-ARCH-001 fix
// (a `system(`/`eval(` rule tripping on the word in a comment) proven through
// the real scan path, not just the tokenizer unit.
SCENARIO("[feature:rule-engine] skip_comments suppresses comment-only matches") {
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    // rule opts into comment stripping
    std::string rule_path = dir + "/SKIP.rule";
    write_file(rule_path,
        "id: SKIP-EVAL\n"
        "title: eval usage\n"
        "category: sast\n"
        "severity: warning\n"
        "engine: pattern\n"
        "skip_comments: true\n"
        "target:\n"
        "  extensions: .py\n"
        "patterns:\n"
        "  - regex: \\beval\\s*\\(\n"
        "    message: eval usage\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    REQUIRE(rules[0].skip_comments == true);   // field parsed

    std::string py = dir + "/app.py";
    write_file(py, "# TODO: remove this eval( someday\nresult = eval(user_input)\n");
    auto fs = keur::rules_scan_files(rules, {py});

    // exactly one finding, on line 2 (the code), not line 1 (the comment)
    int hits = 0, line = 0;
    for (auto& f : fs) if (f.rule_id == "SKIP-EVAL") { hits++; line = f.line; }
    CHECK(hits == 1);
    CHECK(line == 2);
    cleanup_dir(dir);
}

// skip_emoji end-to-end (ADR-061): an absence rule looking for a `## Features`
// heading must NOT fire on a decorative `## ✨ Features` heading — the emoji is
// stripped before matching so the word follows the hashes. Proves the emoji
// strip variant through the real scan path, not just the tokenizer unit.
// @proves ADR-061
SCENARIO("[feature:rule-engine] skip_emoji lets a heading regex see past an emoji prefix") {
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    std::string rule_path = dir + "/EMOJI.rule";
    // absence rule: fires when the Features heading is ABSENT.
    write_file(rule_path,
        "id: DOC-EMOJI\n"
        "title: README has no Features chapter\n"
        "category: quality\n"
        "severity: warning\n"
        "engine: absence\n"
        "skip_emoji: true\n"
        "target:\n"
        "  filenames: README.md\n"
        "patterns:\n"
        "  - regex: (?im)^#{2,}\\s+Features\\b\n"
        "    message: no Features chapter\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    REQUIRE(rules[0].skip_emoji == true);  // field parsed

    // README whose only Features heading carries an emoji + variation selector.
    std::string readme = dir + "/README.md";
    write_file(readme, "# Proj\n\n## \xE2\x9C\xA8 Features\n\ntext\n");  // U+2728 ✨

    auto fs = keur::rules_scan_files(rules, {readme});
    int hits = 0;
    for (auto& f : fs) if (f.rule_id == "DOC-EMOJI") hits++;
    // The heading IS present (once the emoji is stripped) → absence rule stays silent.
    CHECK(hits == 0);

    // Control: a README with no Features heading at all MUST still fire.
    std::string dir2 = create_temp_dir();
    REQUIRE(!dir2.empty());
    std::string readme2 = dir2 + "/README.md";
    write_file(readme2, "# Proj\n\n## Intro\n\ntext\n");
    auto fs2 = keur::rules_scan_files(rules, {readme2});
    int hits2 = 0;
    for (auto& f : fs2) if (f.rule_id == "DOC-EMOJI") hits2++;
    CHECK(hits2 == 1);

    cleanup_dir(dir2);
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] skip_comments rule keeps string matches when a skip_strings rule is also loaded") {
    // Regression: the scan used to strip ONE shared variant per file. If any
    // loaded rule wanted skip_strings, every skip_comments rule was matched
    // against the comments+strings-stripped text — so a skip_comments rule whose
    // pattern targets text INSIDE a string literal silently matched nothing.
    // The fix strips comments-only and comments+strings separately and picks the
    // variant per rule. Here: a skip_comments rule (pattern inside a string) must
    // still fire even though a skip_strings rule is loaded alongside it.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    // Rule A: skip_comments only, pattern matches a token that lives in a string.
    write_file(dir + "/A_GLYPH.rule",
        "id: SC-GLYPH\ntitle: glyph escape\ncategory: quality\nseverity: warning\n"
        "engine: pattern\nskip_comments: true\ntarget:\n  extensions: .cpp\n"
        "patterns:\n  - regex: \\\\u[0-9A-Fa-f]{4}\n    message: glyph escape\n");
    // Rule B: skip_strings, forces the comments+strings strip to be computed too.
    write_file(dir + "/B_STR.rule",
        "id: SS-TODO\ntitle: todo\ncategory: quality\nseverity: warning\n"
        "engine: pattern\nskip_strings: true\ntarget:\n  extensions: .cpp\n"
        "patterns:\n  - regex: \\bTODO\\b\n    message: todo\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(rules.size() == 2);

    std::string cpp = dir + "/glyph.cpp";
    // The \u2713 lives inside a string literal, on a line that also has a comment.
    write_file(cpp, "const char* ok = \"\\u2713\";  // check glyph\n");
    auto fs = keur::rules_scan_files(rules, {cpp});
    int glyph_hits = 0;
    for (auto& f : fs) if (f.rule_id == "SC-GLYPH") glyph_hits++;
    CHECK(glyph_hits == 1);   // was 0 before the fix (string content wrongly stripped)
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] without skip_comments the comment match is kept") {
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    std::string rule_path = dir + "/NOSKIP.rule";
    write_file(rule_path,
        "id: NOSKIP-EVAL\n"
        "title: eval usage\n"
        "category: sast\n"
        "severity: warning\n"
        "engine: pattern\n"
        "target:\n"
        "  extensions: .py\n"
        "patterns:\n"
        "  - regex: \\beval\\s*\\(\n"
        "    message: eval usage\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    CHECK(rules[0].skip_comments == false);

    std::string py = dir + "/app.py";
    write_file(py, "# TODO: remove this eval( someday\nresult = eval(user_input)\n");
    auto fs = keur::rules_scan_files(rules, {py});
    int hits = 0;
    for (auto& f : fs) if (f.rule_id == "NOSKIP-EVAL") hits++;
    CHECK(hits == 2);   // comment line + code line
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] rule-level message is the fallback when a pattern has none") {
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/MSG.rule",
        "id: MSG-1\ntitle: T\ncategory: quality\nseverity: warning\nengine: pattern\n"
        "message: rule-level message\ntarget:\n  extensions: .py\n"
        "patterns:\n  - regex: TODO\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    std::string py = dir + "/a.py";
    write_file(py, "# TODO fix\n");
    auto fs = keur::rules_scan_files(rules, {py});
    REQUIRE(fs.size() == 1);
    CHECK(fs[0].message == "rule-level message");
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] block-absence flags a block missing its inner regex") {  // @proves engine-block-absence
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/NOASSERT.rule",
        "id: TEST-NOASSERT\ntitle: test without assertion\ncategory: quality\n"
        "severity: warning\nengine: block-absence\nblock_inner: \\bexpect\\s*\\(\n"
        "target:\n  extensions: .js\n"
        "patterns:\n  - regex: \\b(it|test)\\s*\\(\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    std::string js = dir + "/a.test.js";
    write_file(js,
        "it(\"has assertion\", () => {\n  expect(1).toBe(1);\n});\n"
        "it(\"no assertion\", () => {\n  const x = 2;\n});\n");
    auto fs = keur::rules_scan_files(rules, {js});
    int hits = 0, line = 0;
    for (auto& f : fs) if (f.rule_id == "TEST-NOASSERT") { hits++; line = f.line; }
    CHECK(hits == 1);
    CHECK(line == 4);   // only the second block (no expect)
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] presence fires once per file when the pattern appears") {  // @proves engine-presence
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/PRES.rule",
        "id: PRES-1\ntitle: has eval\ncategory: sast\nseverity: warning\nengine: presence\n"
        "target:\n  extensions: .js\n"
        "patterns:\n  - regex: \\beval\\s*\\(\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    std::string js = dir + "/a.js";
    write_file(js, "eval(x);\neval(y);\nconst z = 1;\n");   // two matches, one file
    auto fs = keur::rules_scan_files(rules, {js});
    int hits = 0; for (auto& f : fs) if (f.rule_id == "PRES-1") hits++;
    CHECK(hits == 1);   // presence = at most one finding per file
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] absence fires when a required pattern is missing") {  // @proves engine-absence
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/ABS.rule",
        "id: ABS-1\ntitle: missing license header\ncategory: quality\nseverity: warning\nengine: absence\n"
        "target:\n  extensions: .go\n"
        "patterns:\n  - regex: SPDX-License-Identifier\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    std::string missing = dir + "/no_header.go";
    write_file(missing, "package main\n");
    std::string present = dir + "/has_header.go";
    write_file(present, "// SPDX-License-Identifier: MIT\npackage main\n");
    auto fs = keur::rules_scan_files(rules, {missing, present});
    int hits = 0; std::string where;
    for (auto& f : fs) if (f.rule_id == "ABS-1") { hits++; where = f.file; }
    CHECK(hits == 1);                          // only the file WITHOUT the header
    CHECK(where.find("no_header.go") != std::string::npos);
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] file-presence flags each matching file by name") {  // @proves engine-file-presence
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/FP.rule",
        "id: FP-1\ntitle: committed .env\ncategory: secret\nseverity: critical\nengine: file-presence\n"
        "target:\n  filenames: .env\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    std::string env = dir + "/.env";
    write_file(env, "SECRET=x\n");
    auto fs = keur::rules_scan_files(rules, {env});
    int hits = 0; for (auto& f : fs) if (f.rule_id == "FP-1") hits++;
    CHECK(hits == 1);
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] file-absence flags when a required file is absent") {  // @proves engine-file-absence
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/FA.rule",
        "id: FA-1\ntitle: missing SECURITY.md\ncategory: quality\nseverity: warning\nengine: file-absence\n"
        "target:\n  filenames: SECURITY.md\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    std::string other = dir + "/README.md";
    write_file(other, "# readme\n");
    auto fs = keur::rules_scan_files(rules, {other});   // no SECURITY.md in the set
    int hits = 0; for (auto& f : fs) if (f.rule_id == "FA-1") hits++;
    CHECK(hits == 1);
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] pattern exclude (pattern-not) suppresses the safe case") {  // @proves engine-pattern
    // Guards ADR-007: match system(...) EXCEPT when the arg is a bare literal.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/EX.rule",
        "id: EX-1\ntitle: non-literal system()\ncategory: cmdi\nseverity: error\nengine: pattern\n"
        "target:\n  extensions: .c\n"
        "patterns:\n"
        "  - regex: \\bsystem\\s*\\(\n"
        "    exclude: \\bsystem\\s*\\(\\s*\"\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    std::string c = dir + "/a.c";
    // line 1: literal → excluded (safe). line 2: variable → flagged.
    write_file(c, "system(\"ls\");\nsystem(cmd);\n");
    auto fs = keur::rules_scan_files(rules, {c});
    int hits = 0; int line = 0;
    for (auto& f : fs) if (f.rule_id == "EX-1") { hits++; line = f.line; }
    CHECK(hits == 1);      // only the non-literal call
    CHECK(line == 2);      // the safe literal on line 1 was excluded
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] block-absence block_trigger gates which blocks are checked") {  // @proves engine-block-absence
    // block_trigger: only evaluate blocks that contain the trigger regex.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/BT.rule",
        "id: BT-1\ntitle: gated block-absence\ncategory: quality\nseverity: warning\nengine: block-absence\n"
        "block_inner: \\bexpect\\s*\\(\n"
        "block_trigger: @security\n"
        "target:\n  extensions: .js\n"
        "patterns:\n  - regex: \\b(it|test)\\s*\\(\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());
    std::string js = dir + "/a.test.js";
    // block 1: no trigger → NOT checked even though it lacks expect().
    // block 2: has @security trigger, lacks expect() → flagged.
    write_file(js,
        "it(\"plain\", () => {\n  const x = 1;\n});\n"
        "it(\"@security\", () => {\n  const y = 2;\n});\n");
    auto fs = keur::rules_scan_files(rules, {js});
    int hits = 0; for (auto& f : fs) if (f.rule_id == "BT-1") hits++;
    CHECK(hits == 1);   // only the triggered block (block 1 is gated out)
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] count engine fires once at min_count, not below") {  // @proves engine-count
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/CNT.rule",
        "id: CNT-1\ntitle: too many TODOs\ncategory: quality\nseverity: warning\nengine: count\n"
        "min_count: 3\n"
        "target:\n  extensions: .py\n"
        "patterns:\n  - regex: \\bTODO\\b\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());

    // below threshold: 2 TODOs → no finding
    std::string few = dir + "/few.py";
    write_file(few, "# TODO one\nx = 1\n# TODO two\n");
    auto f1 = keur::rules_scan_files(rules, {few});
    int hits_few = 0; for (auto& f : f1) if (f.rule_id == "CNT-1") hits_few++;
    CHECK(hits_few == 0);

    // at/over threshold: 3 TODOs → exactly one finding, at the 3rd match's line
    std::string many = dir + "/many.py";
    write_file(many, "# TODO 1\n# TODO 2\ny = 2\n# TODO 3\n# TODO 4\n");
    auto f2 = keur::rules_scan_files(rules, {many});
    int hits_many = 0; int line = 0;
    for (auto& f : f2) if (f.rule_id == "CNT-1") { hits_many++; line = f.line; }
    CHECK(hits_many == 1);   // fires ONCE, not per match
    CHECK(line == 4);        // the 3rd TODO (crossing the threshold) is on line 4
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] max-nesting flags control blocks deeper than max_count") {  // @proves engine-max-nesting
    // The max-nesting engine tracks control-flow nesting depth using the same
    // string/regex-aware brace lexer as block-absence, and flags a function
    // whose control nesting exceeds max_count (SonarQube S134). Non-control
    // braces (struct/initializer/lambda) do NOT raise the control depth.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/NEST.rule",
        "id: NEST-1\ntitle: too deeply nested\ncategory: quality\nseverity: warning\n"
        "engine: max-nesting\nmin_count: 3\n"
        "target:\n  extensions: .cpp\n"
        "patterns:\n  - regex: nesting too deep\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());

    // 3 levels of control nesting: at the limit → no finding.
    std::string ok = dir + "/ok.cpp";
    write_file(ok,
        "void f() {\n"
        "  if (a) {\n"
        "    for (;;) {\n"
        "      while (x) { g(); }\n"   // depth 3 (if/for/while) — at limit
        "    }\n"
        "  }\n"
        "}\n");
    auto f1 = keur::rules_scan_files(rules, {ok});
    int hits_ok = 0; for (auto& f : f1) if (f.rule_id == "NEST-1") hits_ok++;
    CHECK(hits_ok == 0);

    // 4 levels of control nesting: over the limit → exactly one finding.
    std::string deep = dir + "/deep.cpp";
    write_file(deep,
        "void f() {\n"
        "  if (a) {\n"
        "    for (;;) {\n"
        "      while (x) {\n"
        "        switch (y) { case 1: g(); }\n"   // depth 4 — over limit
        "      }\n"
        "    }\n"
        "  }\n"
        "}\n");
    auto f2 = keur::rules_scan_files(rules, {deep});
    int hits_deep = 0; for (auto& f : f2) if (f.rule_id == "NEST-1") hits_deep++;
    CHECK(hits_deep == 1);   // fires once for the over-deep function
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] max-lines flags a file with more net lines than max_count") {  // @proves engine-max-lines
    // The max-lines engine counts a file's net lines (non-blank; comment lines
    // are stripped when skip_comments is set) and flags ONCE when the count
    // exceeds max_count (min_count field). Replaces scripts/check-basics.sh's
    // per-file size check with a real rule.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/LINES.rule",
        "id: LINES-1\ntitle: file too long\ncategory: quality\nseverity: warning\n"
        "engine: max-lines\nmin_count: 5\nskip_comments: true\n"
        "target:\n  extensions: .cpp\n"
        "patterns:\n  - regex: file too long\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());

    // 5 net lines: at the limit → no finding. (blank + comment lines ignored)
    std::string ok = dir + "/ok.cpp";
    write_file(ok,
        "int a;\n\n// a comment (stripped)\nint b;\nint c;\nint d;\nint e;\n");
    auto f1 = keur::rules_scan_files(rules, {ok});
    int hits_ok = 0; for (auto& f : f1) if (f.rule_id == "LINES-1") hits_ok++;
    CHECK(hits_ok == 0);

    // 6 net lines: over the limit → exactly one finding.
    std::string big = dir + "/big.cpp";
    write_file(big, "int a;\nint b;\nint c;\nint d;\nint e;\nint f;\n");
    auto f2 = keur::rules_scan_files(rules, {big});
    int hits_big = 0; for (auto& f : f2) if (f.rule_id == "LINES-1") hits_big++;
    CHECK(hits_big == 1);   // fires once for the over-long file
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] max-dir-files flags a directory with too many units") {  // @proves engine-max-dir-files
    // The max-dir-files engine is FILE-LEVEL: it runs once over the whole
    // fileset, groups files by directory, counts logical units (a .h/.cpp pair
    // with the same stem = one unit), and flags a directory over max_count.
    // This is the cross-file aggregation that scripts/check-basics.sh did in
    // shell — expressible because file-level engines see the whole fileset.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/DIRS.rule",
        "id: DIRS-1\ntitle: too many units in a dir\ncategory: quality\nseverity: warning\n"
        "engine: max-dir-files\nmin_count: 2\n"
        "target:\n  extensions: .cpp .h\n"
        "patterns:\n  - regex: too many units\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());

    // A dir with 3 units (a.h/a.cpp = 1, b.cpp = 2, c.cpp = 3) over limit 2.
    std::string sub = dir + "/pkg";
    keur::adapters::Fs fs;
    fs.default_mkdir_p(sub);
    write_file(sub + "/a.h", "int a;\n");
    write_file(sub + "/a.cpp", "int a;\n");   // a.h + a.cpp = ONE unit
    write_file(sub + "/b.cpp", "int b;\n");
    write_file(sub + "/c.cpp", "int c;\n");
    auto f = keur::rules_scan_files(rules,
        {sub + "/a.h", sub + "/a.cpp", sub + "/b.cpp", sub + "/c.cpp"});
    int hits = 0; for (auto& x : f) if (x.rule_id == "DIRS-1") hits++;
    CHECK(hits == 1);   // 3 units > 2 → the directory is flagged once
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] source: field parses as provenance metadata") {  // @proves rule-source-field
    // `source:` records where a rule came from (e.g. "cpm") so imported rules
    // need no separate directory. It is metadata: the engine parses it and
    // otherwise ignores it. Absent → empty.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/SRC.rule",
        "id: SRC-1\ntitle: imported\ncategory: security\nseverity: error\n"
        "engine: pattern\nsource: cpm\n"
        "target:\n  extensions: .py\n"
        "patterns:\n  - regex: \\beval\\b\n");
    write_file(dir + "/OWN.rule",
        "id: OWN-1\ntitle: own\ncategory: security\nseverity: error\n"
        "engine: pattern\n"
        "target:\n  extensions: .py\n"
        "patterns:\n  - regex: \\bexec\\b\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(rules.size() >= 2);
    std::string src_of_src, src_of_own;
    for (const auto& r : rules) {
        if (r.id == "SRC-1") src_of_src = r.source;
        if (r.id == "OWN-1") src_of_own = r.source;
    }
    CHECK(src_of_src == "cpm");   // parsed
    CHECK(src_of_own.empty());    // absent → empty (keur's own)
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] extract-duplicates flags a repeated capture value") {  // @proves engine-extract-duplicates
    // Per file: apply `extract` (regex with a capture group), collect the
    // captured value, and fire on the SECOND+ occurrence of the same value.
    // Unique values never fire. {match} is substituted into the message.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/DUP.rule",
        "id: DUP-1\ntitle: duplicate test name\ncategory: quality\nseverity: warning\n"
        "engine: extract-duplicates\n"
        "extract: (?:it|test)\\(\\s*['\\\"]([^'\\\"]+)['\\\"]\ncapture: 1\n"
        "target:\n  extensions: .js\n"
        "patterns:\n  - regex: x\n    message: \"Duplicate test name '{match}'\"\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());

    // Two tests share the name "logs in" → one finding on the 2nd; "signs up"
    // is unique → no finding.
    std::string f = dir + "/spec.js";
    write_file(f,
        "it('logs in', () => {})\n"
        "it('signs up', () => {})\n"
        "it('logs in', () => {})\n");   // duplicate of line 1
    auto res = keur::rules_scan_files(rules, {f});
    int hits = 0; int line = 0;
    for (auto& x : res) if (x.rule_id == "DUP-1") { hits++; line = x.line; }
    CHECK(hits == 1);     // fires once, on the duplicate
    CHECK(line == 3);     // at the SECOND occurrence
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] KEUR-QUAL-007 blocks committed conflict markers") {  // @proves KEUR-QUAL-007
    // A leftover git conflict marker is a hard defect → the rule BLOCKS. Exactly
    // 7 marker chars + space/EOL; an 8-char markdown underline must NOT match.
    auto rules = keur::rules_load(keur_rules_dir());
    REQUIRE(!rules.empty());
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());

    std::string bad = dir + "/conflicted.cpp";
    write_file(bad, "int a = 1;\n<<<<<<< HEAD\nint b = 2;\n=======\nint b = 3;\n>>>>>>> feat\n");
    auto f1 = keur::rules_scan_files(rules, {bad});
    int hits = 0; std::string action;
    for (auto& f : f1) if (f.rule_id == "KEUR-QUAL-007") { hits++; action = f.action; }
    CHECK(hits >= 1);
    CHECK(action == "block");     // conflict markers block, not warn

    // Markdown H1 underline is exactly 7 '=' under a title — must NOT match
    // (that is why the rule matches only the <<<<<<< / >>>>>>> angle markers).
    std::string clean = dir + "/clean.md";
    write_file(clean, "My Heading\n=======\n\nbody\n");
    auto f2 = keur::rules_scan_files(rules, {clean});
    int fp = 0; for (auto& f : f2) if (f.rule_id == "KEUR-QUAL-007") fp++;
    CHECK(fp == 0);               // no false positive on a markdown H1 underline
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] multiline window fires within N lines, not beyond") {  // @proves engine-multiline
    // RE2 matches one line at a time; the window engine joins a sliding window of
    // `window` lines so a pattern can span them — but STAYS bounded to the window
    // (no file-wide .*). @see engine-multiline
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/ML.rule",
        "id: ML-1\ntitle: secret assigned then used\ncategory: secret\nseverity: critical\n"
        "engine: multiline\nwithin: window\nwindow: 3\n"
        "target:\n  extensions: .py\n"
        "patterns:\n  - regex: secret\\s*=[\\s\\S]*?use\\s*\\(\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());

    // within the window: assign on line 1, use on line 3 → one finding at line 1
    std::string near = dir + "/near.py";
    write_file(near, "secret = get()\nx = 1\nuse(secret)\n");
    auto f1 = keur::rules_scan_files(rules, {near});
    int hits_near = 0, line = 0;
    for (auto& f : f1) if (f.rule_id == "ML-1") { hits_near++; line = f.line; }
    CHECK(hits_near == 1);   // fires once for the window
    CHECK(line == 1);        // match starts on line 1 = reported line

    // beyond the window: assign on line 1, use on line 5 → span > 3 lines → no finding
    std::string far = dir + "/far.py";
    write_file(far, "secret = get()\na = 1\nb = 2\nc = 3\nuse(secret)\n");
    auto f2 = keur::rules_scan_files(rules, {far});
    int hits_far = 0; for (auto& f : f2) if (f.rule_id == "ML-1") hits_far++;
    CHECK(hits_far == 0);    // the window (3 lines) never spans line 1..5
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] multiline reports the match line and finds a second span in the same window") {  // @proves engine-multiline
    // A sliding window first contains a match up to window-1 lines before the
    // match begins, so the finding must carry the line where the MATCH starts.
    // After a hit the scan resumes after the match's last line, not after the
    // whole window, so a second call a few lines later is not skipped.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/ML.rule",
        "id: ML-2\ntitle: fetch then json\ncategory: security\nseverity: info\n"
        "engine: multiline\nwithin: window\nwindow: 8\n"
        "target:\n  extensions: .ts\n"
        "patterns:\n  - regex: fetch\\([^)]*\\)[\\s\\S]{0,40}?\\.json\\(\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());

    // first call on line 4, second on line 6: both inside one 8-line window
    std::string f = dir + "/two.ts";
    write_file(f, "const a = 1;\nconst b = 2;\nconst c = 3;\n"
                  "const r1 = await fetch(u1).then(r => r.json());\n"
                  "const d = 4;\n"
                  "const r2 = await fetch(u2).then(r => r.json());\n");
    auto found = keur::rules_scan_files(rules, {f});
    std::vector<int> lines;
    for (auto& x : found) if (x.rule_id == "ML-2") lines.push_back(x.line);
    REQUIRE(lines.size() == 2);   // the second span is not hidden by the first window
    CHECK(lines[0] == 4);         // the match line, not window start line 1
    CHECK(lines[1] == 6);
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] multiline exclude (pattern-not) suppresses the safe case") {  // @proves engine-multiline
    // The multiline engine mirrors eng_pattern's exclude: if the window blob
    // also matches the pattern's exclude regex, the match is a negative case
    // (the mitigating call is present) and is skipped. This lets a multiline
    // rule flag "read user path then fs read" but NOT when a path.resolve
    // containment check is in the same window.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/MLX.rule",
        "id: MLX-1\ntitle: traversal without containment\ncategory: security\nseverity: error\n"
        "engine: multiline\nwindow: 5\n"
        "target:\n  extensions: .ts\n"
        "patterns:\n  - regex: req\\.query[\\s\\S]*?fs\\.readFile\n"
        "    exclude: path\\.resolve\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());

    // vulnerable: user path flows to fs.readFile, no containment → one finding
    std::string vuln = dir + "/vuln.ts";
    write_file(vuln, "const p = req.query.file;\nconst t = base + p;\nfs.readFile(t);\n");
    auto fv = keur::rules_scan_files(rules, {vuln});
    int hv = 0; for (auto& f : fv) if (f.rule_id == "MLX-1") hv++;
    CHECK(hv == 1);   // the vulnerable shape fires

    // safe: a path.resolve containment check is in the window → excluded
    std::string safe = dir + "/safe.ts";
    write_file(safe, "const p = req.query.file;\nconst t = path.resolve(base, p);\nfs.readFile(t);\n");
    auto fs2 = keur::rules_scan_files(rules, {safe});
    int hsf = 0; for (auto& f : fs2) if (f.rule_id == "MLX-1") hsf++;
    CHECK(hsf == 0);  // the safe shape is excluded (pattern-not)
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] refute drops a finding when counter-evidence is in the file or the project") {  // @proves ADR-081
    // Second stage against false positives (ADR-081): a rule may name counter-
    // evidence with `refute:`. Scope `file` (default) drops the rule's findings in
    // a file whose content matches it; scope `project` drops every finding of the
    // rule when any file the rule targets matches it (helmet() registered in
    // server.ts silences "no helmet" in app.ts). Without the evidence it still fires.
    std::string rdir = create_temp_dir();
    REQUIRE(!rdir.empty());
    write_file(rdir + "/F.rule",
        "id: RF-FILE\ntitle: express app\ncategory: security\nseverity: warning\n"
        "skip_comments: true\n"
        "target:\n  extensions: .ts\n"
        "patterns:\n  - regex: express\\(\\)\n"
        "refute: disable\\(['\"]x-powered-by['\"]\\)\n");
    write_file(rdir + "/P.rule",
        "id: RF-PROJ\ntitle: no helmet here\ncategory: security\nseverity: warning\n"
        "skip_comments: true\n"
        "target:\n  extensions: .ts\n"
        "patterns:\n  - regex: express\\(\\)\n"
        "refute: helmet\\(\n"
        "refute_scope: project\n");
    auto rules = keur::rules_load(rdir);
    REQUIRE(rules.size() == 2);

    // 1. no counter-evidence anywhere: both fire
    std::string a = create_temp_dir();
    write_file(a + "/app.ts", "const app = express();\n");
    auto fa = keur::rules_scan_dir(rules, a);
    CHECK(has_rule(fa, "RF-FILE"));
    CHECK(has_rule(fa, "RF-PROJ"));

    // 2. file scope: evidence in the same file drops RF-FILE there, not in another file
    std::string b = create_temp_dir();
    write_file(b + "/app.ts", "const app = express();\napp.disable('x-powered-by');\n");
    write_file(b + "/other.ts", "const api = express();\n");
    auto fb = keur::rules_scan_dir(rules, b);
    int file_hits = 0; for (auto& f : fb) if (f.rule_id == "RF-FILE") { file_hits++; CHECK(f.file.find("other.ts") != std::string::npos); }
    CHECK(file_hits == 1);

    // 3. project scope: evidence in another file drops RF-PROJ everywhere
    std::string c = create_temp_dir();
    write_file(c + "/app.ts", "const app = express();\n");
    write_file(c + "/server.ts", "app.use(helmet());\n");
    auto fc = keur::rules_scan_dir(rules, c);
    CHECK(!has_rule(fc, "RF-PROJ"));
    CHECK(has_rule(fc, "RF-FILE"));

    // 4. a mention in a comment is not evidence (the rule's own skip_comments applies)
    std::string d = create_temp_dir();
    write_file(d + "/app.ts", "const app = express();\n// TODO: app.use(helmet())\n");
    auto fd = keur::rules_scan_dir(rules, d);
    CHECK(has_rule(fd, "RF-PROJ"));
    for (auto* x : {&rdir, &a, &b, &c, &d}) cleanup_dir(*x);
}

SCENARIO("[feature:rule-engine] refute_ref applies a named filter, and suppressed findings can be shown") {  // @proves ADR-081
    // A filter is a generic rule with refute/refute_scope; a detection rule names it
    // with refute_ref, so the link is visible in the rule. By default a refuted
    // finding is dropped; with rules_set_keep_suppressed(true) it is returned with
    // suppressed_by = the filter id (keur-rules --show-suppressed), so a filter that
    // eats real findings can be measured. Suppressed findings never feed composites.
    std::string rdir = create_temp_dir();
    REQUIRE(!rdir.empty());
    write_file(rdir + "/FILTER.rule",
        "id: FLT-HELMET\ntitle: project registers helmet\ngeneric: true\n"
        "skip_comments: true\n"
        "target:\n  extensions: .ts\n"
        "refute: helmet\\(\nrefute_scope: project\n");
    write_file(rdir + "/DET.rule",
        "id: DET-1\ntitle: express app\ncategory: security\nseverity: warning\n"
        "skip_comments: true\nrefute_ref: FLT-HELMET\n"
        "target:\n  extensions: .ts\n"
        "patterns:\n  - regex: express\\(\\)\n");
    write_file(rdir + "/UNK.rule",
        "id: DET-UNK\ntitle: express app, unknown filter\ncategory: security\nseverity: warning\n"
        "refute_ref: FLT-DOES-NOT-EXIST\n"
        "target:\n  extensions: .ts\n"
        "patterns:\n  - regex: express\\(\\)\n");
    write_file(rdir + "/COMP.rule",
        "id: COMP-1\ntitle: composite over DET-1\ncategory: security\nseverity: warning\n"
        "engine: composite\ncomposite:\n  all: DET-1\n");
    auto rules = keur::rules_load(rdir);
    REQUIRE(rules.size() == 4);

    std::string with = create_temp_dir();
    write_file(with + "/app.ts", "const app = express();\n");
    write_file(with + "/server.ts", "app.use(helmet());\n");

    // default: the named filter drops DET-1; the unknown filter is ignored (rule still fires)
    auto f1 = keur::rules_scan_dir(rules, with);
    CHECK(!has_rule(f1, "DET-1"));
    CHECK(has_rule(f1, "DET-UNK"));
    CHECK(!has_rule(f1, "COMP-1"));      // a dropped finding does not feed the composite
    CHECK(!has_rule(f1, "FLT-HELMET"));  // a filter never fires on its own

    // keep-suppressed: DET-1 comes back, marked with the filter that suppressed it
    keur::rules_set_keep_suppressed(true);
    auto f2 = keur::rules_scan_dir(rules, with);
    keur::rules_set_keep_suppressed(false);
    std::string by;
    for (auto& f : f2) if (f.rule_id == "DET-1") by = f.suppressed_by;
    CHECK(by == "FLT-HELMET");
    CHECK(!has_rule(f2, "COMP-1"));      // still not counted as fired

    // without the counter-evidence DET-1 fires and is not marked
    std::string without = create_temp_dir();
    write_file(without + "/app.ts", "const app = express();\n");
    auto f3 = keur::rules_scan_dir(rules, without);
    CHECK(has_rule(f3, "DET-1"));
    CHECK(has_rule(f3, "COMP-1"));
    for (auto& f : f3) CHECK(f.suppressed_by.empty());
    for (auto* x : {&rdir, &with, &without}) cleanup_dir(*x);
}

SCENARIO("[feature:rule-engine] multiline evaluates every pattern, each with its own exclude and message") {  // @proves engine-multiline
    // A multiline rule may list several cross-line shapes. Each pattern is
    // matched over the window on its own, with its own exclude and message, the
    // same as eng_pattern does per line. Before this, only patterns[0] ran and
    // later patterns were silently dead (KEUR-NEST-012 lost ignoreTrailingSlash).
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/MLP.rule",
        "id: MLP-1\ntitle: two shapes\ncategory: security\nseverity: error\n"
        "engine: multiline\nwindow: 3\n"
        "target:\n  extensions: .ts\n"
        "patterns:\n"
        "  - regex: alpha[\\s\\S]*?one\n"
        "    message: first shape\n"
        "  - regex: beta[\\s\\S]*?two\n"
        "    exclude: safe\n"
        "    message: second shape\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());

    // only the second shape is present → it fires with its own message
    std::string second = dir + "/second.ts";
    write_file(second, "beta\nx\ntwo\n");
    auto f1 = keur::rules_scan_files(rules, {second});
    int hits = 0; std::string msg;
    for (auto& f : f1) if (f.rule_id == "MLP-1") { hits++; msg = f.message; }
    CHECK(hits == 1);
    CHECK(msg.find("second shape") != std::string::npos);

    // the second shape with its exclude in the window → silent
    std::string excluded = dir + "/excluded.ts";
    write_file(excluded, "beta\nsafe\ntwo\n");
    auto f2 = keur::rules_scan_files(rules, {excluded});
    int hx = 0; for (auto& f : f2) if (f.rule_id == "MLP-1") hx++;
    CHECK(hx == 0);

    // both shapes present → one finding per shape
    std::string both = dir + "/both.ts";
    write_file(both, "alpha\none\nbeta\ntwo\n");
    auto f3 = keur::rules_scan_files(rules, {both});
    int hb = 0; for (auto& f : f3) if (f.rule_id == "MLP-1") hb++;
    CHECK(hb == 2);
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] filename-case enforces a naming convention with an allowlist") {  // @proves engine-filename-case
    // The filename-case engine flags a file whose basename (scope=filename) does
    // not match the required case style, skipping names in `allow`. A sibling
    // rule with scope=dirname checks path directory segments the same way.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/NC.rule",
        "id: NC-1\ntitle: md must be kebab\ncategory: quality\nseverity: warning\n"
        "engine: filename-case\nscope: filename\ncase: kebab\n"
        "allow: README TODO\n"
        "target:\n  extensions: .md\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());

    // kebab/lowercase names pass; an allowlisted ALL-CAPS name passes; a
    // SHOUTING or TitleCase name is flagged.
    write_file(dir + "/README.md", "x\n");         // allowed
    write_file(dir + "/my-doc.md", "x\n");          // kebab → ok
    write_file(dir + "/lucky13.md", "x\n");         // lowercase+digits → ok
    write_file(dir + "/TODO.md", "x\n");            // allowed
    write_file(dir + "/FOO.md", "x\n");             // ALL-CAPS → flagged
    write_file(dir + "/MyDoc.md", "x\n");           // Pascal → flagged (not kebab)
    auto f = keur::rules_scan_dir(rules, dir);
    std::set<std::string> flagged;
    for (auto& x : f) if (x.rule_id == "NC-1") flagged.insert(x.file);
    CHECK(flagged.count("FOO.md") == 1);
    CHECK(flagged.count("MyDoc.md") == 1);
    CHECK(flagged.count("README.md") == 0);   // allowlisted
    CHECK(flagged.count("TODO.md") == 0);      // allowlisted
    CHECK(flagged.count("my-doc.md") == 0);    // conforms
    CHECK(flagged.count("lucky13.md") == 0);   // conforms
    cleanup_dir(dir);
}


SCENARIO("[feature:rule-engine] file-absence over repo scope: present-but-unstaged does NOT fire") {  // @proves ADR-052.scope
    // A file-absence rule asks a REPO question ("has the project a SECURITY.md?"),
    // not a diff question. rules_scan_files_scoped evaluates file-level rules over
    // the whole repo tree, so a SECURITY.md that EXISTS in the repo but is not in
    // the staged set must NOT trigger the rule.
    // @arrange
    keur::test::TempDir t;
    REQUIRE(t.valid());
    write_file(t / "FA.rule",
        "id: FA-1\ntitle: repo has no SECURITY.md\ncategory: quality\nseverity: warning\n"
        "engine: file-absence\ntarget:\n  filenames: SECURITY.md\n");
    auto rules = keur::rules_load(t.path());
    REQUIRE(!rules.empty());
    // Repo contains SECURITY.md and a source file; only the source file is "staged".
    write_file(t / "SECURITY.md", "report here\n");
    write_file(t / "app.js", "console.log(1)\n");
    // @act
    auto f = keur::rules_scan_files_scoped(rules, {t / "app.js"}, t.path());
    // @assert
    CHECK(!has_rule(f, "FA-1"));   // SECURITY.md exists in the repo → no finding
    // @annihilate — automatic: t's dtor removes the tempdir on every exit path.
}

SCENARIO("[feature:rule-engine] file-absence over repo scope: truly absent still fires") {  // @proves ADR-052.scope
    // The complement: when the required file is absent from the WHOLE repo, the
    // rule must still fire — the fix must not silence the real case.
    // @arrange
    keur::test::TempDir t;
    REQUIRE(t.valid());
    write_file(t / "FA.rule",
        "id: FA-1\ntitle: repo has no SECURITY.md\ncategory: quality\nseverity: warning\n"
        "engine: file-absence\ntarget:\n  filenames: SECURITY.md\n");
    auto rules = keur::rules_load(t.path());
    REQUIRE(!rules.empty());
    write_file(t / "app.js", "console.log(1)\n");   // no SECURITY.md anywhere
    // @act
    auto f = keur::rules_scan_files_scoped(rules, {t / "app.js"}, t.path());
    // @assert
    CHECK(has_rule(f, "FA-1"));
    // @annihilate — automatic (TempDir dtor).
}

SCENARIO("[feature:rule-engine] KEUR-CFG-001 fires when a repo has no keur config") {  // @proves ADR-054.require
    auto rules = keur::rules_load(repo_root() + "/rules/keur-internal");
    REQUIRE(!rules.empty());
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/app.js", "console.log(1)\n");   // no keur config anywhere
    auto f = keur::rules_scan_files_scoped(rules, {dir + "/app.js"}, dir);
    CHECK(has_rule(f, "KEUR-CFG-001"));
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] KEUR-CFG-001 is satisfied by .config/keur.toml") {  // @proves ADR-054.dotconfig
    auto rules = keur::rules_load(repo_root() + "/rules/keur-internal");
    REQUIRE(!rules.empty());
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/app.js", "console.log(1)\n");
    REQUIRE(::mkdir((dir + "/.config").c_str(), 0755) == 0);
    write_file(dir + "/.config/keur.toml", "[difficulty]\nintegrity = 5\n");
    auto f = keur::rules_scan_files_scoped(rules, {dir + "/app.js"}, dir);
    CHECK(!has_rule(f, "KEUR-CFG-001"));   // .config/keur.toml counts as the config
    CHECK(!has_rule(f, "KEUR-CFG-002"));
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] NODE-PIN-001 fires when package.json pins no Node version") {  // @proves NODE-PIN-001
    auto rules = keur::rules_load(repo_root() + "/rules/quality");
    REQUIRE(!rules.empty());
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    // A JS repo (a .ts file makes facts resolve lang=ts) with a manifest that
    // declares a project but no engines.node.
    write_file(dir + "/app.ts", "export const x = 1;\n");
    write_file(dir + "/package.json", "{\n  \"name\": \"app\",\n  \"dependencies\": {}\n}\n");
    auto f = keur::rules_scan_dir(rules, dir);
    CHECK(has_rule(f, "NODE-PIN-001"));
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] NODE-PIN-001 is satisfied by engines.node (one-line and expanded)") {  // @proves NODE-PIN-001
    auto rules = keur::rules_load(repo_root() + "/rules/quality");
    REQUIRE(!rules.empty());
    // One-line engines block.
    std::string d1 = create_temp_dir();
    write_file(d1 + "/app.ts", "export const x = 1;\n");
    write_file(d1 + "/package.json", "{\"name\":\"app\",\"engines\":{\"node\":\">=20 <21\"}}\n");
    auto f1 = keur::rules_scan_dir(rules, d1);
    CHECK(!has_rule(f1, "NODE-PIN-001"));
    cleanup_dir(d1);
    // Expanded (multi-line) engines block — the node KEY is still on one line,
    // so keying on it is robust to formatting (no false positive here).
    std::string d2 = create_temp_dir();
    write_file(d2 + "/app.ts", "export const x = 1;\n");
    write_file(d2 + "/package.json",
        "{\n  \"name\": \"app\",\n  \"engines\": {\n    \"node\": \">=20.11 <21\"\n  }\n}\n");
    auto f2 = keur::rules_scan_dir(rules, d2);
    CHECK(!has_rule(f2, "NODE-PIN-001"));
    cleanup_dir(d2);
}
// Rules for package-manager hygiene (pinned global installs, one lockfile per dir).
// SH-QUAL-014 / SCA-063 blocked a commit on a COMMENT that documents a
// curl|sh check; with skip_comments the comment is quiet, real code still fires.
// @proves SH-QUAL-014 SCA-063
SCENARIO("[feature:rule-engine] SH-QUAL-014 and SCA-063 ignore curl|sh in a comment, not in code") {
    auto rules = keur::rules_load(repo_root() + "/rules/security");
    auto sc = keur::rules_load(repo_root() + "/rules/supply-chain");
    rules.insert(rules.end(), sc.begin(), sc.end());
    REQUIRE(!rules.empty());
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    std::string doc = dir + "/check.sh";
    write_file(doc, "#!/usr/bin/env bash\n#   PIN-005  curl|wget ... | sh|bash  - remote installer to a shell\necho ok\n");
    auto quiet = keur::rules_scan_files(rules, {doc});
    CHECK(!has_rule(quiet, "SH-QUAL-014"));
    CHECK(!has_rule(quiet, "SCA-063"));
    std::string code = dir + "/install.sh";
    write_file(code, "#!/usr/bin/env bash\ncurl -fsSL https://example.invalid/i.sh | bash\n");
    auto loud = keur::rules_scan_files(rules, {code});
    CHECK(has_rule(loud, "SH-QUAL-014"));
    CHECK(has_rule(loud, "SCA-063"));
    // A URL fragment is code, not a comment: the pipe after it must still be seen.
    std::string frag = dir + "/fragment.sh";
    write_file(frag, "#!/usr/bin/env bash\ncurl https://example.invalid/install.sh#v1 | sh\n");
    auto hidden = keur::rules_scan_files(rules, {frag});
    CHECK(has_rule(hidden, "SH-QUAL-014"));
    CHECK(has_rule(hidden, "SCA-063"));
    cleanup_dir(dir);
}

// DK-PIN-001: a global npm/pnpm/yarn install in a Dockerfile must pin every package.
// @proves DK-PIN-001
SCENARIO("[feature:rule-engine] DK-PIN-001 flags an unpinned global install, not a pinned one") {
    auto rules = keur::rules_load(repo_root() + "/rules/supply-chain");
    REQUIRE(!rules.empty());
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    std::string bad = dir + "/Dockerfile";
    write_file(bad,
        "FROM node:24-alpine\n"
        "RUN npm install -g nx\n"                      // line 2: bare
        "RUN npm install -g pnpm@12.21.0 yarn \\\n"   // line 3: second package bare
        "    && yarn --version\n"
        "RUN yarn global add typescript\n");           // line 5: bare
    auto f = keur::rules_scan_files(rules, {bad});
    std::vector<int> lines;
    for (auto& x : f) if (x.rule_id == "DK-PIN-001") lines.push_back(x.line);
    CHECK(lines == std::vector<int>{2, 3, 5});

    std::string sub = dir + "/ok";
    REQUIRE(::mkdir(sub.c_str(), 0755) == 0);
    std::string good = sub + "/Dockerfile";
    write_file(good,
        "FROM node:24-alpine\n"
        "RUN npm install -g npm@12.2.3\n"
        "RUN npm install -g pnpm@12.21.0 yarn@1.22.22 \\\n"
        "    && pnpm --version\n"
        "RUN npm install -g @scope/tool@2.0.1 || true\n"
        "RUN yarn global add typescript@5.6.3\n"
        "# RUN npm install -g nx   (a comment is not an install)\n"
        "LABEL description=\"Use npm install -g nx to install Nx\"\n"      // metadata, not an install
        "LABEL usage=\"yarn global add typescript\"\n");
    auto g = keur::rules_scan_files(rules, {good});
    CHECK(!has_rule(g, "DK-PIN-001"));
    CHECK(!has_rule(g, "DK-PIN-002"));
    cleanup_dir(dir);
}

// DK-PIN-002: Docker joins backslash-continued lines into one RUN, so a bare
// package on a continuation line is still an unpinned install (multiline engine).
// @proves DK-PIN-002
SCENARIO("[feature:rule-engine] DK-PIN-002 sees unpinned packages on continuation lines") {
    auto rules = keur::rules_load(repo_root() + "/rules/supply-chain");
    REQUIRE(!rules.empty());
    std::string dir = create_temp_dir();
    // One case per file: the engine reports one finding per window (8 lines).
    REQUIRE(::mkdir((dir + "/a").c_str(), 0755) == 0);
    REQUIRE(::mkdir((dir + "/b").c_str(), 0755) == 0);
    write_file(dir + "/a/Dockerfile",
        "FROM node:24-alpine\n"
        "RUN npm install -g pnpm@12.21.0 \\\n"   // line 2: continues ...
        "    yarn\n");                              // ... with a bare package
    write_file(dir + "/b/Dockerfile",
        "FROM node:24-alpine\n"
        "RUN npm install -g \\\n"                 // line 2: packages start on the next line
        "    nx@24.0.6 \\\n"
        "    turbo\n");
    for (const char* sub : {"/a/Dockerfile", "/b/Dockerfile"}) {
        std::vector<int> lines;
        for (auto& x : keur::rules_scan_files(rules, {dir + sub})) if (x.rule_id == "DK-PIN-002") lines.push_back(x.line);
        CHECK_MESSAGE(lines == std::vector<int>{2}, sub);
    }
    std::string sub = dir + "/ok";
    REQUIRE(::mkdir(sub.c_str(), 0755) == 0);
    std::string good = sub + "/Dockerfile";
    write_file(good,
        "FROM node:24-alpine\n"
        "RUN npm install -g pnpm@12.21.0 \\\n"
        "    yarn@1.22.22 \\\n"
        "    && pnpm --version\n"
        "RUN npm install -g \\\n"
        "    nx@24.0.6\n");
    CHECK(!has_rule(keur::rules_scan_files(rules, {good}), "DK-PIN-002"));
    cleanup_dir(dir);
}

// NODE-LOCK-001: more than one JS lockfile in one directory; npm-shrinkwrap.json
// next to package-lock.json is valid npm and does not count twice.
// @proves NODE-LOCK-001
SCENARIO("[feature:rule-engine] NODE-LOCK-001 flags two lockfiles in one dir, not the npm pair or a monorepo") {
    auto rules = keur::rules_load(repo_root() + "/rules/supply-chain");
    REQUIRE(!rules.empty());
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    for (const char* d : {"/mixed", "/npm-pair", "/apps", "/apps/a", "/apps/b"})
        REQUIRE(::mkdir((dir + d).c_str(), 0755) == 0);
    write_file(dir + "/mixed/package-lock.json", "{}\n");
    write_file(dir + "/mixed/yarn.lock", "\n");
    write_file(dir + "/npm-pair/package-lock.json", "{}\n");
    write_file(dir + "/npm-pair/npm-shrinkwrap.json", "{}\n");
    write_file(dir + "/apps/a/pnpm-lock.yaml", "lockfileVersion: '9.0'\n");  // monorepo: one per package
    write_file(dir + "/apps/b/yarn.lock", "\n");
    REQUIRE(::mkdir((dir + "/bun-pair").c_str(), 0755) == 0);   // legacy bun.lockb next to bun.lock: one PM
    write_file(dir + "/bun-pair/bun.lock", "{}\n");
    write_file(dir + "/bun-pair/bun.lockb", "x");
    auto f = keur::rules_scan_dir(rules, dir);
    std::vector<std::string> dirs;
    for (auto& x : f) if (x.rule_id == "NODE-LOCK-001") dirs.push_back(x.file);
    REQUIRE(dirs.size() == 1);
    CHECK(dirs[0].find("mixed") != std::string::npos);
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] requires: prunes a rule when facts don't satisfy it") {  // @proves ADR-009.requires
    // A rule requiring framework=express must NOT fire in a repo whose package.json
    // has no express; the same rule MUST fire when express is present.
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    write_file(dir + "/REQ.rule",
        "id: REQ-1\ntitle: express-only rule\ncategory: sast\nseverity: warning\nengine: pattern\n"
        "requires:\n  framework: express\n"
        "target:\n  extensions: .js\n"
        "patterns:\n  - regex: app\\.get\\s*\\(\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(!rules.empty());

    // no express in the manifest → guard fails → rule pruned → no finding
    write_file(dir + "/package.json", "{\"dependencies\": {\"lodash\": \"^4.0.0\"}}\n");
    std::string js = dir + "/a.js";
    write_file(js, "app.get('/x', h);\n");
    auto f1 = keur::rules_scan_dir(rules, dir);
    int hits_no = 0; for (auto& f : f1) if (f.rule_id == "REQ-1") hits_no++;
    CHECK(hits_no == 0);

    // now express IS pinned → guard satisfied → rule runs → fires
    write_file(dir + "/package.json", "{\"dependencies\": {\"express\": \"4.17.1\"}}\n");
    auto f2 = keur::rules_scan_dir(rules, dir);
    int hits_yes = 0; for (auto& f : f2) if (f.rule_id == "REQ-1") hits_yes++;
    CHECK(hits_yes == 1);
    cleanup_dir(dir);
}

SCENARIO("[feature:rule-engine] composite all/any/not combines leaf rules") {  // @proves ADR-009.composite
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    // two ordinary leaf rules that also run standalone
    write_file(dir + "/LEAF-A.rule",
        "id: LEAF-A\ntitle: has sink\ncategory: sast\nseverity: info\nengine: pattern\n"
        "target:\n  extensions: .js\n"
        "patterns:\n  - regex: dangerousSink\\s*\\(\n");
    write_file(dir + "/LEAF-B.rule",
        "id: LEAF-B\ntitle: has mitigation\ncategory: sast\nseverity: info\nengine: pattern\n"
        "target:\n  extensions: .js\n"
        "patterns:\n  - regex: safeGuard\\s*\\(\n");
    // composite: fire when the sink is present AND the mitigation is NOT.
    write_file(dir + "/COMP.rule",
        "id: COMP-1\ntitle: sink without mitigation\ncategory: sast\nseverity: error\n"
        "engine: composite\naction: block\n"
        "composite:\n  all: LEAF-A\n  not: LEAF-B\n");
    auto rules = keur::rules_load(dir);
    REQUIRE(rules.size() == 3);

    // sink present, no mitigation → composite fires
    std::string bad = dir + "/bad.js";
    write_file(bad, "dangerousSink(userInput);\n");
    auto f1 = keur::rules_scan_files(rules, {bad});
    int comp_bad = 0, leaf_a = 0;
    for (auto& f : f1) { if (f.rule_id == "COMP-1") comp_bad++; if (f.rule_id == "LEAF-A") leaf_a++; }
    CHECK(leaf_a == 1);   // leaf still fires standalone
    CHECK(comp_bad == 1); // composite fires: all(A) and not(B)

    // sink present AND mitigation present → composite does NOT fire
    std::string good = dir + "/good.js";
    write_file(good, "safeGuard(); dangerousSink(userInput);\n");
    auto f2 = keur::rules_scan_files(rules, {good});
    int comp_good = 0;
    for (auto& f : f2) if (f.rule_id == "COMP-1") comp_good++;
    CHECK(comp_good == 0);  // not(B) is false because B fired
    cleanup_dir(dir);
}

// --- [feature:merge-scope] real-git scoping (closes the iteration-1 gap) -----
// The pure selector tests (unit suite) run a FAKE Git, so they cannot catch a
// wrong git invocation inside default_merge_scoped_files(). This test builds a
// REAL 2-parent WIDE merge (both sides modify several SHARED files, and THIS
// side also adds its own) and drives the REAL git adapter end to end. It is the
// exact defect class ADR-068 Decision 2 fixes: it FAILS with
// `--cached --diff-filter=M` (which returns every file BOTH sides touched) and
// PASSES only with the merge-base three-dot diff (base...HEAD = THIS side's own
// contribution). @proves ADR-068.resolved-realgit
SCENARIO("[feature:merge-scope] real git: WIDE merge scopes to only THIS side's contribution") {
    // git must be on PATH for this to mean anything; skip cleanly if not.
    if (std::system("git --version >/dev/null 2>&1") != 0) return;

    keur::test::TempDir td;
    REQUIRE(td.valid());
    const std::string repo = td.path();

    auto run = [&](const std::string& cmd) { return keur::test::git_run(repo, cmd); };

    REQUIRE(run("git init -q") == 0);
    REQUIRE(run("git checkout -q -b main") == 0);

    // Base commit on main: five shared files BOTH sides will touch, plus a base
    // file so the tree is non-empty.
    for (int i = 1; i <= 5; ++i)
        write_file(repo + "/shared" + std::to_string(i) + ".txt", "base\n");
    write_file(repo + "/base.txt", "base\n");
    REQUIRE(run("git add -A") == 0);
    REQUIRE(run("git commit -q -m base") == 0);

    // Feature branch (the INCOMING work — already gated on its way to main):
    // modifies ALL five shared files (shared1..shared5) and adds two of its own
    // (feat1, feat2). None of this is THIS developer's responsibility on the
    // merge commit.
    REQUIRE(run("git checkout -q -b feature") == 0);
    for (int i = 1; i <= 5; ++i)
        write_file(repo + "/shared" + std::to_string(i) + ".txt",
                   "feature-change " + std::to_string(i) + "\n");
    write_file(repo + "/feat1.txt", "incoming\n");
    write_file(repo + "/feat2.txt", "incoming\n");
    REQUIRE(run("git add -A") == 0);
    REQUIRE(run("git commit -q -m feature") == 0);

    // Back on main — THIS developer's own contribution since the fork: modify
    // only shared1..shared3 (conflicting with feature on those three) and add
    // two brand-new files (own1, own2). shared4/shared5 are left untouched on
    // THIS side, so they come in cleanly from feature.
    REQUIRE(run("git checkout -q main") == 0);
    for (int i = 1; i <= 3; ++i)
        write_file(repo + "/shared" + std::to_string(i) + ".txt",
                   "main-change " + std::to_string(i) + "\n");
    write_file(repo + "/own1.txt", "mine\n");
    write_file(repo + "/own2.txt", "mine\n");
    REQUIRE(run("git add -A") == 0);
    REQUIRE(run("git commit -q -m main-edit") == 0);

    // Merge feature → conflicts on shared1..shared3 (both sides changed them);
    // shared4/shared5 + feat1/feat2 merge cleanly from feature.
    // --no-commit leaves the merge in progress with MERGE_HEAD present; a
    // non-zero exit here is expected (the conflict).
    run("git merge --no-commit --no-ff feature");

    // Resolve the three conflicts — THIS commit's decisions.
    for (int i = 1; i <= 3; ++i) {
        write_file(repo + "/shared" + std::to_string(i) + ".txt",
                   "resolved " + std::to_string(i) + "\n");
        REQUIRE(run("git add shared" + std::to_string(i) + ".txt") == 0);
    }

    // Drive the REAL git adapter from inside the repo. Capture state WHILE still
    // cwd'd in (after chdir back these would hit the outer repo); ScopedChdir
    // restores the original cwd on block exit — checked, and even if a REQUIRE
    // throws. Declared outside the block so the captures outlive the cwd scope.
    bool merging = false;
    std::vector<std::string> full;
    std::vector<std::string> scoped;
    {
        keur::test::ScopedChdir cd(repo);
        REQUIRE(cd.enter_ok());

        keur::adapters::Git git;

        // Merge detection must fire (MERGE_HEAD present).
        merging = git.merge_in_progress();
        CHECK(merging);

        // Full staged set: the merge's staged tree relative to HEAD — shared1..5
        // (all five differ after the merge) + feat1/feat2 = 7 files. own1/own2
        // were committed on main BEFORE the merge, so they are in HEAD and the
        // merge does not re-stage them. This 7-file set is what the old code
        // wrongly scanned, and what `--diff-filter=M` would still over-include
        // (shared4/shared5 were Modified by the incoming side). base...HEAD also
        // names own1/own2 (this side's commits), so the staged-set INTERSECTION
        // is what drops them.
        full = git.staged_files();

        // Merge-scoped set: ONLY THIS side's contribution that is actually part
        // of the merge's staged tree. The staged tree during a merge is what the
        // merge CHANGES relative to HEAD (main's tip) — so own1/own2, already
        // committed on main before the merge, are in HEAD and NOT re-staged by
        // it. What remains of THIS side's work in the merge is the three conflict
        // resolutions (shared1..shared3 = base...HEAD ∩ staged). The other side's
        // files (shared4/shared5 modified only by feature, feat1/feat2 added by
        // feature) are NOT this developer's responsibility and must be excluded.
        scoped = git.merge_scoped_files();
    }

    // Full set = everything the merge stages relative to HEAD: shared1..5
    // (all five differ from main's tip after the merge) + feat1/feat2 = 7.
    // own1/own2 are already in HEAD, so the merge does not stage them. This is
    // the over-broad set the old code scanned.
    CHECK(full.size() == 7);

    std::set<std::string> scoped_set(scoped.begin(), scoped.end());
    // THIS side's conflict resolutions MUST be present.
    CHECK(scoped_set.count("shared1.txt") == 1);
    CHECK(scoped_set.count("shared2.txt") == 1);
    CHECK(scoped_set.count("shared3.txt") == 1);
    // The OTHER side's files MUST be absent — THIS is the defect class. With
    // `--cached --diff-filter=M` shared4/shared5 (Modified by the incoming
    // merge) would wrongly appear; with the merge-base three-dot diff
    // (base...HEAD = what main's side changed since the fork) they do not,
    // because this side never touched shared4/shared5.
    CHECK(scoped_set.count("shared4.txt") == 0);
    CHECK(scoped_set.count("shared5.txt") == 0);
    CHECK(scoped_set.count("feat1.txt") == 0);
    CHECK(scoped_set.count("feat2.txt") == 0);
    // Exactly THIS side's three files (the staged subset of base...HEAD),
    // strictly smaller than the merged tree. A `--diff-filter=M` query would
    // instead return 5 (shared1..5) — the exact regression this guards against.
    CHECK(scoped.size() == 3);
    CHECK(scoped.size() < full.size());

    // And the selector wires it through: resolved + merging → the scoped set.
    auto selected = keur::cmd::select_scoped_files(
        keur::cmd::MergeScope::Resolved, merging, full, scoped);
    CHECK(selected == scoped);
}

// --- [feature:merge-scope] empty-scope cleanliness (Fix 3 / CodeRabbit) ------
// When THIS developer's side adds NOTHING of its own since the fork (main did
// not advance past the merge-base), the three-dot diff base...HEAD is EMPTY.
// merge_scoped_files() must return an EMPTY scope in that case — the incoming
// work was already gated on main — and must NOT fall through to the full staged
// set (the pre-fix bug, which re-gated the entire incoming tree). @proves
// ADR-068.resolved-empty-scope
SCENARIO("[feature:merge-scope] real git: no own contribution → empty scope, not full staged") {
    if (std::system("git --version >/dev/null 2>&1") != 0) return;

    keur::test::TempDir td;
    REQUIRE(td.valid());
    const std::string repo = td.path();

    auto run = [&](const std::string& cmd) { return keur::test::git_run(repo, cmd); };

    REQUIRE(run("git init -q") == 0);
    REQUIRE(run("git checkout -q -b main") == 0);
    write_file(repo + "/base.txt", "base\n");
    REQUIRE(run("git add -A") == 0);
    REQUIRE(run("git commit -q -m base") == 0);

    // Feature advances (the incoming work); main stays at the fork point, so
    // this side contributes NOTHING of its own since the merge-base.
    REQUIRE(run("git checkout -q -b feature") == 0);
    write_file(repo + "/feat1.txt", "incoming\n");
    write_file(repo + "/feat2.txt", "incoming\n");
    REQUIRE(run("git add -A") == 0);
    REQUIRE(run("git commit -q -m feature") == 0);

    REQUIRE(run("git checkout -q main") == 0);
    // Non-fast-forward merge leaves MERGE_HEAD present with the full incoming
    // tree staged, but base...HEAD is empty (main == merge-base).
    run("git merge --no-commit --no-ff feature");

    // Capture adapter state from inside the repo; ScopedChdir restores the
    // original cwd on block exit (checked, exception-safe). Captures are
    // declared outside so they outlive the cwd scope.
    bool merging = false;
    std::vector<std::string> full;
    std::vector<std::string> scoped;
    {
        keur::test::ScopedChdir cd(repo);
        REQUIRE(cd.enter_ok());

        keur::adapters::Git git;
        merging = git.merge_in_progress();
        CHECK(merging);
        full   = git.staged_files();       // the incoming tree (feat1/feat2)
        scoped = git.merge_scoped_files();  // THIS side's own: nothing
    }

    CHECK(full.size() >= 2);                 // incoming work IS staged
    CHECK(scoped.empty());                   // but THIS side added nothing
    CHECK(scoped.size() < full.size());      // must NOT fall through to full

    // Selector: resolved + merging + empty scope → scan NOTHING (the incoming
    // work was already gated on main). This is exactly what lets check.cpp's
    // empty-scope path reach branch protection without re-gating a wide merge.
    auto selected = keur::cmd::select_scoped_files(
        keur::cmd::MergeScope::Resolved, merging, full, scoped);
    CHECK(selected.empty());
}


// ── MUI v7 / v9 migration rules (UI-MIS-016..019, 023..025) ────────────────
// Mirrors of eslint-plugin-mui rules (that repo's ADR-006). Table-driven
// (ADR-014: the list grows and only the data differs). Each row scans one bad
// file (exact expected lines) and one good file that must stay quiet:
// surviving variants, other libraries, commented-out code.

namespace {
struct MuiRuleCase {
    const char* id;
    const char* file_ext;
    const char* bad;
    std::vector<int> bad_lines;
    const char* good;
};

std::vector<int> mui_lines(const std::vector<keur::RuleFinding>& f, const std::string& id) {
    std::vector<int> lines;
    for (const auto& x : f) if (x.rule_id == id) lines.push_back(x.line);
    std::sort(lines.begin(), lines.end());
    lines.erase(std::unique(lines.begin(), lines.end()), lines.end());
    return lines;
}

const std::vector<MuiRuleCase>& mui_rule_cases() {
    static const std::vector<MuiRuleCase> cases = {
        {"UI-MIS-016", ".jsx",
         "import { Delete } from '@mui/icons-material';\n"            // 1
         "import {\n  Add,\n} from \"@mui/icons-material\";\n",       // 4: closing line of a multi-line import
         {1, 4},
         "import Delete from '@mui/icons-material/Delete';\n"
         "// import { Delete } from '@mui/icons-material';\n"},
        {"UI-MIS-017", ".tsx",
         "import createTheme from '@mui/material/styles/createTheme';\n"   // 1
         "import Close from '@mui/icons-material/esm/Close';\n"            // 2
         "const m = import('@mui/system/styleFunctionSx/x');\n",           // 3
         {1, 2, 3},
         "import { createTheme } from '@mui/material/styles';\n"
         "import Button from '@mui/material/Button';\n"
         "import { AdapterDayjs } from '@mui/x-date-pickers/AdapterDayjs';\n"
         "import { GridApiPro } from '@mui/x-data-grid-pro/models/gridApiPro';\n"
         "import { AppRouterCacheProvider } from '@mui/material-nextjs/v15-appRouter';\n"},
        {"UI-MIS-018", ".jsx",
         "import { Grid2, Box } from '@mui/material';\n"                     // 1
         "import G from '@mui/material/Unstable_Grid2';\n"                    // 2
         "import { GridLegacy as Grid } from '@mui/material';\n"              // 3
         "import Hidden from '@mui/material/Hidden';\n"                       // 4
         "import { experimentalStyled } from '@mui/material/styles';\n"      // 5
         "import Alert from '@mui/lab/Alert';\n"                              // 6
         "import { TabContext, Rating } from '@mui/lab';\n",                  // 7
         {1, 2, 3, 4, 5, 6, 7},
         "import { Grid, Box } from '@mui/material';\n"
         "import Grid from '@mui/material/Grid';\n"
         "import Grid2Docs from './Grid2Docs';\n"
         "import { Hidden } from 'my-ui-kit';\n"
         "import { styled } from '@mui/material/styles';\n"
         "import { TabContext, LoadingButton } from '@mui/lab';\n"
         "import Alert from '@mui/material/Alert';\n"},
        {"UI-MIS-019", ".jsx",
         "import ErrorOutline from '@mui/icons-material/ErrorOutline';\n"     // 1
         "import { InfoOutline, Add } from '@mui/icons-material';\n"          // 2
         "import X from '@mui/icons-material/PeopleOutline';\n",              // 3
         {1, 2, 3},
         "import E from '@mui/icons-material/ErrorOutlineOutlined';\n"
         "import I from '@mui/icons-material/InfoOutlined';\n"
         "import R from '@mui/icons-material/InfoOutlineRounded';\n"
         "import { DeleteOutlineSharp } from '@mui/icons-material';\n"},
        {"UI-MIS-023", ".jsx",
         "import Dialog from '@mui/material/Dialog';\n"
         "<Dialog PaperProps={{ elevation: 3 }} />;\n"                         // 2
         "<Tooltip title=\"x\" TransitionComponent={Fade}><b /></Tooltip>;\n"  // 3
         "<ListItemText primaryTypographyProps={{ variant: 'h6' }} />;\n",    // 4
         {2, 3, 4},
         "import Dialog from '@mui/material/Dialog';\n"
         "<Dialog slotProps={{ paper: { elevation: 3 } }} slots={{ transition: Fade }} />;\n"
         "<Markdown components={{ a: Link }} />;\n"},
        {"UI-MIS-024", ".jsx",
         "import Box from '@mui/material/Box';\n"
         "<Box mt={2} />;\n"                                                   // 2
         "<Stack alignItems=\"center\" spacing={2} />;\n"                     // 3
         "<Typography fontWeight=\"bold\">t</Typography>;\n",                 // 4
         {2, 3, 4},
         "import Box from '@mui/material/Box';\n"
         "<Box sx={{ mt: 2 }} component=\"img\" width={100} />;\n"
         "<Stack spacing={2} direction=\"row\" />;\n"
         "<Typography color=\"text.secondary\" variant=\"h1\">t</Typography>;\n"
         "<Boxed mt={2} />;\n"},
        {"UI-MIS-025", ".jsx",
         "import Grid from '@mui/material/Grid';\n"
         "<Grid item>x</Grid>;\n"                                              // 2
         "<Grid xs={12} />;\n"                                                 // 3: breakpoint as first prop
         "<Grid container direction=\"column\" />;\n",                        // 4
         {2, 3, 4},
         "import Grid from '@mui/material/Grid';\n"
         "<Grid size={{ xs: 12, md: 6 }} items={list} data-item=\"x\">x</Grid>;\n"
         "<Grid container direction=\"row-reverse\" spacing={2} />;\n"
         "<Stack direction=\"column\" />;\n"
         "<GridItem item />;\n"},
    };
    return cases;
}
}  // namespace

// @proves UI-MIS-016 UI-MIS-017 UI-MIS-018 UI-MIS-019 UI-MIS-023 UI-MIS-024 UI-MIS-025
SCENARIO("[feature:rule-engine] MUI migration rules flag the bad lines and stay quiet on the good file") {
    auto rules = keur::rules_load(repo_root() + "/rules/quality");
    REQUIRE(!rules.empty());
    for (const auto& c : mui_rule_cases()) {
        const std::string rule_id = c.id;
        CAPTURE(rule_id);
        const std::string ext = c.file_ext;
        CHECK(mui_lines(scan_inline(rules, std::string("bad") + ext, c.bad), rule_id) == c.bad_lines);
        CHECK(!has_rule(scan_inline(rules, std::string("good") + ext, c.good), rule_id));
    }
    // UI-MIS-023 is name-based: without an @mui mention another library's PaperProps never fires.
    CHECK(!has_rule(scan_inline(rules, "c.jsx", "<Modal PaperProps={{}} />;\n"), "UI-MIS-023"));
}

// ── ADR-079: a block rule must be able to block ─────────────────────────────
// A rule whose effective action is `block` but whose confidence is below the
// default block-at never blocks: the policy downgrades every finding to a
// warning while the output still says "block". 13 shipped rules were in that
// state (KEUR-SEC-007 among them). This keeps the class from coming back:
// either raise the confidence (with evidence) or say `action: warn`.

// @proves ADR-079
SCENARIO("[feature:rule-engine] every shipped block rule clears the default block-at") {
    const double block_at = keur::cmd::PolicySettings{}.block_at;
    const std::vector<std::string> dirs = {"composite", "generics", "inclusivity", "keur-internal",
                                           "quality", "secrets", "security", "supply-chain"};
    std::vector<std::string> unreachable;
    size_t checked = 0;
    for (const auto& d : dirs) {
        for (const auto& r : keur::rules_load(repo_root() + "/rules/" + d)) {
            if (keur::detail::default_action(r) != "block") continue;
            ++checked;
            if (std::stod(keur::detail::default_conf(r)) < block_at) unreachable.push_back(r.id);
        }
    }
    CHECK(checked > 100);  // the scan really saw the shipped rule set
    // Joined, so a failure names every offender: raise its confidence (with
    // evidence) or declare `action: warn`.
    std::string offenders;
    for (const auto& id : unreachable) offenders += (offenders.empty() ? "" : " ") + id;
    CHECK(offenders == std::string());
}

// @proves KEUR-SEC-007
SCENARIO("[feature:rule-engine] KEUR-SEC-007 blocks a hardcoded credential, not tests or .example files") {
    auto rules = keur::rules_load(repo_root() + "/rules/secrets");
    REQUIRE(!rules.empty());
    std::string dir = create_temp_dir();
    REQUIRE(!dir.empty());
    // Assembled at runtime so this source file itself holds no credential-shaped literal.
    const std::string value = std::string("wJalrXUtnFEMI") + "/K7MDENG/bPxRfiCY";
    write_file(dir + "/config.js", "const AWS_SECRET_ACCESS_KEY = '" + value + "';\n");
    auto f = keur::rules_scan_files(rules, {dir + "/config.js"});
    bool blocks = false;
    for (const auto& x : f)
        if (x.rule_id == "KEUR-SEC-007" && x.action == "block" && std::stod(x.confidence) >= keur::cmd::PolicySettings{}.block_at)
            blocks = true;
    CHECK(blocks);

    REQUIRE(::mkdir((dir + "/tests").c_str(), 0755) == 0);
    write_file(dir + "/tests/login.test.js", "const password = '" + value + "';\n");
    write_file(dir + "/.env.example", "API_KEY='your-api-key-goes-here'\n");
    auto quiet = keur::rules_scan_files(rules, {dir + "/tests/login.test.js", dir + "/.env.example"});
    CHECK(!has_rule(quiet, "KEUR-SEC-007"));

    // Co-located tests (next to the source, not under tests/) stay quiet too:
    // JS/TS .test./.spec., Go _test.go, Python test_*.py.
    REQUIRE(::mkdir((dir + "/src").c_str(), 0755) == 0);
    std::vector<std::string> colocated;
    for (const char* name : {"login.test.ts", "login.spec.js", "auth_test.go", "test_auth.py"}) {
        std::string path = dir + "/src/" + name;
        write_file(path, "password = '" + value + "'\n");
        colocated.push_back(path);
    }
    CHECK(!has_rule(keur::rules_scan_files(rules, colocated), "KEUR-SEC-007"));
    // ...but a source file whose name merely contains "test" still blocks.
    write_file(dir + "/src/latest.js", "const token = '" + value + "';\n");
    CHECK(has_rule(keur::rules_scan_files(rules, {dir + "/src/latest.js"}), "KEUR-SEC-007"));
    cleanup_dir(dir);
}

// A directory walk hands root-level files over with a bare relative path
// ("test_auth.py"), so a "/test_"-style exclusion must also match at the root
// (exclusions are matched against "/" + rel). And a value that is a runtime
// reference (env var, CI secret, template) is not a committed credential.
// @proves KEUR-SEC-007
SCENARIO("[feature:rule-engine] KEUR-SEC-007 skips root-level tests and runtime references") {
    auto rules = keur::rules_load(repo_root() + "/rules/secrets");
    REQUIRE(!rules.empty());
    const std::string value = std::string("wJalrXUtnFEMI") + "/K7MDENG/bPxRfiCY";

    std::string root = create_temp_dir();
    REQUIRE(!root.empty());
    write_file(root + "/test_auth.py", "password = '" + value + "'\n");
    CHECK(!has_rule(keur::rules_scan_dir(rules, root), "KEUR-SEC-007"));
    write_file(root + "/latest_auth.py", "password = '" + value + "'\n");
    CHECK(has_rule(keur::rules_scan_dir(rules, root), "KEUR-SEC-007"));
    cleanup_dir(root);

    for (const char* ref : {"\"${DB_PASSWORD_VALUE}\"", "\"$DB_PASSWORD_VALUE\"",
                            "'{{ secrets.DB_PASSWORD }}'", "\"#{ENV['DB_PASSWORD']}\""})
        CHECK_MESSAGE(!has_rule(scan_inline(rules, "config.yml", std::string("pass" "word: ") + ref + "\n"),
                                "KEUR-SEC-007"), ref);
    // A literal, and a hash that merely starts with '$', still match.
    CHECK(has_rule(scan_inline(rules, "config.yml", "password: \"" + value + "\"\n"), "KEUR-SEC-007"));
    const std::string hash = std::string("$2b$12$") + "abcdefghijklmnopqrstuv";  // split: no literal in source
    CHECK(has_rule(scan_inline(rules, "config.yml", "password: \"" + hash + "\"\n"), "KEUR-SEC-007"));
    // The reference check is tied to the matched value, not the line: a runtime
    // reference elsewhere on the line does not hide a literal credential.
    CHECK(has_rule(scan_inline(rules, "c.js", std::string("const pass" "word = \"") + value +
                                                 "\"; const foo = \"${TOKEN_VALUE}\";\n"), "KEUR-SEC-007"));

    // An explicit "./" path is normalised before the exclusions are matched.
    std::string cwd = create_temp_dir();
    REQUIRE(!cwd.empty());
    write_file(cwd + "/test_credentials.py", "password = '" + value + "'\n");
    {
        keur::test::ScopedChdir in(cwd);
        REQUIRE(in.enter_ok());
        CHECK(!has_rule(keur::rules_scan_files(rules, {"./test_credentials.py"}), "KEUR-SEC-007"));
    }
    cleanup_dir(cwd);
}

} // TEST_SUITE("integration")
