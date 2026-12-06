# Making a boat drawing for the app

The home screen shows a drawing of your boat seen from above, with a card for each part
(thrusters, battery, charger) and a line from each card to its spot in the drawing. You
can load your own drawing: Settings → Display → Boat drawing → *Load…*. This page says
how to make one that the cards can point at.

The default drawing, `Gen4_Android_App/web/boats/panta-rhei.svg`, is a working example.

## What the app needs

1. **An SVG file**, the boat seen from above, **bow pointing up**.
2. **A `viewBox`** on the `<svg>` element, e.g. `viewBox="0 0 400 810"`. The app scales the
   drawing to fit and keeps its shape. A tall, narrow drawing (about 1 : 2) fills the
   screen best, as the drawing gets about a quarter of the screen width.
3. **One element per part, with an `id`**: the "marks" the cards point at. A mark can be
   a `<rect>`, `<circle>`, `<ellipse>`, `<path>`, `<polygon>` or a `<g>` group. For a part
   made of several pieces, such as two battery boxes, put them in one `<g>` and give the
   group the id.

   | Part | Example id (any name works) | Where |
   |---|---|---|
   | bow thruster | `bow_thruster` | the tunnel or the motor in the bow |
   | main motor | `main_motor` | the motor (inboard) or the outboard |
   | battery | `battery` | the battery box(es) |
   | charger | `charger` | where the charger sits (e.g. the console) |

4. **Marks as outlines:** draw them with `fill="none"` and a stroke (e.g. a dashed rectangle
   over the motor). The app fills each mark with the card's state colour (green, amber,
   red, grey), so they should cover the area that should light up, and nothing more.
5. **Marks on top:** put the marks last in the file (or at least after whatever lies under
   them), so nothing else covers them.
6. **Ids are unique**, letters, digits, `-` and `_` only (no spaces).

Then in the app: Settings → Display → for each card, choose its id under **Marks**, and
press **Save**.

## What is removed or ignored

For safety the app removes scripts, event handlers (`onclick` …), embedded web content
(`foreignObject`), and links to other files. Use plain shapes and colours. Embedded images
work only as `data:image/…` (better to avoid). Fonts may not match; turn text into paths,
or leave it out.

## The arrows of a thruster

For a card with **Direction bars** on, the app draws a ◀ and a ▶ next to its mark, to show
which way the thruster pushes. Leave a little room left and right of a bow-thruster mark.

## Checking it

- **On a computer:** open the website version's demo
  (https://ispointless.github.io/T2_Gen4_Batrium_Link/app/#demo), go to Settings →
  Display, load the drawing, set the marks, and look at the home screen. The demo works
  without a T2 link.
- **Mark too big or small:** the app outlines the element's own shape; adjust it in the
  SVG.
- **"Not loaded":** the file isn't valid SVG; open it in a browser to see the error.

## Letting an AI agent make it

You can hand this page to an AI assistant (e.g. Claude) with a photo, deck plan or
sketch of your boat. A prompt that works:

> Make an SVG drawing of my boat seen from above, bow pointing up, following the
> instructions in this document (pasted below). The drawing is for a dashboard on a dark
> screen: use muted greys for the hull and deck, no text. viewBox about 400 × 800.
> Add these marks as separate elements with these ids, drawn as dashed outlines with
> fill="none", placed last in the file:
> - `bow_thruster`: the bow thruster tunnel, about 15 % from the bow;
> - `main_motor`: the inboard motor, about halfway;
> - `battery`: a group of two battery boxes, port and starboard, at the stern;
> - `charger`: the charger in the steering console.
> No scripts, no external links, no embedded images.
>
> [paste this document]

Check the result in the demo, as above, and ask for adjustments ("move the battery
boxes 20 px towards the stern", "make the motor mark narrower").
