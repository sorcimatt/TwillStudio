#include "model/Sf2.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

namespace twill {

namespace {

// Generators (SoundFont 2.04, §8.1.2), those read here.
enum Gen {
  kStartOffset = 0, kEndOffset = 1, kLoopStartOffset = 2, kLoopEndOffset = 3, kStartCoarse = 4,
  kModLfoToPitch = 5, kVibLfoToPitch = 6, kModEnvToPitch = 7, kFilterFc = 8, kModLfoToFilter = 10,
  kModEnvToFilter = 11, kEndCoarse = 12, kModLfoToVolume = 13, kPan = 17, kAttackVol = 34, kHoldVol = 35,
  kDecayVol = 36, kSustainVol = 37, kReleaseVol = 38, kInstrument = 41, kKeyRange = 43, kVelRange = 44,
  kLoopStartCoarse = 45, kAttenuation = 48, kLoopEndCoarse = 50, kCoarseTune = 51, kFineTune = 52,
  kSampleId = 53, kSampleModes = 54, kScaleTuning = 56, kExclusiveClass = 57, kRootKey = 58,
  kGenCount = 61,
};

constexpr uint64_t kMaxIndexBytes = uint64_t(32) << 20;  // real ones are well under 1 MB
constexpr uint32_t kMaxSampleFrames = 48000u * 60 * 30;  // as decode_sample's limit

uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

std::string fixed_name(const uint8_t* p, size_t n) {
  std::string s;
  for (size_t i = 0; i < n && p[i]; ++i) s += char(p[i] >= 32 && p[i] < 127 ? p[i] : '?');
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

std::string lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string file_stem(const std::string& path) {
  std::string name = path.substr(path.find_last_of('/') + 1);
  const size_t dot = name.find_last_of('.');
  return dot == std::string::npos ? name : name.substr(0, dot);
}

// Where ".sf2#" is in `ref` (any case), or npos.
size_t sf2_mark(const std::string& ref) {
  const size_t hash = ref.find('#');
  if (hash == std::string::npos || hash < 4) return std::string::npos;
  return lower(ref.substr(hash - 4, 4)) == ".sf2" ? hash : std::string::npos;
}

bool read_int(const std::string& s, size_t& i, int& out) {
  if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i]))) return false;
  long v = 0;
  while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i])) && v < 100000) v = v * 10 + (s[i++] - '0');
  out = int(v);
  return true;
}

// A zone's generators over its level's global zone's.
Sf2Gens over(const Sf2Gens* global, const Sf2Gens& zone) {
  Sf2Gens g = global ? *global : Sf2Gens();
  for (int i = 0; i < kGenCount; ++i)
    if (zone.set[i]) g.set[i] = true, g.value[i] = zone.value[i];
  return g;
}

int range_lo(const Sf2Gens& g, int gen) { return g.set[gen] ? uint16_t(g.value[gen]) & 0xff : 0; }
int range_hi(const Sf2Gens& g, int gen) { return g.set[gen] ? (uint16_t(g.value[gen]) >> 8) & 0xff : 127; }

float timecents_s(int tc) { return tc <= -12000 ? 0.0f : float(std::pow(2.0, std::min(tc, 8000) / 1200.0)); }

}  // namespace

const Sf2Preset* Sf2Index::find(int bank, int program) const {
  for (const Sf2Preset& p : presets)
    if (p.bank == bank && p.program == program) return &p;
  return nullptr;
}

bool is_sf2_file(const std::string& name) {
  return name.size() > 4 && lower(name.substr(name.size() - 4)) == ".sf2";
}

bool parse_sf2_preset_ref(const std::string& ref, std::string& file, int& bank, int& program) {
  const size_t hash = sf2_mark(ref);
  if (hash == std::string::npos) return false;
  size_t i = hash + 1;
  int b = 0, p = 0;
  if (!read_int(ref, i, b) || i >= ref.size() || ref[i] != ':') return false;
  ++i;
  if (!read_int(ref, i, p) || i != ref.size()) return false;
  file = ref.substr(0, hash);
  bank = b;
  program = p;
  return true;
}

std::string sf2_preset_ref(const std::string& file, int bank, int program) {
  return file + "#" + std::to_string(bank) + ":" + std::to_string(program);
}

bool parse_sf2_sample_ref(const std::string& ref, std::string& file, int& left, int& right) {
  const size_t hash = sf2_mark(ref);
  if (hash == std::string::npos || hash + 1 >= ref.size() || ref[hash + 1] != 's') return false;
  size_t i = hash + 2;
  int l = 0, r = -1;
  if (!read_int(ref, i, l)) return false;
  if (i < ref.size() && ref[i] == ',') {
    ++i;
    if (!read_int(ref, i, r)) return false;
  }
  if (i != ref.size()) return false;
  file = ref.substr(0, hash);
  left = l;
  right = r;
  return true;
}

bool is_sf2_ref(const std::string& ref) { return sf2_mark(ref) != std::string::npos; }

std::string sf2_display_name(const std::string& ref, const Sf2Index* index) {
  std::string file;
  int bank = 0, program = 0;
  if (!parse_sf2_preset_ref(ref, file, bank, program)) return file_stem(ref);
  const Sf2Preset* p = index ? index->find(bank, program) : nullptr;
  if (p && !p->name.empty()) return file_stem(file) + ": " + p->name;
  return file_stem(file) + " " + std::to_string(bank) + ":" + std::to_string(program + 1);
}

bool read_sf2_index(const RangeReader& read, Sf2Index& out, std::string& error) {
  out = Sf2Index();
  std::vector<uint8_t> b;
  if (!read(0, 12, b) || std::memcmp(b.data(), "RIFF", 4) != 0 || std::memcmp(b.data() + 8, "sfbk", 4) != 0) {
    error = "not a SoundFont (.sf2) file";
    return false;
  }
  const uint64_t riff_end = 8 + uint64_t(le32(b.data() + 4));
  int major = 2;
  bool have_pdta = false;
  std::vector<uint8_t> pdta;
  // The top-level lists: INFO (version, name), sdta (the samples), pdta (the index).
  for (uint64_t pos = 12; pos + 12 <= riff_end;) {
    if (!read(pos, 12, b)) break;  // cut short: what's there may still do
    const uint64_t len = le32(b.data() + 4);
    if (std::memcmp(b.data(), "LIST", 4) == 0 && len >= 4) {
      const uint64_t body = pos + 12, body_end = pos + 8 + len;
      if (std::memcmp(b.data() + 8, "pdta", 4) == 0) {
        if (len - 4 > kMaxIndexBytes) {
          error = "its index is too big to be a real SoundFont";
          return false;
        }
        if (!read(body, size_t(len - 4), pdta)) {
          error = "the file is cut short (its index is missing)";
          return false;
        }
        have_pdta = true;
      } else {
        const bool info = std::memcmp(b.data() + 8, "INFO", 4) == 0, sdta = std::memcmp(b.data() + 8, "sdta", 4) == 0;
        for (uint64_t sub = body; (info || sdta) && sub + 8 <= body_end;) {
          std::vector<uint8_t> h;
          if (!read(sub, 8, h)) break;
          const uint64_t sl = le32(h.data() + 4);
          if (info && std::memcmp(h.data(), "ifil", 4) == 0 && sl >= 4) {
            std::vector<uint8_t> v;
            if (read(sub + 8, 4, v)) major = le16(v.data());
          } else if (info && std::memcmp(h.data(), "INAM", 4) == 0 && sl > 0 && sl <= 256) {
            std::vector<uint8_t> v;
            if (read(sub + 8, size_t(sl), v)) out.name = fixed_name(v.data(), v.size());
          } else if (sdta && std::memcmp(h.data(), "smpl", 4) == 0) {
            out.smpl_offset = sub + 8;
            out.smpl_bytes = sl;
          }
          sub += 8 + sl + (sl & 1);
        }
      }
    }
    pos += 8 + len + (len & 1);
  }
  if (major >= 3) {
    error = "an SF3 (compressed) SoundFont: this app plays .sf2 only";
    return false;
  }
  if (!have_pdta) {
    error = "the file is cut short or damaged (no preset list in it)";
    return false;
  }

  // The index's nine lists, each a run of fixed-size records ending with a terminal one.
  struct List {
    const uint8_t* p = nullptr;
    size_t n = 0;  // records, the terminal one included
  };
  std::map<std::string, List> lists;
  const struct {
    const char* id;
    size_t size;
  } kinds[] = {{"phdr", 38}, {"pbag", 4}, {"pmod", 10}, {"pgen", 4}, {"inst", 22},
               {"ibag", 4},  {"imod", 10}, {"igen", 4}, {"shdr", 46}};
  for (size_t pos = 0; pos + 8 <= pdta.size();) {
    const uint32_t len = le32(pdta.data() + pos + 4);
    if (len > pdta.size() - pos - 8) break;
    for (const auto& k : kinds)
      if (std::memcmp(pdta.data() + pos, k.id, 4) == 0) lists[k.id] = List{pdta.data() + pos + 8, len / k.size};
    pos += 8 + len + (len & 1);
  }
  // Each list ends with a terminal record; the header lists need one real record before it.
  for (const char* id : {"phdr", "pbag", "pgen", "inst", "ibag", "igen", "shdr"}) {
    const bool headers = std::strcmp(id, "phdr") == 0 || std::strcmp(id, "inst") == 0 || std::strcmp(id, "shdr") == 0;
    if (lists[id].n < (headers ? 2u : 1u)) {
      error = std::string("the file is damaged (its ") + id + " list is missing)";
      return false;
    }
  }
  const List &phdr = lists["phdr"], &pbag = lists["pbag"], &pgen = lists["pgen"], &inst = lists["inst"],
             &ibag = lists["ibag"], &igen = lists["igen"], &shdr = lists["shdr"];
  auto damaged = [&] {
    error = "the file is damaged (its index doesn't add up)";
    return false;
  };
  // Zones: bag i's generators run from its index to the next bag's.
  auto zones = [&](const List& bags, const List& gens, std::vector<Sf2Gens>& to) {
    for (size_t i = 0; i + 1 < bags.n; ++i) {
      const size_t g0 = le16(bags.p + i * 4), g1 = le16(bags.p + (i + 1) * 4);
      if (g0 > g1 || g1 > gens.n) return false;
      Sf2Gens z;
      for (size_t g = g0; g < g1; ++g) {
        const int oper = le16(gens.p + g * 4);
        if (oper < 0 || oper >= kGenCount) continue;
        z.set[oper] = true;
        z.value[oper] = int16_t(le16(gens.p + g * 4 + 2));
      }
      to.push_back(z);
    }
    return true;
  };
  if (!zones(pbag, pgen, out.preset_zones) || !zones(ibag, igen, out.instrument_zones)) return damaged();
  for (size_t i = 0; i + 1 < phdr.n; ++i) {
    const uint8_t* r = phdr.p + i * 38;
    Sf2Preset p;
    p.name = fixed_name(r, 20);
    p.program = le16(r + 20);
    p.bank = le16(r + 22);
    p.bag = le16(r + 24);
    p.bag_end = le16(r + 38 + 24);
    if (p.bag > p.bag_end || size_t(p.bag_end) > out.preset_zones.size()) return damaged();
    out.presets.push_back(p);
  }
  for (size_t i = 0; i + 1 < inst.n; ++i) {
    const uint8_t* r = inst.p + i * 22;
    Sf2Instrument in;
    in.name = fixed_name(r, 20);
    in.bag = le16(r + 20);
    in.bag_end = le16(r + 22 + 20);
    if (in.bag > in.bag_end || size_t(in.bag_end) > out.instrument_zones.size()) return damaged();
    out.instruments.push_back(in);
  }
  for (size_t i = 0; i + 1 < shdr.n; ++i) {
    const uint8_t* r = shdr.p + i * 46;
    Sf2SampleHeader s;
    s.name = fixed_name(r, 20);
    s.start = le32(r + 20);
    s.end = le32(r + 24);
    s.loop_start = le32(r + 28);
    s.loop_end = le32(r + 32);
    s.rate = le32(r + 36);
    s.pitch = r[40];
    s.correction = int8_t(r[41]);
    s.link = le16(r + 42);
    s.type = le16(r + 44);
    out.samples.push_back(s);
  }
  if (out.presets.empty()) {
    error = "it has no presets";
    return false;
  }
  return true;
}

bool sf2_preset_multisample(const Sf2Index& index, const std::string& file, int bank, int program, Multisample& out,
                            std::string& error) {
  out = Multisample();
  const Sf2Preset* p = index.find(bank, program);
  if (!p) {
    error = "There's no preset " + std::to_string(bank) + ":" + std::to_string(program + 1) + " in " +
            file.substr(file.find_last_of('/') + 1);
    return false;
  }
  out.name = p->name;
  const bool drums = bank == 128;
  std::vector<int> header_of;  // each zone's sample header
  std::vector<Envelope> envelopes;
  bool filter = false, modulation = false, exclusive = false, rom = false;
  const Sf2Gens* pglobal = nullptr;
  for (int pz = p->bag; pz < p->bag_end; ++pz) {
    const Sf2Gens& pzone = index.preset_zones[size_t(pz)];
    if (!pzone.set[kInstrument]) {
      if (pz == p->bag) pglobal = &pzone;
      continue;
    }
    const Sf2Gens pg = over(pglobal, pzone);
    const size_t ii = uint16_t(pg.value[kInstrument]);
    if (ii >= index.instruments.size()) continue;
    const Sf2Instrument& in = index.instruments[ii];
    auto add = [&pg](int gen) { return pg.set[gen] ? int(pg.value[gen]) : 0; };  // the preset's, added
    const Sf2Gens* iglobal = nullptr;
    for (int iz = in.bag; iz < in.bag_end; ++iz) {
      const Sf2Gens& izone = index.instrument_zones[size_t(iz)];
      if (!izone.set[kSampleId]) {
        if (iz == in.bag) iglobal = &izone;
        continue;
      }
      const Sf2Gens ig = over(iglobal, izone);
      auto val = [&ig](int gen, int def) { return ig.set[gen] ? int(ig.value[gen]) : def; };
      const size_t si = uint16_t(ig.value[kSampleId]);
      if (si >= index.samples.size()) continue;
      const Sf2SampleHeader& h = index.samples[si];
      if (h.type & 0x8000) {
        rom = true;
        continue;
      }
      if (h.end <= h.start + 1) continue;
      Zone z;
      z.lo_key = std::max(range_lo(ig, kKeyRange), range_lo(pg, kKeyRange));
      z.hi_key = std::min(range_hi(ig, kKeyRange), range_hi(pg, kKeyRange));
      z.lo_vel = std::max(range_lo(ig, kVelRange), range_lo(pg, kVelRange));
      z.hi_vel = std::min(range_hi(ig, kVelRange), range_hi(pg, kVelRange));
      if (z.lo_key > z.hi_key || z.lo_vel > z.hi_vel) continue;
      z.sample = file + "#s" + std::to_string(si);
      const int root = val(kRootKey, -1);
      z.root = root >= 0 && root <= 127 ? root : h.pitch <= 127 ? h.pitch : 60;
      // Kept at the file's rate, played as if 48 kHz: the tune makes up the difference.
      const double rate_shift = h.rate > 0 ? 12.0 * std::log2(double(h.rate) / 48000.0) : 0.0;
      z.tune = float(val(kCoarseTune, 0) + add(kCoarseTune) + (val(kFineTune, 0) + add(kFineTune) + h.correction) / 100.0 +
                     rate_shift);
      z.tune_after_keytrack = true;  // SoundFont's way: scale tuning only scales the keys
      z.keytrack = float(std::max(0, val(kScaleTuning, 100) + add(kScaleTuning))) / 100.0f;
      // Attenuation in centibels, scaled by 0.4 as the EMU hardware it was made for did (and as
      // FluidSynth does); without it, General MIDI sets sound far too quiet.
      const int cb = std::max(0, std::min(1440, val(kAttenuation, 0) + add(kAttenuation)));
      z.gain = float(std::pow(10.0, -cb / 500.0));
      z.pan = float(std::max(-500, std::min(500, val(kPan, 0) + add(kPan)))) / 500.0f;
      // Where it plays, in the sample's own frames from its start.
      const int64_t len = int64_t(h.end) - h.start;
      const int64_t s = int64_t(val(kStartOffset, 0)) + 32768 * int64_t(val(kStartCoarse, 0));
      const int64_t e = len + val(kEndOffset, 0) + 32768 * int64_t(val(kEndCoarse, 0));
      const int64_t ls = int64_t(h.loop_start) - h.start + val(kLoopStartOffset, 0) + 32768 * int64_t(val(kLoopStartCoarse, 0));
      const int64_t le = int64_t(h.loop_end) - h.start + val(kLoopEndOffset, 0) + 32768 * int64_t(val(kLoopEndCoarse, 0));
      z.start = int(std::max<int64_t>(0, std::min<int64_t>(len - 2, s)));
      z.end = e >= len || e <= z.start + 1 ? -1 : int(e);
      const int modes = val(kSampleModes, 0) & 3;
      if ((modes == 1 || modes == 3) && ls >= 0 && le > ls + 1 && le <= len) {
        z.loop = true;
        z.loop_start = int(ls);
        z.loop_end = int(le) - 1;  // a zone's loop end is its last frame; SoundFont's is one past
      }
      // A drum kit's hits ring out whatever the note's length, as on a GM module.
      z.one_shot = drums && !z.loop;
      out.zones.push_back(z);
      header_of.push_back(int(si));
      Envelope env;
      env.attack = timecents_s(val(kAttackVol, -12000) + add(kAttackVol));
      // SoundFont's decay and release times are for a fall of 100 dB; the track's envelope falls
      // 40 dB in its times (VoiceDsp.h): the same slope is 0.4 of the time.
      env.decay = 0.4f * timecents_s(val(kDecayVol, -12000) + add(kDecayVol));
      const int sus = std::max(0, val(kSustainVol, 0) + add(kSustainVol));
      env.sustain = sus >= 1000 ? 0.0f : float(std::pow(10.0, -sus / 200.0));
      env.release = 0.4f * timecents_s(val(kReleaseVol, -12000) + add(kReleaseVol));
      envelopes.push_back(env);
      filter |= val(kFilterFc, 13500) + add(kFilterFc) < 13500;
      for (int g : {kModLfoToPitch, kVibLfoToPitch, kModEnvToPitch, kModLfoToFilter, kModEnvToFilter, kModLfoToVolume})
        modulation |= val(g, 0) + add(g) != 0;
      exclusive |= val(kExclusiveClass, 0) != 0;
    }
  }
  // Left and right over the same keys: one stereo zone, so a note is one voice. Either a linked
  // pair, or (as some fonts do it) two mono samples alike in all but their pan, one hard left and
  // one hard right: a sampler's balance plays them exactly as the stereo sample does.
  std::vector<bool> gone(out.zones.size(), false);
  for (size_t i = 0; i < out.zones.size(); ++i) {
    if (gone[i]) continue;
    const Sf2SampleHeader& h = index.samples[size_t(header_of[i])];
    const bool linked = (h.type & 6) && h.link < int(index.samples.size());
    const bool hard = std::fabs(out.zones[i].pan) >= 0.99f && h.type == 1;
    if (!linked && !hard) continue;
    for (size_t j = i + 1; j < out.zones.size(); ++j) {
      if (gone[j]) continue;
      const Zone &a = out.zones[i], &b = out.zones[j];
      const Sf2SampleHeader& hb = index.samples[size_t(header_of[j])];
      const bool pair = linked ? header_of[j] == h.link
                               : hb.type == 1 && a.pan * b.pan < 0 && std::fabs(b.pan) >= 0.99f && a.root == b.root &&
                                     std::fabs(a.tune - b.tune) < 1e-4f && a.gain == b.gain && a.start == b.start &&
                                     a.end == b.end && a.loop_start == b.loop_start && a.loop_end == b.loop_end &&
                                     a.keytrack == b.keytrack && a.one_shot == b.one_shot && header_of[i] != header_of[j];
      if (!pair) continue;
      if (a.lo_key != b.lo_key || a.hi_key != b.hi_key || a.lo_vel != b.lo_vel || a.hi_vel != b.hi_vel) continue;
      if (hb.end - hb.start != h.end - h.start || a.loop != b.loop) continue;
      const bool i_left = linked ? (h.type & 4) != 0 : a.pan < 0;
      Zone merged = i_left ? a : b;
      merged.sample = file + "#s" + std::to_string(i_left ? header_of[i] : header_of[j]) + "," +
                      std::to_string(i_left ? header_of[j] : header_of[i]);
      merged.pan = (a.pan + b.pan) / 2;
      merged.gain = std::max(a.gain, b.gain);
      out.zones[i] = merged;
      gone[j] = true;
      break;
    }
  }
  {
    std::vector<Zone> kept;
    std::vector<Envelope> envs;
    for (size_t i = 0; i < out.zones.size(); ++i)
      if (!gone[i]) kept.push_back(out.zones[i]), envs.push_back(envelopes[i]);
    out.zones.swap(kept);
    envelopes.swap(envs);
  }
  if (out.zones.empty()) {
    error = rom ? "This preset plays samples from a sound card's memory, which aren't in the file"
                : "This preset has nothing in it to play";
    return false;
  }
  // The track has one amp envelope: the zone's at middle C (or the first). A drum kit's hits
  // ring as recorded, so it only takes their release.
  size_t pick = 0;
  for (size_t i = 0; i < out.zones.size(); ++i)
    if (out.zones[i].lo_key <= 60 && out.zones[i].hi_key >= 60 && out.zones[i].lo_vel <= 100 && out.zones[i].hi_vel >= 100) {
      pick = i;
      break;
    }
  out.has_envelope = true;
  out.envelope = envelopes[pick];
  if (drums) out.envelope = Envelope{0, 0, 1, envelopes[pick].release};
  for (const Envelope& e : envelopes)
    if (!(e == envelopes[pick])) out.mixed_envelopes = true;
  if (filter) out.unused.push_back("its filter");
  if (modulation) out.unused.push_back("vibrato and modulation");
  if (exclusive) out.unused.push_back("one drum cutting off another (open and closed hi-hat)");
  return true;
}

size_t sf2_preset_bytes(const Sf2Index& index, const Multisample& m) {
  std::vector<std::string> seen;
  size_t bytes = 0;
  for (const Zone& z : m.zones) {
    if (std::find(seen.begin(), seen.end(), z.sample) != seen.end()) continue;
    seen.push_back(z.sample);
    std::string file;
    int l = 0, r = -1;
    if (!parse_sf2_sample_ref(z.sample, file, l, r) || l >= int(index.samples.size())) continue;
    const Sf2SampleHeader& h = index.samples[size_t(l)];
    bytes += size_t(h.end > h.start ? h.end - h.start : 0) * (r >= 0 ? 2 : 1) * sizeof(int16_t);
  }
  return bytes;
}

std::shared_ptr<const SampleData> read_sf2_sample(const Sf2Index& index, const RangeReader& read, const std::string& ref,
                                                  std::string& error) {
  std::string file;
  int l = 0, r = -1;
  if (!parse_sf2_sample_ref(ref, file, l, r) || l >= int(index.samples.size()) || r >= int(index.samples.size())) {
    error = "not a sample of this SoundFont";
    return nullptr;
  }
  const Sf2SampleHeader& hl = index.samples[size_t(l)];
  uint32_t frames = hl.end > hl.start ? hl.end - hl.start : 0;
  if (r >= 0) {
    const Sf2SampleHeader& hr = index.samples[size_t(r)];
    frames = std::min(frames, hr.end > hr.start ? hr.end - hr.start : 0);
  }
  for (int i : {l, r}) {
    if (i < 0) continue;
    const Sf2SampleHeader& h = index.samples[size_t(i)];
    if (h.type & 0x8000) {
      error = "a sample in a sound card's memory, not in the file";
      return nullptr;
    }
    if (h.type & 0x10) {
      error = "a compressed (SF3) sample: this app plays .sf2 only";
      return nullptr;
    }
    if (uint64_t(h.start) + frames > index.smpl_bytes / 2) {
      error = "the file is cut short (a sample is past its end)";
      return nullptr;
    }
  }
  if (frames < 2 || frames > kMaxSampleFrames) {
    error = frames < 2 ? "an empty sample" : "a sample too long to play";
    return nullptr;
  }
  const int channels = r >= 0 ? 2 : 1;
  auto s = std::make_shared<SampleData>();
  s->name = hl.name;
  s->frames = int(frames);
  s->source_rate = 48000;  // kept at its own rate: the zone's tune plays it at its pitch
  s->source_channels = channels;
  s->channels = channels;
  s->pcm.resize(size_t(frames) * size_t(channels));
  std::vector<uint8_t> b;
  for (int ch = 0; ch < channels; ++ch) {
    const Sf2SampleHeader& h = index.samples[size_t(ch == 0 ? l : r)];
    if (!read(index.smpl_offset + uint64_t(h.start) * 2, size_t(frames) * 2, b)) {
      error = "the file is cut short (a sample is past its end)";
      return nullptr;
    }
    for (uint32_t i = 0; i < frames; ++i) s->pcm[size_t(i) * size_t(channels) + size_t(ch)] = int16_t(le16(b.data() + i * 2));
  }
  return s;
}

std::vector<uint8_t> build_sf2(const std::vector<Sf2BuildSample>& samples, const std::vector<Sf2BuildPreset>& presets,
                               const std::string& bank_name) {
  struct Buf {
    std::vector<uint8_t> b;
    void u8(int v) { b.push_back(uint8_t(v)); }
    void u16(int v) { u8(v & 0xff), u8((v >> 8) & 0xff); }
    void u32(uint32_t v) { u16(int(v & 0xffff)), u16(int(v >> 16)); }
    void id(const char* s) { b.insert(b.end(), s, s + 4); }
    void name(const std::string& s, size_t n) {
      for (size_t i = 0; i < n; ++i) u8(i < s.size() ? s[i] : 0);
    }
    void chunk(const char* i, const Buf& body) {
      id(i);
      u32(uint32_t(body.b.size()));
      b.insert(b.end(), body.b.begin(), body.b.end());
      if (body.b.size() & 1) u8(0);
    }
    void list(const char* type, const Buf& body) {
      Buf l;
      l.id(type);
      l.b.insert(l.b.end(), body.b.begin(), body.b.end());
      chunk("LIST", l);
    }
  };
  Buf info, ifil, isng, inam;
  ifil.u16(2), ifil.u16(1);
  isng.name("EMU8000", 8);
  inam.name(bank_name, bank_name.size() + 1 + ((bank_name.size() + 1) & 1));
  info.chunk("ifil", ifil), info.chunk("isng", isng), info.chunk("INAM", inam);

  Buf smpl;
  std::vector<uint32_t> starts;
  uint32_t at = 0;
  for (const Sf2BuildSample& s : samples) {
    starts.push_back(at);
    for (int16_t v : s.pcm) smpl.u16(uint16_t(v));
    for (int i = 0; i < 46; ++i) smpl.u16(0);  // the 46 zero points the format asks for after each
    at += uint32_t(s.pcm.size()) + 46;
  }
  Buf sdta;
  sdta.chunk("smpl", smpl);

  Buf phdr, pbag, pmod, pgen, inst, ibag, imod, igen, shdr;
  int pg = 0, ig = 0, izone = 0;
  for (size_t i = 0; i < presets.size(); ++i) {
    const Sf2BuildPreset& p = presets[i];
    phdr.name(p.name, 20), phdr.u16(p.program), phdr.u16(p.bank), phdr.u16(int(i)), phdr.u32(0), phdr.u32(0), phdr.u32(0);
    pbag.u16(pg), pbag.u16(0);
    pgen.u16(kInstrument), pgen.u16(int(i)), ++pg;
    inst.name(p.name, 20), inst.u16(izone);
    for (const Sf2BuildZone& z : p.zones) {
      ibag.u16(ig), ibag.u16(0), ++izone;
      igen.u16(kKeyRange), igen.u8(z.lo_key), igen.u8(z.hi_key), ++ig;
      if (z.pan) igen.u16(kPan), igen.u16(z.pan & 0xffff), ++ig;
      if (z.attenuation) igen.u16(kAttenuation), igen.u16(z.attenuation), ++ig;
      igen.u16(kReleaseVol), igen.u16(z.release_tc & 0xffff), ++ig;
      if (z.loop) igen.u16(kSampleModes), igen.u16(1), ++ig;
      if (z.filter_fc < 13500) igen.u16(kFilterFc), igen.u16(z.filter_fc), ++ig;
      igen.u16(kSampleId), igen.u16(z.sample), ++ig;
    }
  }
  phdr.name("EOP", 20), phdr.u16(0), phdr.u16(0), phdr.u16(int(presets.size())), phdr.u32(0), phdr.u32(0), phdr.u32(0);
  pbag.u16(pg), pbag.u16(0);
  for (int i = 0; i < 10; ++i) pmod.u8(0), imod.u8(0);
  pgen.u32(0);
  inst.name("EOI", 20), inst.u16(izone);
  ibag.u16(ig), ibag.u16(0);
  igen.u32(0);
  for (size_t i = 0; i < samples.size(); ++i) {
    const Sf2BuildSample& s = samples[i];
    const uint32_t st = starts[i];
    shdr.name(s.name, 20), shdr.u32(st), shdr.u32(st + uint32_t(s.pcm.size()));
    shdr.u32(st + uint32_t(s.loop_end > s.loop_start ? s.loop_start : 0));
    shdr.u32(st + uint32_t(s.loop_end > s.loop_start ? s.loop_end : 0));
    shdr.u32(uint32_t(s.rate)), shdr.u8(s.root), shdr.u8(0);
    shdr.u16(s.link >= 0 ? s.link : 0), shdr.u16(s.link < 0 ? 1 : s.right ? 2 : 4);
  }
  shdr.name("EOS", 20);
  for (int i = 0; i < 26; ++i) shdr.u8(0);
  Buf pdta;
  pdta.chunk("phdr", phdr), pdta.chunk("pbag", pbag), pdta.chunk("pmod", pmod), pdta.chunk("pgen", pgen);
  pdta.chunk("inst", inst), pdta.chunk("ibag", ibag), pdta.chunk("imod", imod), pdta.chunk("igen", igen);
  pdta.chunk("shdr", shdr);

  Buf body, riff;
  body.id("sfbk");
  body.list("INFO", info), body.list("sdta", sdta), body.list("pdta", pdta);
  riff.chunk("RIFF", body);
  return riff.b;
}

}  // namespace twill
