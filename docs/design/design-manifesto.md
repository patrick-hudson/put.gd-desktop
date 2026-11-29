# Design manifesto

put.gd's interface is judged against two design philosophies: Dieter Rams' ten
principles for good design and Dave Feldman's Pragmatic Design Manifesto. Four
interaction sources cover what those two leave out: how the app responds,
recovers and asks for attention. Use them all when you design a screen, revise a layout or review UI work, including
every council review of a design. The [visual language](visual-language.md),
[appearance](appearance.md), [interface wording](voice.md) and
[UI catalog](ui-catalog.md) say how put.gd applies them: tokens, controls,
words and renders. This page says what "good" means.

## Dieter Rams: ten principles for good design

Good design is:

1. Innovative
2. Useful
3. Aesthetic
4. Understandable
5. Unobtrusive
6. Honest
7. Long-lasting
8. Thorough down to the last detail
9. Environmentally friendly
10. As little design as possible: "Less, but better"

## The Pragmatic Design Manifesto

Source: Dave Feldman,
[The Pragmatic Design Manifesto](https://uxdesign.cc/the-pragmatic-design-manifesto-efaa260e8c4a).
It has five principles, each a trait preferred over its opposite, like the
Agile Manifesto. This is a summary:

1. **Communication over creation.** A design communicates an experience and its
   reasons to the people who build it. Work that doesn't help build the product
   is waste. Completeness is judged on the product, not on intermediate
   artifacts.
2. **Realism over idealism.** Design is a series of trade-offs against
   engineering effort, goals and budget. Take part in the trade-offs instead of
   arguing only one side. Find compromises that keep the result usable,
   including cutting scope where needed.
3. **Stewardship over choice.** Design shapes choices. Limit choice to limit
   cognitive load, and guide people toward what their best selves would want
   with sensible defaults and gentle nudges, never dark patterns. Asking for an
   explicit choice everywhere is also a choice, and it costs the user effort.
4. **Purpose over art.** Beauty serves purpose. No ugly design, but nothing
   beautiful in a vacuum either. Visuals, motion, interaction and words are one
   job. Density and whitespace follow what the user is doing.
5. **Outcome over process.** Frameworks and processes serve the outcome. Use as
   much of them as the project needs.

## Interaction and attention

Rams and Feldman say what a screen should look like and how much should be on
it. These sources say how it should behave. Only the parts that fit a
capture tool that lives in the tray are used here.

- **Jakob Nielsen,
  [10 usability heuristics](https://www.nngroup.com/articles/ten-usability-heuristics/).**
  put.gd uses four: the system status is always visible (1), errors are
  prevented (5), people recognize instead of recall (6), and people can
  recognize, understand and recover from errors (9).
- **Amber Case, [Calm Technology](https://calmtech.com/).** Technology asks for
  the smallest possible amount of attention, informs and creates calm, works
  in the periphery and keeps working when it fails. Rams 5 keeps a screen
  quiet. Calm Technology keeps the app quiet over time: when it interrupts and
  how loudly.
- **Jef Raskin, *The Humane Interface*.** The computer never harms the user's
  work, and doesn't let it come to harm by doing nothing. It never wastes the
  user's time. Modes cause errors because people act by habit, so every mode
  is visible and easy to leave.
- **Alan Cooper, *About Face*: application posture.** A surface's posture is
  how it holds attention, and it decides that surface's density, chrome and
  input:
  - *Daemonic:* works unseen. The tray resident is daemonic.
  - *Transient:* appears for one job, then goes. The region picker, the tray
    menu and notifications are transient.
  - *Sovereign:* holds attention for a while. The main window with its
    command band, History, Settings and the image editor are sovereign.

Two shorter rules go with these. KDE's
[Human Interface Guidelines](https://develop.kde.org/hig/) ask for software
that is "simple by default, powerful when needed", which is item 8 in a
line. The Doherty threshold (Doherty and Thadani, IBM, 1982) found that
people stay in the flow of their work when the system answers within about
400 ms. put.gd's own rule follows from it: a press answers within that, and
slower work shows progress.

## Accessibility where it makes sense

put.gd is a visual tool. Drawing a region, marking up an image and other
direct work on the picture need a pointer. Forcing a keyboard path through
them breaks them. Don't mark such a task down for having no keyboard path.

Accessibility counts wherever it fits a visual app, and there it is part of
"thorough" (item 6):

- Menus, dialogs, forms, Settings and History work from the keyboard, with a
  sensible focus order and visible focus.
- Every control has an accessible name, and icon-only buttons have text for
  screen readers.
- Text and focus meet the contrast that [appearance](appearance.md#tokens)
  sets and checks.
- Pointer-first surfaces still offer the keys people expect: Esc leaves,
  Enter confirms and the arrow keys nudge where they already do.

## The review list

A design review scores **each item out of 10** on its own, then gives an
overall score. The overall score is the reviewer's own judgment of the whole
design, not an average of the items. As a guide: 10 means nothing worth
changing, 8 is good with minor problems, 6 works but has problems a user would
notice, and 4 or lower gets in the user's way.

For every item, list what keeps it from a 10: the problems you see, ranked by
how much they hurt the user, each with a fix that can be built in Qt Widgets.
Point at the screen, mockup or wireframe, and add `file:line` when the code
exists. Say when a problem is a risk you couldn't confirm, such as interaction
behavior that a static render can't show, rather than a defect you saw. When
the evidence can't support a score for an item at all, such as keyboard use in
a static mockup, write `not assessed` with what would be needed to judge it,
and base the overall score on the items you could judge.

Review only the user interface: what is on screen, how it is arranged, how it
reads and how it responds to input. Agent, CLI and MCP parity, backend
behavior, packaging and process are reviewed elsewhere.

1. **Useful** (Rams 2). Every element on screen serves the task in front of
   the user. Nothing distracts from capturing, editing, recording, uploading
   and finding results.
2. **Understandable** (Rams 4). Each screen explains itself. Its main task,
   current state and next step are clear without hovering or reading the
   documentation. Tooltips and hints may add detail, never the essentials.
3. **As little design as possible** (Rams 10). Remove what doesn't earn its
   place: extra bands, borders, labels, repeated facts, decorative chrome.
   Count the things on each screen and ask which could go.
4. **Unobtrusive** (Rams 5). The interface is a neutral, restrained tool that
   recedes behind the user's content. Screenshots, recordings and the user's
   files lead, and chrome follows.
5. **Honest** (Rams 6). The interface never claims more than it does. States,
   outcomes, privacy, sharing, what is saved and what is uploaded are stated
   exactly, with no false reassurance.
6. **Aesthetic and thorough** (Rams 3 and 8). Craft down to the last detail:
   alignment, spacing rhythm, type, icon optics, every state, light and dark,
   large text, and
   [accessibility where it makes sense](#accessibility-where-it-makes-sense).
   Nothing looks arbitrary or unfinished.
7. **Long-lasting** (Rams 7). Timeless rather than trendy. No fashionable
   effects that will date. A calm visual language that will still look right in
   five years.
8. **Stewardship over choice** (Pragmatic 3). Good defaults and guided
   choices. Fewer, better options. Settings a person rarely needs are out of
   the way, and no choice is offered that the app could make well itself:
   simple by default, powerful when needed.
   Defaults never replace the user's own decision where put.gd's guarantees
   require one: what is uploaded and shared, encryption, where credentials are
   kept, and installing updates.
9. **Purpose over art** (Pragmatic 4). Beauty comes from purpose. Density,
   whitespace, emphasis and motion follow what the user is doing on each
   screen. Visuals, words and interaction work as one.
10. **Realism and communication** (Pragmatic 2 and 1). The design can be built
    and stays consistent in Qt Widgets on Linux desktops. It uses shared
    patterns rather than one-off creations, and the interface itself
    communicates its intent.
11. **Feedback and recovery** (Nielsen 1, 5 and 9; Raskin). Item 2 judges
    whether a screen explains its state. This item judges feedback over time
    and recovery. While put.gd selects, captures, records or uploads, the user
    can tell, in the periphery where that is enough: a tray badge that clears
    is fine when History keeps the outcome. A press answers within about
    400 ms, and slower work shows progress. The current mode is visible, and
    Esc leaves it. The design makes mistakes hard to make. When something
    fails, the message gives the cause and the next step. Nothing is lost
    silently: what a feature keeps survives the failure, and work its
    contract discards, such as an interrupted edit or recording, is reported
    as interrupted. Feedback never turns into friction: an explicit upload
    gets no routine confirmation, undo step or "uploading…" notice
    ([interface wording](voice.md)). A privacy check the user turned on, such
    as the sensitive text check, is not friction.
12. **Calm and posture** (Calm Technology; Cooper). Each surface takes the
    attention its posture calls for. The tray resident stays out of sight and
    speaks only when the user needs to know or act. Transient surfaces open
    fast, do one job and leave nothing behind. Sovereign windows support
    longer work with the density it needs. Notifications report outcomes the
    user needs, once, at the volume the outcome warrants.

Rams 1 (innovative) and Rams 9 (environmentally friendly) count only where they
apply to a desktop interface: innovation that makes the app more useful, and
visual pollution under items 3 and 4.

Answer in this form:

```
Item 1  Useful                        N/10 or not assessed  — one-line justification
...
Item 10 Realism and communication     N/10 or not assessed  — one-line justification
Item 11 Feedback and recovery         N/10 or not assessed  — one-line justification
Item 12 Calm and posture              N/10 or not assessed  — one-line justification
Overall N/10

Findings (grouped by item, most severe first):
- [high|medium|low] item K — where (screen or mockup, file:line if code exists) — problem — concrete fix
```

## Council reviews

A council review gives this page, the design documents linked above and the
work under review to one strong model from each of three providers.

- **Blind reviews.** Reviewers are never told a target score, a pass bar or
  what earlier rounds scored. They score and list problems, and the
  coordinator judges the result from their answers.
- **Scope.** The coordinator holds the scope. Findings that would add features
  or change approved behavior go to their own issue instead of growing the work
  under review. A finding that the work breaks intended behavior, such as the
  wheel rule in [visual language](visual-language.md), is fixed in the work
  itself.
