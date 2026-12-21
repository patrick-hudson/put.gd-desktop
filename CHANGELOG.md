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

- Get short links for your public uploads. Add a service such as Bitly, TinyURL or your own Shlink server in **Settings → Shorteners**, then choose which destinations use it. The service receives the original address and can record visits. put.gd skips private uploads, encrypted links, temporary signed links, diagnostics and Proton Drive. If shortening fails, you still get the original link. ([#2790](https://github.com/putgd/put.gd-desktop/pull/2790))
- Shorten a copied link with a hotkey or from the tray and find it again in **History → Shortened links**. Choose a service for **Clipboard links** first. It receives the full address, including any access code. ([#2793](https://github.com/putgd/put.gd-desktop/pull/2793))
- Install put.gd on NixOS with the Nix flake or AppImage and use it on Hyprland or Plasma 6. ([#2751](https://github.com/putgd/put.gd-desktop/pull/2751))
- The put.gd extension now works on GNOME 51. Log out and back in after updating to load the new extension. ([#2770](https://github.com/putgd/put.gd-desktop/pull/2770))

### Changed

- Release and download links now point to the putgd organization on GitHub. ([#2781](https://github.com/putgd/put.gd-desktop/pull/2781))

### Fixed

- Before you switch to an older AppImage in **Settings → General → Updates**, put.gd copies your settings and shows where to find the copy. If the copy fails, the switch stops. If the older version overwrites your settings, [restore them by hand](https://github.com/putgd/put.gd-desktop/blob/cdfe7d7003c3d296fdbb4e31592567ccefc5049d/docs/design/configuration.md#get-your-old-settings-back). If you downgrade outside put.gd, make your own copy first. put.gd also keeps a copy before saving over a settings file it can’t read. ([#2807](https://github.com/putgd/put.gd-desktop/pull/2807))
- Scrolling capture follows text and pictures more reliably when a browser redraws them as you scroll. Fixed sidebars and chat bars are less likely to cover part of the page. ([#2653](https://github.com/putgd/put.gd-desktop/pull/2653)) ([#2661](https://github.com/putgd/put.gd-desktop/pull/2661)) ([#2663](https://github.com/putgd/put.gd-desktop/pull/2663)) ([#2667](https://github.com/putgd/put.gd-desktop/pull/2667)) ([#2673](https://github.com/putgd/put.gd-desktop/pull/2673)) ([#2688](https://github.com/putgd/put.gd-desktop/pull/2688)) ([#2735](https://github.com/putgd/put.gd-desktop/pull/2735))
- Scrolling capture checks for look-alike rows before joining parts of a table. ([#2665](https://github.com/putgd/put.gd-desktop/pull/2665)) ([#2714](https://github.com/putgd/put.gd-desktop/pull/2714)) ([#2726](https://github.com/putgd/put.gd-desktop/pull/2726))
- If scrolling capture loses the page, you can’t start **Auto-scroll**. Hover over the disabled button to see why. Try scrolling back a little. If put.gd can’t find its place, select **Done** to keep the image so far. ([#2758](https://github.com/putgd/put.gd-desktop/pull/2758))
- Moving the mouse during auto-scroll hands control back to you more reliably, especially on Hyprland. On Plasma Wayland, auto-scroll is less likely to trigger pointer magnification. ([#2659](https://github.com/putgd/put.gd-desktop/pull/2659)) ([#2686](https://github.com/putgd/put.gd-desktop/pull/2686)) ([#2728](https://github.com/putgd/put.gd-desktop/pull/2728))
- Turning off notifications also silences warnings about incomplete scrolling captures. ([#2767](https://github.com/putgd/put.gd-desktop/pull/2767))
- History keeps the selected file’s details visible while they refresh. Clearing History now waits for a deletion in progress to finish writing its changes. ([#2694](https://github.com/putgd/put.gd-desktop/pull/2694)) ([#2690](https://github.com/putgd/put.gd-desktop/pull/2690))
- History and notifications show the full error message. When put.gd skips an album item, it explains why. ([#2678](https://github.com/putgd/put.gd-desktop/pull/2678)) ([#2685](https://github.com/putgd/put.gd-desktop/pull/2685))
- If the system keychain is locked, Proton Drive uploads now tell you to unlock it. ([#2772](https://github.com/putgd/put.gd-desktop/pull/2772))
- On Plasma Wayland, the AppImage tries to register the screen recorder again if KWin misses it at startup. ([#2658](https://github.com/putgd/put.gd-desktop/pull/2658))

## [26.1216.8716] - 2026-12-17

### Added

- Copy a region to the clipboard without saving or uploading it. You can also open a scrolling capture directly in the image editor. ([#2185](https://github.com/patrick-hudson/put.gd-desktop/pull/2185)) ([#2190](https://github.com/patrick-hudson/put.gd-desktop/pull/2190))
- Copy upload links as Markdown or HTML, or drag a History item into another app as a file or link. ([#2187](https://github.com/patrick-hudson/put.gd-desktop/pull/2187)) ([#2188](https://github.com/patrick-hudson/put.gd-desktop/pull/2188))
- Share several items through one link. Arrange pictures, add captions and save a draft before sharing a plain or encrypted album. ([#2217](https://github.com/patrick-hudson/put.gd-desktop/pull/2217)) ([#2220](https://github.com/patrick-hudson/put.gd-desktop/pull/2220)) ([#2300](https://github.com/patrick-hudson/put.gd-desktop/pull/2300))
- Upload to Google Cloud Storage, Google Drive, Dropbox, a self-hosted Uguu server, Catbox or Litterbox. ([#2340](https://github.com/patrick-hudson/put.gd-desktop/pull/2340)) ([#2347](https://github.com/patrick-hudson/put.gd-desktop/pull/2347)) ([#2363](https://github.com/patrick-hudson/put.gd-desktop/pull/2363)) ([#2395](https://github.com/patrick-hudson/put.gd-desktop/pull/2395)) ([#2399](https://github.com/patrick-hudson/put.gd-desktop/pull/2399))
- Upload images to Imgur through your browser. This integration can stop working without notice. Choose another destination for files that an image host cannot accept. ([#2417](https://github.com/patrick-hudson/put.gd-desktop/pull/2417)) ([#2452](https://github.com/patrick-hudson/put.gd-desktop/pull/2452)) ([#2499](https://github.com/patrick-hudson/put.gd-desktop/pull/2499))
- Draw on recordings and choose when each annotation appears. Overlapping drawings and covers have separate timeline lanes. Photos and videos can have different annotation defaults. ([#2549](https://github.com/patrick-hudson/put.gd-desktop/pull/2549)) ([#2544](https://github.com/patrick-hudson/put.gd-desktop/pull/2544)) ([#2571](https://github.com/patrick-hudson/put.gd-desktop/pull/2571))
- Upload from the Folio file manager’s context menu. ([#2356](https://github.com/patrick-hudson/put.gd-desktop/pull/2356))

### Changed

- The redesigned desktop app uses a single layout, Silver. Choose the action on the main capture button and browse History with sharper previews. ([#2611](https://github.com/patrick-hudson/put.gd-desktop/pull/2611)) ([#2563](https://github.com/patrick-hudson/put.gd-desktop/pull/2563)) ([#2565](https://github.com/patrick-hudson/put.gd-desktop/pull/2565))
- Text recognition now uses PaddleOCR by default. The bundled PP-OCRv6 Tiny model works offline from the first use. You can still choose Tesseract in Settings. ([#2605](https://github.com/patrick-hudson/put.gd-desktop/pull/2605))
- Packaged builds send an anonymous daily version count by default. Turn it off under **Settings → General → Updates → Version count** or set `PUTGD_VERSION_COUNT=0`. ([#2505](https://github.com/patrick-hudson/put.gd-desktop/pull/2505))
- The new folded P tray icon shows upload progress. Hotkeys are grouped by task. ([#2552](https://github.com/patrick-hudson/put.gd-desktop/pull/2552)) ([#2561](https://github.com/patrick-hudson/put.gd-desktop/pull/2561)) ([#2327](https://github.com/patrick-hudson/put.gd-desktop/pull/2327))
- Recording review uses hardware video decoding when available and falls back to software. ([#2502](https://github.com/patrick-hudson/put.gd-desktop/pull/2502))
- Uploads reuse connections to return links sooner. ([#2388](https://github.com/patrick-hudson/put.gd-desktop/pull/2388)) ([#2457](https://github.com/patrick-hudson/put.gd-desktop/pull/2457)) ([#2543](https://github.com/patrick-hudson/put.gd-desktop/pull/2543))

### Fixed

- Auto-scroll no longer mistakes repeating rows for the end of the page while the rows are still moving. ([#2627](https://github.com/patrick-hudson/put.gd-desktop/pull/2627))
- Auto-scroll on GNOME now recognizes its own pointer movements even when the desktop reports them a little late. ([#2636](https://github.com/patrick-hudson/put.gd-desktop/pull/2636))
- On pages with repeating rows, auto-scroll can now recognize a shorter final step and finish without skipping frames. ([#2639](https://github.com/patrick-hudson/put.gd-desktop/pull/2639))
- Auto-scroll keeps repeating rows aligned when the desktop draws one scroll movement across several frames. ([#2645](https://github.com/patrick-hudson/put.gd-desktop/pull/2645))
- On GNOME, auto-scroll can now follow repeating rows that move across both sides of the page instead of stopping early. ([#2650](https://github.com/patrick-hudson/put.gd-desktop/pull/2650))
- When another window becomes active, the native X11 region selector cancels the selection and releases the keyboard and pointer. ([#2632](https://github.com/patrick-hudson/put.gd-desktop/pull/2632))
- Scrolling captures handle dark windows and snapping video feeds more reliably, with fewer repeated input bars and gaps. ([#2440](https://github.com/patrick-hudson/put.gd-desktop/pull/2440)) ([#2460](https://github.com/patrick-hudson/put.gd-desktop/pull/2460)) ([#2516](https://github.com/patrick-hudson/put.gd-desktop/pull/2516))
- The sensitive-text check no longer treats letter-prefixed order IDs and CSV cells as phone numbers. ([#2184](https://github.com/patrick-hudson/put.gd-desktop/pull/2184))
- Encrypted links and albums are withheld over plain HTTP. Unsupported encrypted captures stop before the screen is captured. ([#2438](https://github.com/patrick-hudson/put.gd-desktop/pull/2438)) ([#2469](https://github.com/patrick-hudson/put.gd-desktop/pull/2469))
- A lost reply after a request reaches put.gd leaves its outcome marked unknown. ([#2201](https://github.com/patrick-hudson/put.gd-desktop/pull/2201))
- On Hyprland, copied links survive quitting put.gd even when the clipboard keeper starts before put.gd releases the clipboard. ([#2229](https://github.com/patrick-hudson/put.gd-desktop/pull/2229))
- Pressing Tab in History skips invisible focus stops. ([#2249](https://github.com/patrick-hudson/put.gd-desktop/pull/2249))
- AppImage installations and signed update feeds keep working after the repository move. ([#2555](https://github.com/patrick-hudson/put.gd-desktop/pull/2555)) ([#2560](https://github.com/patrick-hudson/put.gd-desktop/pull/2560))
- The AppImage includes two bounds checks for GStreamer’s H.265 parser. ([#2599](https://github.com/patrick-hudson/put.gd-desktop/pull/2599))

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

[Unreleased]: https://github.com/putgd/put.gd-desktop/compare/v26.1216.8716...nightly
[26.1216.8716]: https://github.com/patrick-hudson/put.gd-desktop/compare/v26.1201.7501...v26.1216.8716
[26.1201.7501]: https://github.com/patrick-hudson/put.gd-desktop/compare/v26.1124.6926...v26.1201.7501
[26.1124.6926]: https://github.com/patrick-hudson/put.gd-desktop/compare/v26.1105.3906...v26.1124.6926
[26.1105.3906]: https://github.com/patrick-hudson/put.gd-desktop/releases/tag/v26.1105.3906
