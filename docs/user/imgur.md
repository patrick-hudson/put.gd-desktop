# Imgur destination

Imgur (`imgur`) is a **public image host you don't control**. Anyone who has a link can open the
image. It takes **images only**: PNG (APNG too), JPEG and GIF. It has no private uploads, albums
or encrypted links in put.gd. Choose another destination for everything else under
[Other uploads](#other-uploads), and text, other files, video recordings, encrypted links and
albums go there instead.

Imgur no longer gives out API keys, so put.gd uploads the way a person does: through imgur.com's
own upload page, in **your installed browser**, run in the background for each upload and closed
afterwards. This isn't an official Imgur API. Imgur may change that page or object to it, and
uploads can then stop working until put.gd is updated. The Imgur panel in Destinations says so.

| | Anonymous | Signed in |
| --- | --- | --- |
| Account | None | Your Imgur account, signed in once in put.gd's own browser window |
| Keeps images | Until Imgur removes them (it has removed old anonymous images before) | In your account |
| Largest file | 20 MB (GIFs 200 MB) | 50 MB (GIFs 400 MB) |
| Delete from History | Yes | Yes |

Every request runs in a small helper, `putgd-imgur-worker`, one process per request, which starts
the browser for that request and ends it, with all of its processes, when the request ends.

## Browsers

With **Browser** set to **Automatic** (the default), put.gd uses your desktop's default web
browser when it can drive it: the browser `mimeapps.list` names for `https` links (then `http`)
under `[Default Applications]`, your desktop's own list first. Otherwise it uses the first of
these it finds: Chromium, Google Chrome, Brave, Microsoft Edge, Vivaldi, then Firefox (Firefox
ESR too), from your distribution's packages or a Snap, and then the same browsers installed with
Flatpak, in the same order.
If the browser it picked won't start, Automatic tries the next one. Whichever it uses, it runs
with put.gd's own profile. Chromium-family browsers are a little faster. You can choose one, or
set the browser's program path, under **Upload with** in the Imgur panel. **Check browser** says
which one it uses and why, for example "Uses Firefox, your default browser.", "Uses Chromium.
Your default browser, Web, isn't one put.gd can drive." or "Uses Chromium, the first supported
browser found."

- The browser runs with its own throwaway profile for an anonymous upload (deleted afterwards),
  or with the destination's own signed-in profile. Your everyday browser profile is never used.
- During background uploads, the page may load only Imgur's own addresses. The visible check
  window also allows reCAPTCHA's addresses, and the sign-in window allows others so you can sign
  in with Google or Apple.
- On Ubuntu, `/usr/bin/firefox` and `/usr/bin/chromium-browser` are small scripts that start the
  Snap. put.gd starts the Snap itself instead, whether it found the script on your path or you
  chose it as the browser's program.
- The browser always gets a copy of the image under the upload's own name, never put.gd's stored
  file, because a browser takes a file's type from its name. With a browser installed normally the
  copy and the profile go in a private folder under the temporary folder (`/tmp`). Snap browsers
  can't read hidden folders, so put.gd keeps their profile and the copy under
  `~/snap/<browser>/common/putgd/`.
- **Browsers from Flathub** work when their sandbox has network access, which they have unless
  you turned it off: Chromium (`org.chromium.Chromium`), Google Chrome (`com.google.Chrome`), Brave
  (`com.brave.Browser`), Microsoft Edge (`com.microsoft.Edge`), Vivaldi (`com.vivaldi.Vivaldi`) and
  Firefox (`org.mozilla.firefox`). put.gd asks `flatpak info` which installation each is in and
  starts it with `flatpak run --user` or `flatpak run --system`. Its profile and the copy of the
  image go under `~/.var/app/<id>/putgd/`, for example `~/.var/app/org.chromium.Chromium/putgd/`.
  When one is your default browser, Automatic uses it. **Upload with** lists each one, and you
  can also choose its launcher (`…/exports/bin/<id>`) as the browser's program.
- Fedora Atomic desktops (Silverblue, Kinoite, Aurora, Bazzite) ship Firefox as a Flatpak, and
  put.gd uses it. A Chromium-family browser from Flathub works there too. A browser inside a
  toolbox or distrobox isn't on put.gd's path.
- With **no** supported browser installed, an upload fails with `imgur_browser_missing`, and
  put.gd hands it to you: it opens imgur.com/upload in your default browser and, when it can,
  copies the image, so you can paste it there.

## Setting up Imgur

Go to **Destinations → Add destination → Image hosts → Imgur**. The panel's first line says what
Imgur takes: "Takes PNG, JPEG and GIF images: up to 20 MB (GIFs 200 MB) anonymously, 50 MB (GIFs
400 MB) signed in."

1. Under **Account**, choose **Anonymous** ("No Imgur account. put.gd can delete each upload from
   History.") or **Signed in** ("Uploads go to your Imgur account, signed in once in a browser
   profile put.gd keeps for this destination."). Anonymous adds "Imgur may remove anonymous
   images. Sign in to keep them."
2. For **Signed in**, select **Sign in**. put.gd opens a browser window at Imgur's sign-in page,
   on a profile kept for this destination only. Sign in there (with Google or Apple too, if
   that's how you use Imgur). The window closes once Imgur says you're signed in, and the panel
   says "Signed in to Imgur." Firefox shows a striped address bar with a robot icon while put.gd
   drives it. The sign-in line reads **Signed in**, **Not signed in**, or "Not checked yet.
   Select Check browser to see."
3. Under **Upload with**, leave **Browser** on **Automatic** ("Automatic uses your default
   browser when put.gd can drive it, otherwise the first of Chromium, Chrome, Brave, Edge, Vivaldi
   or Firefox it finds."), or choose one of the browsers put.gd found. **Browser program** is optional: the full path to a browser that isn't on your path,
   such as one you unpacked yourself.
4. Under **Other uploads**, choose where everything Imgur doesn't take goes, or keep
   **Don't upload** ([below](#other-uploads)).
5. Under **How uploads reach Imgur**, select **Test upload and link**. It uploads a small test
   image, fetches it back by its link, then deletes it and its album. **Check browser** only
   opens Imgur's upload page in the browser, out of sight, and says whether it's ready and
   signed in. Nothing is uploaded. The card also says what this way of uploading can't promise:
   "put.gd uploads through imgur.com's own upload page in your browser, not an official Imgur
   API. Imgur may change that page or object to it, and uploads can stop working until put.gd
   is updated."

The signed-in profile keeps Imgur's sign-in cookie on disk, in a folder only you can read
(mode 0700): `~/.local/share/putgd/imgur/<destination>/<chromium or firefox>/`, or for a Snap or
Flatpak browser the folders above. It's the one sign-in put.gd keeps outside the system
keychain, because a browser profile can't live in a keychain. It never goes into settings,
History, logs or diagnostics packages.

**Sign out** deletes every sign-in folder put.gd made for this destination, for every browser,
including one you have since removed: "Signed out. put.gd deleted this destination's browser
profile." It never deletes through a link. If one of those folders is a link to another place,
Sign out fails with `imgur_browser_profile_denied` and names the folder: delete it yourself, then
select **Sign out** again.

## When Imgur asks for a check

Imgur sometimes asks to check that a person is uploading (a CAPTCHA), and a signed-in profile can
be signed out by Imgur. put.gd never answers such a check itself. Instead it stops before the
image is handed over and opens **its own browser window**, on the same profile, with a note at
the top: "put.gd: Imgur wants to check that a person is uploading. Complete the check here.
put.gd then finishes the upload and closes this window." Once you've done the check, the same
upload goes on in that window and it closes. For a sign-in that has lapsed, the window opens at
Imgur's sign-in page instead. After you sign in, the sign-in window closes and the upload resumes
in the background on the same profile. If Imgur then asks for a check, put.gd opens a separate
check window, and the upload continues there. Close a window instead, and nothing is uploaded
(`imgur_challenge` or `imgur_sign_in_required`): upload again when you're ready.

## Other uploads

Imgur takes PNG, JPEG and GIF images only. The **Other uploads** card's **Go to** box says where
everything else goes:

- **Don't upload** (the default). "Imgur takes PNG, JPEG and GIF files only. An upload holding
  anything else, or copied text, doesn't start. Encrypted links and albums don't upload either."
  Such an upload is refused as a whole before anything is sent, with **Upload didn't start** and
  a **Choose what happens** button that brings you back here.
- **One of your other destinations**, such as an S3 bucket. Only a destination that takes every
  type of file and doesn't send its own uploads elsewhere is offered. With Files chosen:
  "Copied text and files Imgur doesn't take, such as WebP or video recordings, go to Files
  without asking. So do encrypted links and albums. Limits on Files still apply, and images too
  large for Imgur aren't sent elsewhere." The second sentence follows what Files can make
  ("Encrypted links and albums don't upload." when it can make neither).
- **Add destination…** adds a destination and chooses it here, if it can be chosen. Cancelling
  leaves the choice as it was.

With a destination chosen, **Upload files…**, **Upload with put.gd** and **Upload clipboard**
split a mixed selection: the images go to Imgur and the rest to the other destination, with one
notification for both. An MP4 or WebM recording goes there too (a GIF recording goes to Imgur),
and the review shows where **Upload** goes. History's details say why something went there:
"Destination changed to Files because Imgur doesn't accept .txt files."

The tray's Output submenu shows the choice: "PNG, JPEG and GIF only", or "Other uploads: Files".
While no destination can show an album, **Make an album** is turned off and **Add host for
albums…** opens Destinations. [Failure codes](errors.md#uploads-an-image-host-doesnt-take) has
every notice's words.

## Links

put.gd records only a link Imgur's page returned for this upload: one
`https://i.imgur.com/<id>.<ext>` address. A PNG over about 5 MB may come back as a JPEG, because
Imgur converts it. If the browser closes, or Imgur stops answering, after the image was handed
over, the upload's status is unknown: the image may already be on Imgur. **Retry upload** sends it
again and may leave a second copy.

## Deleting

**Delete** in History deletes the image and the album Imgur made for it, from inside Imgur's own
page, as Imgur's delete button does, with the two delete keys Imgur gave this upload. put.gd counts
the image as deleted only when Imgur says so, or when its link already shows Imgur's removed
image. If the image goes and its album doesn't, History says so (`imgur_album_left`), and
**Retry deletion** deletes the album alone.

The delete keys work without an account, so put.gd treats them like a password: History's own
store keeps them, and they never appear in History's details, replies to `putgd-cli` or agents,
logs or diagnostics packages (they read `[redacted]`).

## Agents

[cli.md](../automation/cli.md) and [MCP](../automation/mcp.md) list the Imgur destination's
commands. Setup runs through `setup.start` kinds: `testDestination` (Test upload and link),
`inspectAccount` (Check browser), `connectAccount` (Sign in) and `signOut`. `ui.imgurDestination`
(MCP `drive_imgur_destination`) works the panel and the Other uploads card as a person does, and
`ui.show` `{"view":"otherUploads","profileId":…}` opens the card the way **Choose what happens**
does. The failure codes are
in [errors](errors.md#imgur).
