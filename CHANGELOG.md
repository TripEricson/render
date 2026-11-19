# Changelog

## Unreleased
- MPD listing: each Representation now shows the segment numbers seen in the
  capture and the wall-clock media time they cover, from the MPD
  availabilityStartTime, Period start and segment numbering / tfdt decode
  times, plus a check of the decode times against the numbering.
- Capture summary: new "Media Time in Capture" row; for captures with real
  timestamps, "First Packet vs. Media Time" shows delivery latency plus any
  capture clock error.
- Debug files no longer need -t: the capture length is taken from the span of
  the DASH segments when it can be worked out. -t still overrides it.

## 0.4.1
- Replaced the L1 detail parser with the updated drop-in version developed
  for the HDHomeRun TUI.

## 0.4.0
- Most recent public release.
