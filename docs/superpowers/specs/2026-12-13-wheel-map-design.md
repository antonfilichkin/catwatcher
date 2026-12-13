# Wheel map: top view for assigning channels

## Intent
The rover is a 4-wheel mecanum chassis (reference photo `Dantty-6961e336de13c.png`). Assigning motor channels in a
table is hard to picture. The user wants a top view of the rover in Settings → Motors → "3. Assign wheels", with two
dropdowns next to each wheel: channel and direction. A channel chosen for one wheel is not offered for the others.

## Goals
- Top view: chassis plate with a "front" arrow, 4 yellow wheels with slanted roller lines (mecanum X pattern seen
  from above: front-left and rear-right "\", front-right and rear-left "/").
- Per wheel: channel select ("—" + channels not used by other wheels + its own) and direction select
  (forward / reversed).
- Save disabled until every wheel has a channel. Saves the same `/api/config` fields as today (pN, iN).
- Layout option 0 renamed to mean mecanum (or omni wheels on the corners); option 1 (+) keeps working, drawn with
  wheels on the four sides.
- Fits a 360 px wide phone.

## Non-goals
- Firmware changes. The X mixing already equals standard mecanum mixing.
- Per-wheel test button (offered, not requested).

## Approaches
1. **CSS grid with named areas per layout, inline SVG wheels and chassis (chosen).** Native selects, no library,
   small, works on phones.
2. One big SVG with foreignObject selects. Rejected: fiddly on mobile browsers.
3. Absolute positioning over a bitmap of the photo. Rejected: adds an image to the firmware, scales badly.
