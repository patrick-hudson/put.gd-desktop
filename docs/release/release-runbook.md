# Releasing a version: agent runbook

Follow this procedure when the user asks for a release, for example "cut a
release", "ship stable" or "release what's on nightly". [Releases](release.md) explains the
branches, channels and assets; this page is the order of work. Do the steps in
sequence and stop where a step says to.

A version tag is permanent and the version is compiled into every package. So
each version gets exactly one tag, and every set of bytes that ships needs its
own acceptance receipt. Nothing below moves, deletes or retags a `v*` tag.

Versions are calendar versions, `YY.MDD.N` (#373, [versioning.md](versioning.md)).
A stable release's version is the UTC date and commit count of `main`'s merge
commit. It can't be chosen, and it's known only once the promotion merges. There
is no release-candidate channel: acceptance runs on the stable draft itself.

Check [available workloads](https://github.com/putgd/lab/blob/main/docs/workloads.md) before planning a release.
Use private, trusted jobs for release commands. Keep secrets out of test jobs.
Only the stable key owner signs an accepted stage.

## Who decides what

| Action | Who |
| --- | --- |
| Open pull requests, watch runs, rerun failed jobs, run acceptance | The agent |
| Merge any pull request into `nightly` or `main` | The user, unless they told you in this conversation to merge it and your permissions allow it |
| Publish a stable release | The agent, after telling the user the tag, commit and acceptance result and getting Patrick's explicit approval for those exact files |
| Mark a blocked or failed gate as passed | Nobody |

A failed acceptance costs only that version: the fix goes into `nightly`, and the
next promotion is a new commit with a new version.

## 1. Check the source

```sh
git fetch origin --tags
python3 tools/releases/promote.py
```

The preview names the nightly version being promoted (`release: promote nightly
YY.MDD.N`), the change list and `CHANGELOG.md`'s `[Unreleased]` section. Tell the
user the stable version isn't known yet: it will be the merge commit's date and
count, a little higher than that nightly's `N`.

Keep required CI enabled. Check the Kubernetes acceptance results separately.
If a required acceptance job is unavailable, report the gap and stop before promotion.

Then check that the source is ready:

- The latest `CI` run for `nightly` HEAD passed: `gh run list --workflow ci.yml --branch nightly --limit 1`.
- List open pull requests into `nightly` and tell the user which are not
  included. Do not wait for them unless the user asks.
- List known blockers from [verification](https://github.com/putgd/test-harness/blob/trunk/docs/testing/verification.md) and the
  [results repository](https://github.com/putgd/put.gd-evidence). Confirm the
  [lab](https://github.com/putgd/lab/blob/main/docs/bug-checks.md) can stage and run
  the required Kubernetes jobs. Report gaps before promotion.
- Require [independent review](../automation/sol-review-loop.md) and passing CI on
  the current head of every pull request, including promotion and hotfixes.

## 2. Promote nightly into main

```sh
python3 tools/releases/promote.py --open
```

It opens two pull requests:

- `changelog: next stable release` into `nightly`, which adds the
  `[Unreleased]` section;
- `release: promote nightly YY.MDD.N` into `main`.

Show the user the changelog pull request so they can curate its entries, and ask
them to merge it (an ordinary merge into `nightly`). Then wait for the
promotion's `CI` check; it now includes `CHANGELOG.md`. Fix a failure with an
ordinary pull request into `nightly`; the promotion pull request picks it up. Ask
the user to merge the promotion with a merge commit.

## 3. Check the stable draft

The merge starts the Release workflow on `main`: `tag`, then `ci`, then `draft`.
The `tag` job's summary and `release-tag` artifact name the version.

```sh
gh run list --workflow release.yml --branch main --limit 1
tag=$(gh release list --limit 5 --json tagName,isDraft --jq '[.[] | select(.isDraft)][0].tagName')
gh release view "$tag" --json isDraft,isPrerelease,assets --jq '{draft: .isDraft, prerelease: .isPrerelease, assets: (.assets | length)}'
```

Expect a draft for `vYY.MDD.N` that is not a prerelease, with the 19 installer/support assets
listed in [Releases](release.md#github-downloads-and-source), tagged on `main`
HEAD. Check the linked `sources-vYY.MDD.N-files` release and the pinned Proton
source links too; missing corresponding sources block publication. Check that
`vYY.MDD.N` is exactly `main` HEAD's date and count:
`git rev-parse "$tag^{commit}"` must equal `git ls-remote origin refs/heads/main`.
If a job fails for an infrastructure reason, use "Re-run failed jobs" on that
run. If the source is at fault, fix it on `nightly` and promote again; the next
push to `main` is a new version.

## 4. Run acceptance on the stable draft

For manual tests, audits and rebuilds, use disposable Kubernetes containers
and a private, ignored directory for the exact draft bytes. If a job cannot
securely stage the draft or verify its identity, leave acceptance pending.

```sh
tag=vYY.MDD.N
git fetch origin --tags
mkdir -p "work/releases/$tag"
gh release download "$tag" -D "work/releases/$tag/assets"
(cd "work/releases/$tag/assets" && sha256sum --check --strict SHA256SUMS)
```

The hosted Release workflow audits the uploaded draft. Its successful audit
step and matching `exact-asset-audit-TAG` artifact satisfy the byte, source,
license and CVE audit for those exact files. Verify that `audit.json` reports
`passed: true` and that the tag and draft bytes still match. The workflow
also retains failures. If the audit failed, is missing or covers different
bytes, leave acceptance pending until a matching audit passes.

To investigate or repeat the audit manually, run this inside the isolated job.

```sh
python3 tools/releases/audit_assets.py --tag "$tag" \
  --directory "work/releases/$tag/assets" --output /short/private/exact-audit
```

Use a new private output directory. The driver downloads the linked complete and
curated sources and the Proton source packets through `gh`, checks the package
notices and source bindings, regenerates all seven SBOMs, and applies the existing
stable policy with a fresh Grype database. It also checks the embedded Bun version
against Bun's official advisories, which can precede Grype coverage. Keep
`audit.json`, `database.json`, the regenerated SBOMs and raw Grype/summary files,
including failures. `--reuse-downloads PRIOR_AUDIT` reuses and re-verifies source
bytes from a prior run. `--download` downloads a new installer directory too.

Stable collection also requires its exact-source production rebuild receipt.
Nightly collection may omit
that expensive rebuild. For a nightly rehearsal without that receipt, the first
run retains `sources/source-archive.json` from `release-builds.json` and reports
the missing rebuild. With the standard pinned SDK already provisioned (see
[Build](build.md)), build the downloaded source and rerun in a new directory:

```sh
audit_output=/short/private/exact-audit
python3 tools/releases/check_source_build.py \
  --receipt "$audit_output/sources/source-archive.json" \
  --sdk-prefix "$PWD/build/sdk" \
  --sdk-source "$PWD/build/dependencies/aws-sdk-cpp" \
  --output /short/private/source-rebuild --bundle-proton
python3 tools/releases/audit_assets.py --tag "$tag" \
  --directory "work/releases/$tag/assets" \
  --output /short/private/exact-audit-rebuilt --reuse-downloads "$audit_output" \
  --source-build-result /short/private/source-rebuild/results.json
```

This rebuild must reproduce both shipped Proton helper copies. The audit also
requires the producer's member receipt, verifies source files against the tagged
Git blobs, and matches the delivered Proton catalog to `SOURCES.json` inside the
curated source. Distinguish a new rebuild from CI receipts.

The driver does not perform the manual Proton upstream/migration
review, live-service compatibility or desktop acceptance. Any unexplained High or
Critical finding with a fix blocks the stable cut; issue filing records the gap
and does not waive it.

Use the [harness matrix](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md) for proof requirements
and [lab commands](https://github.com/putgd/lab/blob/main/docs/bug-checks.md)
for Kubernetes jobs. Freeze the harness and matrix revision and list every required row,
including each distro, compositor, session and package. The planner's stable tier
samples recipes. A nightly, branch build, CI summary or map export cannot certify a draft.
The branch guide covers private builds and published packages. If no job can
install and verify a required draft asset, record the gap and stop. Never use
a VM, physical desktop, node session or another package as a substitute.

1. Match each [asset](release.md#formats-and-build-environments) to its release
   digest and installed binaries. Exercise native install, upgrade from a published
   version and removal, plus the [AppImage cases](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md#appimage-full-acceptance-profile).
   Keep checks requiring published feeds separate. Use synthetic data and isolated
   destinations. Require independent evidence on the actual container desktop.
   Offscreen tests and mocks prove only their own contracts.
2. Containers support Intel and AMD GPU passthrough. Identify the device and
   driver used by the renderer and encoder separately. Record software fallback
   and leave hardware the lab does not own untested. Retired physical sessions,
   VMs, monitor setups and greeter checks count as no passes.
   Keep raw attempts private. Follow [retention](https://github.com/putgd/test-harness/blob/trunk/docs/testing/evidence-retention.md)
   for a reviewed, dated record with a summary and machine-readable results in
   [put.gd-evidence](https://github.com/putgd/put.gd-evidence). Link the immutable
   record from the receipt. Missing fixtures or unresolved cleanup block acceptance.
3. Write the receipt that publication checks. Start it as `pending`. Replace the example evidence path with the actual record before approval.

```sh
python3 - "$tag" "work/releases/$tag" <<'PY'
import json, subprocess, sys
from pathlib import Path
tag, root = sys.argv[1], Path(sys.argv[2])
sums = dict(reversed(line.split('  ', 1)) for line in (root / 'assets/SHA256SUMS').read_text().splitlines())
commit = subprocess.check_output(['git', 'rev-parse', tag + '^{commit}'], text=True).strip()
(root / 'acceptance.json').write_text(json.dumps({
    'tag': tag, 'gitCommit': commit, 'status': 'pending', 'assetSha256': sums,
    'evidence': 'records/YYYY-MM-DD-' + tag + '-acceptance/README.md', 'counts': {}, 'rows': []}, indent=2) + '\n')
PY
```

Keep the raw receipts private. Give every required check a unique `id`, its matrix `requirement`, `profile`,
`desktop`, exact package identity and `status` (`passed`, `failed` or
`not run or not finished`). Include a failed row's full issue URL and give every
unrun row a reason. Reconcile `counts` against all rows. Record retired routes
outside the pass count. Review the receipts against the frozen matrix and evidence.
The publisher checks the declared status, tag, commit and asset hashes. It does
not verify row completeness, proof quality or user approval. Stop on any gap.

Set the receipt's own `status` to `passed` only when every required row passed on these
exact bytes. If any gate failed or is blocked, leave it `pending`, report to the user and
stop. A failure means leaving the draft unpublished, fixing on `nightly` and starting again
from step 2; the next promotion is a new version. The failed tag stays unreleased, and the
release notes and CHANGELOG skip it.

## 5. Publish stable

Show the user the tag, commit, exact file hashes, acceptance evidence and any
limitations. Obtain Patrick's explicit approval for those files. If any byte changes, stop
and repeat acceptance and approval. Publish from a clean checkout of the tag.

```sh
repo=$PWD
git worktree add "../putgd-$tag" "$tag"
(cd "../putgd-$tag" && python3 tools/releases/publish.py --tag "$tag" \
  --directory "$repo/work/releases/$tag/assets" --publish \
  --acceptance "$repo/work/releases/$tag/acceptance.json")
git worktree remove "../putgd-$tag"
```

It runs the tag's own publisher, re-downloads the draft, checks every byte
against the receipt and makes the release public. A stable release becomes
Latest. Confirm it:

```sh
gh api repos/putgd/put.gd-desktop/releases/latest --jq .tag_name
```

After publication follow the harness [map review](https://github.com/putgd/test-harness/blob/trunk/docs/testing/map-rounds.md#publish).
Reconcile the receipt with the harness release rules and actual actions before
claiming coverage. Report missing mappings or publication support separately.
Never edit generated results to turn an unobserved action into a pass.

## 6. Sign the stable repositories

After GitHub publication, the [package publisher](https://github.com/putgd/lab/blob/main/jobs/signer/README.md)
stages the release. Match the stage, tag and checksums to the approved receipt.
The stable key owner follows the [signing handoff](https://github.com/putgd/lab/blob/main/jobs/signer/README.md#sign-an-approved-stable-stage)
for apt, dnf and pacman. Never transfer stable keys into the cluster.

The publisher verifies the returned signatures on its next poll. Check that
`https://pkg.put.gd/update/v1/stable.json` names `vYY.MDD.N` and that the
[publication receipt](package-repositories.md#stable-publication) says `published`.

## 7. Name the CHANGELOG section

```sh
python3 tools/releases/promote.py --finalize "$tag" --open
```

It opens `changelog: vYY.MDD.N` into `nightly`, which renames `[Unreleased]` to
`[YY.MDD.N] - <publication date>`. Ask the user to merge it. Nothing else starts
the next version: nightlies continue with the next commit's date and count.

## 8. Report

Tell the user, with links:

- The stable tag, its release page and Release run ID.
- Where the receipt and evidence record are, and the reviewed results link.
- Any gate that was blocked, and what remains open.
- The CHANGELOG pull request.

## Other cases

**Hotfix of the released line.** Branch from `origin/main`, make the fix and open
a pull request into `main`. Its merge tags that commit's version and stages its
draft; continue from step 3. Afterwards, open a pull request merging `main` into
`nightly` so the fix is kept. No version is bumped anywhere.

**Promoting an older nightly.** Use this when the user names a published nightly
newer than the last stable and `nightly` has moved past it, for example to keep features that haven't had a
desktop check yet out of stable. `promote.py` always promotes `nightly` HEAD, so
build the promotion by hand:

1. Branch `release/<name>` from the nightly tag's commit. Add one commit with
   `CHANGELOG.md`'s `[Unreleased]` section, listing only what that commit holds.
   `promote.py` has no option for this, since it always fetches and plans
   `origin/nightly`. Instead, point two local refs at the right commits and call
   its `plan()` from Python with its fetch skipped:

   ```sh
   commit=$(git rev-parse HEAD)   # on the new branch, before the CHANGELOG commit
   git update-ref refs/remotes/pin/nightly "$commit"
   git update-ref refs/remotes/pin/main origin/main
   python3 - <<'PY'
   import sys; sys.path.insert(0, 'tools/releases')
   from pathlib import Path
   import promote
   git = promote.git
   promote.git = lambda root, *a, **k: '' if a[0] == 'fetch' else git(root, *a, **k)
   plan = promote.plan(Path('.'), remote='pin', repository='putgd/put.gd-desktop',
                      released=promote.changelog.released_tags)
   if plan['changelog'] is None:
       sys.exit('CHANGELOG.md already has an [Unreleased] section')
   Path('CHANGELOG.md').write_text(plan['changelog'])
   PY
   git update-ref -d refs/remotes/pin/nightly
   git update-ref -d refs/remotes/pin/main
   ```

   If the commit already has an `[Unreleased]` section, the snippet stops: check
   that the section lists only that commit's changes. The section is then
   already on `nightly`, so skip the commit and step 3. Otherwise commit the
   section:

   ```sh
   git add CHANGELOG.md
   git commit -m "changelog: next stable release (<nightly tag>)"
   ```

   Check that the branch's diff against the commit is `CHANGELOG.md` only, then
   push it.
2. Open the promotion pull request into `main` from that branch, and say in its
   body which later merges it leaves out. This is the one promotion that
   `promote.py --open` does not open (opening it by hand is allowed for this case only).
3. Push the same `CHANGELOG.md` commit as a second branch, `changelog/<name>`,
   and open a pull request into `nightly` from it. Unlike an ordinary promotion,
   curating the changelog pull request doesn't update the promotion: push any
   change to the section as a new commit to both branches, so both pull requests
   keep the same head.
4. Require independent review and passing `CI` on both pull requests at that head (on the one, when
   step 3 was skipped). Then ask the user to merge them with merge commits,
   never squash or rebase, as in step 2 above; merge them yourself only if the
   user told you to. Then both
   branches share the `CHANGELOG.md` commit, and the next ordinary promotion
   merges cleanly; a recreated section conflicts there.
5. Continue from step 3 above. The stable is a new build of `main`'s merge commit,
   not the nightly's bytes, so the draft still gets the full desktop check on the
   stable draft and the exact-asset audit.

First used for `v26.1130.7495-nightly`: #2195 into `main` and #2197 into `nightly`,
both merged by the user.

**A run fails after a draft was partly uploaded.** Rerun the failed job of the
same run; the publisher keeps matching uploads and adds missing ones. A new run
rebuilds packages and cannot resume another run's draft. Inspect that draft and
ask the user before deleting an unpublished draft.

**The nightly refuses a version that wouldn't sort after the newest nightly.**
`nightly` HEAD's committer date is older than the last nightly's. Find out how
that commit reached `nightly` before doing anything else.

**Never:** publish without a passed receipt for the exact bytes, accept evidence
from a different tag, substitute a mock or XWayland for native desktop proof, or put credentials or login values in receipts, evidence or logs.
