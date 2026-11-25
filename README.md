# RENDER — RabbitEars NextGen Data Evaluator and Reporter

**Version 0.4.2**

RENDER parses ATSC 3.0 signals and writes the results as an HTML report, similar to the TSReader HTML Export format. It was written with the help of Google Gemini and Anthropic Claude. It targets the Linux command line, but should compile on the Mac with the right prerequisites, and getting it working on Windows should be possible.

## Supported input formats

**Packet data**
- HDHomeRun Debug
- IPv4-PCAP
- ALP-PCAP
- STLTP-PCAP (partial)

**Text data**
- HDHomeRun `plpinfo` format
- HDHomeRun `l1detail` format
- HDHomeRun TUI text output format

Unless the packet data is STLTP-PCAP, you need both the packet data and the text data for full information. The best combination at present is an ALP-PCAP plus either the `l1detail` string or the HDHomeRun TUI text output, from an HDHomeRun with the Dev upgrade. Give the two files the same name. Together they provide everything RENDER can currently parse.

## What it decodes

Supported or mostly supported:

- PLP information (if any text data is available)
- L1 Basic and L1 Detail (if `l1detail` or TUI text from a Dev unit is available)
- Link Mapping Table (ALP-PCAP or STLTP-PCAP)
- Service List Table
- Capability Descriptor Table (signal signing)
- Broadcast Positioning System
- ROUTE-based audio/video and data streams
- Most other LLS tables, including AEAT, RRT, SMT, etc.
- Basic info on MPEG-TS packets
- Data usage analysis (fully supported only for ALP-PCAP or STLTP-PCAP)
- Minimal eGPS support
- Partial ESG support

### Known issues

- **MMT media**: the MMT parsing is believed to work, but no station appears to transmit the signaling it needs to work properly. A workaround is in place, but it captures the audio/video parameters only some of the time and should not be considered reliable.
- **ESG**: some stations still show no ESG data, or incomplete ESG data. This will continue to be reviewed.
- **eGPS**: RENDER displays the raw eGPS data, but it appears to be a proprietary format with little or no public documentation. Attempts to reverse-engineer it beyond minimal header support have been unsuccessful.
- **Bitrates**: the usage chart always shows total data and packet counts. For the debug and IPv4 input formats, the data needed for bitrates is missing and probably cannot be reverse-engineered.

## Building

### Ubuntu / Debian

```bash
sudo apt install build-essential pkg-config libpcap-dev libxml2-dev zlib1g-dev \
    libssl-dev libavcodec-dev libavutil-dev libcurl4-openssl-dev libhdhomerun-dev
```

### Red Hat / Fedora

```bash
sudo dnf install gcc make pkgconf libpcap-devel libxml2-devel zlib-devel \
    openssl-devel libcurl-devel libhdhomerun-devel ffmpeg-devel
```

(`ffmpeg-devel` comes from RPM Fusion.)

Then build:

```bash
make
```

This produces an executable named `render`.

## Running

Put a PCAP or debug file in the folder with the executable. Then create a text file with the same name, ending in `.txt`, containing the output of the HDHomeRun `plpinfo` command and, if available, the `l1detail` string.

If you use the latest HDHomeRun TUI instead, pressing `a` or `z` to capture a debug or PCAP file produces a matching capture and `.txt` file automatically.

Then run:

```bash
./render <pcap or debug file>
```

RENDER writes an HTML file with the same name for you to review.

### Capture time

RENDER takes the capture's time from the transmitter's L1 time wherever it is present: HDHomeRun debug captures record it for every frame, STLTP carries it in the L1-Detail of each preamble (when the station sets `L1B_time_info_flag`), and pcaps made from debug captures carry the same records. L1 time is GPS-locked, so it is the reference. When the capture has a clock of its own (pcap timestamps), the whole capture is moved by one amount, the median difference between the two over all frames, so the spacing of the packets stays exactly as captured. Input Info shows how far the capture's clock was from the L1 time (flagged past half a second; for STLTP, which reaches the transmitter ahead of air, a lead of up to 5 s is normal), the TAI&ndash;UTC offset (from the station's SystemTime table, flagged if it isn't 37 s), and how the first packet compares with the station's encoder clock from the media timestamps (flagged outside -5 to +15 s).

RENDER keeps the capture's own clock, and says why, when the L1 time fails a check: it doesn't keep pace with the capture (frozen or jumping), it is off by exactly the TAI&ndash;UTC offset (a station sending UTC where L1 calls for TAI), or the capture clock and the encoder clock agree with each other and not with it.

Debug files without L1 time carry no timestamps. RENDER works out their length from the DASH media segments in the capture (MPD `availabilityStartTime` plus segment numbering), which also gives the wall-clock time of the media. Give `-t <length>` (e.g. `-t 3:30`) to set the length yourself instead. The media time comes from the station's encoder clock, so it is only as accurate as that clock.

## Feedback

RENDER is highly experimental. If any output looks questionable, or you have questions or comments, reach me by e-mail at webmaster@rabbitears.info or on the [RabbitEars Discord](https://discord.gg/tnamT4eccd).

## Merging debug captures: dbgmerge

`dbgmerge` combines debug (`.dbg`) captures of the same broadcast made on several tuners into one capture with the earliest start, the latest end, and reception errors outvoted.

```bash
./dbgmerge -n rf24-3102_T2 -d merged -s "2026-11-17 14:19:40" finished/rf24/3102_T2/*.dbg
```

This writes `merged/rf24-3102_T2-20261117-141938-p0-eas.dbg`, `...-p1-eas.dbg` and `...-p0p1-eas.pcap`. With `-P` only the `.pcap` is written. It holds every IP packet RENDER uses, plus the LMT and the transmitter's L1 time of every frame (in EtherType 0x88B5 frames), so RENDER can check the packet times against the L1 time. Where tuners covered different PLPs over slightly different spans, the pcap is trimmed to the span every PLP covers, so no stream shows a false gap at the edges; if that would cut more than 10 s at either end, it is left whole and the log says so (`-F` never trims); the merged `.dbg` files are a lossless copy of the voted PLP streams, for re-extracting later. The name uses the merged capture's start: `-s` is taken as the median tuner's start, adjusted to the earliest tuner. The tag (`eas`) comes from the input names, or from `-T`. Without `-n`, `-o prefix` gives `prefix-plpN.dbg` and `prefix.pcap`.

Times come from the transmitter's L1 time. HDHomeRun debug captures record the L1 time of every frame (a small `08 00 05 f0` record in the stream). `dbgmerge` timestamps every packet from those records, names the files from the actual start, and lines up the PLPs through their shared frame times. `-s` is the fallback for captures without L1 time: it is taken as the median tuner's start, and checked against the station's encoder clock from the DASH manifest and segment numbering. The first video packet should arrive -5 to +15 s after the start of the media it carries; if it doesn't, the run is **SUSPECT**. With no manifest, or an encoder clock more than a day off, it is **UNVERIFIED**. With L1 time, the log notes how far the median tuner started from `-s`, and whether the station's encoder clock is off. Each run appends the status, the time source, the reasons and the times compared to `dbgmerge-times.log` in the output directory (or `-L file`). That log also notes tuners that started more than 3 s from the median, files that didn't line up, and tuners with poor reception.

Two-PLP captures (`...p0p1-eas.dbg`, one tuner recording both PLPs) use a different layout: whole ALP packets, each tagged with its PLP by a `08 00 05 f1` record, instead of a PLP's baseband stream. They can't be lined up byte-for-byte with single-PLP captures, so they are merged as their own group. In the pcap, each PLP's packets come from its single-PLP files where there are any; two-PLP captures fill in PLPs and stretches of time those don't cover.

Poor reception: a quick sample vote measures how often each tuner disagrees with the others. A tuner losing more than 1% of sampled votes (`-q`) is left out of the merge and listed in the report and the log, as long as at least one well-received file of that PLP remains. With `-k` such tuners still vote, but where one is the only copy its data is not trusted: it is trimmed at the start and end, and blanked in between.

- Files of the same PLP are lined up by content. Each piece of the merged stream is chosen by majority vote over every copy that covers it. A tie goes to the copy with more valid IP headers around it.
- Timing comes from the millisecond counter in the debug cell headers.
- The PLPs share no content, so they are lined up by assuming the median tuner of each PLP started at the same moment, which should be good to about a second.
- Output: `merged-plpN.dbg` for each PLP, readable by RENDER as before, and `merged.pcap` with the IP packets of all PLPs, timestamped. `-s` sets the local time of the median tuner's start. Without it, the PCAP starts at 1970-01-01.
- `-p N` sets the PLP of the files that follow. Without it, the PLP is read from names like `...ch533000000p1-eas.dbg`.
- Files with dropouts, where the tuner lost data mid-capture, are handled: alignment is checked every 64 KB, dropouts are found and reported, and the rest of the file is still used. A file may also run past the others; that extra stretch is added to the merge.
- The report lists each file's start and end relative to the others, how much data it holds, any gaps, and how often it was outvoted. Use it to spot captures that fired early or late, or had reception problems.
- A dropout in a stretch that only one file covers can't be detected, since there's nothing to compare against. Data after it is then placed early by the length of the dropout.

## Credits

- **drmpeg**: his L1 detail parsing code from [dtv-utils](https://github.com/drmpeg/dtv-utils) has been adapted for RENDER. Like RENDER, it is licensed under GPLv3.
- **FFmpeg / libavcodec**: licensed under the LGPL 2.1.
- **AC-4 patch**: [ffmpeg-with-ac4](https://github.com/funnymanva/ffmpeg-with-ac4), licensed under the MIT license.

## License

RENDER is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version. See [LICENSE](LICENSE).
