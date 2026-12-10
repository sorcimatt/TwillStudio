// What a MIDI controller's knobs, faders and buttons do in the app (this fork, 2026-12-09): each
// learned control (a CC, or a note for a button that sends one) and what it moves or does. Kept
// in the data folder as midimap.txt, a file of its own beside the projects: it belongs to the
// controller, not to a song, so the same knobs work in every song, and the official app's files
// are untouched. Syncthing carries it between a PC and a handheld like the songs.
//
// What a control can do:
//   a setting of the current track    "current 41"   the cutoff of whichever track is selected
//   a sound slot of the current track "sound 1"      the first of four main settings for its kind
//                                                    of sound (sound_slot_params())
//   a setting of one track            "track 3 100"  track 3's level, whatever is selected
//   a setting of the whole mix        "master 304"   the reverb size
//   an action                         "play", "stop", "record", "loop", "rewind", "forward",
//                                     "previous track", "next track"
//   nothing (a knob's twin, a bank   "ignore"
//   button)
//
// The file, one control a line ('#' starts a comment):
//   cc 21 ch 1 = sound 1
//   cc 1 = current 41              no channel: any channel
//   note 36 ch 10 = stop
//
// Knobs and faders take over a setting only once they reach its value (pickup), so moving one
// never makes the sound jump: see Pickup.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "model/Project.h"
#include "platform/Midi.h"

namespace twill {

constexpr const char* kMidiMapFile = "midimap.txt";

// Ignore: a control taken and dropped so it does nothing: a knob's twin, the same knob sent again on
// another of the keyboard's ports with another number (the Oxygen Pro; "all notes off" among them),
// or a keyboard's bank button, which switches what its knobs and faders send.
enum class MidiAction : uint8_t { None, Play, Stop, Record, Loop, Rewind, Forward, PrevTrack, NextTrack, Ignore };
const char* midi_action_name(MidiAction a);  // "play", "previous track"; as the file has them
std::string midi_action_label(MidiAction a);  // "Play", "Previous track"; as the app shows them

struct MidiSource {
  enum Kind : uint8_t { Cc, Note } kind = Cc;
  int channel = -1;  // 0-15; -1: any
  int number = 0;    // the controller or the note, 0-127
  bool operator==(const MidiSource& o) const { return kind == o.kind && channel == o.channel && number == o.number; }
  bool matches(const MidiMessage& m) const;  // a CC, note on or note off from this control
  std::string label() const;                 // "CC 21 ch 1", "Note C1 ch 10", "CC 1"
};

struct MidiTarget {
  enum Kind : uint8_t { None, Current, Slot, Track, Master, Action } kind = None;
  ParamId param = kParamNone;  // Current, Track, Master
  int track = 0;               // Track: 0-based
  int slot = 0;                // Slot: 0-based
  MidiAction action = MidiAction::None;
  bool operator==(const MidiTarget& o) const {
    return kind == o.kind && param == o.param && track == o.track && slot == o.slot && action == o.action;
  }
  bool is_value() const { return kind == Current || kind == Slot || kind == Track || kind == Master; }
};

struct MidiMapping {
  MidiSource source;
  MidiTarget target;
};

// A sound's four main settings, for a controller's knobs (the "sound N" targets): the macro
// oscillator's Harmonics (a DX7 bank's patch), Timbre, Morph and the cutoff; a sample's start,
// cutoff, resonance and release; a kit's cutoff, resonance, drive and release; a multisample's
// (a SoundFont's) attack, cutoff, resonance and release. None for MIDI Out and plugin tracks.
std::vector<ParamId> sound_slot_params(const Track& t);
constexpr int kSoundSlots = 4;
// Whether a track has the setting: its mixer and the mix always; the filter, drive and envelope
// on a synth or a sampler; the macro oscillator's or the sampler's own settings on that sound.
bool param_applies(const Track& t, ParamId id);

class MidiMap {
 public:
  std::vector<MidiMapping> list;

  // From midimap.txt's text: lines that don't read are skipped (and counted in `bad`).
  static MidiMap parse(const std::string& text, int* bad = nullptr);
  std::string text() const;  // for midimap.txt, with a header saying what it is
  // The mapping a message comes from; null if none. Pitch bend and anything but CCs and notes: none.
  const MidiMapping* find(const MidiMessage& m) const;
  int index_of(const MidiMessage& m) const;  // -1 if none
  // Adds a mapping, dropping any other from the same control or to the same target (one knob does
  // one thing, and one thing has one knob); any number of controls can be ignored.
  void set(const MidiMapping& m);
  // Adds a mapping, dropping only another from the same control: a second knob for the same thing
  // (the same knob in a keyboard's second bank sends another number). The file reads this way.
  void add(const MidiMapping& m);
  bool forget(const MidiTarget& t);  // every control it had; false if none
  const MidiMapping* for_target(const MidiTarget& t) const;
  bool operator==(const MidiMap& o) const;
  // The map a controller starts with: the mod wheel (CC 1, any channel) on the current track's
  // cutoff.
  static MidiMap defaults();
};

// Pickup: a knob or fader takes over a setting once it reaches the setting's value, or passes it,
// so the sound never jumps to wherever the knob happens to be. Values are 0-1 (the setting's range).
// Taken over, it keeps hold until the setting is changed some other way (by hand, an undo, another
// track selected): then it waits to reach it again.
struct Pickup {
  int last_in = -1;      // the control's last value, 0-127; -1: none yet
  bool held = false;     // it has the setting now
  float written = -1;    // the setting's value (0-1) as it last set it
  int track = -1;        // the track it was on (current-track targets)
  // A button: pressed now, and since when (some send 127 when let go too: that isn't a press).
  bool down = false;
  int64_t down_us = 0;
  // A value from the control. True if it sets the setting now; `current` is the setting's value.
  // `tolerance`: how near counts as reaching it (an integer setting's half step, at least).
  bool take(int value, float current, int on_track, float tolerance);
};

}  // namespace twill
