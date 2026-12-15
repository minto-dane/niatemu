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

## Commit and release signing

Commits and release artifacts are SSH-signed. The public key for release
artifacts is committed at `.github/release-signing.pub` (fingerprint
`SHA256:RCYzswkR1ePet+PLte2nb0VGFxkvCEpS4Rx1Tpx2CSw`, also registered on the
maintainer's GitHub account as the "niatemu release signing" SSH signing
key, alongside the earlier `devin-verify` key that signed the 0.1.36
history rewrite). The private key exists in two places only: the
maintainer's local `~/.ssh/niatemu-signing`, and the GitHub Environment
secret `NIATEMU_RELEASE_SIGNING_KEY` in the `release` environment, which
only the release workflow job may use. GitHub secrets are write-only, so
the secret doubles as an off-machine backup for the CI signing capability
— keep a copy in a password manager as well; never commit the private key.

Because release signing happens in CI from that secret, a release can be
cut and signed from any machine with GitHub access: push a `v*` tag and
the workflow signs the `.deb` and its `SHA256SUMS-<arch>` checklist with
`ssh-keygen -Y sign -n niatemu-release`, attaches the detached signatures
to the GitHub Release, and refuses to ship if the secret is missing. The
apt repository continues to be signed with the separate
`NIATEMU_APT_KEY` GPG secret.

Verify a downloaded release artifact:

    ssh-keygen -Y verify -f .github/release-signing.pub -I release \
        -n niatemu-release -s niatemu_<version>_<arch>.deb.sig \
        < niatemu_<version>_<arch>.deb
    sha256sum -c SHA256SUMS-<arch>

Verify commits locally by trusting the same key for the committer
identity:

    printf '%s %s\n' "205936182+minto-dane@users.noreply.github.com" \
        "$(cut -d' ' -f2- .github/release-signing.pub)" \
        >> ~/.config/git/allowed_signers
    git config gpg.ssh.allowedSignersFile ~/.config/git/allowed_signers
    git log --show-signature
