# README image sources

The README shows the application icon straight from `packaging/linux/putgd.svg`, so it
always matches the app. Everything else it shows is in `shots/`.

## Screenshots

`shots/` holds six screenshots copied unchanged from the put.gd website
([put.gd-site PR #54](https://github.com/patrick-hudson/put.gd-site/pull/54),
[site commit `23f4f3251`](https://github.com/patrick-hudson/put.gd-site/tree/23f4f3251d86d0b85e5d2362dad278b8f8f7afe3/public/_site/shots)).
They show put.gd 26.1216.8695 (desktop commit `4b52f63cfe292fddf61b2432b153063eed6de9e9`)
in a Fedora Linux 44 QEMU guest running GNOME 50.0 on Wayland at 3840 × 2160
and 200% scale. The lab used the Fedora 44 x86-64 RPM from the stable draft
(SHA-256 `d030bf7cc83e740d36b106ca4c99561c4fdce61fc8b398ef046ea37b1f089eb3`).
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

- `desktop-dark.webp`: `cc2bc2cef7233e63d91e08f3cd2b2fe2825f2d598b4b8da6609d740615811b2a`
- `desktop-light.webp`: `d9675d973bcc10a0977d3e169b637724967e3ea4151c4141afea2eac286a58ee`
- `edit-dark.webp`: `286c3382aa1e9585284a69ab7d44e04f4a5e1b11750981507bd8e080588301b1`
- `edit-light.webp`: `1f5e2c3f16f9643f1b08313dc73843ecd3e759120a07a56178382ed8048ab27f`
- `record-bar-dark.webp`: `9b141e437798b72016e201044654d8ba7b25a67a9f0d6abb3652495d8f16e70b`
- `record-bar-light.webp`: `e3f7a33eece774d0786b0555b99eb795e5e52f377ad358c1e0ff014fe0e5fd5c`

Everything under `docs/readme/` exists only for the repository README. Nothing here is
packaged, exported in the curated source archive or used by a test. The README claims no
acceptance result from these images; acceptance evidence lives in
[put.gd-evidence](https://github.com/patrick-hudson/put.gd-evidence) and is recorded in
`docs/testing/verification.md`.
