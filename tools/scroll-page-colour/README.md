# A page that changes colour under bars that stay

Tools and tests for issue #3657: a page that starts white and turns black (or the
other way round) comes out of a scrolling capture with white areas or missing text.
**No fix here.** Three rules were tried and each one made other pages worse. This
branch keeps what the next attempt needs.

## The cause

put.gd knows two colours of the page: the commonest one on the first screen, and
the one most often behind moving text over the whole capture. After a long white
start, black is neither for thousands of rows. The white of the bars is then taken
for the page and the page's black is refused. Next to a dark button or bar, the
page's dark areas are held back with it, with the text between them.

## What was tried

`tries/` has each one as a patch against `src/core/ScrollTracker.*` of nightly
`eaf976f28` (with #3569).

| Patch | Rule | Keychron, wrong blocks | What got worse |
| --- | --- | --- | --- |
| none | today | 9,454 | |
| `1.patch` | a colour behind an eighth of the text that moves in one step is the page's too | 1,538 | side menu of the Python docs drawn into the page; banners in the colour of a card or of the dark part |
| `2.patch` | the same, but a bar or box in that colour keeps its own rectangle | 1,538 | the same, a little less of it |
| `3.patch` | the colour most often behind moving text over about the last screenful is the page's too | 6,719 | a late navy banner over a page that turns black, a dark banner over one that turns white |

About 1,300 of Keychron's blocks are animated lights, wrong in any version.
`3.patch` leaves the Python docs alone and repairs lines of code missing on MDN at
three times the speed. It fails on Keychron because most of the text there stands
on dark grey cards, not on the black page.

Not tried: treating the bars' own colour as the page's no longer once no moving
text stands on it. The white in Keychron's picture comes from its white bars.

## Tests

`scroll_tracker_contract_colour` (`testPagesThatChangeColour`) has nine pages at
two speeds. Five of the eighteen fail on today's code; the others have to stay
whole. It doesn't catch every way the tries failed, so use the drawn pages too.

## Programs

Run everything on a lab machine.

- `build.sh BEFORE AFTER OUT` builds them for two versions of the tracker.
- `scenes PART PARTS [FOLDER NAME]` draws 3,120 pages under bars, banners, boxes
  and buttons and counts wrong pieces in both versions. Every pixel of the page is
  known, so this is the strictest check. With a name it saves both pictures.
- `both NAME LIST REFERENCE EVERY [FOLDER]` runs a recording through both. Where
  something stands still on the screen, a frame doesn't count as proof of the page;
  `patchy` counts broken-up pieces there, before and after. Look at the saved
  pictures as well: an earlier score called pieces of a menu "better".
- `replay.py NAME VERSION EVERY` does the same for the Keychron and Stripe
  recordings, which are on `k72` in `~/work/kc3657/keep`.
