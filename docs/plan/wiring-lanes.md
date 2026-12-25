# Wiring lanes

Studio One 3 is the UI model. A control lives on the arrange timeline, in a lane under the track, and the thing you draw is the thing that plays. Lua is not part of this DAW. Video is the last lane.

The A button in the track header, and Edit > Show Automation, open the lanes. They share the arrange bars and scroll.

## Lane 1 — Volume curves (this pass)

Under each arrange track, a volume lane. The blue line is the fader, loud at the top, in the same dB scale as the mixer. No points yet means one flat line at the current fader.

- Pointer: click the line to add a node, drag a node to move it. Time snaps to the grid. Delete or right-click removes the node.
- Paint: drag in the lane to draw the curve. Points follow the hand and are not snapped to the bar.
- Two points arm playback. The engine plays straight segments in this dB scale, which is its logarithmic gain curve.
- The lane header shows Volume and the level at the playhead.

Still later in this lane: line, parabola, and sine draw shapes, and a bend handle between two nodes.

## Lane 2 — Pan and plugin lanes (this pass)

Same lane chrome. The header is a menu: Volume, Pan, then each plugin and its knobs. One lane is open at first. + stacks a second, and − on that lane puts it away. A parameter already showing on the other lane stays out of the menu. Pan is its own lane, center in the middle, L at the bottom, R at the top. A plugin lane is that knob, 0 at the bottom and full at the top. Two points arm playback for that parameter. Hiding a lane does not erase the curve.

## Lane 3 — MIDI editing (this pass)

Inside the roll: a velocity lane under the keys, more than one selected note, and a marquee. Each bar shows one octave as twelve columns, one pitch each, so a chord does not stack. Click the octave name to step to the next octave that has notes. Dragging moves or trims the whole selection. The lane does not scroll with the keys, and a click on empty grid still plants a note. On the region, Remove Overlap shortens a note that covers the next one on the same pitch. Patch change, transform, unlink, and deinterlace stay later. Quantize, transpose, and legatize already run from the Region menu.

## Lane 4 — Region finishing

Rename, group and ungroup, align to sync, fade length, split at transients, and make mono.

## Lane 5 — Transport

Playhead to mouse, tab to transient, session start and end, follow playhead. Record with preroll, record with count-in, and the roll transitions stay off until a pass is aimed at them. Play with preroll and play-and-return already work.

## Lane 6 — Session housekeeping

Unused sources, peak rebuild, wastebasket, and metadata. Mixer-strip import and templates wait until the session folder has a place for them.

## Lane 7 — View

Clock modes, the marker ruler, and saved editor views. The extra windows (meterbridge, big clock, MIDI tracer, help links) stay off this list.

## Lane 8 — Video

Last. Open Video stays the alert. No picture monitor, no export to video, no lock to video, until the lanes above are in use.
