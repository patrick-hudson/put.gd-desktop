# Design

How put.gd works today: processes, contracts, formats and features. Start with
the [overview](overview.md) and [architecture](architecture.md).

## Guarantees

- One resident owns accepted work. Closing a window does not cancel an accepted upload.
- Acquire → immutable artifact → archive/upload → history → link copy is the shared path for finalized content.
- Shared core, GUI, history and platform contracts are provider-neutral; AWS headers stay under `src/storage/s3/`.
- Preview, editing, Save a copy, cancellation and restart never authorize a recording's upload. Only explicit Upload admits a validated export to `OperationService`.
- Recovery marks interrupted uploads unknown and never automatically publishes. Local-only actions never call a provider.
- Clipboard acquisition never fetches URLs.
- Configuration and journals contain references, never secret inputs.
- Update checks install nothing without the user.
- The anonymous version count sends only the version and five booleans, with no identifier, and stops for the UTC day after its first successful answer (a failed request is retried hourly, so a lost answer can count twice); app.put.gd keeps no request and no IP address. A setting, `PUTGD_VERSION_COUNT=0` or `/etc/putgd/version-count-off` turns off the resident's counts.
- The idle target is 40 MiB RSS for the resident and any surviving product helpers after work drains.
- The synthetic UI catalog and widget tests establish design and widget behavior only.
- Windows and Flatpak are out of scope.
- A file meant to be encrypted never uploads unencrypted, with no exceptions. A file put.gd can't encrypt fails before anything is sent, and the user turns off Encrypt to upload it as an ordinary link. The resident never maps libcrypto: `putgd-cli` encrypts every file, and it is the only put.gd component that verifies the page before decrypting (the pinned viewer decrypts in the browser), and the key leaves the computer only in the link's fragment.
- Every string a person or an agent reads comes from the English catalog in `src/strings/en/`, except log lines, codes and keys, MCP tool descriptions, the pinned encrypted viewer and `.desktop`/AppStream files. An `en.cat` that is missing, damaged or fails the build checks (fingerprint and slot count) falls back to the English compiled into each program.
- Text is recognized only on an explicit action, and nothing recognized is stored. Recognition runs only in the temporary `putgd-ocr` helper, so the resident and `putgd-ui` never link or load Tesseract, Leptonica or ZXing-cpp.

## Documents

- [put.gd today](overview.md): the features, executables, pipeline and where to read next.
- [Architecture](architecture.md): process boundaries and the contracts shared by GUI, hotkeys and agent clients.
- [Resident memory strategy](memory-strategy.md): the idle target and what keeps the resident small.
- [UI process protocol](ui-process-protocol.md): the resident's supervision of `putgd-ui` and its command transport.
- [UI process state](ui-process-state.md): the `putgd-ui` view state contract.
- [Temporary image worker](image-worker.md): the source contract of `putgd-ui --image-job`.
- [Storage provider contract](storage-providers.md): what a `StorageProvider` must do.
- [Screen recording](recording.md): the recording contract, helper, review, export and packages.
- [Scrolling capture](scroll-capture.md): a region scrolled with injected wheel events and stitched into one tall image: the helper session, frames and injectors per desktop, the control loop, proof rules, limits and end reasons.
- [Image editor](image-editor.md): the Capture region & edit workflow, privacy boundaries and agent control.
- [Encrypted links](encrypted-links.md): end-to-end encrypted uploads in a self-decrypting page: the threat table, format version 1, keys, the pinned viewer and its CSP, the one-page and two-file forms, the `putgd-cli` encryption helper, pipeline rules, History and Forget key, the Test check, per-destination support and testing.
- [Albums (Share as one page)](share-as-one-page.md): several History items or images from this computer as one ordered, captioned album behind one link, plain or encrypted: the bundle format, the plain form, the page job, the draft-owned copies of local images, the one draft (the unfinished album) and its compare-and-swap sharing, the composer and its launchers, per-destination support, deleting, History and the agent contract.
- [Capture style](capture-style.md): padding, a backdrop, rounded corners and a shadow around still captures, off by default; presets, geometry, the image-job `style` task, the editor's Style tool and originals.
- [Text recognition and QR codes](text-recognition.md): Copy text from a capture, the editor's text tools and Quick redact (its five kinds, the account's name and the user's saved list), History's Copy text and Show QR code, the confined `putgd-ocr` helper, untrusted content, languages, the clipboard rules and the agent contract.
- [Capture monitor, delay and repeat](capture-delay.md): the monitor under the pointer, the capture countdown and Repeat last region.
- [File dialogs](file-dialogs.md): open, save and folder dialogs through `putgd::FileDialog`.
- [File manager upload](file-manager-upload.md): **Upload with put.gd** from a file manager.
- [Updates](updates.md): the daily check, feed contract and per-format update paths.
- [Anonymous version count](version-count.md): exactly what is sent once a day, its switches (Settings, environment, the machine-wide file, build options), the lab guard, the server's counters and how no IP address is stored.
- [Logs and diagnostics](diagnostics.md): persistent logs, retention, unclean exits and diagnostics packages.
- [Configuration](configuration.md): `config.json`, its folders and its fields.
- [Credentials](credentials.md): credential references, secret storage and unlock.
- [Appearance and themes](appearance.md): System, Dark and Light, theme tokens and tray tint.
- [Clipboard after quitting](clipboard-keeper.md): the helper that holds a copied result on Budgie and Hyprland.
- [Design manifesto](design-manifesto.md): Rams' ten principles, the Pragmatic Design Manifesto, the interaction sources (Nielsen, Calm Technology, Raskin, Cooper), accessibility where it makes sense and the twelve-item review list that UI design work and UI design reviews, council reviews included, are judged against.
- [Visual language](visual-language.md): the desktop visual language, its shared implementation, and the rule that the wheel over a closed control scrolls the page instead of changing the value.
- [Interface wording](voice.md): the voice guide for titles, status lines, tooltips, notifications, errors, Settings descriptions and dialogs.
- [Interface strings](strings.md): the English catalog, its generator, how `en.cat` loads and falls back, what each program without Qt gets, what stays out of the catalog, the CI check, and how to add or change a string.
- [UI catalog](ui-catalog.md): `putgd-ui-catalog` and the complete render CI publishes.
