# put.gd documentation

Find what you are trying to do. Each folder's `README.md` lists its standing
guarantees and every document in it.

| You want to | Go to |
| --- | --- |
| Use the app | [user/](user/README.md): user guide, troubleshooting, failure codes, S3, B2, R2, Google Cloud Storage, Nextcloud, WebDAV, SFTP, Proton Drive and custom uploader destinations |
| Understand the design | [design/](design/README.md): start with [overview](design/overview.md) and [architecture](design/architecture.md) |
| Look up a desktop's behavior | [desktops/](desktops/README.md): Budgie, Cinnamon, GNOME, Hyprland and Plasma adapters |
| Drive it from an agent or the CLI | [automation/](automation/README.md): agent maps, `putgd-cli` and the MCP helper |
| Build or release it | [release/](release/README.md): build instructions, versions, CI, channels and the release runbook |
| Build a branch or reproduce a bug in a disposable Kubernetes container | [Lab guide](https://github.com/putgd/lab/blob/main/docs/bug-checks.md) and [available workloads](https://github.com/putgd/lab/blob/main/docs/workloads.md) |
| Find desktop checks, fixtures or acceptance criteria | [Test harness](https://github.com/putgd/test-harness/blob/trunk/docs/testing/README.md) |
| Check randomized GUI actions or redaction cases | [GUI fuzzing](https://github.com/putgd/test-harness/blob/trunk/docs/testing/gui-fuzz.md) and [redaction tests](https://github.com/putgd/test-harness/blob/trunk/docs/testing/redact-fuzz.md) |
| Isolate storage services and test data | [Storage fixtures](https://github.com/putgd/lab/blob/main/docs/fixture-checks.md#storage-servers) |
| Look up a result | [put.gd-evidence](https://github.com/putgd/put.gd-evidence) |
| Read retired designs and plans | [history/](history/README.md) |

Standing project rules are in [AGENTS.md](../AGENTS.md). README artwork and its
sources are in [readme/sources.md](readme/sources.md).

Follow the [evidence rules](https://github.com/putgd/test-harness/blob/trunk/docs/testing/evidence-retention.md) and keep new results out of this tree. If you have an old
path from an evidence record or an earlier commit, the
[layout change](history/2026-11-docs-layout.md) maps it to the path used at the time.

Six old paths stay as short stubs. Shipped software links to
[package-repositories.md](package-repositories.md),
[verification.md](verification.md) and [release.md](release.md); the put.gd
website links to [cli.md](cli.md), [mcp.md](mcp.md) and
[user-guide.md](user-guide.md).
