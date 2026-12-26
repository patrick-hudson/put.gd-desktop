# Independent PR review loop

Every pull request gets an independent review before it merges, and the
result goes on the pull request as a comment. Macroscope is the only review app installed on
the repository. Answer what it posts, but this loop is the required review. The `sol-loop`
skill runs this document.

The loop makes the change more correct with the fewest edits. Watch for scope creep and push
back on findings that are wrong.

## Who runs it

- The session that will merge the pull request runs it: in a coordinated campaign, the
  coordinator, before each merge. A top-level session that owns its own pull request runs it
  before asking for a merge. A delegated worker does not start reviewers unless its brief says
  to; it hands back and the coordinator runs the loop.
- Use one reviewer per pull request per round by default. Reviewers must not start subagents.
- Run in parallel when it saves time and you judge it worth the cost:
  - **Different pull requests:** review several at once, each with its own loop, ledger,
    worktree and comment. Pull requests that touch the same files are merged one at a time,
    and each later one gets a short round on its rebased diff.
  - **One large or risky pull request:** up to three reviewers in the same round, each with a
    separate focus written into its brief (for example correctness, security and credentials,
    concurrency and recovery). Merge their findings into one ledger with distinct ids, and
    count the round once against the budget. Later rounds go back to one reviewer unless a
    focus still has open findings.

## Budget

- Three rounds by default. Round 1 reviews the whole change. Later rounds check only the
  code changed since the last round and the findings still open.
- Up to five rounds only for security, permissions, credentials, data loss, or
  state/concurrency, while a blocker or should stays open with evidence, or when Patrick asks.
- Stop early when a round returns only nits. A declined nit needs no new round. Every fix,
  documentation included, is reviewed before approval: a small fix gets a short round on just
  the lines it changed.
- Keep a ledger: id, severity, file:line, claim, outcome, and usage if the tool reports it.
  Never guess usage.

## 1. Scope

1. `git fetch origin`, then
   `gh pr view <n> --json baseRefName,headRefName,headRefOid,title,body,files`.
2. Make a worktree of your own at the PR head on a local branch, outside the shared checkout,
   and work inside it from then on. Set `number` and `headRefOid` from the PR first.

   ```sh
   review_root=$(mktemp -d) &&
     git worktree add -b "review/pr-$number" "$review_root/review" "$headRefOid" &&
     cd "$review_root/review" || exit 1
   git rev-parse HEAD   # must print <headRefOid>
   ```

   Never review or fix in the shared checkout. Fixes are
   pushed with `git push origin HEAD:<headRefName>`.
3. Base: `git merge-base HEAD origin/<baseRefName>`. Use the same diff command in every round:
   `git diff <base>..<head>`.
4. State the intent and what is out of scope in one or two sentences, from the PR body and
   its linked issue.
5. Note the checks: the PR's CI result at this head (`gh pr checks <n>`) and any contract
   groups or tests already run. Run every test and build in Kubernetes containers only.
   The workstation is for reading, editing and git. Never run even one test there.
   Use the [harness matrix](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md) for proof and the
   [lab guide](https://github.com/putgd/lab/blob/main/docs/bug-checks.md) for commands.
   Compare claims with the [available workloads](https://github.com/putgd/lab/blob/main/docs/workloads.md).
   Verify exact build and harness identities. A mock or offscreen pass cannot
   establish desktop behavior. Check Intel or AMD GPU use separately from software
   fallback. Hardware the lab does not own stays untested. Retired physical,
   VM, monitor and greeter routes supply no passes. Record missing checks and
   failures explicitly. Use synthetic inputs and sanitized receipts only.
   Review approval never authorizes stable publication. The
   [runbook](../release/release-runbook.md) requires acceptance on the exact files and Patrick's separate approval.

## 2. Select and start the reviewer

Choose the reviewer by who authored the change. The coordinator and the historical
`sol-loop` name do not determine the reviewer. Apply this to code, website and
documentation PRs, including every recheck.

| Author | Reviewer | T3 `target` |
| --- | --- | --- |
| No Gemini 4 Neon author | Gemini 4 Neon | `{"providerInstanceId":"antigravity","model":"gemini-4-neon","options":{"thought_level":"high"}}` |
| Gemini 4 Neon contributed, Claude Opus 5.5 did not | Claude Opus 5.5 | `{"providerInstanceId":"claudeAgent","model":"claude-opus-5-5","options":{"effort":"high"}}` |

Never let a model review its own work. Before every round, check the whole pull request for
contributions by the lead, subagents and coordinator, review fixes included. A previous
round's model choice does not override this rule. A review alone does not count as
authorship, and another thread, provider, account or effort level does not make the same
model independent.

If both Neon and Opus 5.5 contributed, ask Patrick to pick a third model. An explicit
reviewer override from Patrick follows the same independence rule. If authorship is still
unclear after checking the task history, or the selected model is unavailable, stop and
report the blocker instead of silently switching models.

Patrick allows implementation and planning material to be sent to Anthropic for review. That
does not choose who implements a change. Send any reviewer only the code and specification
the review needs, never secrets or users' payloads.

1. Confirm the selected model in this thread's `orchestrator_capabilities` result.
   Look it up once before the first delegation, then only after an error or a user-named
   provider change. Record the provider, model, effort and service tier when set for each round.
2. Every round is a new `delegate_task` with `role: "review"`, `mode: "async"`,
   `isolation: "worktree"`, a new `clientRequestId` and the selected `target`.
   Save the `taskId`. T3 prepares the
   reviewer's checkout, but from the caller's commit, which may be stale, so the brief has the
   reviewer fetch and move to the reviewed head and check it. Never prepare the reviewer's
   checkout in the shell, and never use `t3_thread_send`, `create_threads` or
   `t3_thread_launch` for a review round.
3. Don't edit the scoped files while a round runs. Wait for the completion notice; don't poll,
   and don't start another reviewer beyond the parallel reviews allowed under "Who runs it".
   When a round has several reviewers, wait for all of them before merging their findings,
   editing the scoped files or declaring approval. A timeout, error or empty reply is not approval: cancel
   it, check it stopped, and restart with the ledger.

Round 1 brief (a delegated child has no history):

```
Review only. Do not edit, commit, push, comment on GitHub, or start subagents.
PR: <url>  Base: <sha>  Head: <sha>
First, in your own checkout: git fetch origin && git switch --detach <head> && git rev-parse HEAD
(it must print <head>; stop and say so if it doesn't). Touch no other checkout.
Read only. Run no tests or product code here. Assess supplied Kubernetes evidence and flag gaps.
Intent: <intent>  Out of scope: <scope>  Checks: <results>
See: git diff <base>..<head>; read AGENTS.md and the docs the change touches.
Read the surrounding code. Find bugs, broken callers, and mismatches with the intent and with
put.gd's documented design (docs/design/). Skip style unless it hides a bug. Hold to the
smallest change: flag code, tests or guards the intent does not need. Judge severity by
impact, evidence and scope, not by how often a case happens: a rare path that leaks a
credential, loses data or corrupts state is still a blocker. Other paths with minor impact,
small performance costs and extra compatibility are nits.
blocker = the intended case is wrong, or any security, credential, data-loss or corruption bug
the change introduces. should = a real bug callers will hit, in scope. nit = the rest.
Reply in plain English:
VERDICT: APPROVE or CHANGES
S1 [blocker|should|nit] <file>:<line> <claim>. Fix: <suggestion>   (stable ids across rounds)
```

## 3. Answer the findings

Check each finding and its severity yourself, by impact, evidence and scope. Another path or
a small cost with minor impact is a nit whatever label it came with. A rare case that leaks a
credential, loses data or corrupts state keeps its severity.

- **Agree:** make the smallest fix. Prefer deleting or narrowing code over a new lock, cache,
  helper or option. Fix the case that happened. Add one focused test that fails without the
  fix when the bug would be silent and costly ([testing](https://github.com/putgd/test-harness/blob/trunk/docs/testing/README.md)).
- **Disagree:** say why, with evidence (file:line, a test, output).
- **Out of scope or nit:** decline in one line. A real bug outside the change becomes a
  GitHub issue, and whoever files it fixes it.

Commit fixes on the PR branch in the worktree, run the checks the fix needs
([contract groups](../release/ci.md#jobs), in Kubernetes jobs), and keep documentation fixes in the separate docs pull
request. Check `git diff --shortstat <base>..HEAD`; if review grew the change, cut first. Don't
agree just to end the loop.

## 4. Next round

Start one only if budget remains and a blocker or should is open, behaviour code changed, or
the approval doesn't cover the current diff. Send the round 1 brief with the new head, the
ledger (`fixed: <id> in <sha>`, `disagree: <id> <evidence>`, `declined: <id> <reason>`), and the
change since the last round. Tell the reviewer to look only at open ids and changed code and to mark
each old id `resolved` or `still open: <reason>`.

## 5. Stop, comment and merge

- **Agreed:** APPROVE on the current diff, no blocker or should open, and no concern of your
  own.
- **Stuck:** an item stays disputed after two replies, or the budget ends. Budget end is not
  approval. Show both sides in two or three lines each; Patrick decides.

Use the Kubernetes lab for local verification and report any gaps. The required CI
check and independent review still apply to each new head.

Push fixes to the PR branch (`git push origin HEAD:<headRefName>`) and wait for CI. In T3, call
`watch_pull_request` and end the turn; the watch wakes you (no sleep, loops or `gh --watch`).
Outside T3, use `gh run watch <id> --interval 60 --exit-status`. Before merging, check that
the required `CI` summary passed at the reviewed head (`gh pr checks <n>`), then
`unwatch_pull_request`.

Always post one comment on the pull request when the loop ends, approved or not, with
`gh pr comment <n> --body-file <file>`. Write it in plain English
([PR and issue writing](pr-and-issue-writing.md)) and starting with the attribution note from
[Leaving comments on GitHub](github-comments.md). `<writer model>` is the model posting the
comment (usually the coordinator). Identify the actual reviewer separately.

```markdown
> [!NOTE]
> 🤖 **<writer model> responding on behalf of Patrick Hudson**

**<reviewer model> review: approved** (or: **changes still open** / **disputed, needs a decision**)

Reviewed head `<sha>` against `<base>` in <N> rounds with <reviewer model> on <effort> (include the service tier when set).

| ID | Severity | Where | Finding | Outcome |
|---|---|---|---|---|
| S1 | should | `src/app/X.cpp:120` | A cancelled retry marks an unknown upload failed. | Fixed in `<sha>`; added a test that fails without it. |
| S2 | nit | `tools/lab/y.py:40` | Unused import. | Declined: outside this change. |

**Checks.** Give the CI status at `<sha>`, Kubernetes job results and untested scope.

**Follow-ups.** #1234 (filed for S4, outside this change).
```

If no findings came back, say so in one line under the heading. If the loop is stuck, give
both sides of each disputed item.

A pull request merges only when the selected reviewer has approved its current head and the
latest review summary records that approval. A push starts a new loop. Apply section 2, review
the new commits, and post a new comment.
Docs-only pull requests start with a single round, plus a short round on any fix.

Remove the review worktree when the pull request is merged or closed.
