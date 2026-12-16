# Choose annotation defaults

In **Settings → Advanced → Annotation defaults**, select **Photo** or
**Video**, then choose a tool. For example, choose **Photo → Step** and
pick a blue marker. Switch to **Arrow** to choose a different color and
line width. The preview shows a sample, scaled to fit. Settings saves
each change automatically.

New editing sessions start with those choices. You can still adjust a
mark while editing. This leaves your saved defaults alone. Existing marks
keep their styles and steps still number themselves. Redaction always
covers the selected area with opaque black.

## Copy or reset one editor

Select the editor you want to **change**. With Video selected, **Mirror
from Photo** replaces the shared settings for every video tool. With Photo
selected, **Mirror from Video** copies in the other direction and keeps
your photo font and choice of blur or pixelation. The editors stay
independent after the copy.

**Reset Photo** or **Reset Video** restores all tools in the selected
editor to their original defaults. To hide sensitive information, use
Redact. Blur and pixelation can leave information readable.

## CLI and MCP

Read the current revision with `putgd-cli settings.get`. Replace the
placeholder below with `observedRevision`. Use the new revision after
each successful change.

```sh
putgd-cli settings.patch '{"patch":{"preferences":{"annotationDefaults":{"photo":{"step":{"color":"#2563eb","size":52},"arrow":{"color":"#15803d","size":7}}}}},"expectedRevision":"RETURNED-OBSERVED-REVISION"}'
```

For MCP, pass the same `patch` object and `expected_revision` to
`patch_configuration`. Both interfaces accept partial tool settings in
`preferences.annotationDefaults.photo` and `preferences.annotationDefaults.video`.
Use `color` in `#RRGGBB` form for every tool except blur.

| Tool | Meaning of `size` in image pixels | Other options |
| --- | --- | --- |
| `step` | Marker diameter, 16–256 | Automatic numbering |
| `arrow`, `line`, `pen`, `rectangle`, `ellipse` | Stroke width, 1–32 | |
| `highlighter` | Omit size | |
| `text` | Text size, 8–200 | Photo accepts a `font` family name |
| `blur` | Effect strength, 2–64 | Photo accepts `pixelate` as a boolean |

For a single copy or reset, pass just one editor under `annotationDefaults`.
For example, `{"preferences":{"annotationDefaults":{"video":"mirror"}}}`
copies Photo defaults to Video. Use `"reset"` in place of `"mirror"` to
reset Video. These commands work only in a patch. The saved configuration
contains the resulting settings. Explicit style values when adding a mark
take precedence over defaults.
