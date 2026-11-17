# Repository ruleset

`main-branch.json` is an API payload for a repository ruleset targeting the
default branch. GitHub does not activate rulesets from files in the repository;
an administrator must review and create it in the repository's **Settings →
Rules → Rulesets** page or through the REST API.

The ruleset requires one approving review, resolved review threads, an approval
after the latest push, and these CI checks from `.github/workflows/ci.yml`:

- `core / linux-x64`
- `core / windows-x64`
- `graphics / linux-x64 (lavapipe)`
- `rust-tools / fmt-clippy-test`

Update the contexts if workflow job names change. The `clang-format` CI job is
advisory and is intentionally not a required check. This policy has no bypass
actors, so verify that the repository has another reviewer available before
activating it.

An administrator with permission to manage repository rulesets can create it
from the repository root with:

```sh
gh api --method POST repos/trywhale/whale/rulesets --input .github/rulesets/main-branch.json
```

Review the payload and repository's current branch settings before applying it;
the file itself does not change GitHub settings.
