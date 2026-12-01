# README image sources

The README shows the application icon straight from `packaging/linux/putgd.svg`, so it
always matches the app. Everything else it shows is in `shots/`.

## Screenshots

`shots/` holds six screenshots copied unchanged from the put.gd website
([put.gd-site](https://github.com/patrick-hudson/put.gd-site) `public/_site/shots/`, commit
`1aba051` from put.gd-site PR #30, the `@2x` WebP files). They are real windows of put.gd 26.1201.7501
stable (commit `72543132d6139b621d315c7194543ddbee70344c`) on GNOME 50.6 (Wayland), Fedora Linux 44, taken by
the site's `tools/shots/` and recorded in its `shots.json`. Each comes in a dark and a light
version, and the README picks one with `<picture>` and `prefers-color-scheme`, as GitHub's
theme does. Uploads in them went to `demo.put.gd`, the site's demo destination.

| README file | Site file | What it shows |
| --- | --- | --- |
| `desktop-dark.webp`, `desktop-light.webp` | `desktop-*@2x.webp` (3840 × 2160) | History on the Fedora GNOME desktop |
| `edit-dark.webp`, `edit-light.webp` | `edit-*@2x.webp` (3218 × 2040) | The editor with a box, steps, an arrow, a label, a highlight and a redaction on the Apollo 11 plaque |
| `record-bar-dark.webp`, `record-bar-light.webp` | `record-bar-*@2x.webp` (2556 × 1494) | A region over a playing video and the recording bar |

To refresh them, copy the same files from a newer put.gd-site commit and update the version
and commit above and the credit line at the end of the README.

Demo media, credited at the end of the README as on the website:
[Sintel](https://commons.wikimedia.org/wiki/File:Sintel_trailer-1080p.ogv) © copyright
Blender Foundation | durian.blender.org, [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)
(the recording bar); NASA photos, public domain (the Apollo 11 lunar plaque `S69-38749` in the
editor, and the History thumbnails).

## Image checksums

- `desktop-dark.webp`: `c910a4b134fda3405b567b9c89a9401e0143a07dc84ef7c5b7d458c3ae561e07`
- `desktop-light.webp`: `f3cc504a672221c49d250df6e97aa7623899b52bbe60122825fd65df9b65c5e6`
- `edit-dark.webp`: `e3cf3add0292e9c3ba4921d39a657964978ae91dcccbd8b06ae10339c12f05d6`
- `edit-light.webp`: `b15f599d6f0403143594cd356dea35b84ec6a4df4f70e601f00ddcdac1ec8f28`
- `record-bar-dark.webp`: `cfcd5812b43d06267f819a7fb8c7161ad7d67552c044f75953fbc8ae1bfcc666`
- `record-bar-light.webp`: `a334130b8dd98efa19d9dbcd2faae70de1e7d5f77aa6a8643a436055369a4243`

Everything under `docs/readme/` exists only for the repository README. Nothing here is
packaged, exported in the curated source archive or used by a test. The README claims no
acceptance result from these images; acceptance evidence lives in
[put.gd-evidence](https://github.com/patrick-hudson/put.gd-evidence) and is recorded in
`docs/testing/verification.md`.
