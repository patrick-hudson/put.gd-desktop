# Moving put.gd-desktop to the putgd organization: cutover runbook

> **Historical record.** The transfer is complete. The host, timer and access
> procedures below are obsolete. See the [Kubernetes lab](https://github.com/putgd/lab/blob/main/docs/bug-checks.md)
> for new work. The warning about the old repository name still applies.

This was the order of work for transferring `patrick-hudson/put.gd-desktop` to
`putgd/put.gd-desktop` (#2554). The transfer keeps the repository id (1409524888), history,
issues, pull requests, releases, tags, secrets, variables and the ruleset. Package names,
signing keys, channels and domains don't change.

> [!CAUTION]
> **Never recreate `patrick-hudson/put.gd-desktop`.** Not as a fork, not as a placeholder, not
> for a test. GitHub redirects the old path to `putgd/put.gd-desktop` only while nothing exists
> there. Installed put.gd clients from v0.1.1-nightly.801 onward check that a download link is
> exactly `https://github.com/patrick-hudson/put.gd-desktop/releases/...` before they follow
> it, and the v1 update feed keeps serving those links (#2560). A new repository at the old
> path would take over every one of those downloads. Never transfer the repository back
> either: that also re-creates the old path.

## Who does what

| Step | Who |
| --- | --- |
| Pick the cutover window, click **Transfer**, make the CI image package public if the step 6 check fails | Patrick, in the GitHub web interface |
| Make the two replacement lab tokens and write them into their files on d69 and k72 | Patrick only. A token never passes through an agent session |
| Apply put.gd-site Terraform, merge pull requests | The Sr Manager |
| Everything else below, including the supervised nightly once Patrick says go | The cutover agent |

## What moves and what doesn't

We checked this on 2026-12-20 (UTC) with read-only API calls and a practice transfer of a throwaway
repository, reading names only, never values.

| Item | After the transfer |
| --- | --- |
| Repository id, default branch `nightly`, public visibility, issues, pull requests, releases, tags | Moves |
| Old URLs: web pages, `releases/download/<tag>/<file>`, `releases/latest`, git clone, fetch and push | Redirect: `301` to `putgd`, then the usual `302` to the asset. Asset downloads gain one hop |
| Old API paths | `GET` answers `301` to `/repositories/1409524888`, other methods answer `307`. `gh api` follows both |
| Actions secrets `CACHIX_AUTH_TOKEN`, `PUTGD_DROPBOX_APP_KEY`, `PUTGD_GDRIVE_OAUTH_CLIENT_ID`, `PUTGD_GDRIVE_OAUTH_CLIENT_SECRET`, `SITE_DISPATCH_TOKEN` | Moves with its value. `SITE_DISPATCH_TOKEN` is Patrick's fine-grained token for `patrick-hudson/put.gd-site`, which isn't moving |
| Variables `MAP_BUCKET`, `MAP_DISTRIBUTION_ID`, `MAP_PUBLISH_ROLE_ARN` | Moves |
| Ruleset "nightly and main" (no deletion or force push, pull request required, required check `CI`) | Moves |
| Actions permissions (all actions allowed, read-only default token, may approve pull requests) | Moves, but an organization policy can narrow it: check in the UI first |
| OIDC subject `use_immutable_subject: true` | Moves. The subject becomes `repo:putgd@368084315/put.gd-desktop@1409524888:...` |
| AWS role `putgd-map-publish` | Trusts both subjects since put.gd-site#55 (applied 2026-12-20) |
| GitHub Apps | Apps don't move. On `putgd`, Patrick installed only Macroscope, for this repository. CodeRabbit, cubic, Greptile, Graphite and Blacksmith stay off; every job runs on GitHub-hosted runners |
| Renovate | Runs as `renovate.yml` with the workflow's own token: nothing to do |
| Container package `ghcr.io/patrick-hudson/putgd-ci` | Stays with the account. CI pushes `ghcr.io/putgd/putgd-ci`, which came up public on its first push because `putgd` allows public packages. Step 6 checks it with an anonymous pull |
| Environments, deploy keys, webhooks, Pages, autolinks, Dependabot and Codespaces secrets | None exist |
| Organization Actions policy, organization secrets and variables | Not readable with the agent's token: Patrick checks them in the UI before cutover |
| Signer `~/.config/putgd-signer/signer.json` on d69 | Has no `repository` key, so it uses `pkgrepo.REPOSITORY`. Set it at cutover |
| Nightly controller and Imgur canary, `~/.config/putgd-nightly/config.json` on d69 | `"repository": "patrick-hudson/put.gd-desktop"`. Set it at cutover |
| Their token `~/.config/putgd-nightly/github-token` on d69, and the weekly stress lane's `~/.config/putgd-stress/github-token` on k72 | Both are fine-grained tokens owned by `patrick-hudson`, so they lose access when the repository leaves the account. Patrick makes new ones for `putgd/put.gd-desktop` |
| Weekly stress wrapper `~/.local/libexec/putgd-stress/stress_weekly.py` on k72 | An installed copy with `REPO = 'patrick-hudson/put.gd-desktop'`. Reinstall it after #2781 merges |
| Builder and workstation checkouts (about 37 on the builders) | Keep working through the redirect. Update remotes when convenient |
| put.gd-site and put.gd-evidence | Not moving now. Their own references stay |

## Before the window

1. **Pull requests are ready.** The code pull request that switches references to `putgd`
   (#2781) is green, approved by its reviewer on its current head, and still open.
2. **Patrick checks the putgd organization in the UI:**
   - **Settings → Actions → General:** allow all actions and reusable workflows, and let
     workflows create and approve pull requests. Otherwise the repository's own setting is
     capped.
   - **Settings → Secrets and variables → Actions:** no organization secret or variable shares
     a name with the repository's.
   - **Settings → Packages → Package creation:** allow public packages.
   - **Settings → Personal access tokens → Settings:** allow fine-grained personal access
     tokens. New organizations block them, and the two lab tokens need them.
3. **Nothing is running.** No nightly, release or CI image run is in progress:
   `gh run list -R patrick-hudson/put.gd-desktop --status in_progress`. Finish or park open
   pull requests that would merge during the window.
4. **The signer has #2560.** On d69,
   `git -C ~/putgd-signer/src merge-base --is-ancestor d90b7c5d1 HEAD` must succeed. Without
   that commit the signer would write feed links under `putgd`, which clients older than #2553
   don't accept.
   Update the signer first if it fails.
5. **Know the time.** Nightly runs on schedule at 10:23 UTC and CI images at 00:17 UTC. The d69
   signer runs every ten minutes, and the nightly desktop check at 12:30 UTC.

## Cutover

### 1. Pause publishing

```sh
gh workflow disable nightly.yml -R patrick-hudson/put.gd-desktop
```

On d69, stop the timers that act on the repository, then wait for any run already started:

```sh
systemctl --user stop putgd-signer.timer putgd-nightly-desktops.timer putgd-imgur-canary.timer
systemctl --user is-active putgd-signer.service putgd-nightly-desktops.service putgd-imgur-canary.service
# repeat until all three print "inactive"
```

On k72, stop the weekly stress lane the same way:
`systemctl --user stop putgd-stress-weekly.timer`, then repeat
`systemctl --user is-active putgd-stress-weekly.service` until it prints `inactive`.

### 2. Record what is known to be good

Save the output somewhere you will find it during recovery:

```sh
for c in stable nightly; do curl -s https://app.put.gd/update/v1/$c.json | jq -r '.channel+" feed "+.release.tag+" "+.generatedAt'; done
curl -s https://app.put.gd/_site/releases.json | jq -r '"site "+.repo+" stable "+.stable.tag+" nightly "+.nightly.tag'
gh release list -R patrick-hudson/put.gd-desktop -L 5
```

On d69 (SSH as [remote builders](https://github.com/putgd/put.gd-desktop/blob/211c70f1a377b04497d966e2dff934080a62185d/docs/lab/remote-builders.md) pins it):

```sh
git -C ~/putgd-signer/src log --oneline -1
ls -t ~/.local/state/putgd-signer/receipts/live | head -4
```

### 3. Trust the new OIDC subject

put.gd-site#55 added the new subject to `putgd-map-publish`, and the Sr Manager applied it on
2026-12-20. Only `putgd/put.gd-desktop` can use the new subject, and that repository doesn't
exist until the transfer, so applying early was safe. Check that the role still lists both
subjects:

```sh
aws iam get-role --role-name putgd-map-publish --query 'Role.AssumeRolePolicyDocument.Statement[0].Condition'
```

### 4. Transfer

Patrick opens **Settings → General → Danger Zone → Transfer ownership**, picks `putgd`, keeps
the name `put.gd-desktop` and confirms. Then check:

```sh
gh api repos/putgd/put.gd-desktop --jq '{full_name,id,default_branch,visibility}'
# id 1409524888, default_branch nightly, visibility public
gh api repos/putgd/put.gd-desktop/actions/oidc/customization/sub
# use_immutable_subject true, prefix repo:putgd@368084315/put.gd-desktop@1409524888
gh api repos/putgd/put.gd-desktop/rulesets --jq '.[].name'
gh api repos/putgd/put.gd-desktop/actions/secrets --jq '[.secrets[].name]'
gh api repos/putgd/put.gd-desktop/actions/variables --jq '[.variables[].name]'
T=$(gh release list -R putgd/put.gd-desktop -L 1 --exclude-drafts --json tagName --jq '.[0].tagName')
curl -sIL https://github.com/patrick-hudson/put.gd-desktop/releases/download/$T/SHA256SUMS | grep -iE '^(HTTP|location)'
```

The last command must show `301` to `putgd`, then `302`, then `200`.

### 5. Point d69 at the new path

Set the signer's repository without printing the file:

```sh
python3 -I - <<'EOF'
import json, os, pathlib
path = pathlib.Path(os.path.expanduser('~/.config/putgd-signer/signer.json'))
config = json.loads(path.read_text())
config['repository'] = 'putgd/put.gd-desktop'
temporary = path.with_suffix('.json.new')
temporary.write_text(json.dumps(config, indent=2) + '\n')
os.chmod(temporary, path.stat().st_mode & 0o777)
os.replace(temporary, path)
print('repository set')
EOF
```

The signer stays on its current checkout, which reads the repository from `signer.json` and
already keeps the v1 feed links on `patrick-hudson` (#2560, checked before the window). It moves to a nightly that contains #2781 only after the supervised nightly
below, as an ordinary signer update with Patrick's approval. Set the same value in the
controller's configuration:

```sh
python3 -I - <<'EOF'
import json, os, pathlib
path = pathlib.Path(os.path.expanduser('~/.config/putgd-nightly/config.json'))
config = json.loads(path.read_text())
config['repository'] = 'putgd/put.gd-desktop'
temporary = path.with_suffix('.json.new')
temporary.write_text(json.dumps(config, indent=2) + '\n')
os.chmod(temporary, path.stat().st_mode & 0o777)
os.replace(temporary, path)
print('repository set')
EOF
```

Patrick makes the two replacement fine-grained tokens, each with resource owner `putgd` and
access to `put.gd-desktop` only:

- **d69, `~/.config/putgd-nightly/github-token`** (nightly controller and Imgur canary): Issues
  read and write, and Actions read, because the controller downloads the `ui-catalog` artifact
  with `gh run download`.
- **k72, `~/.config/putgd-stress/github-token`** (weekly stress lane): Issues read and write.

Patrick writes each file himself on its builder, mode 0600, the way
[remote builders](https://github.com/putgd/put.gd-desktop/blob/211c70f1a377b04497d966e2dff934080a62185d/docs/lab/remote-builders.md) shows for the stress token, and revokes the old
tokens afterwards. Never create, copy, print or paste a token in an agent session.

Run the signer once by hand and read its log. With no new release it changes nothing:

```sh
systemctl --user start putgd-signer.service; journalctl --user -u putgd-signer.service -n 30 --no-pager
```

### 6. Build the CI images under putgd

The ghcr.io/putgd/putgd-ci package doesn't exist yet. `package.yml` sets
`permissions: contents: read`, so its token can't read packages, and its container jobs fail
unless the package is public. Dispatching the workflow builds every profile.

```sh
gh workflow run ci-images.yml -R putgd/put.gd-desktop --ref nightly
```

In the 2026-12-20 cutover the package came up public with the first push, because the putgd
organization allows public packages. When the run has pushed its first image, check an
anonymous pull:

```sh
R=putgd/putgd-ci
token=$(curl -fsS "https://ghcr.io/token?scope=repository:$R:pull" | jq -er .token) &&
tag=$(curl -fsS -H "Authorization: Bearer $token" "https://ghcr.io/v2/$R/tags/list" | jq -er '.tags[0]') &&
curl -fsS -o /dev/null -H "Authorization: Bearer $token" \
  -H 'Accept: application/vnd.oci.image.index.v1+json, application/vnd.oci.image.manifest.v1+json, application/vnd.docker.distribution.manifest.v2+json' \
  "https://ghcr.io/v2/$R/manifests/$tag" && echo "anonymous pull ok: $tag"
```

The token is the anonymous pull token GHCR gives anyone. If the package is private the first
request fails with `403`: Patrick then opens the `putgd-ci` package under the organization's
**Packages**, **Package settings → Change visibility → Public**. The API can't change this.

### 7. Merge the code pull request

Wait for step 6's `ci-images.yml` run to succeed. Then close and reopen #2781, which starts a
new `pull_request` run under `putgd/put.gd-desktop` on the same head. Don't rerun an old run: a
rerun replays the event from before the transfer. When `CI` passes, the Sr Manager merges it. Its
push to `nightly` runs CI on `putgd/put.gd-desktop`.


### 8. Supervised nightly

With Patrick's go, and only then:

```sh
gh workflow enable nightly.yml -R putgd/put.gd-desktop
gh workflow run nightly.yml -R putgd/put.gd-desktop --ref nightly
```

Watch it publish, notify put.gd-site, push the flake to Cachix (`nix-cache`), publish map.put.gd
through `putgd-map-publish`, and prune.
Then start the signer timer (`systemctl --user start putgd-signer.timer`) and wait for its
receipt. Then check:

- **Feed:** `https://app.put.gd/update/v1/nightly.json` names the new tag. Its asset URLs
  still start with `https://github.com/patrick-hudson/put.gd-desktop/releases/download/`, and its
  `notesUrl` names `putgd`.
- **Packages:** apt, dnf and pacman on pkg.put.gd carry the new version, signed by the nightly key.
- **Updates:** a current AppImage has no newer version on its own channel, so test updates
  from older ones. On nightly, update the nightly before the supervised one to the new nightly
  with **Download and install**, once by zsync and once by full download. On stable, the
  2026-11-05 stable 26.1105.3906 updates to the current stable, through the old-path links the
  v1 feed still serves.
- **Current builds:** the new nightly AppImage reports itself up to date, its release-notes
  link opens the `putgd` release page, and **Switch to stable** and back works. The new DEB and
  RPM install from pkg.put.gd.

Stable has no new release here. Its feed and old clients keep working through the redirect, and
the practice transfer showed it. The next stable promotion from `putgd` is the first stable to
check the same way.

### 9. Resume

```sh
systemctl --user start putgd-nightly-desktops.timer putgd-imgur-canary.timer
systemctl --user list-timers --all | grep putgd
```

On k72, reinstall the stress wrapper from a checkout of the merged `nightly`:
`sh tools/lab/install-stress-weekly.sh`, as [remote builders](https://github.com/putgd/put.gd-desktop/blob/211c70f1a377b04497d966e2dff934080a62185d/docs/lab/remote-builders.md) shows.
The installer copies the wrapper, which now names `putgd/put.gd-desktop`, and starts
`putgd-stress-weekly.timer` again.

Step 8 turned the scheduled nightly back on. Watch the next scheduled nightly and the
signer run after it.

## After the first full cycle

1. **Remove the old OIDC trust.** In put.gd-site, delete `patrick-hudson` from
   `desktop_owner_ids` in `infra/variables.tf`, read the full plan (only
   `aws_iam_role.map_publish` changes) and apply.
2. **Move the signer** to a nightly that contains #2781 the usual way: stop the timer between
   runs, fast-forward `~/putgd-signer/src`, start the timer.
3. **Update remotes** on the workstation and builders:
   `git remote set-url origin https://github.com/putgd/put.gd-desktop.git`.
4. **Documentation and site.** Switch `README.md`, `docs/` and put.gd-site (its checkout in
   `deploy.yml`, `releases.json`'s `repo`, changelog links) to `putgd` in their own pull
   requests. The redirects keep the old links working until then.
5. **Keep `ghcr.io/patrick-hudson/putgd-ci`** until no branch can still use it, then delete
   it from Patrick's account packages.

## If a check fails

First stop publishing: disable `nightly.yml` and stop `putgd-signer.timer`. That prevents new
publication and changes nothing already published.

**Before the signer publishes the supervised nightly,** pkg.put.gd and both feeds still serve
the versions recorded in step 2. Fix the permission, credential or configuration that failed,
and resume only after its check passes.

**After the signer has published it,** the new nightly is live in `update/v1/nightly.json`,
`dl/nightly/appimage.zsync` and the nightly apt, dnf and pacman repositories. Stable doesn't
change, because the window has no stable release. If installed clients can't update to it:

1. **Roll the nightly feed back.** The `putgd-pkg` bucket is versioned and keeps old object
   versions for 14 days. With the signer timer still stopped, copy back the versions that were
   current in step 2, then invalidate the two distributions that serve them:

   ```sh
   for k in update/v1/nightly.json update/v1/nightly.json.minisig dl/nightly/appimage.zsync; do
     aws s3api list-object-versions --bucket putgd-pkg --prefix "$k" \
       --query "Versions[?Key=='$k'].[Key,VersionId,LastModified,IsLatest]" --output text
   done
   # pick the version whose LastModified is before the supervised nightly, then for each key:
   aws s3api copy-object --bucket putgd-pkg --key "$k" --copy-source "putgd-pkg/$k?versionId=$V"
   aws cloudfront create-invalidation --distribution-id EP85P0MVCKASG --paths '/update/v1/nightly.json*' '/dl/nightly/appimage.zsync'
   aws cloudfront create-invalidation --distribution-id EY4KKRLYNFZ1W --paths '/update/v1/nightly.json*' '/dl/nightly/appimage.zsync'
   ```

   Restore the feed and its `.minisig` together, or clients reject the feed's signature.
   Clients then see the earlier nightly as the newest and are offered nothing.
2. **Leave the package repositories alone.** apt's `InRelease` and pacman's database signature
   cover their whole metadata, and dnf's `repomd.xml` lists the hash of each repodata file.
   Copying back single objects would leave the metadata and the files out of step. The new nightly's packages are signed and verified like
   any other. If the build itself is at fault, fix forward with the next nightly, as with any
   bad nightly. dnf keeps the last three versions (`dnf downgrade putgd`).
3. Keep the signer timer stopped and `nightly.yml` disabled until the cause is fixed. The
   signer records the supervised nightly in `published.json` and skips any release at or below
   that version, so restarting it doesn't rewrite the rolled-back feed. The feed moves again only
   when a newer nightly is released, which is the fix-forward nightly.

Don't transfer the repository back, don't recreate the old path, and never bypass a signature
check.

## Practice transfer, 2026-12-20 UTC

A throwaway public repository, `patrick-hudson/putgd-transfer-rehearsal-2554`, had prerelease
and stable releases with a dummy AppImage, `.zsync` and `SHA256SUMS`, a secret, a variable and an
OIDC probe workflow. We transferred it to `putgd` at 03:17 UTC on 2026-12-20 and deleted it at
03:22 UTC. Both paths then answered `404`.

- Every old URL redirected as the table above says. Asset hashes and range requests matched.
- `gh api` `POST` and `PATCH` through the old path worked. git `ls-remote`, clone and push
  through the old remote worked.
- The token's subject changed to `repo:putgd@368084315/...` with the same repository id, and
  `use_immutable_subject` stayed `true`. The secret and the variable carried over.
- Two real put.gd AppImages ran on d69 in a private Xvfb, before and after the transfer:
  stable 26.1105.3906 (before #2553) and nightly 26.1219.8940. Each ran **Download and
  install** against a local feed that named the original put.gd-desktop path, with
  `PUTGD_UPDATE_RELEASE_URL` aimed at the throwaway's old path. Each fetched `SHA256SUMS`
  through the redirects and stopped at the signature check, as it must for an unsigned dummy
  release. A control run aimed at a missing path failed earlier, with
  `update_sums_unavailable`.
