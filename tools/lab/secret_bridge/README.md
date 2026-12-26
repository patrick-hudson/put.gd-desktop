# Retired live credential bridge

The [former bridge](https://github.com/putgd/put.gd-desktop/blob/211c70f1a377b04497d966e2dff934080a62185d/tools/lab/secret_bridge/README.md)
describes the old guest transport and keychain contracts. Its deployment and
session transfer procedures are obsolete. Never copy a session into a branch
check, log key material or revoke a shared account to exercise an error.

Use [synthetic fixtures](https://github.com/putgd/lab/blob/main/docs/fixture-checks.md) for private trials.
Only the [trusted controller](https://github.com/putgd/lab/blob/main/nightly/README.md) handles live
provider sessions in separately authorized jobs. Require an isolated destination,
verified cleanup and sanitized receipts. Leave unresolved cleanup visible and
keep private state intact for the owner. Fixture checks cannot prove live access.
