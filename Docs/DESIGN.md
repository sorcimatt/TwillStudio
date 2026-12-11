# Twill Studio: design

*Twill Studio (called Fluorescent, a placeholder, until 2026-11-14). A portable groovebox with
Plaits and sample instruments, edited in a piano roll. Draft 3, 2026-11-11.*

## 1. What it is

Something with the depth of the Dirtywave M8, but edited in a clean piano roll instead of tracker
screens:

- **Tracks**, as many as the platform can run (§6, "Track count"), each playing one instrument: **Plaits** (Mutable Instruments' macro-oscillator, all 24
  engines; a superset of the Braids engine behind M8's Macrosynth), **Sampler** (pitched, looped or
  sliced) or **MIDI Out**. Later perhaps an FM synth and a wavetable synth of our own.
- **Instruments are deep, as on the M8:** a filter and drive after the sound source, **modulators**
  (envelopes and LFOs that can drive any parameter), and send levels to shared effects.
- **Notes carry expression:** each note has velocity, length, probability, glide, and **parameter
  locks**: its own values for any instrument parameter, Elektron-style. That's the piano-roll
  equivalent of M8's per-step FX commands.
- **Automation lanes** under the piano roll draw parameter changes over time, where the M8 would use
  FX columns and tables.
- **Clips and an arrangement:** each track's music lives in clips, placed on a timeline. A clip can be
  reused, so editing one copy edits every placement, like M8 chains and phrases.
- **Mixer:** per-track level, pan, mute/solo, and sends to **chorus, delay and reverb**, then master EQ
  and a limiter.
- **Portable** across handhelds (TrimUI Brick Pro first), desktop and, later, other targets, the way
  LittleGPTracker (LGPT) is.

### Non-goals (for now)

- No tracker views. Everything is edited as notes, curves and clips.
- No plugin hosting and no audio tracks (recording long takes to a timeline).
- No targets without floating-point hardware or with less than about 64 MB RAM. Plaits needs fast
  float, and a piano roll needs a real screen (see §7).

## 2. What we take from the M8, and what we don't

| M8 | Twill Studio |
|---|---|
| Song → chains → phrases of 16 steps | Arrangement → clips of any length → notes at any position |
| One note per track per step | Chords allowed: each track has 1–8 voices |
| FX commands in phrase columns, tables | Parameter locks on notes, automation lanes, modulators |
| Instrument modulators (envelopes, LFOs) | Same idea: 4 per instrument |
| Grooves (per-step tick lengths) | Groove templates applied at playback (swing and custom feels) |
| Live mode (queue chains per track) | Later: launch clips per track, quantized to the bar |
| Eight buttons, keyboard-free | Same goal: everything reachable from d-pad and buttons |

## 3. Portability, borrowed from LGPT and fixed where it bit us

LGPT ports to about 20 platforms because the application never talks to the OS directly: everything
goes through small adapters (system, audio, display/events, files, MIDI, timer). We keep that, and
change three things:

1. **Shared code places the picture.** On the Brick Pro, LGPT's SDL2 adapter drew 960×720 into the
   top-left of a 1024×768 screen and never cleared the rest, leaving a band of garbage. Here the
   adapter only presents a finished full-screen buffer at the device's native resolution.
2. **Button maps per device, not per build:** a table of known controllers (by SDL GUID or name) plus
   an override file, instead of one `mapping.xml` per platform zip.
3. **A headless platform from day one,** so the whole app can be tested and rendered to WAV without a
   display.

## 4. Layers

```
┌───────────────────────────────────────────────────────────┐
│ app/      views (piano roll, arrangement, instrument,     │
│           mixer, browser), editing, undo                  │  portable C++
├───────────────────────────────────────────────────────────┤
│ model/    Project, Track, Clip, Note, Lane, Instrument    │  portable
│ engine/   transport, scheduler, voices, mixer, FX         │  portable, real-time safe
│ gfx/      2D rasterizer, fonts, layout, presenter         │  portable
├───────────────────────────────────────────────────────────┤
│ platform/ Platform interface (abstract)                   │
│   sdl2/   desktop + Linux handhelds (Brick Pro, RG35XX…)  │
│   headless/ tests, WAV render, benchmarks                 │
│   later:  web (Emscripten+SDL2), iOS/Android, more        │
│           Linux handhelds                                 │
└───────────────────────────────────────────────────────────┘
third_party/  plaits/, stmlib/, clouds reverb (MIT), dr_wav and dr_flac (public domain)
```

Rules that keep it portable:

- **C++17, no exceptions, no RTTI.** The RG35XX Plus SDK that LGPT uses is GCC 11 and KNULLI's own
  build is GCC 13; Emscripten is Clang.
- **No OS headers outside `platform/`:** no `<thread>`, `<filesystem>` or SDL includes in core code.
  The core works with either a threaded audio callback or a single loop that calls `Engine::render()`.
- **Nothing on the audio thread allocates, locks or does I/O.**
- **Single-precision float** in the audio path.

## 5. The platform interface

One abstract class per platform; optional features answer "not available".

```cpp
class Platform {
public:
  // Audio. The engine always runs at 48 kHz; a shared resampler bridges other device rates.
  virtual bool audio_open(int preferred_rate, int preferred_block, AudioCallback cb, void* user) = 0;
  virtual int  audio_rate() const = 0;
  virtual void audio_close() = 0;
  virtual bool audio_input_open(...)        { return false; }   // mic / USB in, for sampling

  // Display: present a finished full-screen buffer at native resolution.
  virtual Size  display_size() const = 0;
  virtual float display_dpi() const          { return 0; }      // 0 = unknown; used for UI scale
  virtual void  present(const uint32_t* pixels, int stride, const Rect* dirty, int n_dirty) = 0;

  // Input: abstract buttons, plus optional pointer/touch and keyboard.
  virtual void poll_input(InputState& out) = 0;
  virtual bool has_pointer() const           { return false; }
  virtual bool has_keyboard() const          { return false; }

  virtual FileSystem& files() = 0;           // rooted at a data folder: projects/, samples/, settings
  virtual MidiPort* midi()                   { return nullptr; }
  virtual int  max_tracks() const = 0;      // from benchmarks, see §6 "Track count"
  virtual int  max_voices() const = 0;
  virtual uint64_t micros() const = 0;
  virtual void log(const char* msg) = 0;
};
```

The **SDL2 adapter** covers macOS, Linux, Windows and the Linux handhelds. On the Brick Pro it uses
KNULLI's system SDL2 (2.32.8, `mali` video driver, PipeWire behind ALSA `default`), so nothing needs
bundling. The **headless adapter** plays scripted input and writes audio to WAV and frames to PNG.

Later, in this order of likely effort: **other Linux handhelds** (RG35XX-class devices with 640×480 or
larger screens; mostly button maps and packaging, since the SDL2 adapter already covers them),
**Web** (Emscripten + SDL2, running in a browser), and **iOS/Android** (touch makes the piano roll
easier, not harder). A DAW plugin build is not planned.

## 6. Audio engine

### Time

- The engine runs at **48 kHz**, Plaits' native rate.
- Musical time is in **ticks, 960 per quarter note** (fine enough for triplets, quintuplets and
  off-grid playing recorded from MIDI). Positions are 32-bit, which covers more than 100 hours at 300 BPM.
- The scheduler works in **12-sample blocks** (Plaits' `kBlockSize`) on a fixed grid counted from
  the engine's start. A note starts at the beginning of the block that contains its exact time, so
  up to 0.25 ms early. Because the grid doesn't depend on the device's callback size, a song
  renders bit-identically at any block size (tested). Instruments that can start mid-block (the
  sampler) may later start on the exact sample.
- **No drift:** the tick position is computed from an anchor (the tick and sample of the last
  tempo change, locate or loop) rather than summed block by block.
- **Grooves** shift note start times at playback by a per-grid-position amount, so the stored notes stay
  on the grid and the feel can be swapped.
- **Time signature** (after 0.9.5): one per song, 1 to 16 beats of a whole, half, quarter, eighth or
  sixteenth note (Main menu, under Tempo: Left/Right steps through them all in order, 1/1, 1/2, 1/4,
  1/8, 1/16, 2/1 ... 16/16; R + Left/Right a top number at a time). One row, with R still meaning
  bigger steps: a second row for the bottom number, or R meaning "bottom number" here alone, read as
  confusing. A
  beat is the bottom note and a bar that many of them; everything counted in bars follows it: the
  piano roll's grid, ruler and positions, the arrangement's bars, new clips, clip loop lengths (a
  beat at a time), the song loop and render length, the delay's and synced LFOs' "bar". Swing pairs
  its steps from each bar's start, so a bar's first beat never moves and an odd bar (7/8 on eighths)
  plays its last step straight. Changing it keeps every note where it is in time; only the bar lines
  move. All bar arithmetic goes through `Project::bar_ticks()`, `bar_at()` and `bar_start()`, which
  is where meter changes within a song would go.

### Rendering on several cores (after 0.9.1)

On handhelds the voices render on helper threads beside the audio thread, one for each core but the
audio thread's, up to three (`Engine::start_workers`; `TWILL_THREADS` sets how many, 0 none). Not on
desktops or in the browser.

- **Same sound, sample for sample.** Each 12-sample grid block stays as it was: the audio thread
  starts notes, updates lanes and, in voice order, the modulators (the random LFOs share one
  generator). Then the block's voices are shared out; each renders into its own buffer
  (`render_voice`), and the audio thread adds them up in voice order, so the sums don't depend on who
  rendered what (tested with 0, 1 and 3 helpers, at two callback sizes). Voices can't render a whole
  callback ahead: which voice a note takes depends on how the others ended the block before.
- **Each synth voice keeps its own noise generator.** Plaits draws noise from one global generator
  (`stmlib::Random`, now `thread_local` in the vendored copy); each `PlaitsVoice` puts its own state in
  place while it renders. So the noisy engines' samples changed once, in this version (same character).
- **Sharing out.** One atomic holds the block's number, its job count and the next job; a thread takes
  a job by advancing it, which only succeeds while the block is current, so a late helper can't take
  or lose one of the next block's. The audio thread takes jobs too, so a helper slow to wake costs
  nothing. Helpers sleep between callbacks. During one, a helper with nothing to take spins 200 µs for
  the next grid block's voices, then sleeps until the audio thread posts more (after 0.9.5). 50 µs
  made the worst blocks 10-20 points worse on the Brick Pro (sndstation, ondemand governor): helpers
  fell asleep between grid blocks and woke late; 200 µs matched the old spinning there. Until then
  they spun through the whole callback, holding every core at real-time priority even while the audio
  thread played a plugin. On sndstation (PREEMPT_RT, real-time throttling off) that left ordinary
  threads, such as a plugin's streaming or message thread, only the kernel's small reserve (50 ms a
  second, served late): a plugin whose audio thread waited on a lock one of them held stalled about
  950 ms. Measured with a stand-in plugin (branch `sched-experiments`, `twill_sched_bench`) on the
  RG28XX and the Brick Pro: the same headroom as before without plugins, a quarter of the CPU on a light
  song, and waits of a few ms instead of ~950.
- **Plugins play on a helper** (sndstation, after 0.9.5). With helpers running, each plugin block a
  helper plays the plugins while the audio thread renders the voices, instead of the audio thread
  playing them first. A plugin track then sounds one plugin block later (4 ms after the other
  instruments, not 2; the same notes and sound, tested). If no helper takes the block in time, the
  audio thread plays it itself. The CLAP host takes whichever thread plays a plugin as its audio
  thread. Measured (heavy song plus a stand-in plugin): 30% average load instead of 40%.
- **Priority.** Helpers are real-time just below the audio thread (69 to its 70; on sndstation one
  below the unit's setting), and not real-time while it isn't (`Platform::audio_real_time`), checked
  as they go. Above or equal to it, a helper spinning for work could keep the audio thread off its core:
  that happened on the original Brick (767 late blocks) and again after a buffer change, whose new audio
  thread had been left at normal priority since the start (fixed for every build). A long wait for a
  helper sleeps 20 us so one stuck on the same core can finish.
- **Measured** (`twill_bench`, `compare:` lines; real-time, paced as a sound device, full speed; average /
  99th percentile / worst block, % of the block's time), 1 thread -> 4:
  original Brick (KNULLI, 1.4 GHz): demo 256 frames 41/64/70 -> 18/26/78*, heavy 256 61/89/102 -> 25/33/35,
  heavy 1024 59/85/88 -> 23/30/31. Brick Pro (KNULLI, 1.6 GHz): demo 256 34/54/61 -> 15/31/82*, heavy 256
  53/79/95 -> 21/29/30, heavy 1024 52/73/76 -> 20/27/27. (* one stray block a run, under the limit.)
  In the app: the Brick and the Brick Pro play at the Low buffer (512 frames) with 0 late blocks (highest
  28% and 52%, the latter across a sleep); the RG28XX at sndstation's 256 frames: highest 25%, 0 late.

### Threads and edits

The model is variable-sized (clips hold any number of notes), so the engine can't simply share
fixed-size arrays with the UI. Instead:

- **The UI owns the editable project.** Every edit is a command, which gives undo/redo for free.
- **The audio thread plays immutable snapshots.** After an edit, the UI builds a compact playback
  copy (notes sorted by start, lanes as breakpoint arrays) and sends a pointer through a lock-free
  single-producer/single-consumer queue. The audio thread swaps it in at the start of its next
  callback and sends the old one back through a second queue for the UI to free. As built in M2,
  the snapshot covers the whole project, which is quick at handheld sizes; rebuilding only the
  changed clip is an optimization for later if big projects need it.
- Small, frequent changes (moving a fader, turning a parameter) go through the same queue as
  parameter messages, without rebuilding anything.
- **Audio → UI:** the playhead position, which notes are sounding (to light them up), meters.
- **Samples** load and convert on a loader thread (or the main loop where there are no threads) and are
  handed to the engine only when complete.

### Track count

- **Set per platform**, from that platform's benchmarks (M1): each platform declares how many tracks
  and how many voices in total it can run (`Platform::max_tracks()`, `max_voices()`), with a
  safety margin. A desktop might allow 16 tracks, a handheld 8.
- **The file format allows up to 16 tracks**, so a project made on a bigger machine opens anywhere.
  If it has more tracks than the device runs, the extra tracks load, show and can be edited, but are
  marked as not playing on this device. Nothing is dropped from the file.
- Voices are the finer limit: when the total across tracks would exceed `max_voices()`, the oldest
  releasing voices are stolen first. *As built:* when that cuts off a held note, or a tail still
  above -30 dB, the top bar shows "Voices full" (in place of "Playing") for 1.5 s. The demo song
  steals only quieter tails, so it never shows.
- *As built:* a project always has the platform's number of tracks; they aren't added or deleted.
  The track settings panel (X on a track's name) opens on Engine, under **Name**: Left/Right steps
  through a list of part names (Drums, Bass, Chords, Lead...), and A opens the letter editor the
  song's name uses, where X gives the next part name. It has **Position** (Left/Right moves the
  track one place, R + Left/Right to the top or the end) and **Clear track** (no clips, default
  sound, named "Synth"). Renames, moves and clearing are single undo steps. Names say what a track
  is for, never where it is: new songs name their tracks for the parts they're set up for. A track's colour is its own (an index into the
  theme's set, saved in the file), so it keeps it when moved.

### Voices and polyphony

- Each track has **1–8 voices** (default 1 for Plaits, 4 for Sampler), with oldest-note stealing.
  Mono tracks get legato and glide, as on the M8.
- *As built:* in a kit, Voices counts per drum (per note): drums never cut each other off, even at
  one voice, while a drum hit again cuts off its own last hit. The row reads "Voices per drum".
- *As built (2026-11-15):* **kit drums are one-shots.** A drum plays to the end of its sample however
  short its note: the note's end (or a live key's release) doesn't release it. It stops early when its
  choke group cuts it, when it is stolen (at one voice per drum, by its own next hit) or at Stop. The
  ADSR still shapes every hit through its attack, decay and sustain. Single and slice modes still end
  at the note's end.
- *As built:* on a one-voice macro track every note retriggers, including a note that starts
  exactly where the last one ended. A note with **glide** slurs into the next pitch with no
  retrigger. **Voices: Legato** (one step below 1; stored as 0) slurs every overlapping or touching
  note without sliding. In ADSR mode the low-pass gate stays open and the ADSR is a plain amplifier
  after it; a retrigger restarts the attack from zero, ramping down to it over one grid block.
- *As built (device):* the whole engine averages about 37% of one Brick Pro core on the demo song
  with effects. Plaits itself is about 2% per voice; that song keeps about 14 voices sounding.
  Handhelds use 512-frame audio blocks on a SCHED_FIFO thread: 256 frames underran.
  The Audio buffer setting picks Low (512 on a handheld, about 11 ms) or Safe (1024, about 21 ms).
  Under KNULLI's PipeWire, an app asking for 512 drops the whole graph to a 512 quantum, and the
  Brick Pro's speaker output then runs short a few times every 10 minutes (one quantum of
  silence); at 1024 it doesn't. So Safe is the default on handhelds where PipeWire runs, Low
  elsewhere, until the user picks one. While a song plays, the app also keeps the device awake
  (the platform's keep_awake: KNULLI's battery saver otherwise mutes after 5 minutes without a
  button press).
- *As built (device):* the Brick Pro's codec compresses its output in hardware (the device tree's
  `dacdrc_cfg`; bit 29 of DAC_DAP_CTL), which made beats pump. While audio is open the SDL2
  platform turns that bit off (`OutputCompressor`, Linux, this codec only) and restores it on close.
- **Plaits is monophonic per voice**, so a 4-voice Plaits track runs four `plaits::Voice` instances.
  Its chord engine is still there for one-voice chords.
- **CPU budget (measured in M1 with `twill_macro_lab bench`, 256-frame blocks).** On the Brick
  Pro (Cortex-A53 at 1.6 GHz) one macro-oscillator voice costs 0.6–2.7% of one core on average,
  depending on the engine (Chiptune Arp and Speech cheapest; Formant, Particles and Plucked string
  dearest), with worst-case blocks up to 5.2% (Swarm). That is about 36 voices per core for the
  heaviest engines. The Brick Pro's limit is set at **16 voices** for now, under half of one core
  in the worst case, leaving room for samplers, effects and the UI. On an Apple-silicon Mac a voice
  costs at most 0.5% of a core.
- **Handhelds have 32 voices, at most 16 of them on the macro oscillator** (2026-11-21). A
  multisample song needs more than 16: release tails keep their voices after the notes end, and a
  preset with two layers plays two voices a note. Measured on the Brick Pro (engine only, 256-frame
  blocks, average): a sample voice costs about 0.9% of a core, a Swarm voice 2.7%, the effects with
  nothing playing 5%; 16 Swarm voices and 16 sample voices together about 63%. A macro note with all
  16 synth voices busy takes one of those, never a sample's. Two fixes came out of measuring it: the
  drive's soft clip uses `fast_tanh` (within 0.0001 of tanh; std::tanh had made the drive cost as much
  as the rest of a sample voice), and a layered note counts once against the track's voices (its
  layers used to count separately, so a 2-layer preset held half the notes).
- **Speed-ups for the Brick Pro's Cortex-A53** (2026-11-21, engine only, average share of one core).
  The A53 runs in order and glibc's `sin`, `tanh`, `log10` and `pow` are slow on it, so per-sample
  calls to them cost far more there than on a Mac. Changes: the drive's `fast_tanh`; the chorus turns
  one sweep (a rotating sine and cosine) instead of four `sin` calls a sample; the compressor takes
  its logs only above the threshold; each send effect sleeps once nothing is sent to it and its
  tail has died away (the chorus after its 85 ms ring, the delay once its echoes fall below
  -140 dB, the reverb a second after it falls below -120 dB) and wakes with the next block sent;
  a sample voice reads a run of frames with no edge, loop point or crossfade in reach without the
  per-frame checks; the envelope ramp has no divide; a track with no sends skips the send mixing.
  Results: nothing playing 5.4% to 2.2%; Misty Kite (20 multisample voices) 14% to 7.4%; 16 choir
  voices with drive 34% to 12.6%; 8 Swarm voices 27% to 23.5%. Benchmarks for this kind of work:
  render the engine alone with a NullPlatform holding the song's files, cross-built with the
  KNULLI toolchain, run over SSH (the Brick has no `perf`).
- Voice rendering can be spread over cores (tracks are independent until the mixer) if one core isn't
  enough. The core exposes that as "render these tracks" jobs the platform may run in parallel.

### Instruments

Every instrument has the same tail: **source → filter → drive → amp envelope → pan/level → sends**,
plus 4 **modulator** slots.

#### Plaits

- **Naming:** the eurorack repository asks that derivative works not use the "Mutable Instruments"
  name (a registered trademark) and recommends against keeping module names. So the app never calls
  this instrument "Plaits": it needs its own name (to be chosen), and its engines use descriptive
  names ("Virtual analog", "Formant", "6-op FM bank 1", …). The code keeps upstream names internally,
  and the MIT notices stay with the vendored source (`third_party/eurorack/`).
- Built from Mutable Instruments' source (`plaits/dsp` and the `stmlib` parts it uses), **unmodified**,
  pinned to eurorack commit `f4cfa76` (2026-10-12). MIT-licensed, so it doesn't restrict our license.
- **Two hardware ties, worked around without editing their code:**
  1. `plaits/user_data.h` reads custom wavetables and DX7 patches from a fixed flash address. Built with
     `-DTEST`, it returns "no user data" and the six-op FM engines use their built-in banks. Loading
     user banks later needs a small shim.
  2. Plaits tunes against `kCorrectedSampleRate` (47,872.34 Hz, the module's real clock), so at a true
     48 kHz it plays about 4.6 cents sharp. We subtract that from the `note` we pass in.
- **Each voice:** a `plaits::Voice` plus a 16 KB working buffer, producing `out` and `aux` as 16-bit
  samples.
- **Parameters:** engine (by name), harmonics, timbre, morph, decay, LPG colour, the three internal
  modulation amounts, and output (Out / Aux / Mix).
- **Envelope modes:**
  - **LPG** (default): a note holds Plaits' trigger input high for its length, as a **gate**, and its
    own envelope and low-pass gate shape the sound, as on the module. It must be a held gate, not a
    short pulse: the six-op FM engines sustain their DX7-style envelopes only while the gate is high,
    and with a pulse most of their patches are silent (found in M1).
  - **ADSR:** the low-pass gate is held open and our amp envelope is applied after the voice, as a
    plain amplifier, so note length and release behave like a normal synth. The ADSR also takes the
    internal envelope's place for the three modulation amounts (fed in as if patched into the FM,
    timbre and morph inputs), except where two engines use those amounts for something else:
    speech's FM and morph amounts and chiptune's timbre amount. Decay and LPG colour then do
    (almost) nothing, so the sound view shows them only with the gate, under Amp.
- **Chiptune Arp** (engine 7): with its trigger patched, the engine is an arpeggiator that steps
  once per trigger, so Twill clocks it itself while a note is held, at 1/8, 1/16 (default), 1/32 or
  1/64 notes of the song's tempo (the **Arpeggio** row, saved per track), and restarts it at each
  note so the note begins on its own pitch (a marked change in the vendored engine,
  `third_party/eurorack/README.md`). Harmonics picks the chord (octave, fifth, sus4, minor, minor
  7th, 9th and 11th, 6/9, major 9th and 7th, major) and Timbre the pattern (up, down, up-down or
  random, over 1, 2 or 4 octaves); the sound view names both and steps them one at a time (the
  Chords engine's Harmonics too). Triggered, the engine passes the low-pass gate by, so under the
  gate setting Twill applies the gate's part: each trigger rises to full in 1 ms and dies away at
  the Decay's rate, as the other engines do.

#### Sampler

- One sample per instrument, pitched around a root note; start, end, loop (off / forward / ping-pong)
  and loop points, reverse, fine tune.
- **Slice mode:** 2–64 equal slices or slices at transients, mapped to consecutive notes, for breaks
  and drum kits.
- **Drum kits** are a sampler in **multi-sample mode:** up to 32 samples, each on its own note, with
  per-sample tune, level, pan and choke group. The piano roll then labels its rows with the sample
  names (§7).
- Cubic (Hermite) interpolation; linear as a fallback on weak targets.
- **As built in M4:** single, slice (equal slices, or at transients: see below) and kit
  modes. Kits have **16 slots** on notes C2 to D#3 (MIDI 36–51), each with its own sample, tune,
  level, pan and choke group (four groups). Start, end, forward and ping-pong loops and reverse.
  A note name at the end of a file name ("Pluck C3") sets the root note when the sample is picked.
- *As built (2026-11-14):* **slicing at transients.** "Slice: At transients" cuts the region
  between Start and End where sounds begin instead of into equal parts; "Most slices" (the Slices
  setting) caps how many, keeping the strongest onsets. Onsets are found once, when a sample loads,
  with a spectral transient detector (`find_onsets`, at a fixed sensitivity of 0.8): 5 ms frames,
  the rise in energy and above all in treble over the frames before, a peak standing well above the local median and loud enough to matter, at least 30 ms
  apart; each cut sits just before the attack at a zero crossing. Each onset keeps a strength (how
  far it stands above its surroundings, favouring loud hits) for the cap.
  Slice n plays on root + n as before, and the waveform shows the cuts.
- **Factory kit (2026-11-15):** 22 drum samples recorded for the app from an analog drum machine
  (kicks, snares, claps, hats, toms, cymbals, cowbell, FM percussion), in `assets/factory/` as 16-bit
  48 kHz mono WAVs named by note ("36 Kick.wav"). They're built into the binary
  (`cmake/embed.cmake`) and written to `samples/Factory/` on first launch, so no package carries a
  sample folder. `load_factory_kit()` lays them out in General MIDI order from note 36 with levels,
  hats in choke group 1, and the open hat as the long hat take with a slot decay (the ride is the
  same take in full); "Load the factory kit" and new songs use it. The snare has a light EQ (less
  166/211 Hz body, more top) and Clap 2 is a snare made into a clap (layered attacks). No
  third-party samples. Until 2026-11-15 the factory sounds were rendered from the macro oscillator.
- **New songs** start with the factory kit on track 1 ("Drums", one voice per drum) and macro
  oscillators on tracks 2–8 (virtual analog, wavetable, formant, plucked string, string machine,
  two-op FM, analog + filter). The demo song (100 BPM, C minor) is the same kit with a four-bar
  groove, under bass, chords, lead, pluck and pad. The UI tests drive a fixed copy of the earlier
  demo, so the demo can change without touching them.

#### Multisamples (planned 2026-11-20, built 2026-11-21)

For small sample libraries (tens of MB: a piano, keys, a plucked or bowed instrument, with a few
velocity layers and round robins), read from a preset file a library already ships with.

- **One model, readers on top.** A **multisample** is a list of **zones**, each: a sample file, a key
  range, a velocity range, a root note, tuning (semitones), level (linear), pan (-1..1), start and
  end, loop (off / forward, with points), and a round-robin place (sequence mode, length,
  position). A reader turns a preset file into this list; everything after it (playing, memory,
  the screens, the song file) is written once, for every format.
- **Sampler mode "Multi"**, beside Single, Slices and Kit. The sound view picks a preset file in the
  file browser (`.dspreset` first, `.sfz` later) and shows its name, its zone count, its key range
  and anything it couldn't use. Tune, level and pan apply to the whole instrument; the track's
  filter, ADSR, modulators and sends work as for any sampler track. Zones aren't edited in Twill.
- **Playing a note:** every zone whose key and velocity ranges hold the note plays (layered zones
  are layered voices, counted against the track's voices), at note - root + tuning semitones, with
  its level and pan; the note's velocity sets the level as on any sampler track, or as the preset's
  velocity tracking says. Round robins: a zone in a sequence plays when its position comes up
  (`round_robin`), or a random one does (`random`: never the same twice running; `true_random`).
- **The envelope:** when a preset gives one amp envelope for all its zones, choosing it sets the
  track's ADSR to that (one undoable change), since a piano's release matters; afterwards it's the
  track's to change. Presets with different envelopes per group use the first, and say so.
- **Memory.** Today a sample is kept as stereo float at 48 kHz, 384 KB a second. Every sample (not
  only zones: one path for all) moves to **16-bit at the file's own channel count**, resampled to
  48 kHz on load as now: 96 KB a second for mono, 192 for stereo, a quarter or half, with its noise
  floor at about -96 dB. A platform sets a **budget** for loaded samples, to be found by trying
  libraries on the devices (a starting guess: 256 MB on a handheld with 1 GB); a preset that would
  go over it isn't loaded, with a message saying how big it is. Zones share loaded samples by path,
  as tracks do.
- **Loading** happens on a thread of its own, with progress in the hint bar ("Loading 23 of 60
  samples"); notes play once it's done. Today's loads are quick enough to run on the UI thread; 50
  MB from an SD card isn't.
- **FLAC**, which libraries use a lot, is read with `dr_flac` from the same `dr_libs` as `dr_wav`.
  WAV and AIFF are already read.
- **Songs** refer to the preset by path (track chunk version 10), with its samples beside it as the
  library has them, nothing copied into the song. A missing preset or sample is said once, when the
  song loads, and its notes are silent.

*As built (2026-11-21):*

- The zone model (`model/Multisample.h`), the DecentSampler reader (`model/DsPreset.cpp`), the SFZ
  reader (`model/SfzPreset.cpp`) and `read_multisample()`, which picks one by file extension.
  Besides the fields above, a zone has key tracking (with tuning applied before it, DecentSampler's
  way, or after, SFZ's), velocity tracking, one-shot playback, a random range (SFZ's
  `lorand`/`hirand`: one random number a note), and "loop if the file has loop markers" (SFZ's
  default when no `loop_mode` is given).
- Multi mode in the engine: layers, round robins, random groups and ranges, polyphony in notes, zone
  and WAV loop markers. A new snapshot (any edit) leaves the voices of a preset still in use playing.
- **Loading** (`app/PresetLoader`): one preset at a time on a thread of its own, the rest queued.
  The thread reads the preset and decodes its samples, sharing ones already loaded; the UI thread
  takes the finished preset, adds its samples to the cache, and rebuilds the snapshot, so notes play
  from then on. Until then the track's Multi zones are empty (silent). The hint bar says "Loading
  Grand: 23 of 60", and the sound view shows a progress bar. The web build has no threads and loads
  in place. Rendering a song (export, stems) waits for its presets first. A preset no track names is
  forgotten, its samples freed as any others are; using it again loads it again.
- **Picking a preset** (`App::pick_multisample`) keeps the track's old one playing while the new one
  loads; once it's ready the track takes it, with its amp envelope, as one undo step. A preset that
  can't load leaves the track as it was and says why in the hint bar.
- **The notice:** if the preset has things that aren't played (or samples that couldn't be read),
  a card over the view says what, once, when it's picked; A closes it (B and X too), and the view
  gets no buttons while it's up. (This replaced a "Not used" row in the settings list, which read
  as a setting and was cramped.)
- **The sound view** in Multi mode: Preset (A opens the browser, which lists `.dspreset` and `.sfz`
  files and folders), Zones ("66, A1 to D7, 2 missing", or "Loading...", or why it can't load), Fine
  tune. The picture on the right is a **zone map**: keys across, velocity up, each zone a tinted
  rectangle (layers and round robins overlap darker), a keyboard below with a dot on each key a
  sample was recorded at, octave names, the preset's memory, and all samples' memory against the
  budget.
- **The zone map lights the zones sounding** (solid in the track's colour, outlined): each voice
  records its zone, and the engine publishes them after every callback (`Engine::sounding_zones`,
  lock-free), which the sound view checks each frame and redraws on a change. It shows velocity
  layers and round robins at work, and why a note is silent.
- **Library bundles** (DecentSampler's `.dsbundle` folders, as libraries are usually unpacked): in
  the preset browser a bundle with one preset is listed as that preset, by the bundle's name ("Basic
  Piano"), and A picks it; one with several is a folder that opens to just its presets (not its
  Samples and Images folders). Reopening the browser on a one-preset bundle's preset starts beside
  the bundle.
- **Memory budget** (`Platform::sample_budget()`): on a handheld, set once at start from the memory
  the kernel says is free (`MemAvailable` in `/proc/meminfo`): 60% of what's left after keeping 160
  MB back for the system and the app, from 64 MB to 1 GB (`Sdl2Platform::budget_for`), logged at
  start. Without a reading, 256 MB. Computers have no limit. It counts every loaded sample (kits and
  single samples too), and a preset is refused when its new samples would go past what's left, with
  a message saying so. The About panel shows "Samples: 120 of 380 MB".
- Still to come: `.dslibrary` zips, release triggers (if ever), and making multisamples of one's own
  (below).

**DecentSampler presets (`.dspreset`)**, written from the format's public documentation (its
developer guide and schema):

- XML: `<DecentSampler><groups><group><sample .../></group></groups></DecentSampler>`. Parsed with
  pugixml (MIT), vendored in `third_party/`.
- Read from `<sample>`: `path` (relative to the preset), `rootNote`, `loNote`/`hiNote`,
  `loVel`/`hiVel`, `start`/`end`, `tuning`, `volume`, `pan`, `loopStart`/`loopEnd`/`loopEnabled`
  (and a WAV's own loop markers when no points are given), `seqMode`/`seqLength`/`seqPosition`,
  `attack`/`decay`/`sustain`/`release` (and their `ampEnv` spellings).
- Inheritance as documented: most attributes set on `<groups>` or `<group>` apply to the samples
  below unless a sample sets its own. Volume doesn't inherit; the three levels multiply (`volume`, or
  `globalVolume` / `groupVolume`), in linear or in dB ("-3dB"). `pan` inherits, and `globalPan` and
  `groupPan` are added to it, clamped. Tuning adds up (`globalTuning`, `groupTuning`, `tuning`), and
  so does transposing (`globalTranspose`, `transpose`). Groups with `enabled="false"` are left out.
- **Not used, and named in the notice when the preset is picked:** effects, the UI and its controls,
  modulators, buses, MIDI mappings, tags, note sequences, the arpeggiator, oscillators, release and
  legato triggers (`trigger` other than `attack`: release triggers, for a piano's key-off and pedal
  noises, aren't planned for now), key switches and CC ranges, MIDI
  channel ranges, glide and the monophonic settings, sample slicing and tempo-synced loops. A preset
  still plays its sample zones without them.
- Libraries come as a folder; `.dslibrary` files (zips) are a later step (miniz, MIT).

Two more of its documented attributes are played: `pitchKeyTrack` (with `tuningIgnoresKeyTrack`) and
`ampVelTrack`. **Loop crossfades** too (2026-11-21): `loopCrossfade` (frames, inheriting) and
`loopCrossfadeMode` (`equal_power`, the default, or `linear`); SFZ's `loop_crossfade` (seconds) the
same way. Over the loop's last crossfade-length frames the voice also reads the audio that far
before the loop's start, fading it in as the end fades out; at the loop's end it goes back to the
start, which carries on from what was fading in. The crossfade is cut to fit the loop and the audio
before it.

**SFZ (`.sfz`)**, written from the format's public documentation (sfzformat.com):

- Comments (`//`, `/* */`), `#define $NAME value` (replaced wherever it comes after, longest names
  first) and `#include "file"` (relative to the `.sfz`'s folder, up to 8 deep).
- Headers `<control>`, `<global>`, `<master>`, `<group>` and `<region>`: a region takes the opcodes of
  the group, master and global above it, its own winning; a header clears the levels below it. An
  opcode's value runs to the next opcode, header or line end, so sample paths may hold spaces.
- `<control>`: `default_path`, `note_offset`, `octave_offset`, `set_ccN` (`set_hdccN`).
- Read: `sample`, `lokey`/`hikey`/`key`, `pitch_keycenter` (note numbers or names, "c4" = 60),
  `lovel`/`hivel`, `tune` (cents) and `transpose` (both change the pitch, not the mapping),
  `pitch_keytrack`, `volume` and `amplitude` (with their `global_`/`master_`/`group_` forms,
  multiplied), `pan`, `amp_veltrack`, `offset`/`end`, `loop_mode` (`no_loop`, `one_shot`,
  `loop_continuous`; `loop_sustain` plays as continuous) and `loop_start`/`loop_end` (or
  `loopstart`/`loopend`), `seq_length`/`seq_position` (a round robin per group header),
  `lorand`/`hirand`, `trigger` (only `attack` plays), and `ampeg_attack`/`decay`/`sustain` (%)/
  `release`, the first region that sets them being the instrument's.
- Key switches: only one articulation plays, `sw_default`'s, else the lowest `sw_last`. Controller
  ranges (`loccN`/`hiccN`) are read as if each controller were at its `set_ccN` value, else 0 (a
  sustain pedal up); regions a controller triggers (`on_loccN`) aren't played.
- Listed as not used, by kind: filters, EQ, LFOs, other envelopes, effects, curves, velocity curves,
  crossfades, pitch bend, voice muting (`group`/`off_by`), polyphony limits, release and legato
  triggers, built-in waveforms (`*sine`...), and any other opcode ("other settings").

**SF2** isn't planned: most good SoundFonts are large General MIDI sets, which suit neither the
handhelds' memory nor this model's scope.

**Tests** use presets made for them, with generated samples: key and velocity mapping, layers,
each round-robin mode, attribute inheritance and the volume and pan rules, dB values, a missing
sample, ignored elements, the memory budget, FLAC decoding, and the song file round trip; SFZ's
headers, defines, includes, note names, key switches, controller ranges, one-shots, key and
velocity tracking and random ranges; loading in the background (a preset ready later reaches the
engine without an edit; one no track uses is let go), picking a preset and its notice; and held
notes playing on through an edit.

**Making multisamples of one's own (planned, not soon).** Kits can be made in Twill; multisamples
should be too, simply: no SFZ- or DecentSampler-sized feature set. A sketch: a screen of its own,
reached from Multi mode's preset row ("New multisample"), listing zones as rows (sample, root, key
range, velocity range, level, tune). Adding samples from a folder maps them by the note in their
names ("Pluck C3.wav", as the Single mode's root already does), spread to fill the keys between
them; velocity layers from a second folder or a name suffix. Saved as a small `.dspreset` (so it
also opens in DecentSampler) beside its samples, written with pugixml. Editing a library's own
preset would save a copy, never the original.

**Sound view pictures for the envelope.** While one of the amp ADSR's settings is chosen (any
instrument), the picture on the right is the envelope's shape: a linear attack, then exponential
decay and release as the engine makes them, each stage as wide as its time on a log scale, the held
part a fixed stretch, the chosen stage filled in the track's colour and its value under it. While
the low-pass gate's Decay or LPG colour is chosen, the picture is a struck note through the gate,
worked out block by block with the engine's own gate formulas: its level, and its brightness (how
open the filter is), with how long the note lasts. Chiptune Arp shows the app's own envelope for it
(no brightness); engines that make their own envelope say so instead.

#### Sound picker (this fork, 2026-12-11)

- **What:** the Sound row opens lists of lists (`app/SoundPicker.h`): DX7 sounds by kind (a kind
  with one category bank is that bank; with several, a list of them), DX7 banks (Twill's own three,
  then every `.syx` in the banks folder by folder, three deep, each opening into its 32 sounds by
  name), Synth engines, Sampler, SoundFonts and MIDI out, and "DX7: a bank file..." (the browser).
  The title shows the way down ("Sound > DX7 banks > Dexed"). It opens at the track's sound, on it
  and nothing tried; else at the top.
- **Keys:** in a list of lists Up/Down choose, A or Right opens, B or Left goes back up (at the top:
  closes), X closes. In a list of sounds Up/Down try each (heard), Left/Right the list beside it
  (the next bank) at the same place, A keeps, B goes back up and puts the old sound back, X closes
  and puts it back, Y listens. Trying stays one undo step.
- **How:** a bank's list is read only when it's opened, stepped to or holds the track's sound, so
  a big banks folder costs nothing until then. Silent "(empty)" voices are left out.
- **Seeing where you are (2026-12-11):** a path bar ("Sound > DX7 banks > Dexed", the track on the
  right); a folder mark on rows that open, a note on sounds, a square on choices; a tag "now" on
  the rows down to the track's sound ("before" once another is tried: what B puts back). On a
  screen 480 units wide or more, a side panel says what the selected row is in plain words (each
  top list has an `about`), names what's in it (a bank is read when selected, to list its sounds)
  and what the buttons do to it. Typed on a computer, the hints name its keys, Enter for A while a
  list is open; Menu (Esc) closes the picker or the file list as X does, and the hint bar then
  leaves out "settings" for the list's own keys.

#### SoundFonts (this fork, 2026-12-07)

- **What:** `.sf2` files in `soundfonts/` play on a track. The sound picker's SoundFonts list has
  one per file, its presets by name, bank and program; a file of more than 40 presets (a General
  MIDI set) by its sixteen instrument families, its drum kits apart. With no file there is a
  single row, "SoundFonts: none yet", which says where to put them. On the Sound page the
  multisampler's preset row reads "SoundFont" and opens the picker.
- **How:** a SoundFont preset is a Multi-mode sampler whose preset is `soundfonts/GM.sf2#0:1`
  (bank:program). The reader (`model/Sf2.cpp`, written from the SoundFont 2.04 specification, so
  no third-party code) turns the preset's zones into the multisample model:
  - key and velocity ranges, root, tuning, scale tuning, attenuation (×0.4, as EMU and FluidSynth
    do), pan, sample offsets and loops;
  - the volume envelope of the zone at middle C becomes the track's;
  - drums (bank 128) play as one-shots.
  Polyphony, voice stealing and the helper threads are the multisampler's own. A left/right
  pair becomes one stereo sample (one voice a note), whether linked or two mono samples
  mirrored hard left and right. Not played, and said in the notice: filter, LFOs and
  modulation envelopes, exclusive classes, and the modulators.
- **Memory:** nothing reads the file whole. The index (pdta) is read once; each sample is read by
  its own byte range (`Platform::read_file_range`) when a preset that plays it loads. Samples stay
  at their own rate, 16-bit (the zone's tune makes up the rate), so a loop's length stays exact
  and a 22 kHz sample takes half the memory of one resampled to 48 kHz. What a preset needs is
  known from the index, so the device's sample budget refuses it before a byte is read. The
  file's size doesn't matter, only the presets in use.
- **Songs:** the track chunk stores an empty preset, and an `SFNT` chunk (version 1: track,
  preset) holds the SoundFont. Builds that don't know `SFNT` skip it and read an empty,
  silent multisampler.
- **Missing file:** when a song opens or the app starts, a message names the missing file and
  counts the tracks that are silent. The Sound page says "isn't in the soundfonts folder".
- Not read: SF3 (compressed) files and ROM samples, each refused with a reason; 24-bit `sm24`
  data (the 16-bit part plays).

#### MIDI controllers: knobs, faders, buttons, pedal, wheels (this fork, 2026-12-09)

A keyboard's knobs and faders move settings, its buttons run the transport, and its pedal and
wheels do what a keyboard's do. It works with any class-compliant controller; the ready-made
layout was made for the M-Audio Oxygen Pro Mini in its Preset mode.

- **Ports (2026-12-10):** every port of a device is read, on Windows (MIDIIN2, MIDIIN3...) and on
  Linux (each subdevice of /dev/snd/midiC*D*: the first opened read and write, the others read
  only, each open taking the next free one; the log says how many). The Oxygen Pro Mini, recorded
  on a PC in Preset mode, sends each knob on two ports at once: CC 120-123 on its own port and
  22-25 on the DAW port (port 3); faders 33-36 and 12-15; transport only on port 3 (Play 118, Stop
  117, Record 119, Loop 114, << 115, >> 116, pressed 127 and let go 0); Bank < and > CC 110 and 111
  on its own port, 127 when pressed and 127 again when let go; Shift + Stop CC 121 and 123 at 0 on
  all 16 channels. **Banks:** the bank buttons switch the knobs and faders to a second bank, 4
  numbers on (seen on the PC: knobs 26-29 and 124-127, faders 37-39 and 16-19; fader 4's 40 is
  inferred), and at the end of the range a bank button may send nothing.
  **Twins:** a control just learned is watched while it moves; a twin is a CC from another port of
  the same device with a value the control sent meanwhile (it may come a message or two behind),
  within 100 ms of the control's last message by the frame and 30 ms by the stamps. One number is
  kept and the other written as `ignore`: kept is one that isn't 120-127 (channel mode messages:
  all notes off...), else the lower port's. Both arrival orders give the same map. A watch that ends
  with no twin is logged ("learned; no twin came from another port"): on the PC, fader 4's twin was
  once missed by the first watch, probably because it ended at the control's own next message. A twin ignored
  before can be learned again by the setup (a handheld that reads only one port has only that one).
  **Buttons:** a second 127 within 1.5 s with no release between is the release, not a press.
  **Panic:** CC 120 or 123 only at 0 counts as all notes off, so a knob on those numbers isn't one.

- **The map** (`model/MidiMap.h`) is the app's, not a song's: `midimap.txt` in the data folder,
  one control a line (`cc 21 ch 1 = sound 1`). Songs are unchanged, so the official app reads them
  as before. Syncthing carries the file between PC and handheld; only settings.txt is per device.
  The app reads it again when it changes on disk (checked every 3 s) and before each change it
  makes, so a layout learned on the other device is taken up, not written over.
- **Marks:** a setting a knob moves has a small dot: beside its name in the sound view, at the end
  of its slider (or the top of the level) in the mixer.
- **Targets:** a setting of the current track (`current 41`), one of the current sound's four main
  settings (`sound 1`-`sound 4`: Harmonics or a DX7 bank's patch, Timbre, Morph, cutoff on the
  synth; start, cutoff, resonance, release on a sample; cutoff, resonance, drive, release on a kit;
  attack, cutoff, resonance, release on a multisample or SoundFont), a setting of one track
  (`track 3 100`), the mix (`master 304`), or an action (play, stop, record, loop, rewind,
  forward, previous track, next track), or nothing (`ignore`: a twin, a bank button). A thing can
  have more than one control (the same knob in two banks: `MidiMap::add`); Learn replaces them all,
  and forgetting forgets them all.
- **Pickup:** a knob or fader takes over a setting only once it reaches or passes its value, and
  lets go when the setting changes some other way (by hand, an undo, another track), so the sound
  never jumps. A turn is one undo step (consecutive changes to a setting merge).
- **Learn:** Select + Y on a setting in the sound view, the mixer or the effects panel, then move a
  knob; Select + Y again forgets its knob. Learn takes CCs only, so keys go on playing.
- **Set up a controller** (main menu, MIDI): 26 steps, each learned as the control moves or
  skipped: knobs 1-4 on the sound settings, faders 1-4 on track levels 1-4, Play, Stop, Record,
  Loop, rewind, forward, Track < and > on the previous and next track (not the Oxygen's bank
  buttons); then a bank button (Bank >, or Bank < if that sends nothing), the knobs again on the
  same sound settings, the faders on tracks 5-8, and the other bank button. The bank buttons are
  learned as `ignore`: on a two-bank keyboard they switch the knobs and faders, so they do nothing
  else (and aren't passed on to a MIDI Out track). It doesn't matter which bank the keyboard starts
  on: at the end the faders' bank with the lower numbers goes on tracks 1-4. A first-bank knob or
  fader where the second's is asked for means the bank didn't switch: back to the bank button step,
  "Still the first bank". The full Oxygen Pro Mini map is 41 lines: the mod wheel, 8 knobs, 8
  faders, their 16 twins, 6 transport buttons, 2 bank buttons. A control already learned in the
  setup, a button's release, the pedal and the mod wheel are never taken for the next step; nor is
  a note on the channel the keys play on (a key touched by mistake), only a pad's or a button's.
  A button's release is a 0, or 127 again within 1.5 s (as when playing). The one exception: a
  button learned as Track < or > and pressed again at a bank step is a bank button after all (the
  Oxygen Pro Mini has no Track buttons, and its Bank buttons get pressed there): it moves to the
  bank step, and Track < or > is left skipped. The same bank button at the other bank step asks for
  the other one.
- **Pedal, wheels:** the sustain pedal (CC 64) holds keys let go of until it comes up; the pitch
  wheel bends the current track two semitones either way (Engine::set_live_bend, live playback
  only) and moves with it to another track; the mod wheel starts out mapped to the current track's
  cutoff. Moving a cutoff whose filter is off turns the filter on, a low-pass. While the pedal is
  down the top bar says PEDAL; all notes off (CC 120 or 123, a keyboard's panic) and opening
  another song put it up and centre the wheel, so a pedal that never sends its release can't hold
  notes for ever. Notes the pedal held are let go 24 a frame (the engine takes 64 commands a block).
- **MIDI Out tracks:** the pedal, the pitch wheel, the current-track knobs and any CC nothing has
  learned go on to the track's synth, on its channel.
- **Buttons** act on their press: a CC at 64 or more, or a note on (its note isn't played). MIDI
  Machine Control (SysEx) and Mackie/HUI aren't read.

#### MIDI Out

- Sends the track's notes, velocities and two assignable CC lanes to a MIDI channel, for sequencing
  external synths over USB MIDI. The Brick Pro's kernel has the USB MIDI class driver built in.
- **As built in M5:** notes and velocities on a channel (1–16), with note offs timed by the engine
  and flushed when the transport stops.
- *As built (2026-11-14):* two controllers per track, CC A and CC B (CC 1 and 74 to start; any
  number 0–127, set in the sound view). Automation lanes for them send a CC when the lane's value
  changes (a ramp sends each step once), on the track's channel, from the start of playback. A note
  can lock either controller: its value goes out just before the note and holds until the note ends,
  then the lane takes over again. The lanes and locks show the controller's number ("CC 74").
- *As built (2026-11-14):* adding a note on a MIDI Out track auditions it on the device. Notes
  played into a MIDI Out track from a MIDI keyboard go out on the track's channel to every device
  except the one they came from (a synth plays its own keys, and one that echoes its input would
  loop); they still record into the clip. Each incoming message carries its device
  (`MidiMessage::source`) for this.

#### Filter, drive, modulators

- **Filter:** state-variable low-pass, band-pass and high-pass (from `stmlib`), cutoff and resonance;
  later a ladder model.
- **Drive:** soft clipping before the amp envelope.
- **Modulators (4 per instrument):** ADSR or AHD envelope, LFO (shapes, free or tempo-synced, retrigger
  per note or free-running), and "note tracking" (pitch or velocity mapped to a parameter). Each has a
  destination parameter and a depth. They run per voice at 12-sample control rate.
- **As built in M5:** the filter is `stmlib`'s SVF (12 dB/octave; low-pass, band-pass, high-pass) and
  drive is gain-compensated tanh. The amp envelope is an ADSR; the macro oscillator can use it or
  its own low-pass gate. Modulators: an attack/decay envelope, an LFO (sine, triangle, saw, square,
  random; free 0.05–20 Hz or synced 4 bars to 1/16), velocity and key tracking, each to pitch
  (±24 semitones) or a continuous sound setting, with a signed depth.
  Order of application: track setting, then automation lane, then the note's lock, then modulators.
- *As built (0.8.1):* **sound presets and kits.** The sound view's second and third rows ("Load a sound
  preset" and "Save as a sound preset", or "Load a kit" and "Save the kit"; Multi mode's preset row is
  "Library preset", so the two aren't confused), keep a track's whole sound (copy_sound(): the instrument, engine or sampler settings, kit
  slots, filter, drive, envelope, modulators and voices; not the mix, name, colour or MIDI) in the
  data folder's `sounds/` (`.twillsound`), or for a kit track `kits/` (`.twillkit`). The file is a
  project file holding one track, so it is read and written by the song code and keeps every
  setting. Loading is one undoable edit and plays a note; the list stays open to try the next. A
  kit's list starts with the factory kit (this replaced the "Load the factory kit" row). A track
  still called "Track N" takes the preset's name. Saving over a different preset asks first.
- *As built (after 0.8.1):* the sampler's four modes are four entries of the **Engine** row, after the
  synth engines: **Sampler** (Single), **Slicer**, **Drum kit** and **Multisampler**, each with its own
  heading ("ENGINE 25".."ENGINE 28" and its name) over its picture; the Mode row is gone. Underneath
  it is still one instrument with one set of sampler settings and `SamplerMode` (the file is
  unchanged), so stepping between them keeps the sample, the pads and the preset. Choosing Drum kit
  on a track whose pads are all empty loads the factory kit (one undoable edit with the change).
  Pads too short for a number and two lines of name (a 640x480 screen) show only the name; empty pads
  keep their number. A rule under "Save as a sound preset" / "Save the kit" ends the top group of rows.
- *As built (after 0.8.1):* each kit pad has its own **Slot reverb**, **Slot delay** and **Slot chorus**
  sends (0-100%, track chunk version 12), added to the track's sends (capped at 100%) for that drum's
  voices only: a snare to the reverb with the kick dry. They're kept in kits and sound presets; not
  automatable or modulated (sixteen pads' worth would crowd those lists).
- *As built (after 0.8.1):* **Delay time** runs from 1/32 to a bar: 1/32, 1/16, 1/8 T, 1/8, 1/8 dotted,
  1/4, 1/4 dotted, 1/2, 1 bar (a bar from the time signature: 3 beats in 3/4). PROJ version 9; older
  songs' settings and lanes are moved onto the same times when loaded. The ring is 8 s, a bar of 4/4
  down to 30 BPM; a longer bar is held to it. It is no longer cleared when the delay sleeps (its
  content is below -140 dB, and clearing 4.6 MB would hold up the audio thread).
- *As built (after 0.8.1):* the delay's first echo is in the centre; from the second the echoes
  ping-pong (left first) as far apart as **Delay width** says (Mix effects panel and automation
  lanes; 0% all in the centre, 100% hard left and right; 70% for a new song, 100% for songs from
  before, PROJ version 8). Each echo is panned at constant power, so the width doesn't change how
  loud the echoes are. The ring holds three channels (the first echo, left, right), each with the
  same low-pass in its feedback.
- *As built (after 0.8.1):* the reverb keeps its tail in floats (engine/SendReverb.h, the same
  design with its delay memory's format as a template parameter), so it fades smoothly; the
  original kept it at 12 bits, which turned the tail grainy from about 1.5 s and cut it off at about
  3.3 s (default size). **Reverb type** in the Mix's effects panel: *Clean* (the default, and what
  songs from before load as) or *Lo-fi* (the 12-bit original). PROJ version 7. Switching starts the
  other one empty. The clean tail sleeps later (about 9 s after a sound at the default size); on the
  Mac it costs a little less than the 12-bit one (3.9 against 5.2 us a 256-frame block).
- *As built (after 0.8.1):* a track's **Timing** (Sound page, after Voices; MIDI out tracks too):
  -250..+250 ms, shown as "On the beat", "30 ms early" or "30 ms late". The notes stay where they
  are; the engine looks that much ahead of (early) or behind (late) the transport for that track's
  notes, so a slow-starting sample can land on the beat. In milliseconds rather than ticks, so it
  stays right at any tempo. Part of the sound (kept in sound presets and kits; track chunk version
  13). Early: a note at the point where playback starts plays at once. Looping: an early track's
  notes just after the loop start play before the wrap, a late track's from the loop's end after
  it; on the first pass a late track plays nothing from before the start. Notes played live and
  automation lanes are not moved. The offset is held to half the loop's length.
- *As built (after 0.9.2):* **Swing**, the first of §2's grooves. Main menu, under Music: *Swing*
  (Off, 51% to 75%) and *Swing on* (1/16 or 1/8). The amount is where the off-beat step of each
  pair falls, as on drum machines: 50% straight, 66% a triplet feel. PROJ version 10. A track's
  *Swing* on its Sound page (after Timing) is "Song's" (the default) or its own amount, Off
  included, so hats can swing over a straight bass or the other way round; track chunk version 14.
  It isn't part of the sound, so sound presets don't keep it. The notes stay where they are: the
  engine warps song time piecewise-linearly within each pair (swing_tick(); the pairs start at 0,
  so bar lines never move) and finds the notes whose swung places fall in each block, by looking
  up the unswung window (unswing_tick()). Each note's end is swung too, so a 16th on the beat
  lasts longer and one off it shorter. Notes in between grid steps move with the stretch. The
  loop's ends stay put: a note swung past the loop's end plays at the end, before the wrap.
  Timing applies after swing. Automation, LFOs and the arpeggiator aren't swung.
- *As built (0.8.1):* a note cut off for a new one (a track's polyphony, a one-voice sampler track,
  a drum hit again, the engine's voice pool) fades out over 5 ms on its own voice while the new note
  starts at once on another; the engine keeps 2 voices beyond its pool for these fades. A one-voice
  synth keeps its voice (legato, glide); with Amp on ADSR its envelope dips to silence in at most
  3 ms before the new attack.
- *As built (0.8.1):* a fifth filter type, **Low + high-pass**: a low-pass into a high-pass, each
  12 dB/octave at a Q of 0.707 (no resonance). The sound page shows **LP cutoff** (the usual cutoff)
  and **HP cutoff** (its own setting, track chunk version 11) in place of Cutoff and Resonance; both
  can be automated and modulated.
- *As built (0.2.0):* each LFO has a **Phase** setting. *Each note* (the default) restarts it at
  every note-on, per voice. Otherwise there is one LFO per track that runs across notes: a free LFO
  runs from when playback starts (so a song plays the same each time) and keeps going while
  stopped; a synced one follows the song position, so a 1-bar LFO starts its cycle on every downbeat
  wherever the notes fall, and jumps with the song at a loop or a locate (when stopped it runs on
  at the tempo). A legato note (one-voice macro track, legato or glide) carries its modulators on
  as it does the amp envelope: the LFOs keep their phase and the envelope modulator does not
  restart.

### Mixer and effects

- Per track: level, pan, mute, solo, and sends to **chorus**, **delay** (tempo-synced, ping-pong) and
  **reverb** (Clouds' reverb from `clouds/dsp/fx`, MIT).
- **Master:** 3-band EQ, compressor, and `stmlib`'s limiter.
- Effect parameters can be automated like anything else.
- **As built in M5:** sends are taken after the track's level and pan. Chorus: two swept taps per side.
  Delay: ping-pong, 1/16 to 1/2 including triplet and dotted values, damped feedback. Reverb: Clouds'
  reverb, vendored unmodified and fully wet on its bus (it keeps its 12-bit delay memory, part of its
  character). The effects run every block, so tails ring on after a send is turned down; with nothing
  sent they add exact zeros. Master: three-band EQ (bypassed when flat), a compressor (off by default;
  threshold, ratio and release in the effects panel; stereo-linked peak envelope, 10 ms attack,
  automatic makeup of half the full-scale reduction; its gain reduction shows on the master strip),
  level, and a tanh soft limit. PROJ version 5 stores the compressor.
- *As built (2026-11-14):* the tanh soft limit is replaced by a **look-ahead peak limiter**
  (stereo-linked, 64 frames = 1.3 ms of look-ahead, ceiling -0.3 dBFS, 100 ms release), last on the
  master after the level. Below the ceiling it changes nothing. It's on by default; switched off
  ("Limiter" in the effects panel, PROJ version 6) the master goes through the old tanh soft clip
  instead, still through the same delay so switching doesn't jump. `stmlib`'s limiter wasn't used:
  it scales everything by 0.8 and lets the first peaks through. A fast compressor followed by a
  clip was the other option, but without look-ahead every attack reaches the clip. MIDI out waits
  the extra 1.3 ms too.
  The whole master chain now runs a grid block at a time, so automation of it lands the same at
  any callback size.
- *As built (2026-11-14):* lanes automate the effects and master too: reverb size and tone, delay
  time and feedback, chorus rate and depth, the three EQ bands and the master level. They're in
  every track's lane menu, after the track's own settings; a lane for one of them on any playing clip
  sets it for the whole mix (if two tracks automate the same one, the later track wins). The master
  level ramps across each audio callback so automating it doesn't click. The compressor isn't
  automatable.

### Samples

- WAV and AIFF, 8/16/24-bit and float, mono or stereo, via `dr_wav` (0.14.6 reads AIFF too, so no
  separate reader was needed), and FLAC via `dr_flac` (2026-11-20); resampled to 48 kHz on load
  (Hermite). *As built (2026-11-20):* kept as **16-bit at the file's own channel count** (mono stays
  mono), a quarter of stereo float's memory for mono and half for stereo; until then, stereo float.
  *As built (2026-11-14):* a loaded sample stays in memory while any track names it (whatever the
  track's instrument, so switching back doesn't reload). Once none does, it's freed when the engine
  has let go: it's playing a snapshot built without it (sampler voices on a sample a new snapshot
  drops stop when it arrives), nothing else holds it (a browser preview, the waveform shown), and two
  audio callbacks have passed since, so a preview command has been applied. The app checks twice a
  second. Undo brings the name back and the sample loads again.
- A project refers to samples by path relative to its folder. **Save as bundle** copies every used
  sample into the project's `samples/` folder, so a project moves between devices as one folder.
- **The master output at another rate** (built 2026-11-27): the engine stays at 48 kHz, and where the
  device runs at another rate (sndstation hands over the device's own: a USB device at 44.1 kHz) the
  output callback converts it with `engine/Resampler`, a 32-tap Kaiser-windowed sinc whose cutoff
  sits below the lower Nyquist, so pitch and tempo hold and nothing folds back. The rate is checked
  each block, so a device that moves to another rate is followed. SDL's platforms never need it (SDL
  converts). Monitoring a recording follows the same ratio.

#### Recording samples (designed 2026-11-26; built for desktops the same day)

Recording a one-shot from the device's microphone or a USB input, into a sampler track or a kit
slot. Desktop and handhelds; not the browser. Waiting on the Brick Pro: under its beta KNULLI the
mic records through raw ALSA (16-bit; one mic, on the left channel), but PipeWire's capture node
fails to start ("invalid rate setting") and keeps the device, so nothing can record through it.
The plan is to wait for KNULLI's official Brick Pro release, and sndstation's equivalent.
*As built (2026-11-26):* on desktops; handhelds offer it only with `TWILL_CAPTURE=1` set, which
every handheld launcher does (KNULLI, sndstation, TrimUI and NextUI tested; PortMaster and muOS
on from 2026-11-27 untested): a USB input (tested: a synth with USB audio,
on the Brick Pro and the RG28XX) records through the default (PipeWire's default source on KNULLI,
ALSA's on sndstation, which follows a USB card), though the Brick Pro's own mic still can't; never
in the browser. `app/Recorder` holds the recording itself (meter,
listening with 50 ms kept from before the sound, the 30 s limit, trimming, normalizing, the WAV),
apart from the screen, so the tests drive it directly.

- **Where:** a **Record** row under **Sample** (Single and Slices modes) and under **Slot sample**
  (Kit: "Record into slot"). A on it opens the recorder, which replaces the settings list the way
  the browser does. The row is there only when the platform can record (from its default at least).
- **The recorder** has three states, each with the input's meter on the left and the waveform on
  the right:

  ```
  READY                          RECORDING  0:02.4               KEEP?  0:01.8
  Input   Built-in mic           ●  ▁▂▅▇▅▃▂▁▁▂▆▇▅▂             [▕▁▃▇▅▃▂▁▁▏]  trimmed: 0.12 s
  Channel Left                                                   Normalize   On
  Gain    ████████░░  +24 dB     meter  ▮▮▮▮▮▮▯▯                 Name        Kick rec 1
  Start   When sound starts
  meter   ▮▮▮▯▯▯▯▯
  A record   B back              A stop   B cancel               A keep   Y play   B again   X discard
  ```

  - **Ready:** up/down picks a setting, left/right changes it, the meter moves live. **A** starts.
    *Start* is "On A" or "When sound starts" (the default: armed, it begins when the input passes
    a threshold, keeping 50 ms from before it, so a hit isn't cut). **B** goes back.
  - **Recording:** the waveform draws as it comes, with the time; "Rec" in the top bar as for MIDI
    recording. **A** stops, **B** cancels. It stops by itself at 30 s.
  - **Keep?:** the take, already trimmed (silence before the sound and after it falls below
    −50 dB goes; a 10 ms fade at the end), shown with what was cut. **Y** plays it, **A** keeps
    it, **B** records again, **X** discards and goes back. Kept, it's saved and loaded into the
    track (or slot) as if picked in the browser, and undo brings back the sample it replaced.
    Start and End can be adjusted afterwards with the sampler's own rows.
- *As built:* each state's rows end with its actions as rows too (Ready: Record, Close;
  Listening and Recording: Record now or Stop, Cancel; Keep?: Keep, Play, Record again, Discard),
  so a mouse or a finger can do everything; the picture is one large button (record, stop; in
  Keep?, play). A on a setting row does the state's main job. The trims: the kept part starts
  5 ms before the first sample 30 dB under the peak, and ends 10 ms after the last one above both
  50 dB under the peak and two and a half times the noise before the sound.
- **Settings:** *Input* lists the system's capture devices (built-in mic, USB mics and
  interfaces); *as built*, always shown, starting with "Default" (the system's own choice); *Channel*: Left, Right, a mono mix (an
  interface's inputs by number) or *Stereo* (the first two channels, a stereo take; *as built*); *Gain*: the device's own input gain where the platform has one
  (the Brick's mic preamp clips loud sounds at full gain), otherwise digital. *As built:* digital
only, −12 to +36 dB. Input, channel and
  gain are app settings, kept per device (a USB input is remembered by name, and the built-in mic
  stands in when it's unplugged); *Start* and *Normalize* too. Normalize (on by default) brings the
  peak to −1 dBFS. *Monitor* (off by default, since a mic through speakers would howl; changeable while recording) plays the input
  through the output as it comes in, with the channel and gain chosen; not while a take is
  reviewed. On a handheld, the inputs listed are only those that open: under KNULLI SDL lists the
  ALSA cards, which PipeWire holds, so only "Default" (through PipeWire, whose default source is a
  USB input when one is plugged in) is there; an input remembered that won't open falls back to it.
- **Saved as** `samples/Recorded/<track name> rec <n>.wav`, 16-bit mono (or stereo), next to the
  factory samples in the browser: at 48 kHz through SDL (which converts), at the card's own rate on
  sndstation (the loader converts it, as any file).
- **The song** keeps playing or stays stopped as it was: with headphones, a take can be recorded
  against it. Through the speakers a mic would hear them, so the recorder says so once ("If the
  audio input is a microphone…"; it can't always tell what the default input is).
- **The pointer:** the picture area is one large button (press: start or stop), and the rows work
  as in the settings list.
- **Platform, sndstation** (2026-11-27): the SDK's own input, `InputMeter` (`audioin.h`), which opens
  the card on alsa-lib, on `hw`, in its own format, as the launcher's input meters do; inputs are
  the cards that record, by name, USB ones first (the default). Through SDL it clicked on the Brick
  Pro with a USB synth: SDL opens a listed input through `default:CARD=` (dsnoop, which overran),
  and even through `plughw` the conversion overran now and then (arecord in float: 50+ jumps in
  20 s; in 16-bit at any buffer: none). With InputMeter: none.
- **Platform, other Linux handhelds** (2026-11-27): an input chosen by name is read from the card
  itself by `AlsaCapture` (alsa-lib loaded with dlopen; the card's `hw` device, its own format of
  S16/S32/S24, 256-frame periods in a 16-period buffer, a real-time thread), as InputMeter does on
  sndstation: through SDL a USB synth clicked on stock TrimUI firmware (36-41 jumps in 12 s).
  SDL is the fallback when the card won't open that way (KNULLI's PipeWire may hold it), and
  for the default input (on KNULLI, PipeWire's default source); SDL is asked for 16-bit there.
- **Platform:** SDL's capture devices (`SDL_OpenAudioDevice` with `iscapture`), a second device
  beside the output, read into a lock-free ring buffer the app drains each frame. Monitoring has a
  ring of its own from the input's thread straight to the output's, kept about 1.5 blocks full by
  reading up to 0.5% faster or slower (the two devices' clocks drift apart). On macOS the first recording may ask for microphone
  access (for Terminal when run from it). Settings are `rec.*` lines in `settings.txt`.

## 7. Interface

### Drawing: native resolution, not a pixel-art canvas

A clean piano roll needs thin lines, readable small text and smooth zooming, so the UI always uses
the **highest resolution the device offers**: the panel's native mode on handhelds (1024×768 on the
Brick Pro), full-screen at the display's native mode on desktop, and the full backing-pixel resolution
on high-DPI screens (a Retina window draws at 2× its point size). It is never a small canvas scaled up.
The SDL2 adapter asks for the largest display mode and a high-DPI window, and reports the real pixel
size back.
- *Portrait panels* (a portrait panel in a landscape case, like the RG28XX's): the app draws
  landscape and turns the picture on its way out, the way the kernel says the panel is mounted
  (`fbcon=rotate:` on the boot command line, else the DRM panel's `panel_orientation`, the same
  sources PortMaster reads), else 270°. `TWILL_ROTATE=0/90/270` overrides it.

- **gfx/** is a small software rasterizer of our own: filled and rounded rectangles, lines, alpha
  blending, clipping, bitmap blits. It needs no GPU, so it ports anywhere a framebuffer can be shown.
- **Fonts** are pre-rendered at build time from open-licence fonts (OFL: Inter, and Barlow Condensed
  for names and labels) into antialiased bitmap atlases at several pixel sizes, with each size's
  capital height for centring. There's no FreeType or font file parsing on the device.
- **Layout in points:** views are laid out in logical units times a UI scale chosen from the screen
  size and DPI (Brick Pro about 1.5×, desktop user-adjustable). Views get more room, not bigger
  pixels, on larger screens: a wider screen shows more bars, a taller one more octaves.
- **Only changed regions are redrawn** (the playhead, a moved note, a meter). On the Brick Pro a full
  redraw is 3 MB per frame; dirty rectangles keep CPU and battery use down. The presenter passes
  them on to the platform.
- **Memory bandwidth is the limit on handhelds, not arithmetic** (measured in M0). On the Brick Pro
  one opaque full-screen layer costs about 1 ms and a blended one several more, about 30 times the
  Mac. So views paint each pixel as few times as possible (each area fills only its own
  background), and full redraws are done in horizontal strips of about 32 rows, so all the layers
  of a strip are drawn while it is still in the CPU cache. M0's full frame went from 9 ms to under
  3 ms on the device this way.
- **Smallest screen:** the layout is designed and tested down to 640×480. Below that (320×240
  handhelds) it would need a compact layout, which is not planned.
- **Look: light by default.** A light, paper-like background with fine grey grid lines and bar
  lines a step darker; scale rows as a faint tint; notes as solid fills in one clear colour per track,
  with velocity as saturation rather than glow. No neon, gradients or glow effects. Contrast is
  chosen for reading a handheld screen in daylight.
  *Changed 2026-11-16, the paper look:* cream paper (#F5EFE1) and near-black ink, with firm ink
  rules under the top bar and rulers. Names, tabs and labels are in Barlow Condensed (bold, mostly
  capitals, small labels letter-spaced); values and running text stay in Inter. Text is centred on
  the capitals' height. The current tab and a selected list row are solid ink blocks with paper
  text. The hint bar is ink in both themes, each button drawn as a keycap. The cursor is four
  viewfinder corners, in every view; the playhead is an ink line with a marker in the ruler. Track
  colours are muted (the same hues as before, so projects keep theirs), each with a pale fill and a
  deep shade: clips are the pale fill with notes in the deep shade (inverted in the dark theme).
  Columns that stay put while the rest scrolls (track headers, the roll's keys or names, the
  mixer's labels) and panels are sheets a shade lighter than the page, casting a soft shadow. The
  keyboard is flat: cream keys, ink black keys, firm lines between keys. Kit rows are taller (16
  points) for 14-point names. Mockups were judged on the RG28XX's own screen at 640x480 before
  any code changed.
- **Themes:** a small set of colour tokens (background, grid lines, bar lines, scale rows, note fill
  per track, selection, playhead). Light is the default. *As built:* a dark theme (cool graphite with
  off-white ink, the same design; piano keys stay light) is the first row of the Settings panel (Menu). It is an app
  setting, kept in `settings.txt` in the data folder, not in projects and not undoable.

### Views

- **Piano roll** (the main view): one clip of the current track.
  - Time across, pitch down. Bar and beat lines; the grid follows the snap setting (1/4 to 1/64,
    triplets).
  - **Scale mode:** pick a key and scale, then either highlight the scale's rows or fold the roll to
    show only scale notes. Folding makes gamepad editing much faster: up/down moves by scale degree.
  - **Drum mode** for multi-sample instruments: one row per sample, labelled with its name, no black/white
    keys.
  - **Ghost notes:** other tracks' notes faintly behind, for writing parts against each other.
  - **Note colour** shows velocity (saturation), and a small mark shows notes with their own parameter
    values or probability below 100%.
  - **Lanes** under the roll: velocity bars, and any number of automation lanes (pick a parameter, draw
    breakpoints or steps).
- **Arrangement:** tracks down, time across, clips as blocks. Reused clips show a link mark. Loop
  region, markers, tempo.
- **Instrument:** the sound source on top (for Plaits: engine name and a live scope of its output; for
  Sampler: waveform with start, end, loop and slice markers), then filter, drive, envelope, and the
  modulator slots with their destinations.
- **Mixer:** one strip per track with meters, level, pan, three sends, mute and solo; master EQ and limiter.
- **Browser:** projects, samples (with preview), instrument presets.
- **Inspector** (a side panel that opens over any view): the selected note's or clip's properties.

### Editing with buttons

The hard design problem is making a piano roll fast without a mouse. The approach is a **cursor**
plus **held-button modifiers**, the same grammar the M8 uses so successfully (hold Edit + direction to
change a value), mapped onto a handheld's buttons. L and R are the first shoulder buttons (L1, R1).

*Changed 2026-11-15:* **L2 / R2 switch view** (previous / next), in one press. Switching views is the
most frequent move, and Select + left/right needs two hands' reach on devices where Select sits by the
D-pad (RG28XX, RG35XX H, RG351P, RG552, RG34XX); Select + left/right still works. Every aarch64
device PortMaster lists has L2/R2, though reviewers often call them awkward, so nothing depends on
them alone. A tap of L or R on its own no longer changes track (it was easy to hit by accident); L
and R are now only held modifiers. The track is picked in the arrangement, or with Select + up/down
in the sound view. **Select + X** opens the settings panel as Menu does, since Menu is awkward or
taken by the system on some devices and many have no sticks to click; the hint bar names it second,
so small screens show it. (It was Select + L for a day; recording from MIDI, which Select + X used to
arm, is now "Record from MIDI" in the settings panel.) The settings panel starts with **Controls**,
a page listing every button combination by view, since the hint bar shows only what fits (about
four hints at 640x480).

*Changed 2026-11-21: Menu, the main menu, and clip loops.*

- **Menu opens the settings of what the screen shows:** the main menu in the arrangement (the song)
  and the mixer, the open clip's panel in the roll (wherever the cursor is, whatever is selected:
  X on a note could open the note panel by surprise when selected notes were off screen), the
  track's settings in the sound view. Tapping it again puts the panel away. **Select + X** opens the
  main menu from any view (a second press closes it). X on an empty bar in the arrangement opens it
  too. *Since 2026-11-23 Select + X does exactly what Menu does; see below.*
- **Select + X is Menu** *(changed 2026-11-23)*: it opens the settings of what the screen shows,
  the same panel Menu opens in each view, and a second press puts it away. Two ways to one thing are
  easier to learn than a chord that opens something else; and on sndstation handhelds Menu (and
  Select + Start, which the system reports as Menu) is kept for a quit and sleep menu, so Select +
  X is where the screen's settings go there. The main menu is still one step away from any view:
  Menu or Select + X in the arrangement and mixer, and the last row, **Main menu**, of the clip's
  panel (roll) and the track's settings (sound view).
- **On sndstation, Menu quits and sleeps** *(2026-11-23)*. sndstation keeps Menu (FN, or Select then
  Start, which its SDK reports as Menu to every app) for leaving: in its launcher it opens a power
  menu, and a plugin it hosts never gets it. Twill does the same there: Menu opens a small card over
  whatever shows, **Back to Twill**, **Sleep** and **Quit Twill**, the cursor on Back to Twill so a
  stray A is harmless (Up/Down choose, A does it, B or Menu closes it). Back to Twill closes the
  menu, and over a plugin's own screen also leaves it for the Sound page, as the launcher's Close
  does. Decent Sampler's standalone app has the same menu. Sleep saves the song and stops it first. The screen's
  settings are on Select + X alone there, and Controls says so. Other platforms keep Menu as above.
- **The main menu** (it was the "settings panel") is titled MAIN MENU, with the version and commit
  beside the title for testing, and runs in sections as a desktop app's menus do: **Song** (Name,
  New project, Load, Save, Render to WAV, Render stems), **Music** (Tempo, Key, Scale), **MIDI**
  (Record from MIDI, MIDI clock, MIDI devices), **Settings** (Theme, New song names, Audio buffer)
  and **Help** (Controls, About).
- **The clip panel** starts with **Loop length** (it was "Clip length", further down): how long the
  clip's pattern is before it repeats, as against how long the arrangement plays it. Its last row,
  **Main menu**, opens the main menu.
- **A + Y on a clip in the arrangement: no repeat.** A + Left/Right sets how long a placement plays
  the clip, repeating its loop; pressing Y while A is still held makes the clip's loop that long, so
  it plays once. The notes stay where they are (a longer loop has empty bars at its end; a shorter
  one hides later notes, which come back if it's lengthened). Every placement of the clip plays the
  new loop. One undo step.
- *Changed after 0.9.2 (GitHub issue 2):* **stretching a clip extends it** instead of repeating it.
  A + Right, dragging its end, or Length in its panel: when the placement grows past the clip's
  loop, the loop grows with it (new bars empty), in the same undo step. Repeats come from Duplicate
  (Y, linked copies). Shrinking shortens only the placement, so the hidden notes come back when it's
  stretched again. A clip that already repeated (songs from before, or a loop set shorter in the
  roll) keeps repeating when stretched. **A + Y + Left/Right** stretches the old way: the loop stays
  as it is and the clip repeats it (the hints say so while A, then Y, is held). Y previews: while A
  is held, Y down shows the stretch repeating and Y up shows it extended, in either order, worked
  out each time from the clip as it was when A went down; letting go of A keeps what's showing. "No repeat" moved
  from A + Y to the clip panels as **Fit loop** (the roll's, under Loop length, for the placement
  the roll was opened from; and the arrangement's, from a right-click or a long touch): the loop
  set to what the placement plays, shorter included.
- **Output boost** (main menu, Settings: Off, +3, +6, +9, +12 dB; kept in `settings.txt`): gain
  before the master limiter, for a device that plays quietly. Twill's mixes peak at the limiter's
  ceiling but average about -21 dBFS RMS (the demo song), some 10 dB under commercial music; on the
  RG28XX under sndstation that was too quiet even with the hardware at full. It's live playback
  only: renders and stems use an engine of their own and stay as mixed.
- **Battery** (main menu, Settings: Off or Percent; kept in `settings.txt` as `battery=on`): the
  charge in the top bar, just left of the transport: "73%" in grey, in ink with a lightning bolt before it while charging,
  orange at 15% and under, and hidden while REC shows (at 640 x 480 the two together left no room
  for the track name). It's off to start with, and the row is there only where the platform
  reports a battery (`Platform::power_info`), so a desktop or the browser never offers it.
  Percent only: a time left would need an estimate from a drain that swings with the song, and a
  wrong one is worse than none. Charging is a drawn bolt (the fonts are ASCII), not "CHG", which crowded the track name on a
  640 x 480 screen; on a narrower one the readout gives way to the tabs, and the track name to it.
  It stands closer to its neighbours than the rest of the bar, so at 640 x 480 a short track name
  ("DRUMS") stays whole in every state but charging at 100%.
  The charge comes from the kernel's power supplies (`/sys/class/power_supply`: the supply of type
  `Battery`; the USB supply beside it has a type and no capacity), and from SDL after that, for a
  laptop; SDL alone says "unknown" on many handhelds. KNULLI shows another figure than the gauge's:
  its `batteryplus` daemon learns a voltage calibration and writes it to `/tmp/battery.percent`,
  which the home screen, its battery HUD and its low-battery check read (on an RG35XX Plus the
  gauge said 51% where the home screen said 60%). Twill takes the percentage from that file when
  it holds a valid one, and charging from the kernel either way. The app asks every 5 s (the
  charge moves in minutes, but a charger plugged in should show soon) and redraws the top bar only
  when the reading changed.
- **A button that closes a panel is the panel's until it's let go.** B closes a panel on its press;
  its release used to reach the view underneath, and in the arrangement releasing B deletes the
  clip under the cursor.

*Changed 2026-11-16:* **X in the sound view** opens the track's settings, as X on a track header
does in the arrangement (it did nothing there; every other screen's X opens a panel). **Y in the
mixer** plays the track's sound, as Y does in the sound view: Y means "listen" wherever there is
nothing to select (sound view, mixer, sample browser), and stays select in the roll and duplicate
in the arrangement.

*Added 2026-11-14:* **select all** in the roll: Y + A, or "Select all" in the clip panel (X off a
note); A, B, X and copy then work on every note. Tapping **Menu** again puts the settings panel (or
any panel opened from it) away. The settings panel ends with **About**: version, commit (with "+"
when built with uncommitted changes), build date, audio and screen. `cmake/version.cmake` writes
`Version.h` at every build.


| Input | Piano roll |
|---|---|
| D-pad | move the cursor by grid step (left/right) and by row or scale degree (up/down) |
| A (tap) | add a note at the cursor with the last-used length, or select the note under it |
| A held + left/right | shorten / lengthen the note (by grid step) |
| A held + up/down | transpose the note (row or scale degree; with R: octave) |
| B (tap) | delete the note under the cursor |
| B held + d-pad | move the selected note(s) in time and pitch |
| A or B held + L + left/right | fine: resize or move by an eighth of the grid step, off the grid (the cursor stays on it, and finds any note overlapping its cell) |
| X on a note: Start, Length | move or resize by an eighth of the grid (R: a whole step); "Snap to grid" puts the selected notes back on it, and the clip panel's "Snap all notes to grid" does the whole clip |
| Select + Y / Select + R | copy the selected notes (or the one under the cursor) / paste them at the cursor, keeping pitches and spacing; also Copy and Cut in the note panel and "Paste at cursor" in the clip panel. In the arrangement: copy a clip / paste an independent copy at the cursor on any track |
| Y held + d-pad | extend a selection rectangle; then A/B act on all selected notes |
| X | open the inspector for the selection (velocity, probability, glide, parameter locks) |
| L / R held + d-pad | in the roll: the grid (left/right; the view zooms with it, and a message names the new grid) and scroll by page (up/down); in the arrangement: zoom |
| L2 / R2, or Select + left/right | switch view: arrangement, piano roll, instrument, mixer |
| Select + up/down | in the roll: between the notes and the lane strip; in the sound view: previous / next track |
| Menu, or Select + X | the settings of what the screen shows: main menu (arrangement, mixer), clip (roll), track (sound view); the clip's and track's end with a "Main menu" row |
| Start | play / stop (L or R + Start: play from the cursor) |

Most handhelds also have analog sticks; they could add shortcuts (scrolling) but nothing requires
them. On desktop, a mouse and keyboard work as in any piano
roll, and touch works on phones and tablets. **Live input:** with a USB MIDI keyboard connected, play
and record into the clip, quantized or not.

**As built in M3** (to be refined by use on the device):

- **A and B act on the selection** when the note under the cursor is part of it (or there's no note
  under the cursor); otherwise on just the note under the cursor. Each held gesture (a whole resize
  or move) is one undo step.
- **B deletes on release**, and only if the d-pad wasn't used while it was held; B + d-pad moves.
- **Y alone** toggles the note under the cursor in the selection (or clears the selection on an
  empty cell); Y + d-pad selects a rectangle.
- **Zoom is the grid step:** L/R + left/right steps through 1 bar ... 1/64 (with triplets); cells
  keep their width, so the cursor always moves one cell.
- **Global chords:** Select + left/right switches view, Select + B undoes, Select + A redoes,
  L or R + Start plays from the cursor (it was Select + Start until 0.2.0; that's PortMaster's and
  most handheld front ends' "close the app" shortcut, so the app leaves it free). **Menu + Start
  quits** (on a few devices PortMaster closes ports with that same chord, which is just as good). *Since 2026-11-24* the main menu ends with
  **Quit Twill** (pressed twice; not in the browser).
  **Menu on its own opens the project panel** (tempo, key, scale, files, MIDI clock) from any view; the hint bar says so when
  there is room. (X on an empty bar in the arrangement still opens it too.) *Since 2026-11-21 Menu
  opens the screen's own settings and Select + X the main menu; see above.*
  (Select + up/down changed tempo in M3; since M5 it moves between the notes and the lane strip, and
  tempo is in the project panel.)
- **Start** plays the song in the arrangement and loops the edited clip's placement in the roll.
- **X** opens a side panel: the selected notes (velocity, probability, glide, length), or with
  nothing selected the clip and grid (grid, key, scale, fold to scale, clip length).
- The hint bar at the bottom changes with the buttons held, so the grammar teaches itself.

**Arrangement** (M3): the d-pad moves by track, and along a track an empty bar or a whole clip at a
time (left of bar 1 is the track header): the cursor never stops part way along a clip. A on
an empty bar makes a one-bar clip, A held + left/right resizes a clip by bars (on a header:
changes engine), B deletes, B held + left/right moves a clip, Y duplicates it (linked: the copy
plays the same clip), X opens it in the roll (on a header: the track's settings). Projects
autosave a few seconds after each change and when quitting.

**As built in M4 and M5:**

- **Views:** Arrange, Roll, Sound, Mix, in that order for Select + left/right.
- **Engine** is one list everywhere (Sound view, track settings, A + left/right on a header): the
  macro oscillator's 24 engines, then **Sampler**, then **MIDI out**. A sampler track's settings in
  Arrange have a "Sound settings" row that opens the Sound view, where its sample is chosen.
- **Sound:** a list of the current track's settings (engine, sample, filter,
  drive, envelope, voices, then the four modulators) beside a picture: the engine, the sample's
  waveform with start, end, loop and slice markers, or the kit's sixteen slots. Up/down picks a
  setting, left/right changes it (R: bigger steps), B resets it, A on a sample opens the browser,
  Y plays the sound, L/R changes track.
- **Browser:** folders and WAV/AIFF files anywhere on the device; A opens or picks, Y previews, B
  goes up a folder. Paths inside the data folder are stored relative to it.
- **Roll:** a kit track shows one row per slot, named after its sound, instead of piano keys. A
  strip under the roll shows velocity or one automation lane (chosen in the clip panel).
  Select + Down puts the cursor in it, Select + Up takes it back to the notes; in the strip,
  up/down changes the value at the cursor (a held run is one undo step) and B removes a point. The
  note panel lists each lockable setting with the note's lock ("-" when it follows the track), and
  a Clear locks action.
- **Mix:** a strip per track (meter, level, pan, chorus, delay and reverb sends, mute, solo) and a
  master strip (meter, level, EQ). The d-pad moves; holding A with the d-pad changes the value
  under the cursor; A switches mute and solo; B resets; X opens the effect settings.
- **Project panel** (X on an empty bar in the arrangement): tempo, key, scale, name (edited a letter
  at a time with the d-pad), Save, Load, New project, MIDI clock out, the MIDI devices found, and
  Render to WAV and Render stems. Projects go to `projects/<name>.twill`, renders to
  `renders/<name>.wav`. Stems go to `renders/<name> stems/` as `01 Drums.wav` and so on: one 32-bit
  float WAV per track the mix plays (respecting mute and solo; MIDI out tracks have none), each with
  its own share of the chorus, delay and reverb and none of the master section (EQ, compressor,
  level, limiter), all the song's length plus 3 s. They add up to the mix before the master in
  level and sound, though not sample for sample: rendered alone, a track's notes can land on voices
  whose oscillators sit at other phases, and noise-based engines draw other random numbers. Loading
  or starting anew with unsaved changes asks for a second press.
- **MIDI:** notes from any connected keyboard play the current track. "Record from MIDI" in the
  settings panel arms recording ("Rec" in the top bar): while playing, notes are recorded into the open clip, snapped to 1/16.
  MIDI clock (24 per beat) with start and stop goes out when switched on. *Polish round:* the
  engine stamps every MIDI event (notes, note-offs, clock on its own steady grid) with its sample,
  and `MidiSender`'s thread sends each when its audio reaches the speaker (two blocks after
  rendering), mapping samples to time from each callback's anchor, smoothed. Notes played live
  through a MIDI Out track go out at once. MIDI on Windows is still to come.
- *As built (2026-11-14):* **following an external clock.** The project setting "MIDI clock" is
  Off, Send or Follow (the byte that held clock-out on/off). Incoming messages carry the time they
  arrived: CoreMIDI's callback stamps them, and on Linux a reader thread waits on the raw devices
  for that (the UI thread only polls once a frame). `ClockFollower` takes the tempo from a
  least-squares line through the last 96 pulses (four beats), starting again from the last beat when
  it disagrees by more than 2%; start and continue wait for the next pulse, which is beat 0; stop
  stops; song position (while stopped) locates. The engine takes the tempo as an override (a command,
  no snapshot) and counts the ticks it has played since play; each frame the app compares that, as
  heard (less the output latency), with the master's beats and nudges the tempo up to 3% to close
  the gap, so it stays in phase rather than only near the tempo. The top bar shows "Ext 123.4 BPM".

### The pointer (2026-11-26)

Where there is a mouse or a touch screen (the desktop and the browser), it works too, where that
makes sense; the buttons stay the way to work, and nothing on screen or in the help mentions it. The
platform passes on what the mouse and fingers did, in display pixels (`PointerEvent` in
`InputState`; handheld builds pass nothing, and don't build the code that reads them, since a
handheld's own SDL can be older). `app/Pointer` turns those into gestures: tap and double tap, drag,
long press, wheel, and two fingers' pan and pinch. A mouse and a finger make the same gestures where
they can, and a finger gets three times the slop. Whatever the mouse does has a touch way too, so a
tablet or phone build could come later on the same code: a right-click or Shift-click is a shortcut,
never the only way.

A pointer moves the same cursor and selection the buttons do, so the two mix. What a drag can't
mean anything else for happens on the press, not the release, so it answers at once (acting on the
release felt slow: a click is down for a tenth of a second or more, and a trackpad's tap-to-click
waits longer). A finger waits for its tap where a press might be the start of a scroll.

- **Top bar:** a view's name shows it; the transport starts and stops.
- **Panels:** a press selects a row; a press on the selected row does its job (A) from a mouse, a
  tap from a finger; a click on a selected value row steps it (Shift: the other way). A drag across
  a row changes its value, up and down goes through the rows, as does the wheel. A press off the
  panel, or a right-click, puts it away (B). A double click whose first click opened another panel
  doesn't act on the new one. The quit menu and notices take presses.
- **Piano roll:** a press on an empty cell adds a note (a finger: its tap), and dragging on draws
  its length; a press on a note selects it (Shift: in or out of the selection); dragging a note
  moves it (with the selection), dragging its right end changes its length; a double click or a
  right-click deletes. Shift or the right button dragged over empty cells selects an area (a
  finger: a long press, then a drag; a finger's plain drag scrolls). A key sounds while it's held (as a MIDI keyboard's
  key does, playing or not), sliding from key to key; the ruler moves the cursor (and, while playing,
  playback), and the lane strip takes a press or a drag for velocity or a setting's
  points (right-click: removes one). The wheel scrolls (Shift: across), as do two fingers; a pinch
  changes the grid. A press or drag is one undo step.
- **Arrangement:** a press on a clip selects it, on a header selects the track, on the ruler moves
  the cursor (and, while playing, playback); a press on an empty bar makes a one-bar clip (a finger:
  its tap), and dragging on makes it longer. Dragging a clip moves it along its track, a bar at a
  time, as far as there's room; dragging its right end changes its length. A double click opens a
  clip in the roll, or a header's track settings. A right-click (a finger: a long press) opens a
  clip's menu (open, length, duplicate, copy, delete), the track's settings, or on an empty bar a
  menu with New clip, Paste clip and the main menu: that menu is how a finger deletes. A finger's
  drag elsewhere scrolls, as do the wheel (Shift: along the bars) and two fingers; a pinch zooms.
  Clips don't move between tracks yet (a clip belongs to its track).
- **Mixer:** a press on a slider sets it there and a drag goes on setting it (the level upright,
  the rest across; a centred one catches at the middle); a double click or a right-click puts it
  back to its default (B); a press on M or S switches it; the wheel nudges the slider under it
  (Shift: more). The mixer doesn't scroll, so a finger acts on its press too.
- **Sound view:** the settings work as a panel's rows do (a press selects; a press on the selected
  row does its job, a click steps its value, a drag across changes it), and a press or drag on a
  setting's bar sets it there; a right-click or a double click resets it (B). The wheel over a bar
  changes it, elsewhere goes through the list. A press on the picture plays the sound (Y); on a
  kit, it selects that pad and plays it. In the file browser (and the plugin list) a press selects
  (an audio file is heard too) and a press on the selection opens or picks it (a finger: its tap);
  a press on the folder's name goes up a folder; a right-click or a long press puts it away.

## 8. Project model

```
Project
  name, tempo (20–300, automatable), time signature, groove, master settings, effects settings
  tracks[1–16]   (how many play depends on the device, §6)
    name, colour, voice count, mixer settings
    instrument: Plaits | Sampler | MIDI Out   (+ filter, drive, envelopes, modulators[4])
  clips (shared pool; a clip belongs to one track)
    length (ticks), loop on/off
    notes: sorted list of
      start, length (ticks)          pitch (0–127)      velocity (0–127)
      probability (0–100%), glide on/off
      parameter locks: a short list of (parameter id, value)   ← the M8 FX-command equivalent
    lanes: list of (parameter id, breakpoints[(tick, value, curve)])
  arrangement: per track, a list of (start tick, clip id, offset, length)
  markers, loop region
```

- **Parameter ids** are stable numbers per instrument type, so saved projects survive new parameters
  being added.
- **File format:** a chunked binary project file (RIFF-style chunks, each versioned) for fast
  loading on small devices, plus a JSON export/import for diffs, scripting and tests.
- **Limits** (to keep the audio side bounded): up to 256 clips, 16,384 notes per clip, 32 lanes per
  clip, 4 parameter locks per note. Generous for a handheld; easy to raise on desktop.

## 9. Build

- **CMake**, a toolchain file per target, a preset per platform (`brickpro`, `macos`, `linux-x64`,
  `headless`, later `web`).
- **Brick Pro / KNULLI:** AArch64, Cortex-A53, cross-compiled with **Zig** (`zig c++`, target
  `aarch64-linux-gnu.2.29`), which supplies glibc stubs and links libc++ statically. The binary needs
  only glibc and the device's own SDL2. *Since 2026-11-15* the target is glibc 2.29, PortMaster's
  floor (the binary itself asks for no more than 2.27); the KNULLI SDL2 it links against was built
  for a newer glibc, so the link skips checking that library's own references
  (`--allow-shlib-undefined`), which the device resolves. The Cortex-A53 tuning stays: the binary
  has only ARMv8.0 instructions, so any 64-bit handheld runs it, and it's about 4% faster on the
  Brick than generic ARMv8-A. A small sysroot holds that SDL2 and matching headers
  (`tools/make-knulli-sysroot.sh`). On the device SDL2 uses the `mali` video driver with the
  OpenGL ES 2 renderer, and ALSA (PipeWire) audio.
- **Packaging:** a launcher script and an app folder for KNULLI's Ports, as with
  LittleGPTracker; and a PortMaster package (*2026-11-15*): `packaging/portmaster/` holds the
  launcher (PortMaster's standard template: its controller mapping, gptokeyb2 for the close-app
  shortcut only, no bundled libraries), `port.json` (rtr, `!lowres`, `min_glibc` 2.27), the README
  and gameinfo; `tools/make-portmaster-zip.sh` adds the stripped binary as `twill.aarch64` and the
  licences from `third_party/` and writes a zip in the installed layout. Checked at PortMaster's
  test sizes with headless renders: 640x480, 720x720 (the top bar drops the track name, the master
  strip uses short EQ labels) and 1280x720 are fine; 480x320 works but is cramped, hence `!lowres`.
  *Since 2026-11-24* KNULLI has a package of its own, for people who'd rather not set PortMaster up:
  `tools/make-knulli-zip.sh` writes `TwillStudio-KNULLI.zip` (`packaging/knulli/`'s launcher and the
  `twill/` folder), unzipped into `roms/ports`. It has PortMaster's folder and program names, so
  either package updates the other and songs stay. With no gptokeyb2, the launcher sets
  `TWILL_SELECT_START_QUITS` and Twill watches for that chord itself. The launcher asks for full CPU
  speed while Twill runs (the `performance` governor, put back on exit), as the NextUI one does.
  *Since 2026-11-25* muOS has one too: `tools/make-muos-app.sh` writes `TwillStudio-muOS.muxapp`
  (`packaging/muos/`), a zip of one application folder that muOS's Archive Manager unpacks. Its
  launcher follows muOS's application runner (`SETUP_APP` sets SDL's screen rotation and buttons),
  keeps songs in `TwillStudio/` at the top of the first card, outside the application's folder, or
  goes on using PortMaster's `ports/twill/` if there are songs there. While a song plays, muOS's
  `idle_game_inhibit` and `idle_sleep_inhibit` files (with Twill's process id in them) hold off its
  dimming, muting and sleeping when nobody presses a button, but not the power button. Its sleep on
  the H700 handhelds leaves other programs running on one slow core, so Twill stops its sound while
  muOS's `quiet_wake` file says it's asleep (`TWILL_SLEEP_FILE`). As a safety net anywhere, the
  real-time audio thread is scheduled normally while it can't keep up. muOS puts its own CPU setting back after any application.
  On a GameController pad a stick click stands in for Menu (not every handheld has one).
- **Third-party code** is vendored under `third_party/` with its licences and source commit: `plaits/dsp`,
  the `stmlib` subset, Clouds' reverb, `dr_wav`, and the font (OFL).

## 10. Testing

- **Headless renders:** fixture projects render to WAV and are compared with golden files within a
  tolerance, catching timing and instrument regressions.
- **Unit tests:** scheduler timing (notes land on the right sample at every tempo and groove), the
  snapshot hand-off between threads, file round trips (including every older file version), the
  resampler.
- **UI tests:** scripted button presses on the headless platform, checking the project model and the
  rendered frames (PNG).
- **Benchmarks:** every Plaits engine, the sampler, modulators and effects, timed per block on each
  target.

## 11. Milestones

| | | Proves |
|---|---|---|
| M0 | Toolchain and a "hello" app on the Brick Pro: native-resolution window, the rasterizer and a font, a tone, buttons moving a cursor, launched from Ports | cross-compiling, packaging, drawing speed |
| M1 | Plaits in the engine, headless: every engine rendered to WAV on the Mac and benchmarked on the Brick Pro | CPU budget and voice counts; Plaits builds unmodified |
| M2 | Project model, scheduler, snapshot hand-off, file format; headless golden tests | timing and the threading model |
| M3 | Piano roll and arrangement on SDL2 (Mac for development, Brick Pro for real use), with the button grammar | that a gamepad piano roll is pleasant; iterate here |
| M4 | Instrument view, Sampler (slices, multi-sample kits), browser | both instrument families |
| M5 | Modulators, automation lanes, parameter locks, mixer and effects, MIDI in/out | M8-level depth |
| M6 | A second platform (web or another handheld) with no core changes | the portability claim |

M3 is the riskiest: the button grammar in §7 is a starting point, and it needs real time on the device.

**Status:** M0–M5 done (2026-11-11/12): arrangement, piano roll, sound, mixer; macro-oscillator
and sampler instruments with modulators, automation lanes and parameter locks; send effects; project
files; MIDI. Each section above has an "as built" note where the build differs from or settles the
plan. Next is M6.

### Song names (2026-11-14)

New projects get a made-up two-word name, an adjective-like word and a thing or place ("Velvet
Harbour", "Folded Voyage"), from two lists of our own (`app/SongNames.cpp`: 183 x 154 words, about 28,000 names, in three
moods: weather and materials, empty buildings after hours, and rainbows and old sound chips), one
no saved project already has. "New song names: Made up / Untitled" in the settings panel turns it
off (an app setting, kept in settings.txt). X in the name editor makes up another.

## 12. Decisions so far, and open questions

Decided (2026-11-11):

- **Name:** Twill Studio (decided 2026-11-14; Fluorescent was the placeholder). Where the full
  name won't fit, just **Twill**. The program is
  `twill`, its KNULLI folder `roms/ports/twill/` with the launcher "Twill Studio.sh", and projects
  are `.twill` files tagged "TWIL". Files from before, tagged "FLUO" (with the old `.fluo`
  extension), still load.
- **Track count** is set per platform (§6).
- **Polyphony:** chords per track (1–8 voices per track, §6).
- **Resolution:** always the highest the device offers (§7).
- **Parameter locks:** yes, from the start.
- **Instruments:** Plaits, Sampler and MIDI Out. No further instrument types planned for now.
- **No name for the synth family (2026-11-12):** Engine is one list (the 24 synth engines by
  descriptive names, then Sampler, then MIDI out), so the app never needs one. "Plaits" and
  "Mutable Instruments" stay out of everything user-facing; credit goes in the README.
- **Live/clip-launching mode:** after version 1. The engine should still be able to switch a track's
  clip on a bar boundary, so it can be added without restructuring.
- **Targets:** the Brick Pro and desktop (macOS, Linux, Windows) first; then other Linux handhelds,
  web and phones/tablets. Not embedded targets such as Daisy, and not a DAW plugin.
- **Hosting:** a private repository on the NAS for now, kept so that it could be open-sourced later.

Open:

1. **License** for an eventual open-source release. Plaits and stmlib are MIT, so any choice works;
   note that GPL is a problem for the iOS App Store.
