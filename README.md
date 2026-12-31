# Audex

Audex is an audio CD ripper engineered for **bit-perfect** extractions, combining a dedicated secure reading engine with **AccurateRip** and **CUETools Database** (CTDB) verification and automatic **image repair**.

| ![Audex main window with a loaded disc: metadata, track list and output profile](screenshots/main-window.png) | ![Time-lapse of a secure rip: reading, verification against AccurateRip and CTDB, encoding and the rip log](screenshots/rip-timelapse.gif) |
|:---:|:---:|
| *Disc, metadata and output profile in one window* | *A secure rip in time-lapse, up to the verified rip log* |

---

## Table of Contents
- [Key Features](#key-features)
- [Requirements](#requirements)
- [Build and Install](#build-and-install)
- [Quick Start](#quick-start)
- [Extraction & Verification Modes](#extraction--verification-modes)
- [Advanced Features](#advanced-features)
  - [HDCD Detection](#hdcd-detection)
  - [CD+G Graphics](#cdg-graphics)
  - [Pre-emphasis](#pre-emphasis)
  - [CTDB Repair](#ctdb-repair)
- [CLI Tool (`audex-cli`)](#cli-tool-audex-cli)
- [Verifying a Rip](#verifying-a-rip)
- [Changes from Audex 0.x](#changes-from-audex-0x)
- [Known Limitations](#known-limitations)
- [Developer Notes](#developer-notes)
- [Roadmap](#roadmap)
- [Author's Note](#authors-note)
- [Authors & Acknowledgments](#authors--acknowledgments)

---

## Key Features

### Extraction Engine

- **Secure Mode:** Multi-pass sector comparison with drive cache defeat and multi-round error recovery.
- **Verification:** Integrated AccurateRip (v1/v2) and CUETools Database (CTDB) verification.
- **Hardware Integration:** Per-device read offset correction, overread into lead-in/lead-out and optional C2 error pointer support.
- **Disc Layout Support:** Supports Hidden Track One Audio (HTOA / Track 0), Enhanced CD / CD-Extra, Mixed Mode CDs, CD-Text, CD-G and Q sub-channel scanning.
- **Sub-channel Extraction:** Error detection via CRC and parity, correction and re-reading of faulty sectors, automatic de-interleaving and Q-channel offset correction.
- **Pregap Handling:** Pregaps can be placed at the end of the preceding track or at the start of their own track.

### Encoding & Tagging

- **On-the-Fly Encoding:** Encodes tracks live while ripping using temporary .part files, renaming them only once complete and tagged.
- **Native Encoder Plugins:** Built-in support for FLAC (libFLAC), MP3 (LAME), Opus (libopusenc), AIFF and uncompressed WAVE.
- **Custom Encoders:** Configurable CLI encoder integration via STDIN (e.g. `fdkaac`, `ffmpeg` ALAC) with presets in `encoderpresets.json`.
- **Comprehensive Tagging:** TagLib-powered tagging across all formats (ID3v2.4, Vorbis comments, MP4 atoms) with MusicBrainz IDs and embedded cover art.

### Metadata & Output

- **Multi-Source Metadata:** MusicBrainz disc ID lookups, CD-Text and gnudb (CDDB) support with Cover Art Archive integration.
- **Metadata Caching:** Lookups are cached locally in `~/.cache/audex/metadata` using full TOC requests to avoid disc ID collisions.
- **Output Profiles:** Flexible profiles control track splitting or full-disc image output, file/folder naming, cue sheets, M3U playlists, log files and post-rip automation scripts.

### Secure Mode and Verification

In secure mode (off by default, enabled per drive), Audex reads a track only once if the result can be proven: its checksum is compared with AccurateRip and, if enabled, the CUETools Database (CTDB). A confirmed track needs no second read, which saves time and reduces wear on the drive.

Audex falls back to a full secure read, with sector-by-sector comparison and error recovery, if

- neither database knows the disc, or
- the checksum of the track is not confirmed.

Well-known, undamaged CDs are done after a single read, while rare or scratched ones get the full treatment. See [Extraction & Verification Modes](#extraction--verification-modes) for the details.

---

## Requirements

Audex runs exclusively on Linux and requires kernel SG_IO interface access (`/dev/sr*`).

### Build Dependencies

- **Build System & Compiler:** CMake ≥ 3.16 and a C++20 compiler (GCC or Clang).
- **Frameworks:** Qt ≥ 6.6 and KDE Frameworks ≥ 6.5.
- **Tagging:** TagLib ≥ 1.12 (TagLib 2.x required for cover art embedding across all formats).

### Encoders

WAVE and AIFF are built into Audex. All other formats come as plugins. A plugin that needs a library is built only if CMake finds that library; if the plugin is missing later on, its profiles are disabled but keep their settings.

| Format | Library             | Debian / Ubuntu  | Fedora             | Arch         |
|--------|---------------------|------------------|--------------------|--------------|
| WAVE   | built in            | –                | –                  | –            |
| AIFF   | built in            | –                | –                  | –            |
| FLAC   | libFLAC             | `libflac-dev`    | `flac-devel`       | `flac`       |
| MP3    | LAME                | `libmp3lame-dev` | `lame-devel`       | `lame`       |
| Opus   | libopusenc          | `libopusenc-dev` | `libopusenc-devel` | `libopusenc` |

All of them also work in a sandbox (Flatpak, Snap).

### Custom Encoders

Other formats (such as Ogg Vorbis, AAC, ALAC, WavPack, or Monkey's Audio) rely on custom encoders—command-line tools that accept WAVE input via stdin. Because sandboxed Audex packages (e.g., Flatpak, Snap) cannot execute external binaries, custom encoding is unavailable there. Instead, rip to FLAC first and convert the files outside the sandbox afterward; FLAC preserves lossless audio, metadata tags, and embedded cover art.

### Drive Access

The user account requires read/write access to the optical device node (typically via the `cdrom` or `optical` group or systemd-logind seat ACLs). Write access is required for commands like `SET CD SPEED`.

Audex holds an advisory lock on the device node during extraction.

---

## Build and Install

```sh
cmake -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
sudo cmake --install build
```

To uninstall:

```sh
sudo xargs rm < build/install_manifest.txt
```

### Sandboxed Packages

When compiled with `-DAUDEX_SANDBOX=ON` (e.g. for Flatpak), custom encoders and post-rip commands are disabled. Profiles configured with custom encoders automatically fall back to WAVE output.

### Running from Build Directory

Point Audex to freshly built plugins before running without installation:
```sh
AUDEX_ENCODER_PLUGIN_PATH=$PWD/build/plugins/audex_encoders ./build/bin/audex
```

Search order for encoder plugins:
1. `$AUDEX_ENCODER_PLUGIN_PATH`
2. `<application dir>/plugins/audex_encoders`
3. `<Qt plugin paths>/audex_encoders`
4. `${KDE_INSTALL_PLUGINDIR}/audex_encoders`

---

## Quick Start

1. **Test Your Drive:** Insert a CD, open *Settings -> Configure Audex... -> Device settings*, select your drive and click **Test this drive...**. Audex reads a few short passages and measures how the drive behaves (accurate stream, audio cache, C2 error pointers, overread, Q sub-channel). The settings below are filled in from the result.
2. **Configure Read Offset:** Click **Fetch from AccurateRip** to look up the offset of your drive model, or **Detect with inserted CD** to measure it with any disc that is in the AccurateRip database (about a minute).
3. **Review Extraction Settings:** *Secure mode* is off by default. Enable it and keep *Defeat drive cache* enabled if your drive has an audio cache (the drive test sets this). Enable *Use C2 error pointers* only if your drive supports them reliably. AccurateRip verification is on by default; CTDB verification can be enabled under *General settings*.
4. **Select an Output Profile:** Choose or create a profile defining file formats, naming schemes, cue sheets and playlists.
5. **Insert CD & Rip:** Audex reads TOC/CD-Text, fetches metadata from MusicBrainz and presents track details. Click **Rip...**.
6. **Check Rip Log:** Ensure tracks report `Copy OK` and AccurateRip status shows `accurately ripped`.

---

## Extraction & Verification Modes

Two primary settings control disc extraction:

- **Secure mode:** Configured per drive under *Device settings* (off by default).
- **AccurateRip / CTDB Verification:** Configured under *General settings* (AccurateRip on by default, CTDB off by default).

|                     | Verification Off                       | Verification On                                                                                |
|---------------------|----------------------------------------|------------------------------------------------------------------------------------------------|
| **Secure Mode Off** | Fast single pass.                      | Fast single pass, verified post-rip.                                                           |
| **Secure Mode On**  | Secure dual pass with byte comparison. | Single pass per track if confirmed by database; falls back to secure dual pass if unconfirmed. |

AccurateRip (v1/v2) and CTDB checksums are computed on-the-fly during extraction without requiring extra disc passes.

### Secure Mode Off

Each sector is read once. Re-reads are only initiated on hardware read errors or C2 error flags up to *Max. read retries*.

```text
  disc ──► read once ──────────────────────────► encode ──► file
               │
               └─ read error ─► re-read sector (up to max retries)
```

### Secure Mode On, Verification Off

Discs are read in 512-sector windows. Every window is read twice with drive cache defeat (setting *Defeat drive cache*) performed in between.

- **Matching passes:** Kept immediately.
- **Differing / Unreadable sectors:** Trigger recovery (up to 5 rounds of 16 reads). A sector is accepted when 8 reads match within a round. Unrecoverable sectors are output as best-copy or silence and logged as suspicious positions.
- **C2 Enabled:** Replaces the second pass. Sectors without C2 errors are accepted on the first read.

```text
  window of 512 sectors
    ┌─ read 1 ─┐
    │          ├─► compare ─── equal ─────────────────────► keep
    └─ read 2 ─┘      │
     (cache defeat)   └─ different or unreadable
                           │
                           ▼
                      recovery: up to 5 rounds of 16 reads
                           │
                           ├─ 8 reads agree in a round ──► keep
                           └─ no agreement ──► best copy / silence (suspicious position)
```

### Secure Mode On, Verification On

Tracks are initially read once and checked against AccurateRip and CTDB checksums:

- **Confirmed track:** Accepted after a single pass (AccurateRip confidence ≥ 2 or CTDB confidence ≥ 2).
- **Unconfirmed track:** Discarded and re-extracted in full secure dual-pass mode.

```text
  look up disc in AccurateRip and CTDB
                           │
  track 1 ─► read once ─► confirmed by database? ── yes ─► keep (1 read)
  track 2 ─► read once ─► confirmed by database? ── no ─────────────────────┐
  track 3 ─► read once ─► confirmed by database? ── yes ─► keep (1 read)    │
                                                                            │
                           ┌────────────────────────────────────────────────┘
                           ▼
  track 2 ─► discard first read ─► re-read track in secure mode
```

**Full-Disc Images:** Single-pass audio is written directly to the image while unconfirmed tracks are securely extracted to temporary files. Post-rip, Audex rewrites the image, replacing unconfirmed sections with secure extractions.

### Sub-channel Extraction

Unlike audio, CD sub-channels (Q for track/pregap indexing, R–W for CD+G graphics) lack drive-level error correction, so Audex verifies them directly: Q frames via CRC and CD+G packs via their parity symbols. Errors are corrected where possible and unrecoverable sectors are re-read; discs without parity are read twice and compared. De-interleaving is automatic, and the Q channel is used to detect and compensate for sub-channel offsets on drives that return shifted data.

---

## Advanced Features

### HDCD Detection

With *Detect HDCD encoded discs* enabled (*General settings*, off by default), Audex scans a few seconds of audio for High Definition Compatible Digital (HDCD) control codes when a disc is detected and marks HDCD discs in the disc header. While ripping, every track is checked: HDCD tracks are noted in the rip log and tagged (`HDCD=1`; the tag name is configurable, empty means no tag). Bit-perfect rips preserve HDCD control codes in the LSBs.

To decode HDCD files post-rip via FFmpeg:
```sh
ffmpeg -i track01.flac -af hdcd -sample_fmt s32 -c:a flac track01_hdcd.flac
```

### CD+G Graphics

Karaoke CD+G graphic sub-channels (300 pack commands/sec) can be detected (*Detect CD+G graphics*) and saved as `.cdg` files alongside the audio tracks (*Save CD+G graphics as .cdg files*). Both settings are under *General settings* and off by default. With `audex-cli rip`, use `--cdg`.

To render `.cdg` graphics with audio into a video via FFmpeg:
```sh
ffmpeg -i "01 - Artist - Title.cdg" -i "01 - Artist - Title.flac" \
       -map 0:v -map 1:a \
       -vf "scale=1200:864:flags=neighbor,fps=25" \
       -c:v libx264 -pix_fmt yuv420p -c:a copy -shortest \
       "01 - Artist - Title.mkv"
```

### Pre-emphasis

Discs with pre-emphasis mastering are flagged in the GUI, cue sheets (`FLAGS PRE`) and file tags (`PRE_EMPHASIS=1`; the tag name is configurable under *General settings*, empty means no tag). Audio data remains unaltered to preserve bit-exact verification.

To apply de-emphasis post-rip via FFmpeg:

```sh
ffmpeg -i track01.flac -af aemphasis=type=cd -c:a flac track01_deemph.flac
```

### CTDB Repair

For full-disc image rips, Audex can repair corrupted audio using CTDB Reed-Solomon parity data.

1. If CTDB verification fails post-rip, Audex downloads parity recovery data (~300 KB max).
2. The image is corrected in-memory and rewritten only if the resulting CRC matches the database.
3. Up to 8 corrupted 16-bit values per 10-sector column (~1 second of continuous damage) can be restored.

---

## CLI Tool (`audex-cli`)

`audex-cli` provides headless extraction and verification without KDE dependencies (requires Qt 6 and TagLib only).

### Basic Commands

```sh
audex-cli info                 # Display drive and disc TOC information
audex-cli info --toc-only      # Read the TOC only (skips the HDCD and CD+G checks)
audex-cli offset               # Measure and save read offset
audex-cli rip -o ~/music/disc  # Rip full disc to WAV + cue + log
audex-cli verify <log>         # Verify an existing rip log
```

### Read Offset Measurement

`audex-cli offset` measures hardware read offset against AccurateRip entries and saves the result per drive model in `~/.config/audex-cli.conf`:

```text
HL-DT-ST BD-RE WH16NS60 = +6  # discs: <MusicBrainz IDs disc>
```

### CLI Ripping Options

`audex-cli rip` outputs WAV files (`01.wav`, `02.wav`), `disc.cue` and `disc.log` using secure dual-pass mode and AccurateRip verification.

```sh
audex-cli rip -o ~/music/disc               # Rip all tracks
audex-cli rip -o ~/music/disc -t 1,2,5-7,9  # Rip specific tracks (0 = HTOA)
audex-cli rip -o ~/music/disc --offset +6   # Override drive offset
```

Key options: `-d/--device <node>`, `-t/--tracks <list>`, `-o/--output <dir>`, `--offset <samples>`, `--fast`, `--c2`, `--overread`, `--speed <x>`, `--pregaps-with-track`, `--cdg`, `--overwrite`, `-q/--quiet`, `--no-accuraterip`.

### CLI Log Verification

Re-verify existing logs and audio files offline or online:

```sh
audex-cli verify "Artist - Album.log"
audex-cli verify --offline --quiet */*.log
audex-cli verify --json "Artist - Album.log"
audex-cli verify --dir ~/music/moved "Artist - Album.log"   # files moved elsewhere (one log only)
audex-cli verify --min-confidence 5 "Artist - Album.log"    # stricter database confidence (default: 2)
```

Exit Codes:
- `0`: All files intact and verified against database.
- `1`: Files modified, database contradicts rip, or unreadable sectors.
- `2`: Files intact but unconfirmed (e.g., unknown pressing).
- `3`: Could not be done (e.g. missing audio files, databases not reachable, drive or disc problems).
- `64`: Invalid usage or missing read offset.
- `130`: Cancelled with Ctrl+C.

---

## Verifying a Rip

Verify existing lossless rips (FLAC, WAV, AIFF) at any time via **Audex -> Check Rip...**.

- **Integrity Check:** Verifies audio file CRCs against values stored in the `.log` file.
- **Database Re-check:** Performs fresh queries against AccurateRip and CTDB to confirm previously unknown pressings.
- **Relocation Friendly:** Looks in the log's recorded path first, then falls back to the current log directory.

---

## Changes from Audex 0.x

- **No cdparanoia dependency:** Replaced entirely by the native Linux SG_IO extraction engine.
- **Built-in Encoding:** Internal thread-managed FLAC, MP3, Opus, AIFF and WAVE encoders replace external binary processes.
- **Custom Encoder Pipeline:** Legacy Ogg Vorbis and AAC profiles use custom STDIN commands.
- **Direct Metadata Integration:** MusicBrainz, CD-Text and gnudb (CDDB) are built-in (removed `libkcddb` dependency).
- **Per-Device Settings:** Multi-drive configuration with individual offsets and parameters.

---

## Known Limitations

- Operating system limited to Linux (SG_IO interface).
- Drives lacking "accurate stream" support (pre-2000 CD-ROM devices) experience sample jitter after seeks.
- SCSI drives requiring vendor-specific non-MMC commands are unsupported.
- CTDB repair is currently restricted to full-disc image profiles.

---

## Developer Notes

### Test Suite

The extraction engine is verified using an automated test framework in `tests/` operating against a simulated drive (`sim/`).

```sh
cmake --build build --target audex_tests
ctest --test-dir build --output-on-failure
```

Direct test execution:
```sh
./build/bin/audex_tests              # Run all tests
./build/bin/audex_tests offset c2    # Filter by keyword
```

Randomized rip tests verify the engine against random discs, drives, and defects. `ctest` runs a small subset as a smoke test; run thousands manually after engine changes or before releases. Each rip's index serves as its seed to reproduce failures:
```sh
cmake --build build --target audex_random_rips
./build/bin/audex_random_rips 1 3000 # Rips 1 to 3000, takes some minutes
./build/bin/audex_random_rips 632    # This one again
```

### Source Code Layout

| Directory                         | Responsibilities                                                                                                                |
|-----------------------------------|---------------------------------------------------------------------------------------------------------------------------------|
| `core/`                           | Engine core: TOC parsing, read plan, `RipEngine`, CRC32, AccurateRip, CTDB, CD-Text, MMC parsers, rip report generation.        |
| `device/`                         | Linux SG_IO device transport, MMC command layer (`MmcSectorReader`).                                                            |
| `sim/`                            | Simulated optical drive for unit tests.                                                                                         |
| `encoding/`                       | Encoder/decoder interfaces, WAVE/custom encoders, threaded output pipelines, TagLib integration.                                |
| `plugins/`                        | Native encoder plugins (AIFF, FLAC, MP3/LAME, Opus).                                                                            |
| `metadata/`, `online/`            | Data models (`CDInfo`), MusicBrainz/gnudb importers, Cover Art Archive, AccurateRip/CTDB clients.                               |
| `utils/`                          | Worker threads, CTDB image repair, Solid drive detection (`DiscController`), profile request builders, cue/playlist generators. |
| `cli/`                            | `audex-cli`: headless rip, offset measurement, disc info, log verification (no KDE).                                            |
| `models/`, `widgets/`, `dialogs/` | KF6 graphical user interface.                                                                                                   |

### Translations and Localization Tests

Audex uses two translation catalogs:

* **`audex` (gettext):** Covers the KDE GUI via `i18n()` / `i18nc()` (`KLocalizedString`). Installed from `po/` with `ki18n_install()`.
* **`audex_qt` (Qt):** Covers the extraction engine, native encoder plugins, and `audex-cli` via `tr()` / `QCoreApplication::translate()` to avoid KDE Frameworks dependencies. Installed as `.qm` files from `poqm/` via `ecm_install_po_files_as_qm()` and loaded at startup via `ecm_create_qm_loader()` in `audex` and `audex-cli`.

**Extraction & Translator Context**
* **Translator comments:** Place `// i18n:` on the line directly preceding the string (for `xgettext`), or use the `extracomment` attribute in `.ui` files. Adding comments never marks existing translations as fuzzy.
* **Qt context requirement:** `Messages.sh` extracts both catalogs (`$XGETTEXT` and `$EXTRACT_TR_STRINGS`). Because Qt lookups require a context resolvable by `lupdate`, every `tr()` needs a `Q_OBJECT` class, `Q_DECLARE_TR_FUNCTIONS()`, or a literal context in `QCoreApplication::translate()`.
* **Build dependency:** Building from a release tarball containing `poqm/` requires Qt Linguist tools (`lconvert`, `lrelease`).

**Logs & Dual-Language Strings**
* The rip log is always English because `audex-cli verify` parses it and users share it.
* Strings shown in both the UI and the log use `Audex::Text` (`core/text.h`): `Text::translate()` is extracted like `QCoreApplication::translate()` and stores both versions (`toString()` for UI, `toEnglish()` for logs).
* System errors (e.g., `strerror()`, `QIODevice::errorString()`) are passed through untranslated.

#### Integration Testing

The integration test (`tests/test_i18n.cpp`) checks the Qt catalog as it is installed and loaded by the ECM loader. CTest runs it once each with `LANGUAGE=de`, `fr` and `en`, the variable the application language of KXmlGui uses, which KI18n follows as well. It covers:

- German and French translations and the English plural forms of the catalog.
- Plural forms (`%n`), contexts with disambiguation and placeholder substitution.
- Isolation of unrelated Qt translation contexts.

The test uses dedicated catalogs in `tests/i18n/`, compiled with `lconvert` and `lrelease` like `ecm_install_po_files_as_qm()` does. `XDG_DATA_DIRS` points to the build directory, so installed system translations do not affect the results.

Build and run the test with:

```sh
cmake --build build --target audex_i18n_tests
ctest --test-dir build -R '^audex_i18n_tests_' --output-on-failure
```

**Note:** The integration test validates the translation setup, not the completeness of the production catalogs.

### Recording a Drive

For a bug that depends on the drive or the disc, Audex can record every command it sends to the drive together with the answer. Turn on *Record drive commands for bug reports* in the general settings, or start it with:
```sh
AUDEX_RECORD_DRIVE=1 audex      # audex-cli works as well
```
The recordings are text files in `~/.cache/audex/recordings`, one each time the drive is opened (disc read, rip, drive test); the last 20 are kept. When a rip ends, its recording moves to the folder of the ripped files as `audex-recording.log`. After a crash or a hang it stays in the cache, and its last line is the command that did it.

A recording contains no audio, only which sectors were different when they were read again. It does tell which disc it was, like the rip log. The format is described in `device/recorder.h`.

### Platform Support

The extraction engine builds as a static library (`audexengine`) depending on Qt Core, Gui, Network and TagLib. Non-Linux builds compile SCSI device access as a stub while maintaining full simulation test coverage (e.g. on FreeBSD).

What is planned: To enable full FreeBSD support, probably only a CAM transport (camlib/pass(4)) implementing the device/scsidevice.h interface is needed. Contributions are more than welcome.

---

## Roadmap

- MusicBrainz: Enhanced metadata integration
- Discogs: Additional metadata source
- CTDB: Submit verified rips (opt-in)
- FreeBSD: Native support via CAM transport (camlib/pass(4))
- CTDB: Improved repair functionality using suspicious sector locations
- Damaged discs: Combine rips from several drives into one
- CD-Text: Export support as raw binary data
- Sub-channel:
  - Read audio and sub-channel data in a single pass
  - Support saving extracted sub-channel data (R-W) as raw binary data

---

## Author's Note

Audex 27.04 fulfills a long-term vision: Twenty years after I started Audex, it combines an entirely new extraction engine of its own with the familiar GUI.

The engine goes back to a private prototype I started in 2015. Over the past year I completed it with AI tools as an aid, mostly for refactoring, tests and bug hunting. I reviewed and review every single change before it went in. It is tested on three real drives with a selection of technically interesting audio CDs (e.g. HDCD and CD+G) and on simulated drives with as many kinds of read errors as possible.

As the maintainer, I retain full responsibility for all submitted code, ensuring it meets quality standards and complies with the project's license.

- **Homepage:** <https://apps.kde.org/audex>
- **Bug Tracker:** <https://bugs.kde.org/enter_bug.cgi?product=audex>
- **License:** GPL-3.0-or-later

---

## Authors & Acknowledgments

- **Maintainer & Main Developer:** Marco Nelles, with contributions from Craig Drummond, Elson and others. Special thanks to credativ GmbH.
- **CTDB Verification & Repair:** Based on CUETools by Gregory S. Chudov (<https://github.com/gchudov/cuetools.net>).
- **HDCD Detection:** Ported from FFmpeg's `af_hdcd` filter by Chris Moeller.
- **CD-R/RW ATIP Lookup:** Based on `libburn` by Thomas Schmitt (<https://libburnia-project.org>).
