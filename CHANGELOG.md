# Changelog

All notable changes to put.gd, newest first. The format is based on
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/). put.gd uses calendar
versions `YY.MDD.N`: the UTC date of the released commit (month times 100 plus
day) and its commit count.

`tools/releases/promote.py --open` writes the `[Unreleased]` section from the
pull requests merged since the previous stable release, curated in its
`changelog: next stable release` pull request. Once the stable release is
published, `promote.py --finalize vYY.MDD.N` names the section after it; the
date is the day it was published.

## [Unreleased]

### Added

- Copy a selected region's image to the clipboard without saving or uploading it ([#2185](https://github.com/patrick-hudson/put.gd-desktop/pull/2185)), closes [#2178](https://github.com/patrick-hudson/put.gd-desktop/issues/2178)
- Copy upload links as Markdown or HTML ([#2187](https://github.com/patrick-hudson/put.gd-desktop/pull/2187)), closes [#2180](https://github.com/patrick-hudson/put.gd-desktop/issues/2180)
- Drag a row or tile out as its local file, or as its link ([#2188](https://github.com/patrick-hudson/put.gd-desktop/pull/2188)), closes [#2182](https://github.com/patrick-hudson/put.gd-desktop/issues/2182)
- Open a scrolling capture in the editor from the tray and action bar ([#2190](https://github.com/patrick-hudson/put.gd-desktop/pull/2190)), closes [#2183](https://github.com/patrick-hudson/put.gd-desktop/issues/2183)
- Put.gd builds and opens one-page links holding several items, plain or encrypted ([#2191](https://github.com/patrick-hudson/put.gd-desktop/pull/2191))
- Share History items as one page from the resident, putgd-cli and MCP ([#2192](https://github.com/patrick-hudson/put.gd-desktop/pull/2192))
- Share several History items as one page from a composer window ([#2193](https://github.com/patrick-hudson/put.gd-desktop/pull/2193))
- Share several History items as one ordered, captioned page behind one link ([#2217](https://github.com/patrick-hudson/put.gd-desktop/pull/2217)), closes [#2179](https://github.com/patrick-hudson/put.gd-desktop/issues/2179)
- Settings, Hotkeys and History use the room of a wide window ([#2256](https://github.com/patrick-hudson/put.gd-desktop/pull/2256))
- Shared albums keep pictures in shape and zoom where you point, in a redesigned page ([#2298](https://github.com/patrick-hudson/put.gd-desktop/pull/2298))
- Put every capture and upload on the action bar and tray, and make albums from images on this computer ([#2300](https://github.com/patrick-hudson/put.gd-desktop/pull/2300))
- Group hotkeys by task, show desktop changes, and add missing actions ([#2327](https://github.com/patrick-hudson/put.gd-desktop/pull/2327)), closes [#2330](https://github.com/patrick-hudson/put.gd-desktop/issues/2330)
- Add Google Cloud Storage destination ([#2340](https://github.com/patrick-hudson/put.gd-desktop/pull/2340)), closes [#2339](https://github.com/patrick-hudson/put.gd-desktop/issues/2339)
- Consolidate system tray menu into depth-1 submenus ([#2343](https://github.com/patrick-hudson/put.gd-desktop/pull/2343)), closes [#2342](https://github.com/patrick-hudson/put.gd-desktop/issues/2342)
- Add Google Drive destination ([#2347](https://github.com/patrick-hudson/put.gd-desktop/pull/2347)), closes [#2346](https://github.com/patrick-hudson/put.gd-desktop/issues/2346)
- Wire built-in Google Drive OAuth client into package builds ([#2352](https://github.com/patrick-hudson/put.gd-desktop/pull/2352))
- Add Folio upload menu plugin and Omarchy 4.6 right-click test ([#2356](https://github.com/patrick-hudson/put.gd-desktop/pull/2356))
- Add Dropbox destination ([#2363](https://github.com/patrick-hudson/put.gd-desktop/pull/2363)), closes [#2359](https://github.com/patrick-hudson/put.gd-desktop/issues/2359)
- Add engine-agnostic recognition seam and ONNX Runtime packaging ([#2367](https://github.com/patrick-hudson/put.gd-desktop/pull/2367))
- Add pure-C++ PaddleOCR PP-OCRv5 engine backend in putgd-ocr ([#2369](https://github.com/patrick-hudson/put.gd-desktop/pull/2369))
- Add PaddleOCR model downloader, Settings UI and unified engine wiring ([#2370](https://github.com/patrick-hudson/put.gd-desktop/pull/2370))
- Upgrade PaddleOCR to PP-OCRv6 Tiny with concurrent recognition and cold-start overlap ([#2373](https://github.com/patrick-hudson/put.gd-desktop/pull/2373))
- Upload to your own self-hosted Uguu server ([#2395](https://github.com/patrick-hudson/put.gd-desktop/pull/2395))
- Add Catbox and Litterbox destinations and warn about upload limits before Upload ([#2399](https://github.com/patrick-hudson/put.gd-desktop/pull/2399))
- Send what an image-only destination refuses to the destination it names for other uploads ([#2413](https://github.com/patrick-hudson/put.gd-desktop/pull/2413))
- Upload to Imgur through your own browser, and delete from History ([#2417](https://github.com/patrick-hudson/put.gd-desktop/pull/2417))
- Set up an Imgur destination and choose where its other uploads go in Destinations ([#2452](https://github.com/patrick-hudson/put.gd-desktop/pull/2452))
- Upload through Chromium, Chrome, Brave, Edge and Vivaldi installed from Flathub ([#2475](https://github.com/patrick-hudson/put.gd-desktop/pull/2475)), closes [#2471](https://github.com/patrick-hudson/put.gd-desktop/issues/2471)
- Every interface string comes from one English catalog loaded at startup ([#2482](https://github.com/patrick-hudson/put.gd-desktop/pull/2482))
- Send an anonymous version count once a day, with a switch to turn it off ([#2505](https://github.com/patrick-hudson/put.gd-desktop/pull/2505))
- Widen the recording review window into a five-band workbench ([#2518](https://github.com/patrick-hudson/put.gd-desktop/pull/2518))
- Dim outside the selected region in ready state ([#2526](https://github.com/patrick-hudson/put.gd-desktop/pull/2526)), closes [#2521](https://github.com/patrick-hudson/put.gd-desktop/issues/2521)
- Expose putgd and putgd-cli commands in ~/.local/bin ([#2541](https://github.com/patrick-hudson/put.gd-desktop/pull/2541)), closes [#2530](https://github.com/patrick-hudson/put.gd-desktop/issues/2530)
- Keep Redact and Blur sticky and expand timeline into multiple lanes ([#2544](https://github.com/patrick-hudson/put.gd-desktop/pull/2544)), closes [#2536](https://github.com/patrick-hudson/put.gd-desktop/issues/2536), [#2538](https://github.com/patrick-hudson/put.gd-desktop/issues/2538)
- Offer a compact Silver layout and browse History in a filmstrip ([#2547](https://github.com/patrick-hudson/put.gd-desktop/pull/2547))
- Draw and time annotations in video review ([#2549](https://github.com/patrick-hudson/put.gd-desktop/pull/2549)), closes [#2537](https://github.com/patrick-hudson/put.gd-desktop/issues/2537)
- Give put.gd a Folded P icon and native 16 and 22 px frames ([#2552](https://github.com/patrick-hudson/put.gd-desktop/pull/2552)), closes [#2551](https://github.com/patrick-hudson/put.gd-desktop/issues/2551)
- Choose the main capture button in Silver ([#2563](https://github.com/patrick-hudson/put.gd-desktop/pull/2563))
- Choose and copy separate photo and video annotation defaults ([#2571](https://github.com/patrick-hudson/put.gd-desktop/pull/2571)), closes [#2570](https://github.com/patrick-hudson/put.gd-desktop/issues/2570)
- Keep thumbnails when the detailed preview cache fills ([#2573](https://github.com/patrick-hudson/put.gd-desktop/pull/2573)), closes [#2569](https://github.com/patrick-hudson/put.gd-desktop/issues/2569)
- Open Silver by default and keep saved layout choices ([#2603](https://github.com/patrick-hudson/put.gd-desktop/pull/2603)), closes [#2602](https://github.com/patrick-hudson/put.gd-desktop/issues/2602)
- Read text offline with PaddleOCR by default ([#2605](https://github.com/patrick-hudson/put.gd-desktop/pull/2605)), closes [#2601](https://github.com/patrick-hudson/put.gd-desktop/issues/2601)
- Keep seven days of nightly packages and verify backups before expiry ([#2615](https://github.com/patrick-hudson/put.gd-desktop/pull/2615))
- Back up verified nightly fixture images and worker summaries ([#2617](https://github.com/patrick-hudson/put.gd-desktop/pull/2617))

### Fixed

- A running put.gd completes the file manager menu when a package changes, and keeps Upload encrypted beside an older package ([#2181](https://github.com/patrick-hudson/put.gd-desktop/pull/2181)), closes [#2138](https://github.com/patrick-hudson/put.gd-desktop/issues/2138)
- Stop flagging letter-prefixed order IDs and CSV cells as phone numbers ([#2184](https://github.com/patrick-hudson/put.gd-desktop/pull/2184))
- Mark the outcome unknown when a reply is lost after the request reached put.gd ([#2201](https://github.com/patrick-hudson/put.gd-desktop/pull/2201))
- Make storage, keychain and helper errors name the real cause, and refuse Encrypted links unlock where the card offers none ([#2202](https://github.com/patrick-hudson/put.gd-desktop/pull/2202))
- Count every link Copy result copied in its notice ([#2208](https://github.com/patrick-hudson/put.gd-desktop/pull/2208)), closes [#2207](https://github.com/patrick-hudson/put.gd-desktop/issues/2207)
- Release Shift after typing over RFB so later wheel turns scroll ([#2209](https://github.com/patrick-hudson/put.gd-desktop/pull/2209))
- A plain page shows its first items even when the page is rendered only once ([#2211](https://github.com/patrick-hudson/put.gd-desktop/pull/2211))
- Copy a WebDAV link without a Link address as a plain link, and keep backslashes in Markdown links ([#2218](https://github.com/patrick-hudson/put.gd-desktop/pull/2218))
- The composer saves its draft and agents can drive page actions ([#2220](https://github.com/patrick-hudson/put.gd-desktop/pull/2220))
- Show warnings, errors, confirmations and help as put.gd dialogs, not desktop-framed Qt boxes ([#2221](https://github.com/patrick-hudson/put.gd-desktop/pull/2221))
- Tier 1 tray menu cell accepts Copy image from region and Capture scrolling region & edit ([#2224](https://github.com/patrick-hudson/put.gd-desktop/pull/2224))
- Keep the copied link after Quit on Hyprland when the keeper starts before put.gd lets go ([#2229](https://github.com/patrick-hudson/put.gd-desktop/pull/2229))
- Omarchy's tray menu cell reads a row the host cut short with an ellipsis as that row, not a repeat ([#2231](https://github.com/patrick-hudson/put.gd-desktop/pull/2231))
- Omarchy's tray menu cell scrolls and reads again until it has read every row ([#2234](https://github.com/patrick-hudson/put.gd-desktop/pull/2234))
- Keep redactions, reviewed drafts and pinned sources safe (Sol round 1) ([#2235](https://github.com/patrick-hudson/put.gd-desktop/pull/2235))
- Keep covers through cancels, hold cleanup while a draft pins, refuse a share the draft outgrew (Sol round 2) ([#2239](https://github.com/patrick-hudson/put.gd-desktop/pull/2239))
- A cover that can't be kept never restores the original; images load when Download is focused early (Sol round 3) ([#2241](https://github.com/patrick-hudson/put.gd-desktop/pull/2241))
- Delete warnings never overpromise; Edit page loads with a lost redacted copy (Sol round 4) ([#2242](https://github.com/patrick-hudson/put.gd-desktop/pull/2242))
- Tab from the details' close button reaches the preview ([#2243](https://github.com/patrick-hudson/put.gd-desktop/pull/2243)), closes [#2240](https://github.com/patrick-hudson/put.gd-desktop/issues/2240)
- A page's first-screen items load in screenshots and previews again, plain or encrypted ([#2244](https://github.com/patrick-hudson/put.gd-desktop/pull/2244))
- A page item the browser can't read keeps only its Save to file message ([#2245](https://github.com/patrick-hudson/put.gd-desktop/pull/2245))
- Tab stops only on controls a user can see in History ([#2249](https://github.com/patrick-hudson/put.gd-desktop/pull/2249)), closes [#2248](https://github.com/patrick-hudson/put.gd-desktop/issues/2248)
- Find split and file-chooser dialogs; two identical cut tray lines are a repeat ([#2250](https://github.com/patrick-hudson/put.gd-desktop/pull/2250))
- Show Ctrl+Shift+1 in the tray's hotkey hints, not KDE's Ctrl+! ([#2251](https://github.com/patrick-hudson/put.gd-desktop/pull/2251))
- Release a desktop lock after the host is put back on its newest published package ([#2253](https://github.com/patrick-hudson/put.gd-desktop/pull/2253)), closes [#2252](https://github.com/patrick-hudson/put.gd-desktop/issues/2252)
- Keep a draft's sources when their pin lookup fails, and keep draft text out of the error log ([#2255](https://github.com/patrick-hudson/put.gd-desktop/pull/2255))
- Keep a destination's name whole at large text and History's details inside their pane ([#2259](https://github.com/patrick-hudson/put.gd-desktop/pull/2259)), closes [#2258](https://github.com/patrick-hudson/put.gd-desktop/issues/2258)
- Ui.encryptedLinks reads a change made elsewhere before it acts ([#2264](https://github.com/patrick-hudson/put.gd-desktop/pull/2264))
- A control reached by Tab stays in view while the details settle ([#2267](https://github.com/patrick-hudson/put.gd-desktop/pull/2267))
- Refuse a share to a destination changed since Share, keep rows by ID in the composer, and keep the window alive on a late answer ([#2276](https://github.com/patrick-hudson/put.gd-desktop/pull/2276))
- A saved draft change answers from its own commit, so a retried add never adds items twice ([#2280](https://github.com/patrick-hudson/put.gd-desktop/pull/2280)), closes [#2279](https://github.com/patrick-hudson/put.gd-desktop/issues/2279)
- An older add's notices go next to a newer add's instead of replacing them ([#2286](https://github.com/patrick-hudson/put.gd-desktop/pull/2286)), closes [#2285](https://github.com/patrick-hudson/put.gd-desktop/issues/2285)
- Copy link after each upload copies each file's link when several files upload together ([#2290](https://github.com/patrick-hudson/put.gd-desktop/pull/2290)), closes [#2289](https://github.com/patrick-hudson/put.gd-desktop/issues/2289)
- Show each file of a multi-file upload as its own History row ([#2293](https://github.com/patrick-hudson/put.gd-desktop/pull/2293)), closes [#2287](https://github.com/patrick-hudson/put.gd-desktop/issues/2287), [#2289](https://github.com/patrick-hudson/put.gd-desktop/issues/2289)
- Share as one page opens in put.gd's own frame, sized to its items, with History's file names ([#2294](https://github.com/patrick-hudson/put.gd-desktop/pull/2294)), closes [#2288](https://github.com/patrick-hudson/put.gd-desktop/issues/2288)
- Keep Cancel on a failed file during a queued Retry when a skipped file kept a stale phase ([#2297](https://github.com/patrick-hudson/put.gd-desktop/pull/2297)), closes [#2296](https://github.com/patrick-hudson/put.gd-desktop/issues/2296)
- Show every Tier 1 guest on the workstation display wall and remove it at retirement ([#2302](https://github.com/patrick-hudson/put.gd-desktop/pull/2302)), closes [#2200](https://github.com/patrick-hudson/put.gd-desktop/issues/2200)
- Expect Upload encrypted files… in Tier 1's tray menu where the file manager's encrypted entry shows ([#2303](https://github.com/patrick-hudson/put.gd-desktop/pull/2303))
- Click Upload clipboard in Tier 1 now that the button has a ▾ menu ([#2304](https://github.com/patrick-hudson/put.gd-desktop/pull/2304))
- Keep GNOME's tray menu up to date when a change is found as it opens ([#2306](https://github.com/patrick-hudson/put.gd-desktop/pull/2306))
- Keep reading saved keychain credentials when a secret-service session can't decrypt ([#2308](https://github.com/patrick-hudson/put.gd-desktop/pull/2308)), closes [#2305](https://github.com/patrick-hudson/put.gd-desktop/issues/2305)
- Stop turning off other GNOME extensions when put.gd runs with its own XDG_CONFIG_HOME ([#2309](https://github.com/patrick-hudson/put.gd-desktop/pull/2309)), closes [#2307](https://github.com/patrick-hudson/put.gd-desktop/issues/2307)
- Stop the Proton session check failing on KDE's keychain fault with an old lab app ([#2315](https://github.com/patrick-hudson/put.gd-desktop/pull/2315)), closes [#2313](https://github.com/patrick-hudson/put.gd-desktop/issues/2313)
- Stop link password saves failing about 1 in 300 times on KDE ([#2318](https://github.com/patrick-hudson/put.gd-desktop/pull/2318)), closes [#2314](https://github.com/patrick-hudson/put.gd-desktop/issues/2314)
- A large album says "Opening…" while it downloads, not that it didn't load ([#2320](https://github.com/patrick-hudson/put.gd-desktop/pull/2320))
- Say "log out and back in" when GNOME runs an older put.gd extension than the installed one ([#2325](https://github.com/patrick-hudson/put.gd-desktop/pull/2325))
- Close the editor cleanly when a capture is decided during a false-alarm report ([#2328](https://github.com/patrick-hudson/put.gd-desktop/pull/2328)), closes [#1889](https://github.com/patrick-hudson/put.gd-desktop/issues/1889)
- Stop Quick redact photo-noise key runs and KPI-metric phone false alarms ([#2333](https://github.com/patrick-hudson/put.gd-desktop/pull/2333)), closes [#2331](https://github.com/patrick-hudson/put.gd-desktop/issues/2331), [#2332](https://github.com/patrick-hudson/put.gd-desktop/issues/2332)
- Stop requiring restart after external AppImage updates ([#2335](https://github.com/patrick-hudson/put.gd-desktop/pull/2335)), closes [#2334](https://github.com/patrick-hudson/put.gd-desktop/issues/2334)
- Keep login startup and file-manager entries when Gear Lever renames to put.gd.appimage ([#2338](https://github.com/patrick-hudson/put.gd-desktop/pull/2338)), closes [#2337](https://github.com/patrick-hudson/put.gd-desktop/issues/2337)
- Harden sign-out/refresh coordination and re-added destination History actions ([#2350](https://github.com/patrick-hudson/put.gd-desktop/pull/2350)), closes [#2349](https://github.com/patrick-hudson/put.gd-desktop/issues/2349)
- Bind Omarchy live admission to the omarchy-hyprland-20261206 golden ([#2354](https://github.com/patrick-hudson/put.gd-desktop/pull/2354))
- Include squash-merged pull requests in changelogs ([#2366](https://github.com/patrick-hudson/put.gd-desktop/pull/2366))
- Wait on concurrent SQLite writes during share updates and stabilize dropbox_integration ([#2372](https://github.com/patrick-hudson/put.gd-desktop/pull/2372)), closes [#2368](https://github.com/patrick-hudson/put.gd-desktop/issues/2368)
- Keep Renovate postUpgradeTasks on docs/user/s3.md so AWS SDK refreshes pins ([#2379](https://github.com/patrick-hudson/put.gd-desktop/pull/2379))
- Show hotkey rows side by side on the first view of the Hotkeys page ([#2381](https://github.com/patrick-hudson/put.gd-desktop/pull/2381))
- Say the PaddleOCR model isn't downloaded, and start its download when PaddleOCR is chosen ([#2383](https://github.com/patrick-hudson/put.gd-desktop/pull/2383))
- Name the PaddleOCR model folder without its resolved path in error messages ([#2386](https://github.com/patrick-hudson/put.gd-desktop/pull/2386))
- Keep the side panes of a multi-pane window clean in scrolling captures ([#2393](https://github.com/patrick-hudson/put.gd-desktop/pull/2393))
- Upload to Backblaze B2's S3 endpoint and other services that refuse conditional headers ([#2401](https://github.com/patrick-hudson/put.gd-desktop/pull/2401)), closes [#2398](https://github.com/patrick-hudson/put.gd-desktop/issues/2398)
- Auto-scroll moves a chat pane whose first wheel point is over a fixed side pane ([#2411](https://github.com/patrick-hudson/put.gd-desktop/pull/2411)), closes [#2408](https://github.com/patrick-hudson/put.gd-desktop/issues/2408)
- Revoke leftover Proton share links and settle links on every exit path ([#2415](https://github.com/patrick-hudson/put.gd-desktop/pull/2415)), closes [#2412](https://github.com/patrick-hudson/put.gd-desktop/issues/2412)
- Keep Catbox and Dropbox choice rows at one line per explanation ([#2418](https://github.com/patrick-hudson/put.gd-desktop/pull/2418)), closes [#2403](https://github.com/patrick-hudson/put.gd-desktop/issues/2403)
- Send people to the Destinations tab, not Settings → Destinations ([#2421](https://github.com/patrick-hudson/put.gd-desktop/pull/2421)), closes [#2420](https://github.com/patrick-hudson/put.gd-desktop/issues/2420)
- Let Hyprland's pick see a dialog drawn over a full-screen window ([#2434](https://github.com/patrick-hudson/put.gd-desktop/pull/2434)), closes [#2433](https://github.com/patrick-hudson/put.gd-desktop/issues/2433)
- Keep title bars, input bars and the desktop edge out of the page in scrolling captures of dark windows ([#2440](https://github.com/patrick-hudson/put.gd-desktop/pull/2440)), closes [#2390](https://github.com/patrick-hudson/put.gd-desktop/issues/2390)
- Show why Tier 1 refused a live cell instead of a missing receipt ([#2441](https://github.com/patrick-hudson/put.gd-desktop/pull/2441)), closes [#2439](https://github.com/patrick-hudson/put.gd-desktop/issues/2439)
- Refusals before sending say "Upload didn't start" and stay in History, and one oversized file no longer stops the rest ([#2443](https://github.com/patrick-hudson/put.gd-desktop/pull/2443)), closes [#2427](https://github.com/patrick-hudson/put.gd-desktop/issues/2427), [#2428](https://github.com/patrick-hudson/put.gd-desktop/issues/2428), [#2429](https://github.com/patrick-hudson/put.gd-desktop/issues/2429), [#2430](https://github.com/patrick-hudson/put.gd-desktop/issues/2430)
- Settings, History, the tray, Hyprland and GNOME stop finding things by their visible text ([#2453](https://github.com/patrick-hudson/put.gd-desktop/pull/2453))
- Stop the clipboard helper blocking on an unread stdout pipe ([#2455](https://github.com/patrick-hudson/put.gd-desktop/pull/2455)), closes [#2454](https://github.com/patrick-hudson/put.gd-desktop/issues/2454)
- Don't draw the first screen's input bar again below the first screen ([#2460](https://github.com/patrick-hudson/put.gd-desktop/pull/2460))
- Refuse an encrypted capture before capturing where the destination can't encrypt ([#2469](https://github.com/patrick-hudson/put.gd-desktop/pull/2469)), closes [#2464](https://github.com/patrick-hudson/put.gd-desktop/issues/2464)
- Follow Other uploads only on destinations that take only some types ([#2472](https://github.com/patrick-hudson/put.gd-desktop/pull/2472)), closes [#2465](https://github.com/patrick-hudson/put.gd-desktop/issues/2465)
- Keep capture_preparation_x11 passing under the sanitizers after the fontconfig warm-up ([#2474](https://github.com/patrick-hudson/put.gd-desktop/pull/2474))
- Importing a ShareX uploader names a still-default destination again after switching away ([#2485](https://github.com/patrick-hudson/put.gd-desktop/pull/2485))
- Uploads through an unsandboxed browser no longer fail with "doesn't accept this type of file" ([#2489](https://github.com/patrick-hudson/put.gd-desktop/pull/2489))
- Tier 1 Proton cleanup finishes an unknown share link, then revokes it ([#2494](https://github.com/patrick-hudson/put.gd-desktop/pull/2494)), closes [#2493](https://github.com/patrick-hudson/put.gd-desktop/issues/2493)
- Track snap-scrolling video feeds without black patches or hollowed sidebars ([#2516](https://github.com/patrick-hudson/put.gd-desktop/pull/2516)), closes [#2510](https://github.com/patrick-hudson/put.gd-desktop/issues/2510)
- Skip NVIDIA DRM nodes for VA-API decode and export ([#2522](https://github.com/patrick-hudson/put.gd-desktop/pull/2522)), closes [#2520](https://github.com/patrick-hudson/put.gd-desktop/issues/2520)
- Compile test-only hooks out of release packages and remove dead lab overrides ([#2524](https://github.com/patrick-hudson/put.gd-desktop/pull/2524))
- Read selected and monospace filenames reliably in Folio right-click upload ([#2531](https://github.com/patrick-hudson/put.gd-desktop/pull/2531)), closes [#2529](https://github.com/patrick-hudson/put.gd-desktop/issues/2529)
- Keep AppImage installs working across the putgd transfer ([#2555](https://github.com/patrick-hudson/put.gd-desktop/pull/2555))
- Preserve installed clients’ URLs in the signed v1 feed ([#2560](https://github.com/patrick-hudson/put.gd-desktop/pull/2560))
- Show upload progress from the first green pixels on the Folded P ([#2561](https://github.com/patrick-hudson/put.gd-desktop/pull/2561))
- Prevent preview workers from starting after shutdown ([#2578](https://github.com/patrick-hudson/put.gd-desktop/pull/2578))
- Let Dolphin open the right-click upload folder on Fedora 45 Budgie ([#2580](https://github.com/patrick-hudson/put.gd-desktop/pull/2580)), closes [#2579](https://github.com/patrick-hudson/put.gd-desktop/issues/2579)
- Reject builds with an outdated D-Bus library ([#2586](https://github.com/patrick-hudson/put.gd-desktop/pull/2586))
- Keep compatible captures working after an update ([#2590](https://github.com/patrick-hudson/put.gd-desktop/pull/2590)), closes [#2567](https://github.com/patrick-hudson/put.gd-desktop/issues/2567), [#2568](https://github.com/patrick-hudson/put.gd-desktop/issues/2568)
- Ship updated ONNX and protobuf in AppImage and Ubuntu 24.04 ([#2593](https://github.com/patrick-hudson/put.gd-desktop/pull/2593))
- Keep ICU text converters usable after a clone closes ([#2597](https://github.com/patrick-hudson/put.gd-desktop/pull/2597)), closes [#2595](https://github.com/patrick-hudson/put.gd-desktop/issues/2595)
- Backport both GStreamer H.265 parser bounds checks ([#2599](https://github.com/patrick-hudson/put.gd-desktop/pull/2599)), closes [#2596](https://github.com/patrick-hudson/put.gd-desktop/issues/2596)
- Recheck Budgie History on the VM display when its pixels don’t match ([#2608](https://github.com/patrick-hudson/put.gd-desktop/pull/2608))

### Changed

- Stable SBOM scan accepts the SQLite CLI .recover CVE that Qt's SQLite driver does not contain ([#2177](https://github.com/patrick-hudson/put.gd-desktop/pull/2177)), closes [#1210](https://github.com/patrick-hudson/put.gd-desktop/issues/1210)
- changelog: next stable release (v26.1130.7495-nightly) ([#2197](https://github.com/patrick-hudson/put.gd-desktop/pull/2197))
- changelog: v26.1201.7501 ([#2204](https://github.com/patrick-hudson/put.gd-desktop/pull/2204))
- chore(pages): bring nightly's 82 commits into the Share as one page branch ([#2210](https://github.com/patrick-hudson/put.gd-desktop/pull/2210))
- chore(pages): catch up with nightly, and drag a page row out as its link ([#2215](https://github.com/patrick-hudson/put.gd-desktop/pull/2215))
- Share as one page: UI council round 2 fixes ([#2223](https://github.com/patrick-hudson/put.gd-desktop/pull/2223))
- Share as one page: UI council round 3 fixes ([#2227](https://github.com/patrick-hudson/put.gd-desktop/pull/2227))
- chore(pages): catch the share-as-one-page branch up with nightly ([#2228](https://github.com/patrick-hudson/put.gd-desktop/pull/2228))
- Share as one page: UI council round 4 fixes ([#2233](https://github.com/patrick-hudson/put.gd-desktop/pull/2233))
- Share as one page: final UI polish (council round 5) ([#2236](https://github.com/patrick-hudson/put.gd-desktop/pull/2236))
- Share as one page: catch up with nightly's put.gd panel dialogs ([#2247](https://github.com/patrick-hudson/put.gd-desktop/pull/2247))
- chore(lab): the surface map knows Share as one page's windows, rows and menus ([#2263](https://github.com/patrick-hudson/put.gd-desktop/pull/2263))
- chore(pages): bring the share-page branch up to date with nightly, keeping History's page actions and its new details pane ([#2272](https://github.com/patrick-hudson/put.gd-desktop/pull/2272))
- Bring nightly's #2266 large-text Settings flake fix into Share as one page ([#2277](https://github.com/patrick-hudson/put.gd-desktop/pull/2277))
- Nightly publishing retries GitHub reads that fail for a moment ([#2312](https://github.com/patrick-hudson/put.gd-desktop/pull/2312))
- deps: Update aws/aws-sdk-cpp to v1.11.945 ([#2360](https://github.com/patrick-hudson/put.gd-desktop/pull/2360))
- deps: Update KDE/layer-shell-qt to v6.8.4 ([#2361](https://github.com/patrick-hudson/put.gd-desktop/pull/2361))
- deps: bump the github-actions group with 2 updates ([#2362](https://github.com/patrick-hudson/put.gd-desktop/pull/2362))
- perf(ocr): speed up emoji scan with lossless coarse pruning and SIMD ([#2375](https://github.com/patrick-hudson/put.gd-desktop/pull/2375))
- deps: Update zxing-cpp/zxing-cpp to v3.2.1 ([#2376](https://github.com/patrick-hudson/put.gd-desktop/pull/2376))
- Update @protontech/drive-sdk to 0.25.0 ([#2378](https://github.com/patrick-hudson/put.gd-desktop/pull/2378))
- perf(upload): put links on the clipboard sooner after S3, B2 and X11 captures ([#2382](https://github.com/patrick-hudson/put.gd-desktop/pull/2382))
- perf(capture): show the region crosshair at the hotkey on KDE and start the selector sooner ([#2387](https://github.com/patrick-hudson/put.gd-desktop/pull/2387))
- perf(s3): keep one S3 worker and its connection from an upload's name check to its link ([#2388](https://github.com/patrick-hudson/put.gd-desktop/pull/2388))
- An encrypted upload is checked against the destination's rules by what it sends ([#2409](https://github.com/patrick-hudson/put.gd-desktop/pull/2409)), closes [#2405](https://github.com/patrick-hudson/put.gd-desktop/issues/2405)
- The editor opened from the sensitive-text check offers other destinations ([#2410](https://github.com/patrick-hudson/put.gd-desktop/pull/2410)), closes [#2407](https://github.com/patrick-hudson/put.gd-desktop/issues/2407)
- Retry checks the destination's file rules before sending anything ([#2424](https://github.com/patrick-hudson/put.gd-desktop/pull/2424)), closes [#2406](https://github.com/patrick-hudson/put.gd-desktop/issues/2406)
- The editor-job test helper keeps its own answer after a timeout ([#2425](https://github.com/patrick-hudson/put.gd-desktop/pull/2425))
- Encrypted links' check says that a link address on this computer passes too ([#2432](https://github.com/patrick-hudson/put.gd-desktop/pull/2432)), closes [#2423](https://github.com/patrick-hudson/put.gd-desktop/issues/2423)
- Imgur uploads work with Firefox installed from Flathub ([#2435](https://github.com/patrick-hudson/put.gd-desktop/pull/2435))
- An encrypted link or album is never given out on plain http ([#2438](https://github.com/patrick-hudson/put.gd-desktop/pull/2438)), closes [#2436](https://github.com/patrick-hudson/put.gd-desktop/issues/2436)
- History says a withheld link wasn't given out, and a deletion check says why it wasn't made ([#2451](https://github.com/patrick-hudson/put.gd-desktop/pull/2451)), closes [#2449](https://github.com/patrick-hudson/put.gd-desktop/issues/2449)
- perf(proton): reach the share link sooner on repeat uploads and with the text check on ([#2457](https://github.com/patrick-hudson/put.gd-desktop/pull/2457))
- perf(proton): send two Proton reads beside other requests so the link is ready sooner ([#2459](https://github.com/patrick-hudson/put.gd-desktop/pull/2459))
- A destination rule's refusal no longer goes in the Error log ([#2468](https://github.com/patrick-hudson/put.gd-desktop/pull/2468)), closes [#2466](https://github.com/patrick-hudson/put.gd-desktop/issues/2466)
- Lab docs: d69 no longer keeps the older Omarchy and three Budgie golden copies ([#2477](https://github.com/patrick-hudson/put.gd-desktop/pull/2477))
- Remote Tier 1 hosts run again when the input archive holds thousands of files ([#2487](https://github.com/patrick-hudson/put.gd-desktop/pull/2487))
- strings_catalog_contract passes under the full sanitizer run with an ASan-built Qt ([#2488](https://github.com/patrick-hudson/put.gd-desktop/pull/2488))
- Tier 1 file manager upload waits for the notice put.gd now shows ([#2492](https://github.com/patrick-hudson/put.gd-desktop/pull/2492))
- Imgur destination leads with a warning that it can stop working without notice ([#2499](https://github.com/patrick-hudson/put.gd-desktop/pull/2499))
- Imgur docs name the panel's new warning and its Check and test card ([#2500](https://github.com/patrick-hudson/put.gd-desktop/pull/2500))
- perf(record): use GPU video decode in the recording review editor with software fallback ([#2502](https://github.com/patrick-hudson/put.gd-desktop/pull/2502)), closes [#2501](https://github.com/patrick-hudson/put.gd-desktop/issues/2501)
- perf(storage): keep upload workers warm per operation for B2, GCS, Dropbox, Google Drive and WebDAV ([#2543](https://github.com/patrick-hudson/put.gd-desktop/pull/2543)), closes [#2397](https://github.com/patrick-hudson/put.gd-desktop/issues/2397)
- Keep sharper History previews alongside the configurable Silver capture action ([#2565](https://github.com/patrick-hudson/put.gd-desktop/pull/2565))
- deps: bump renovatebot/github-action ([#2581](https://github.com/patrick-hudson/put.gd-desktop/pull/2581))
- deps: Update zxing-cpp/zxing-cpp to v3.2.2 ([#2583](https://github.com/patrick-hudson/put.gd-desktop/pull/2583))
- deps: Update KDE/extra-cmake-modules to v6.33.0 ([#2584](https://github.com/patrick-hudson/put.gd-desktop/pull/2584))
- deps: build S3 support with AWS SDK for C++ 1.11.949 ([#2585](https://github.com/patrick-hudson/put.gd-desktop/pull/2585))
- refactor: open every desktop window in Silver ([#2611](https://github.com/patrick-hudson/put.gd-desktop/pull/2611)), closes [#2609](https://github.com/patrick-hudson/put.gd-desktop/issues/2609)

Also 129 documentation and test changes: [#2175](https://github.com/patrick-hudson/put.gd-desktop/pull/2175), [#2186](https://github.com/patrick-hudson/put.gd-desktop/pull/2186), [#2189](https://github.com/patrick-hudson/put.gd-desktop/pull/2189), [#2196](https://github.com/patrick-hudson/put.gd-desktop/pull/2196), [#2198](https://github.com/patrick-hudson/put.gd-desktop/pull/2198), [#2203](https://github.com/patrick-hudson/put.gd-desktop/pull/2203), [#2205](https://github.com/patrick-hudson/put.gd-desktop/pull/2205), [#2206](https://github.com/patrick-hudson/put.gd-desktop/pull/2206), [#2212](https://github.com/patrick-hudson/put.gd-desktop/pull/2212), [#2214](https://github.com/patrick-hudson/put.gd-desktop/pull/2214), [#2216](https://github.com/patrick-hudson/put.gd-desktop/pull/2216), [#2219](https://github.com/patrick-hudson/put.gd-desktop/pull/2219), [#2222](https://github.com/patrick-hudson/put.gd-desktop/pull/2222), [#2230](https://github.com/patrick-hudson/put.gd-desktop/pull/2230), [#2232](https://github.com/patrick-hudson/put.gd-desktop/pull/2232), [#2238](https://github.com/patrick-hudson/put.gd-desktop/pull/2238), [#2246](https://github.com/patrick-hudson/put.gd-desktop/pull/2246), [#2254](https://github.com/patrick-hudson/put.gd-desktop/pull/2254), [#2257](https://github.com/patrick-hudson/put.gd-desktop/pull/2257), [#2260](https://github.com/patrick-hudson/put.gd-desktop/pull/2260), [#2268](https://github.com/patrick-hudson/put.gd-desktop/pull/2268), [#2269](https://github.com/patrick-hudson/put.gd-desktop/pull/2269), [#2270](https://github.com/patrick-hudson/put.gd-desktop/pull/2270), [#2271](https://github.com/patrick-hudson/put.gd-desktop/pull/2271), [#2274](https://github.com/patrick-hudson/put.gd-desktop/pull/2274), [#2275](https://github.com/patrick-hudson/put.gd-desktop/pull/2275), [#2278](https://github.com/patrick-hudson/put.gd-desktop/pull/2278), [#2281](https://github.com/patrick-hudson/put.gd-desktop/pull/2281), [#2282](https://github.com/patrick-hudson/put.gd-desktop/pull/2282), [#2284](https://github.com/patrick-hudson/put.gd-desktop/pull/2284), [#2291](https://github.com/patrick-hudson/put.gd-desktop/pull/2291), [#2292](https://github.com/patrick-hudson/put.gd-desktop/pull/2292), [#2295](https://github.com/patrick-hudson/put.gd-desktop/pull/2295), [#2299](https://github.com/patrick-hudson/put.gd-desktop/pull/2299), [#2301](https://github.com/patrick-hudson/put.gd-desktop/pull/2301), [#2310](https://github.com/patrick-hudson/put.gd-desktop/pull/2310), [#2311](https://github.com/patrick-hudson/put.gd-desktop/pull/2311), [#2316](https://github.com/patrick-hudson/put.gd-desktop/pull/2316), [#2321](https://github.com/patrick-hudson/put.gd-desktop/pull/2321), [#2322](https://github.com/patrick-hudson/put.gd-desktop/pull/2322), [#2324](https://github.com/patrick-hudson/put.gd-desktop/pull/2324), [#2326](https://github.com/patrick-hudson/put.gd-desktop/pull/2326), [#2329](https://github.com/patrick-hudson/put.gd-desktop/pull/2329), [#2336](https://github.com/patrick-hudson/put.gd-desktop/pull/2336), [#2341](https://github.com/patrick-hudson/put.gd-desktop/pull/2341), [#2344](https://github.com/patrick-hudson/put.gd-desktop/pull/2344), [#2345](https://github.com/patrick-hudson/put.gd-desktop/pull/2345), [#2348](https://github.com/patrick-hudson/put.gd-desktop/pull/2348), [#2351](https://github.com/patrick-hudson/put.gd-desktop/pull/2351), [#2353](https://github.com/patrick-hudson/put.gd-desktop/pull/2353), [#2355](https://github.com/patrick-hudson/put.gd-desktop/pull/2355), [#2357](https://github.com/patrick-hudson/put.gd-desktop/pull/2357), [#2358](https://github.com/patrick-hudson/put.gd-desktop/pull/2358), [#2365](https://github.com/patrick-hudson/put.gd-desktop/pull/2365), [#2371](https://github.com/patrick-hudson/put.gd-desktop/pull/2371), [#2374](https://github.com/patrick-hudson/put.gd-desktop/pull/2374), [#2377](https://github.com/patrick-hudson/put.gd-desktop/pull/2377), [#2380](https://github.com/patrick-hudson/put.gd-desktop/pull/2380), [#2384](https://github.com/patrick-hudson/put.gd-desktop/pull/2384), [#2385](https://github.com/patrick-hudson/put.gd-desktop/pull/2385), [#2389](https://github.com/patrick-hudson/put.gd-desktop/pull/2389), [#2392](https://github.com/patrick-hudson/put.gd-desktop/pull/2392), [#2394](https://github.com/patrick-hudson/put.gd-desktop/pull/2394), [#2396](https://github.com/patrick-hudson/put.gd-desktop/pull/2396), [#2400](https://github.com/patrick-hudson/put.gd-desktop/pull/2400), [#2402](https://github.com/patrick-hudson/put.gd-desktop/pull/2402), [#2404](https://github.com/patrick-hudson/put.gd-desktop/pull/2404), [#2414](https://github.com/patrick-hudson/put.gd-desktop/pull/2414), [#2416](https://github.com/patrick-hudson/put.gd-desktop/pull/2416), [#2422](https://github.com/patrick-hudson/put.gd-desktop/pull/2422), [#2437](https://github.com/patrick-hudson/put.gd-desktop/pull/2437), [#2442](https://github.com/patrick-hudson/put.gd-desktop/pull/2442), [#2445](https://github.com/patrick-hudson/put.gd-desktop/pull/2445), [#2447](https://github.com/patrick-hudson/put.gd-desktop/pull/2447), [#2448](https://github.com/patrick-hudson/put.gd-desktop/pull/2448), [#2450](https://github.com/patrick-hudson/put.gd-desktop/pull/2450), [#2462](https://github.com/patrick-hudson/put.gd-desktop/pull/2462), [#2467](https://github.com/patrick-hudson/put.gd-desktop/pull/2467), [#2470](https://github.com/patrick-hudson/put.gd-desktop/pull/2470), [#2476](https://github.com/patrick-hudson/put.gd-desktop/pull/2476), [#2480](https://github.com/patrick-hudson/put.gd-desktop/pull/2480), [#2481](https://github.com/patrick-hudson/put.gd-desktop/pull/2481), [#2484](https://github.com/patrick-hudson/put.gd-desktop/pull/2484), [#2491](https://github.com/patrick-hudson/put.gd-desktop/pull/2491), [#2497](https://github.com/patrick-hudson/put.gd-desktop/pull/2497), [#2498](https://github.com/patrick-hudson/put.gd-desktop/pull/2498), [#2506](https://github.com/patrick-hudson/put.gd-desktop/pull/2506), [#2507](https://github.com/patrick-hudson/put.gd-desktop/pull/2507), [#2508](https://github.com/patrick-hudson/put.gd-desktop/pull/2508), [#2509](https://github.com/patrick-hudson/put.gd-desktop/pull/2509), [#2517](https://github.com/patrick-hudson/put.gd-desktop/pull/2517), [#2523](https://github.com/patrick-hudson/put.gd-desktop/pull/2523), [#2525](https://github.com/patrick-hudson/put.gd-desktop/pull/2525), [#2527](https://github.com/patrick-hudson/put.gd-desktop/pull/2527), [#2528](https://github.com/patrick-hudson/put.gd-desktop/pull/2528), [#2532](https://github.com/patrick-hudson/put.gd-desktop/pull/2532), [#2533](https://github.com/patrick-hudson/put.gd-desktop/pull/2533), [#2534](https://github.com/patrick-hudson/put.gd-desktop/pull/2534), [#2535](https://github.com/patrick-hudson/put.gd-desktop/pull/2535), [#2539](https://github.com/patrick-hudson/put.gd-desktop/pull/2539), [#2540](https://github.com/patrick-hudson/put.gd-desktop/pull/2540), [#2542](https://github.com/patrick-hudson/put.gd-desktop/pull/2542), [#2545](https://github.com/patrick-hudson/put.gd-desktop/pull/2545), [#2546](https://github.com/patrick-hudson/put.gd-desktop/pull/2546), [#2548](https://github.com/patrick-hudson/put.gd-desktop/pull/2548), [#2550](https://github.com/patrick-hudson/put.gd-desktop/pull/2550), [#2556](https://github.com/patrick-hudson/put.gd-desktop/pull/2556), [#2557](https://github.com/patrick-hudson/put.gd-desktop/pull/2557), [#2558](https://github.com/patrick-hudson/put.gd-desktop/pull/2558), [#2559](https://github.com/patrick-hudson/put.gd-desktop/pull/2559), [#2562](https://github.com/patrick-hudson/put.gd-desktop/pull/2562), [#2564](https://github.com/patrick-hudson/put.gd-desktop/pull/2564), [#2566](https://github.com/patrick-hudson/put.gd-desktop/pull/2566), [#2572](https://github.com/patrick-hudson/put.gd-desktop/pull/2572), [#2574](https://github.com/patrick-hudson/put.gd-desktop/pull/2574), [#2576](https://github.com/patrick-hudson/put.gd-desktop/pull/2576), [#2587](https://github.com/patrick-hudson/put.gd-desktop/pull/2587), [#2588](https://github.com/patrick-hudson/put.gd-desktop/pull/2588), [#2589](https://github.com/patrick-hudson/put.gd-desktop/pull/2589), [#2591](https://github.com/patrick-hudson/put.gd-desktop/pull/2591), [#2594](https://github.com/patrick-hudson/put.gd-desktop/pull/2594), [#2598](https://github.com/patrick-hudson/put.gd-desktop/pull/2598), [#2600](https://github.com/patrick-hudson/put.gd-desktop/pull/2600), [#2604](https://github.com/patrick-hudson/put.gd-desktop/pull/2604), [#2606](https://github.com/patrick-hudson/put.gd-desktop/pull/2606), [#2610](https://github.com/patrick-hudson/put.gd-desktop/pull/2610), [#2616](https://github.com/patrick-hudson/put.gd-desktop/pull/2616), [#2618](https://github.com/patrick-hudson/put.gd-desktop/pull/2618), [#2620](https://github.com/patrick-hudson/put.gd-desktop/pull/2620).

## [26.1201.7501] - 2026-12-01

### Added

- Add Upload encrypted with put.gd beside Upload with put.gd ([#2122](https://github.com/patrick-hudson/put.gd-desktop/pull/2122)), closes [#2119](https://github.com/patrick-hudson/put.gd-desktop/issues/2119)
- Not sensitive saves a false-alarm report for diagnostics ([#2140](https://github.com/patrick-hudson/put.gd-desktop/pull/2140)), closes [#2134](https://github.com/patrick-hudson/put.gd-desktop/issues/2134)
- Proton Drive page shows a loading strip while the helper works ([#2153](https://github.com/patrick-hudson/put.gd-desktop/pull/2153)), closes [#2149](https://github.com/patrick-hudson/put.gd-desktop/issues/2149)
- Split Settings → Capture into Capture, Save & share, and Text & redaction ([#2172](https://github.com/patrick-hudson/put.gd-desktop/pull/2172)), closes [#2151](https://github.com/patrick-hudson/put.gd-desktop/issues/2151)

### Fixed

- Promote.py --open opens the promotion pull request even when the change list is over GitHub's body limit ([#2013](https://github.com/patrick-hudson/put.gd-desktop/pull/2013)), closes [#2010](https://github.com/patrick-hudson/put.gd-desktop/issues/2010)
- The stable draft audit no longer fails on runners without libva, because its AppImage probes use AppRun's bundled libva fallback ([#2014](https://github.com/patrick-hudson/put.gd-desktop/pull/2014))
- A putgd-signer run on d69 no longer blocks a desktop lock release ([#2018](https://github.com/patrick-hudson/put.gd-desktop/pull/2018)), closes [#2015](https://github.com/patrick-hudson/put.gd-desktop/issues/2015)
- Auto-scroll measures its step size again after a first step that missed it ([#2020](https://github.com/patrick-hudson/put.gd-desktop/pull/2020)), closes [#2000](https://github.com/patrick-hudson/put.gd-desktop/issues/2000)
- Keep a flaky-test issue closed when the run predates its fix ([#2027](https://github.com/patrick-hudson/put.gd-desktop/pull/2027))
- Say what happened in tray, status and notification text ([#2033](https://github.com/patrick-hudson/put.gd-desktop/pull/2033))
- Say what failed and how to fix it in app and CLI error messages ([#2034](https://github.com/patrick-hudson/put.gd-desktop/pull/2034))
- Say what failed and how to fix it in upload destination errors ([#2035](https://github.com/patrick-hudson/put.gd-desktop/pull/2035))
- Say what failed and how to fix it in desktop and recording errors ([#2036](https://github.com/patrick-hudson/put.gd-desktop/pull/2036))
- Say what failed and how to fix it in window error messages ([#2037](https://github.com/patrick-hudson/put.gd-desktop/pull/2037))
- Keep Settings descriptions to what matters at the control ([#2040](https://github.com/patrick-hudson/put.gd-desktop/pull/2040))
- Show sizes as KB, never raw bytes or Qt's kB ([#2041](https://github.com/patrick-hudson/put.gd-desktop/pull/2041))
- Reword titles, tooltips, hints, dialogs and editor text to say less, plainly ([#2042](https://github.com/patrick-hudson/put.gd-desktop/pull/2042))
- Recording review's blur warning matches the image editor; "cancelled" default and History row hint reworded ([#2045](https://github.com/patrick-hudson/put.gd-desktop/pull/2045)), closes [#2044](https://github.com/patrick-hudson/put.gd-desktop/issues/2044)
- Retry an S3 request whose connection was never set up, so History delete stops leaving files behind ([#2052](https://github.com/patrick-hudson/put.gd-desktop/pull/2052))
- Live S3 cells name the delete's settled status and the pass and step that failed ([#2053](https://github.com/patrick-hudson/put.gd-desktop/pull/2053))
- A restored window ends saved after a rename and turning daily checks off and on ([#2058](https://github.com/patrick-hudson/put.gd-desktop/pull/2058))
- Upload an edit whose editor is slow to close after handing it off ([#2060](https://github.com/patrick-hudson/put.gd-desktop/pull/2060))
- Stop reading freed memory when a pen stroke ends ([#2068](https://github.com/patrick-hudson/put.gd-desktop/pull/2068)), closes [#2067](https://github.com/patrick-hudson/put.gd-desktop/issues/2067)
- Capture X11 scrolling at 60 frames a second, falling back to 30 when it can't keep up ([#2071](https://github.com/patrick-hudson/put.gd-desktop/pull/2071))
- Build the Arch package with GCC 16 again ([#2075](https://github.com/patrick-hudson/put.gd-desktop/pull/2075))
- Stop flagging dates with their times as phone numbers or cards ([#2078](https://github.com/patrick-hudson/put.gd-desktop/pull/2078))
- Stop warning on misread UPS tracking numbers as card numbers ([#2082](https://github.com/patrick-hudson/put.gd-desktop/pull/2082))
- Stop reading process IDs, setting counts, versions and file sizes as phone numbers ([#2083](https://github.com/patrick-hudson/put.gd-desktop/pull/2083))
- Keep the closing tray menu out of captures started from it ([#2086](https://github.com/patrick-hudson/put.gd-desktop/pull/2086)), closes [#2081](https://github.com/patrick-hudson/put.gd-desktop/issues/2081)
- Keep misread sha256sum and git log hashes from being flagged as keys ([#2090](https://github.com/patrick-hudson/put.gd-desktop/pull/2090))
- Group and alphabetize the Add destination and Storage service menus ([#2092](https://github.com/patrick-hudson/put.gd-desktop/pull/2092)), closes [#2088](https://github.com/patrick-hudson/put.gd-desktop/issues/2088)
- Retry a refused guest keychain import and keep the Proton cell's second attempt ([#2106](https://github.com/patrick-hudson/put.gd-desktop/pull/2106)), closes [#2105](https://github.com/patrick-hudson/put.gd-desktop/issues/2105)
- Ui.encryptedLinks answers a mode change only once it is saved ([#2108](https://github.com/patrick-hudson/put.gd-desktop/pull/2108)), closes [#2103](https://github.com/patrick-hudson/put.gd-desktop/issues/2103)
- Make a failed Proton guest collect once more instead of stopping the lend ([#2113](https://github.com/patrick-hudson/put.gd-desktop/pull/2113)), closes [#2111](https://github.com/patrick-hudson/put.gd-desktop/issues/2111)
- Stop Quick redact's key search rereading a long line for each run ([#2116](https://github.com/patrick-hudson/put.gd-desktop/pull/2116)), closes [#2112](https://github.com/patrick-hudson/put.gd-desktop/issues/2112)
- The wheel over a closed dropdown or number field scrolls the page instead of changing it ([#2120](https://github.com/patrick-hudson/put.gd-desktop/pull/2120))
- X11 scrolling-capture test accepts a fallback to 30 fps only when the host was busy ([#2124](https://github.com/patrick-hudson/put.gd-desktop/pull/2124)), closes [#1535](https://github.com/patrick-hudson/put.gd-desktop/issues/1535), [#2099](https://github.com/patrick-hudson/put.gd-desktop/issues/2099)
- Copy one request's several links once, as one list ([#2133](https://github.com/patrick-hudson/put.gd-desktop/pull/2133)), closes [#2127](https://github.com/patrick-hudson/put.gd-desktop/issues/2127)
- The installed package moves aside the AppImage's old menu entries that hide its own ([#2137](https://github.com/patrick-hudson/put.gd-desktop/pull/2137)), closes [#2132](https://github.com/patrick-hudson/put.gd-desktop/issues/2132)
- Hyprland right-click check finds Upload with put.gd again ([#2146](https://github.com/patrick-hudson/put.gd-desktop/pull/2146)), closes [#2144](https://github.com/patrick-hudson/put.gd-desktop/issues/2144)
- Hide Encrypted links where the destination can't encrypt ([#2147](https://github.com/patrick-hudson/put.gd-desktop/pull/2147)), closes [#2145](https://github.com/patrick-hudson/put.gd-desktop/issues/2145)
- Draw rounded box outlines at one even weight, crisp at fractional scales ([#2154](https://github.com/patrick-hudson/put.gd-desktop/pull/2154)), closes [#2150](https://github.com/patrick-hudson/put.gd-desktop/issues/2150)
- Count the recording bar's time smoothly in milliseconds ([#2159](https://github.com/patrick-hudson/put.gd-desktop/pull/2159)), closes [#2158](https://github.com/patrick-hudson/put.gd-desktop/issues/2158)

### Changed

- deps: update the AWS SDK for C++ to 1.11.937 with its CRT submodules re-pinned ([#1549](https://github.com/patrick-hudson/put.gd-desktop/pull/1549))
- deps: update the SBOM scanners to syft 1.57.2 and grype 0.122.1 ([#1550](https://github.com/patrick-hudson/put.gd-desktop/pull/1550))
- deps: update the AppImage's qtkeychain to 0.18.0, layer-shell-qt to 6.8.3 and extra-cmake-modules to 6.32.0 ([#1552](https://github.com/patrick-hudson/put.gd-desktop/pull/1552))
- deps: bump renovatebot/github-action from 46.3.12 to 46.3.15 ([#1553](https://github.com/patrick-hudson/put.gd-desktop/pull/1553))
- changelog: v26.1124.6926 ([#2016](https://github.com/patrick-hudson/put.gd-desktop/pull/2016))
- Compile the Proton helper with Bun 1.4.5 and stop it inheriting Bun switches ([#2021](https://github.com/patrick-hudson/put.gd-desktop/pull/2021)), closes [#2005](https://github.com/patrick-hudson/put.gd-desktop/issues/2005)
- deps(appimage): build the bundled FFmpeg from 9.1 to clear its critical and high CVEs ([#2049](https://github.com/patrick-hudson/put.gd-desktop/pull/2049))
- A nightly guest's retirement retried after an interrupted cleanup finishes from its own evidence ([#2055](https://github.com/patrick-hudson/put.gd-desktop/pull/2055)), closes [#1681](https://github.com/patrick-hudson/put.gd-desktop/issues/1681)
- The lab docs say a retried nightly guest retirement writes no new evidence ([#2056](https://github.com/patrick-hudson/put.gd-desktop/pull/2056))
- perf(tray): stop waiting 184 ms for a Cinnamon tray menu that's already gone ([#2094](https://github.com/patrick-hudson/put.gd-desktop/pull/2094))
- Encrypted links that only the people holding the link can open ([#2097](https://github.com/patrick-hudson/put.gd-desktop/pull/2097)), closes [#2079](https://github.com/patrick-hudson/put.gd-desktop/issues/2079)
- Encrypted links in the user guide, design and automation docs ([#2098](https://github.com/patrick-hudson/put.gd-desktop/pull/2098))
- XBackBone deletions that redirect after confirming count as removed once the link is gone ([#2101](https://github.com/patrick-hudson/put.gd-desktop/pull/2101)), closes [#2100](https://github.com/patrick-hudson/put.gd-desktop/issues/2100)
- The custom uploader guide says when a redirected deletion counts as removed ([#2102](https://github.com/patrick-hudson/put.gd-desktop/pull/2102))
- Encrypted links says it needs one passed Test upload and link, and offers the test where it's asked for ([#2125](https://github.com/patrick-hudson/put.gd-desktop/pull/2125))
- User guide leads Encrypted links with its one-test requirement ([#2128](https://github.com/patrick-hudson/put.gd-desktop/pull/2128))
- Offline S3 fixture returns an object's Content-Type, as S3 does ([#2130](https://github.com/patrick-hudson/put.gd-desktop/pull/2130))
- Upload encrypted with put.gd hides where the destination can't encrypt ([#2139](https://github.com/patrick-hudson/put.gd-desktop/pull/2139)), closes [#2136](https://github.com/patrick-hudson/put.gd-desktop/issues/2136)
- deps: Update aws/aws-sdk-cpp to v1.11.940 ([#2167](https://github.com/patrick-hudson/put.gd-desktop/pull/2167))
- deps: Update Qt (AppImage) to v6.12.1 ([#2168](https://github.com/patrick-hudson/put.gd-desktop/pull/2168))
- deps: Update tesseract-ocr/tesseract to v5.5.5 ([#2169](https://github.com/patrick-hudson/put.gd-desktop/pull/2169))
- deps: bump the github-actions group with 2 updates ([#2170](https://github.com/patrick-hudson/put.gd-desktop/pull/2170))
- A file manager removal watch stops itself once its launcher is gone ([#2174](https://github.com/patrick-hudson/put.gd-desktop/pull/2174)), closes [#2173](https://github.com/patrick-hudson/put.gd-desktop/issues/2173)

Also 51 documentation and test changes: [#2012](https://github.com/patrick-hudson/put.gd-desktop/pull/2012), [#2019](https://github.com/patrick-hudson/put.gd-desktop/pull/2019), [#2022](https://github.com/patrick-hudson/put.gd-desktop/pull/2022), [#2023](https://github.com/patrick-hudson/put.gd-desktop/pull/2023), [#2026](https://github.com/patrick-hudson/put.gd-desktop/pull/2026), [#2030](https://github.com/patrick-hudson/put.gd-desktop/pull/2030), [#2031](https://github.com/patrick-hudson/put.gd-desktop/pull/2031), [#2032](https://github.com/patrick-hudson/put.gd-desktop/pull/2032), [#2038](https://github.com/patrick-hudson/put.gd-desktop/pull/2038), [#2039](https://github.com/patrick-hudson/put.gd-desktop/pull/2039), [#2043](https://github.com/patrick-hudson/put.gd-desktop/pull/2043), [#2046](https://github.com/patrick-hudson/put.gd-desktop/pull/2046), [#2048](https://github.com/patrick-hudson/put.gd-desktop/pull/2048), [#2050](https://github.com/patrick-hudson/put.gd-desktop/pull/2050), [#2054](https://github.com/patrick-hudson/put.gd-desktop/pull/2054), [#2057](https://github.com/patrick-hudson/put.gd-desktop/pull/2057), [#2059](https://github.com/patrick-hudson/put.gd-desktop/pull/2059), [#2070](https://github.com/patrick-hudson/put.gd-desktop/pull/2070), [#2072](https://github.com/patrick-hudson/put.gd-desktop/pull/2072), [#2073](https://github.com/patrick-hudson/put.gd-desktop/pull/2073), [#2074](https://github.com/patrick-hudson/put.gd-desktop/pull/2074), [#2080](https://github.com/patrick-hudson/put.gd-desktop/pull/2080), [#2087](https://github.com/patrick-hudson/put.gd-desktop/pull/2087), [#2089](https://github.com/patrick-hudson/put.gd-desktop/pull/2089), [#2091](https://github.com/patrick-hudson/put.gd-desktop/pull/2091), [#2093](https://github.com/patrick-hudson/put.gd-desktop/pull/2093), [#2095](https://github.com/patrick-hudson/put.gd-desktop/pull/2095), [#2096](https://github.com/patrick-hudson/put.gd-desktop/pull/2096), [#2107](https://github.com/patrick-hudson/put.gd-desktop/pull/2107), [#2109](https://github.com/patrick-hudson/put.gd-desktop/pull/2109), [#2110](https://github.com/patrick-hudson/put.gd-desktop/pull/2110), [#2114](https://github.com/patrick-hudson/put.gd-desktop/pull/2114), [#2115](https://github.com/patrick-hudson/put.gd-desktop/pull/2115), [#2121](https://github.com/patrick-hudson/put.gd-desktop/pull/2121), [#2123](https://github.com/patrick-hudson/put.gd-desktop/pull/2123), [#2126](https://github.com/patrick-hudson/put.gd-desktop/pull/2126), [#2135](https://github.com/patrick-hudson/put.gd-desktop/pull/2135), [#2141](https://github.com/patrick-hudson/put.gd-desktop/pull/2141), [#2142](https://github.com/patrick-hudson/put.gd-desktop/pull/2142), [#2143](https://github.com/patrick-hudson/put.gd-desktop/pull/2143), [#2148](https://github.com/patrick-hudson/put.gd-desktop/pull/2148), [#2152](https://github.com/patrick-hudson/put.gd-desktop/pull/2152), [#2155](https://github.com/patrick-hudson/put.gd-desktop/pull/2155), [#2156](https://github.com/patrick-hudson/put.gd-desktop/pull/2156), [#2157](https://github.com/patrick-hudson/put.gd-desktop/pull/2157), [#2160](https://github.com/patrick-hudson/put.gd-desktop/pull/2160), [#2163](https://github.com/patrick-hudson/put.gd-desktop/pull/2163), [#2164](https://github.com/patrick-hudson/put.gd-desktop/pull/2164), [#2165](https://github.com/patrick-hudson/put.gd-desktop/pull/2165), [#2166](https://github.com/patrick-hudson/put.gd-desktop/pull/2166), [#2171](https://github.com/patrick-hudson/put.gd-desktop/pull/2171).

## [26.1124.6926] - 2026-11-24

New places to upload, an optional check that looks for passwords, keys and card numbers before an image uploads, styled screenshots, text reading in more languages, and many reliability fixes. The AppImage's bundled FFmpeg moves to 9.0.2.

### Added

- **SFTP:** upload to your own server over SSH, signing in with a password or a key file.
- **Nextcloud:** sign in through your browser, upload to a folder of your files, and copy a public share link when the server allows one.
- **WebDAV:** upload to a folder on any WebDAV server. The link is the file's address, or a public address you set that serves the same folder.
- **Cloudflare R2** is its own destination type, including tokens scoped to one bucket.
- **Custom HTTP uploader:** send captures to your own endpoint, or import a ShareX `.sxcu` file.
- **Expiring links:** S3 links can expire, and S3 and B2 links can be renewed from History.
- **Sensitive text check** (off by default): before a capture, clipboard image or image file uploads, put.gd looks for card numbers, keys and tokens, email addresses, phone numbers, IP addresses, your username and name, and your own words or patterns. Each kind is Off, Warn or Redact automatically. A warning on a single image offers **Redact and upload**, **Open in editor** (when the image can be edited), **Upload anyway** and **Cancel**. The user guide lists which uploads are checked.
- **Quick redact** covers connection-string passwords, secret-named values, passwords in flags, labels and diffs, webhooks, two-factor secrets, QR codes that hold a secret, many more providers' keys, and your own list.
- **Capture style** (off by default): a backdrop, padding, rounded corners and a shadow, with a dark grey gradient, Amber, Paper, Clear and Custom looks and a Style tool in the editor.
- **Text in other scripts:** with no language set, text recognition can detect Chinese, Russian and other supported non-Latin scripts and read them again in their own language, when that language's data is installed.
- **Unhinged mode** (off by default): text recognition, recording and History thumbnails may use every processor core.
- **Scrolling capture:** capture a page taller than the screen, scrolled by you or by put.gd's auto-scroll.
- **Capture:** one monitor, a delay, and Repeat last region.
- **Copy text and QR codes:** copy text from a screen region, select and copy text in the editor, use History's **Copy text** on local images, read QR codes in a capture, and **Show QR code** for a share link.
- **Editor:** step numbers, pen, ellipse, line, pixelate and Copy image. Highlight keeps text readable on light and dark pages and snaps to words and lines.
- **Recording:** microphone audio, click highlights, cutting out the middle of a recording, a filmstrip in review, and single-window recording on KDE and GNOME Wayland without the portal chooser.
- **Desktops and packages:** Budgie on Wayland, Hyprland (tested on Omarchy), a Fedora 45 RPM and Arch Linux packages from a signed pacman repository.
- **Updates:** the AppImage updates itself with put.gd's own zsync client, downloading from pkg.put.gd first.

### Changed

- The tray menu and action bar have a new layout, and the tray shows capture, processing and upload stages.
- History is refined, and an upload whose share link didn't finish can be completed in one click.
- Settings keeps errors in its own error log and saves one request at a time.
- Small Proton Drive uploads with a share link are much faster, and large B2 files send up to four parts at once.
- **Retry deletion** in History carries on from a stopped deletion's saved progress, and leaves files alone that a newer deletion has taken over.
- Text recognition uses up to eight cores and reads faint lines a second time.
- GNOME 50 setup finishes with one logout.

### Fixed

- The recorder no longer gets stuck when a recording's PipeWire screen share is lost. If the share can't be recovered, put.gd opens the partial recording in review when it can finish the clip, and otherwise reports an error.
- An accepted region is kept when the capture helper is slow to exit, on X11 and Wayland.
- Scrolling capture fixes several stitching faults (stray lines, white patches over text, frames placed a table short), keeps a playing video as it first appeared while following the page, and handles sticky headers and pinned side columns. Moving the mouse pauses auto-scroll.
- An incomplete reply from a custom HTTP uploader no longer causes an automatic second upload. Slow S3 and B2 uploads use progress-based timeouts instead of a fixed request deadline, and an unclear S3 multipart completion is checked instead of resent.
- Uploads with an unknown outcome are listed under Failed uploads and stay unknown when a resend fails.
- S3 deletion works on Garage and on R2 with a bucket-scoped token. S3 settings refuse a Region the SDK can't use and an Endpoint with a path.
- Proton recovers when KDE's keyring fails a new helper's first read.
- Quitting stops waiting deletions instead of waiting for the server.
- Long tooltips and file names stay readable, and failure notices no longer come back from notification servers that keep them.

### Security

- The AppImage updates its bundled FFmpeg from 7.1.5 to 9.0.2, which clears the scanner's fixed critical and high FFmpeg findings reported against 26.1105.3906 ([#1309](https://github.com/patrick-hudson/put.gd-desktop/issues/1309)). It is built without network protocols, reading and writing local files only.
- A token from a `.sxcu` address stays out of thumbnail URLs and error messages, and Test upload and link no longer keeps its signed link.
- The Proton Drive helper is still built with Bun 1.4.4. Bun's HTTP/3 advisory GHSA-p268-p2w7-qr8x is accepted for this release because HTTP/3 is off by default when put.gd launches the helper. A move to Bun 1.4.5 is planned ([#2005](https://github.com/patrick-hudson/put.gd-desktop/issues/2005)).

### Known limitations

- The sensitive text check covers only text put.gd can read; very small, faint or low-contrast text can be missed.
- On a page in a script you haven't chosen, the check can mistake text for a key.
- On Fedora GNOME the image editor occasionally closes by itself as it opens; open it again.
- GNOME 50 still needs the put.gd Shell extension, and Fedora recording still needs extra encoder packages.

## [26.1105.3906] - 2026-11-05

The first stable release of put.gd for Linux: screenshots and screen recordings that upload to your own storage and leave a shareable link on your clipboard.

### Added

- **Capture:** a region, the active window or the whole desktop, from the main window, the tray menu or a keyboard shortcut you can change.
- **Region selection:** the desktop stays live while you drag. A setting freezes the screen first if you prefer.
- **Image editor:** crop, add arrows and text, and redact private details. Nothing uploads until you choose Upload.
- **Screen recording:** record a region, with pause and resume, then trim it and add timed blur or solid covers. Export MP4 or WebM with system audio, or a silent GIF or animated WebP.
- **Storage:** Amazon S3, Cloudflare R2 and other S3-compatible services, plus Backblaze B2. Large files upload in parts and several uploads can run at once, with live progress.
- **Proton Drive (experimental):** save privately or share through Proton Drive. This is a third-party integration, and its links open a share page rather than the image itself.
- **File managers:** right-click files or folders and choose Upload with put.gd.
- **History:** search past captures in a list or gallery, copy a link again, or reopen a saved image to edit it.
- **Appearance:** System, Dark and Light themes.
- **Credentials:** saved in your system keychain. The configuration file only stores references to them.
- **Install:** a one-line installer that verifies its download, with DEB packages for Ubuntu 24.04, Linux Mint 22, Ubuntu and Kubuntu 26.04 and Debian 13, an RPM for Fedora 44, and an AppImage for Aurora and other distributions with glibc 2.39 or newer.
- **Updates:** a daily check. DEB and RPM installs update from the signed repository at pkg.put.gd, and AppImage updates are offered in the app.
- **Desktops:** Cinnamon on X11, GNOME 50 on Wayland, and KDE Plasma on Wayland or X11.
- **Scripting and agents:** `putgd-cli` controls the running app, and an optional MCP helper gives agents capture, editing, recording, uploads and History.
- **Troubleshooting:** persistent logs, crash records, and a diagnostics package you can save locally or upload to one of your destinations.

### Changed

For anyone moving from the nightly builds:

- Versions are now calendar based: `YY.MDD.N`.
- put.gd now uses less memory while idle, and its region picker opens faster on Cinnamon, GNOME and KDE.
- The AppImage now bundles Qt 6.12.

### Known limitations

- **Monitors:** capture across monitors with different scaling, rotated monitors and unplugging a monitor mid-capture haven't been tested on real hardware.
- **KDE Plasma on X11:** tested less than Plasma on Wayland.
- **Software stores:** installing through a graphical software store isn't tested. Use the installer, `apt` or `dnf`.
- **Right-click upload:** in Thunar it's under Send To. With the AppImage, Files and Caja list it under Scripts.
- **Cinnamon tray:** the tray icon can show a placeholder image for a few seconds after put.gd starts. It recovers by itself.
- **GNOME 50:** needs the put.gd Shell extension. After installing a DEB or RPM, log out and back in, then enable it. The AppImage needs the matching extension installed separately; see the [GNOME desktop notes](docs/desktops/gnome.md).
- **Fedora recording:** needs extra encoder packages. See the [recording guide](docs/design/recording.md).

[Unreleased]: https://github.com/patrick-hudson/put.gd-desktop/compare/v26.1201.7501...nightly
[26.1201.7501]: https://github.com/patrick-hudson/put.gd-desktop/compare/v26.1124.6926...v26.1201.7501
[26.1124.6926]: https://github.com/patrick-hudson/put.gd-desktop/compare/v26.1105.3906...v26.1124.6926
[26.1105.3906]: https://github.com/patrick-hudson/put.gd-desktop/releases/tag/v26.1105.3906
