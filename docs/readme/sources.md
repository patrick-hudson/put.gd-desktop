# README image sources

The README shows the application icon straight from `packaging/linux/putgd.svg`, so it
always matches the app. Everything else it shows is in `shots/`.

## Screenshots

`shots/` holds six screenshots copied unchanged from the put.gd website
([put.gd-site PR #54](https://github.com/putgd/put.gd-site/pull/54),
[site commit `1939c6bc9`](https://github.com/putgd/put.gd-site/tree/1939c6bc9f75dc39ef9999d76db941f1e70bd4ec/public/_site/shots)).
They show put.gd 26.1216.8709 (desktop commit `add9e4bf13bf939bb4ac9e459903829c4d44a755`)
in a Fedora Linux 44 QEMU guest running GNOME 50.0 on Wayland at 3840 × 2160
and 200% scale. The lab used the Fedora 44 x86-64 RPM from the stable draft
(SHA-256 `afad9b0a050935339e86efdbd39c3dbe99a70f1efb68a044368bcaf474ff692c`).
The site's `tools/shots/` workflow records the build and dimensions in `shots.json`.
Each screenshot comes in a dark and a light
version, and the README picks one with `<picture>` and `prefers-color-scheme`, as GitHub's
theme does. Uploads in them went to `demo.put.gd`, the site's demo destination.

| README file | Site file | What it shows |
| --- | --- | --- |
| `desktop-dark.webp`, `desktop-light.webp` | `desktop-*@2x.webp` (3840 × 2160) | History on the Fedora GNOME desktop |
| `edit-dark.webp`, `edit-light.webp` | `edit-*@2x.webp` (3218 × 2040) | The editor with a box, steps, an arrow, a label, a highlight and a redaction on the Apollo 11 plaque |
| `record-bar-dark.webp`, `record-bar-light.webp` | `record-bar-*@2x.webp` (2556 × 1494) | A region over a video and the recording bar |

To refresh them, copy the same files from a newer put.gd-site commit and update the version
and commit above and the credit line at the end of the README.

Demo media, credited at the end of the README as on the website:
[Sintel](https://commons.wikimedia.org/wiki/File:Sintel_trailer-1080p.ogv) © copyright
Blender Foundation | durian.blender.org, [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)
(the recording bar); NASA photos, public domain (the Apollo 11 lunar plaque `S69-38749` in the
editor, and the History thumbnails).

## Image checksums

- `desktop-dark.webp`: `c57bfa9cabc89fa5dba4c46ab39e52119be3c45ded235e34d3c48d00e84f551f`
- `desktop-light.webp`: `d7da8dafb0d3514df36ff89a84134fb34b9f9d73cb8fcf4db6625d1203563f87`
- `edit-dark.webp`: `286c3382aa1e9585284a69ab7d44e04f4a5e1b11750981507bd8e080588301b1`
- `edit-light.webp`: `1f5e2c3f16f9643f1b08313dc73843ecd3e759120a07a56178382ed8048ab27f`
- `record-bar-dark.webp`: `db403d4baad09b78d77dc29433bc95a45c235f9269056dccf7514eb958dcc6c1`
- `record-bar-light.webp`: `8ef0675dce57cf31dcd555e4afaad74d4b8301a038fe18860b7a50c9220438cd`

Everything under `docs/readme/` exists only for the repository README. Nothing here is
packaged, exported in the curated source archive or used by a test. The README claims no
acceptance result from these images; acceptance evidence lives in
[put.gd-evidence](https://github.com/putgd/put.gd-evidence) and is recorded in
[verification](https://github.com/putgd/test-harness/blob/trunk/docs/testing/verification.md).
