// The sound picker's lists: a track's sound chosen by kind rather than by engine number, as a tree
// of lists. At the top: DX7 sounds by kind (the banks in banks/Categories, "Bass 1.syx",
// "Bass 2.syx"... together, a kind with several banks a list of them), DX7 banks (Twill's own three,
// then every bank in the banks folder by folder, each opening into its 32 sounds by name), the other
// synth engines, the sampler, SoundFonts (one list a file; a big one by instrument family) and MIDI
// out. A DX7 bank is read only when it's opened (or the track's sound is found in it).
#pragma once
#include <string>
#include <vector>

#include "model/Project.h"

namespace twill {

class App;

struct PickerItem {
  // SoundFont: a preset of a .sf2 (`bank` its name, "soundfonts/GM.sf2#0:1"). SoundFontNote: a
  // list that only says something (`where`): no SoundFonts yet, or a file that can't be read.
  enum class Kind { Dx7, Engine, Sampler, MidiOut, BankFiles, SoundFont, SoundFontNote };
  Kind kind = Kind::Engine;
  std::string label;  // as listed: "SOLID BASS", "Wavetable"
  std::string where;  // shown beside it, dimmer: "#1"
  int engine = 0;     // Dx7 (2-4) and Engine
  std::string bank;   // Dx7: the bank file (relative to the data folder), empty for a built-in one;
                      // SoundFont: the preset
  int patch = 0;      // Dx7: 0-31
  SamplerMode mode = SamplerMode::Single;  // Sampler: which of the four sampler engines
};

// A list: of more lists (`groups`), of sounds (`items`), or neither: one choice (`action`).
struct PickerGroup {
  std::string label;  // "DX7 sounds by kind", "Bass", "Synth & Lead 03"
  std::string right;  // shown beside it, dimmer: "12 banks", "32 sounds"
  std::string about;  // what's in it, in a sentence (the picker's side panel; may be empty)
  std::vector<PickerGroup> groups;
  std::vector<PickerItem> items;
  PickerItem action;  // MIDI out, BankFiles (opens the bank browser), SoundFontNote
  // A DX7 bank, read when opened (read_picker_bank): its file ("" for a built-in one) and the
  // engine that plays it (2-4: a built-in bank's own; 2 for a file).
  std::string fm_bank;
  int fm_engine = -1;  // -1: not a bank
  bool read = false;
  bool is_bank() const { return fm_engine >= 0; }
  // Opens into sounds (a bank, read or not, or a list of sounds), not more lists or a choice.
  bool has_sounds() const { return is_bank() || !items.empty(); }
};

// The top lists, in order: DX7 sounds by kind, DX7 banks, Synth engines, Sampler, SoundFonts, MIDI
// out and "DX7: a bank file..." (the bank browser). Silent "(empty)" voices are left out.
std::vector<PickerGroup> sound_picker_groups(App& app);

// Reads a DX7 bank's list if it hasn't been: its sounds by name, "#1".."#32". False if it can't be
// read (it then has no sounds).
bool read_picker_bank(App& app, PickerGroup& g);

// Sets a track's sound to `item` (Dx7, Engine, Sampler, SoundFont or MidiOut), leaving the rest as
// it was. A SoundFont's envelope and samples are the app's to add (App::sf2_preset, load_multisample).
void apply_picker_item(Track& t, const PickerItem& item);

// Where a track's current sound is in `groups`: the path of list indices down to the list it's in,
// and its index there (path empty and item -1 if it's in none; MIDI out: the path to its choice, item
// -1). The first place wins (a category bank's sound is found under DX7 sounds by kind). Reads the
// one bank it's in.
void find_in_picker(App& app, std::vector<PickerGroup>& groups, const Track& t, std::vector<int>& path, int& item);

// Is `item` the track's sound?
bool picker_item_plays(const Track& t, const PickerItem& item);

// The list at `path` (nullptr if there's none).
PickerGroup* picker_group_at(std::vector<PickerGroup>& groups, const std::vector<int>& path);

}  // namespace twill
