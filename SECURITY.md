# Security Policy

## Reporting a Vulnerability

Please report security vulnerabilities by opening a private security advisory on
GitHub (https://github.com/minto-dane/niatemu/security/advisories/new) rather
than filing a public issue.

Include: the affected version or commit, the input or interaction that triggers
the problem, and whether you observed a crash, memory corruption, or a policy
violation. Proof-of-concept inputs are welcome; please keep exploit payloads
out of public channels.

## Scope

niatemu handles attacker-controlled input (terminal output from remote
programs) in a memory-safe isolated parser process (Fil-C compiled, seccomp
confined). The UI process runs with scudo/CFI/SafeStack hardening. Bugs in
either layer — memory safety, sandbox escape, or confused-deputy paths through
the session/url/font brokers — are in scope.

Resource-access policy (what remote output may request) is documented in
docs/security-policy.md; the architecture-level threat model for the parser
isolation is in docs/parser-isolation-threat-model.md.
