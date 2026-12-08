# Changelog

## 0.4.2

### Building
- Builds on macOS: the Makefile finds Homebrew's OpenSSL, and compiles
  libhdhomerun into a static library from a `libhdhomerun` folder cloned
  from SiliconDust (see the README). The Linux build is unchanged.

### Debug files
- Packet times come from the transmitter's L1 time when the HDHomeRun debug
  capture carries it (one record per frame), so Capture Start, Capture
  Duration and the bitrates reflect real broadcast time instead of estimates.
- The LMT is read from the ALP signaling in debug files and shown in the LMT
  section, which also fills in the PLP column of the Service Summary.
- Without L1 signaling (debug files and pcaps made from them), the PLP table
  is filled from the LMT: every PLP it lists, including ones the capture
  didn't take, with Lock showing whether the capture has data for the PLP.
  The other L1 values are left blank and the L1 BSID is shown as not in the
  capture.
- Debug files no longer need -t: without L1 time, the capture length is taken
  from the span of the DASH segments when it can be worked out. -t still
  overrides it.

### Timing
- MPD listing: each Representation now shows the segment numbers seen in the
  capture and the wall-clock media time they cover, from the MPD
  availabilityStartTime, Period start and segment numbering / tfdt decode
  times, plus a check of the decode times against the numbering.
- Capture summary: new "Media Time in Capture" row; for captures with real
  timestamps, "First Packet vs. Media Time" shows delivery latency plus any
  capture clock error.

### Capture time
- The transmitter's L1 time is the reference for when a capture was made,
  wherever it is present: debug files, STLTP (the L1-Detail time of each
  preamble) and pcaps carrying the L1 time records in EtherType 0x88B5
  frames. A capture with its own clock is moved by one amount, the median
  difference over all frames, so packet spacing is unchanged.
- Input Info shows the capture clock against the L1 time (flagged past 0.5 s;
  for STLTP a lead of up to 5 s is normal), the TAI-UTC offset (from the
  station's SystemTime, flagged if not 37 s) and the first packet against the
  station's encoder clock (flagged outside -5 to +15 s).
- The L1 time is set aside, with the reason shown, when it doesn't keep pace
  with the capture, is off by exactly the TAI-UTC offset, or disagrees with
  both the capture clock and the encoder clock.
- STLTP captures without timestamps get their start and length from the L1
  time.

### PCAP input
- ALP signaling packets (such as the LMT) carried in Ethernet frames with the
  IEEE local experimental EtherType 0x88B5 are read into the LMT section
  instead of being misread as IPv4.

### Report
- When an MPD gives a Dolby channel mask (AC-4's
  `audio_channel_configuration:2015`, or AC-3/E-AC-3's `:2011`), the MPD
  details list the speakers as well as the count, e.g. "10 (5.1.4: L/R, C,
  Ls/Rs, Top front L/R, Top back L/R, LFE)". The `tag:dolby.com,2015` form of
  the AC-4 scheme is recognized, and AC-4 masks beyond the few listed before
  get a real channel count instead of the hex value.
- KEYDATA gains an `ATSC3:` section after the program lines, one line per
  program in the same order: `serviceId|channel|category|encrypted|broadband
  required|protocol|PLPs|hidden|hide in guide|^|`. Encrypted follows the
  lock icon (the SLT's `protected`), broadband required the globe icon, and
  PLPs come from the LMT. The existing lines are unchanged.
- The `ATSC3:` section starts with two signal-wide lines: `L1-BSID:` (the
  L1 signaling's BSID; `-1` when the L1 signaling has none, `nif` when the
  capture has no L1 signaling; the `BSID:` line stays the SLT's)
  and `CDT:` (1 if the capture has a Certification Data Table).
- The SLT's service configuration (`configuration="Broadcast"` or
  `"Broadband"`) is read and shown in each service's details. A Broadband
  service gets the Internet Required icon even when the station leaves out
  `broadbandAccessRequired="true"`, which A/331 requires with it; that
  omission is flagged.
- KEYDATA: the video bitrate fields hold the minimum, average and maximum of
  the service's video stream from the Data Usage chart, in bits per second,
  instead of zeros. The Source field is left blank instead of holding the
  service's signaling address. The last field holds the number of audio
  streams (the service's audio AdaptationSets: main, SAP, DVS...) instead of
  always 1; it stays 1 when the service has no MPD to count from. App-based services (category 3) that aren't
  hidden, such as GameLoop and Roxi, are listed along with TV and audio.
- The bitrate sparklines in Usage Analysis span the full width of the table.
- The explanations in Input Info moved into "i" pop-ups next to each label.
- Durations are shown in one consistent format.
- Clearer wording for capture time vs. broadcast (media) time in the summary.

### Fixes
- An MPD carried in a multipart service signaling package was dropped unless
  its part began with one of a few expected tags. MPDs from shaka-packager,
  which open with an XML comment, were never read: the service had no MPD
  section, and KEYDATA showed the codec, resolution and audio as Unknown.
  Any part that begins with `<` (after a byte-order mark or whitespace),
  gzip data or MIME headers is now read; a part that is still skipped is
  logged with its first bytes and headers under `-d`. The check that an MPD
  or S-TSID arrived complete also accepts a namespace-prefixed closing tag
  (`</mpd:MPD>`).
- Each update of a live MPD was listed as its own instance (14 in a
  one-minute capture). The `UTCTiming` value, the packager's clock, changes
  on every update and is now ignored when removing duplicates, as are
  SegmentTimeline entries; MPDs with a namespace-prefixed root are now
  compared the same way. The update with the newest `publishTime` is kept.
- A Representation without a `scanType` attribute was reported as interlaced
  in KEYDATA (a 59.94 fps 3840x2160 stream showed as `2160i`) and with
  neither `i` nor `p` in the service summary. Both now show `p` unless the
  MPD says `scanType="interlaced"`.
- A media segment whose number was damaged in the capture (a bit error in
  its TOI) no longer stretches the segment range and the Broadcast Time of
  the Media (one WPCH capture showed the media ending in 2043). Numbers far
  from the run the rest of a stream's segments form are set aside, and the
  report says how many.
- Signed Multi-Tables are read by their structure (LLS_table_id 0xFE:
  per-table headers, then the signature length). Any LLS table with bytes
  left over after its gzip data used to be listed as another "SMT Signature
  Block" with a made-up length and an unknown algorithm.
- RENDER could hang at 100% CPU on a corrupted metadataEnvelope (infinite loop
  in XML normalization).
- MMT streams were counted twice in the data usage figures, which could put
  the average bitrate above the maximum.
- The L1B PAPR reduction field was too short for "Tone reservation only" and
  showed "Tone reservatio".
- Copies into fixed-size text fields always end the string.
- Captures with an RTP/MPEG-TS stream carrying null packets wrote one byte
  past the stream type field ("RTP/MPEG-TS Null" is 16 characters); with
  the optimized build this stopped RENDER with "buffer overflow detected".

### Performance
- The duplicate-table check normalizes each document once instead of once per
  pair compared, which was most of the run time on long captures.
- Per-packet work no longer scans every stored table or every data stream.
- Storing a table no longer compares it with every stored table of its type:
  tables are indexed by a hash of their content. On stations whose tables
  change slightly with each repetition this took minutes (one capture went
  from 367 s to a fraction of that).
- Working out each packet's media type (video, audio, captions…) from the
  S-TSID no longer searches every stored table each time; the answer for each
  stream is remembered and only newly stored tables are searched.
- Built with the compiler's optimizer (-O2); the build has no warnings.
- Reports are byte-identical to before, apart from the run time stamps; the
  work on a test capture dropped by more than half.

## 0.4.1
- Replaced the L1 detail parser with the updated drop-in version developed
  for the HDHomeRun TUI.

## 0.4.0
- Most recent public release.
