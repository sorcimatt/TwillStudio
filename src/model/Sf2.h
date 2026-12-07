// SoundFont 2 files (.sf2), read for the sampler's Multi mode (design §6, "SoundFonts"). Written
// here from the SoundFont 2.04 specification, so it is the project's own code under its licence.
//
// A SoundFont holds many presets (a General MIDI set has 128 or more) and the samples they share,
// often 100 MB or more in one file. Nothing reads it whole: its index (the "pdta" lists: preset,
// instrument and sample headers) is read once, and each sample by its own byte range when a
// preset that plays it is picked. So memory is the picked presets' samples only, and those count
// against the device's sample budget like any multisample's.
//
// Names, as the rest of the app sees them (paths relative to the data folder):
//   a preset   "soundfonts/GM.sf2#0:1"   bank 0, program 1 (a track's sampler.preset, Multi mode)
//   a sample   "soundfonts/GM.sf2#s12"   sample header 12; "#s12,13" a linked left/right pair,
//                                        kept as one stereo sample
// Samples are kept at their own rate (not resampled to 48 kHz like files are), so a loop's length
// stays exact: SampleData::source_rate then says 48000 and the zone's tune makes up the
// difference.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/Sample.h"
#include "model/Multisample.h"

namespace twill {

constexpr const char* kSoundFontsFolder = "soundfonts";

// Reads `size` bytes at `offset` of the file; false if it can't (a short read included).
using RangeReader = std::function<bool(uint64_t offset, size_t size, std::vector<uint8_t>& out)>;

struct Sf2Preset {
  std::string name;
  int bank = 0, program = 0;
  int bag = 0, bag_end = 0;  // its zones in the index's preset bags
};

// One zone's generators as read: what it sets, the rest left to the level above or the default.
struct Sf2Gens {
  int16_t value[61] = {};
  bool set[61] = {};
};

struct Sf2SampleHeader {
  std::string name;
  uint32_t start = 0, end = 0, loop_start = 0, loop_end = 0;  // in sample points, in smpl
  uint32_t rate = 0;
  int pitch = 60, correction = 0;  // original key; cents
  int link = 0, type = 1;          // type: 1 mono, 2 right, 4 left, 8 linked; 0x8000 in ROM
};

struct Sf2Instrument {
  std::string name;
  int bag = 0, bag_end = 0;
};

// The file's index: everything but the sample data.
struct Sf2Index {
  std::string name;  // the bank's own name (INAM), may be empty
  uint64_t smpl_offset = 0, smpl_bytes = 0;  // where the 16-bit sample data is
  std::vector<Sf2Preset> presets;            // in file order; presets() sorts them for lists
  std::vector<Sf2Gens> preset_zones, instrument_zones;
  std::vector<Sf2Instrument> instruments;
  std::vector<Sf2SampleHeader> samples;
  const Sf2Preset* find(int bank, int program) const;
};

bool is_sf2_file(const std::string& name);

// "soundfonts/GM.sf2#0:1" -> file, bank, program. False if it isn't one.
bool parse_sf2_preset_ref(const std::string& ref, std::string& file, int& bank, int& program);
std::string sf2_preset_ref(const std::string& file, int bank, int program);
// "soundfonts/GM.sf2#s12,13" -> file, left (or mono) and right (-1 for mono).
bool parse_sf2_sample_ref(const std::string& ref, std::string& file, int& left, int& right);
// Any SoundFont name of the two kinds.
bool is_sf2_ref(const std::string& ref);

// A preset as the app shows it: "GM: Grand Piano" (the file's name, then the preset's); the bank's
// file name alone for a preset it can't find in `index` (null: just the file's name and numbers).
std::string sf2_display_name(const std::string& ref, const Sf2Index* index = nullptr);

// Reads the index. The file is at most `max_index_bytes` of index (a sanity bound: real ones are
// well under 1 MB). False, with why in `error` for a person to read.
bool read_sf2_index(const RangeReader& read, Sf2Index& out, std::string& error);

// The preset's zones as a multisample, with sample names as above (`file` is the .sf2's path).
// False, with why, if the preset isn't there or plays nothing.
bool sf2_preset_multisample(const Sf2Index& index, const std::string& file, int bank, int program,
                            Multisample& out, std::string& error);

// What the zones' samples will take in memory, in bytes (decoded: 16-bit, at their own rate).
size_t sf2_preset_bytes(const Sf2Index& index, const Multisample& m);

// Reads a sample ("#s12" or "#s12,13" of `ref`) from the file. Null, with why, if it can't.
std::shared_ptr<const SampleData> read_sf2_sample(const Sf2Index& index, const RangeReader& read,
                                                  const std::string& ref, std::string& error);

// Builds a small SoundFont in memory (for tests and the benchmark): each preset one instrument,
// each instrument one zone per sample given. Samples are mono 16-bit; `loop` frames are
// [loop_start, loop_end) in the sample, or none when loop_end <= loop_start.
struct Sf2BuildSample {
  std::string name;
  std::vector<int16_t> pcm;
  int rate = 44100, root = 60;
  int loop_start = 0, loop_end = 0;
  int link = -1;  // a stereo pair: the partner's index, and `right` says which this one is
  bool right = false;
};
struct Sf2BuildZone {
  int sample = 0;
  int lo_key = 0, hi_key = 127;
  int pan = 0;                  // -500..500
  int attenuation = 0;          // centibels
  int release_tc = -12000;      // timecents
  bool loop = false;
  int filter_fc = 13500;        // absolute cents; under 13500: a filter (which isn't played)
};
struct Sf2BuildPreset {
  std::string name;
  int bank = 0, program = 0;
  std::vector<Sf2BuildZone> zones;
};
std::vector<uint8_t> build_sf2(const std::vector<Sf2BuildSample>& samples, const std::vector<Sf2BuildPreset>& presets,
                               const std::string& bank_name = "Test");

}  // namespace twill
