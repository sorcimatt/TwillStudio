#include "model/MidiMap.h"

#include <cmath>
#include <cstdlib>
#include <sstream>

namespace twill {

namespace {

struct ActionName {
  MidiAction action;
  const char* file;
  const char* label;
};
const ActionName kActions[] = {
    {MidiAction::Play, "play", "Play"},
    {MidiAction::Stop, "stop", "Stop"},
    {MidiAction::Record, "record", "Record"},
    {MidiAction::Loop, "loop", "Loop"},
    {MidiAction::Rewind, "rewind", "Rewind"},
    {MidiAction::Forward, "forward", "Forward"},
    {MidiAction::PrevTrack, "previous track", "Previous track"},
    {MidiAction::NextTrack, "next track", "Next track"},
    {MidiAction::Ignore, "ignore", "Nothing"},
};

const char* const kNoteNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
  return s.substr(a, b - a);
}

bool read_int(const std::string& s, int lo, int hi, int& out) {
  if (s.empty()) return false;
  char* end = nullptr;
  const long v = std::strtol(s.c_str(), &end, 10);
  if (*end != 0 || v < lo || v > hi) return false;
  out = int(v);
  return true;
}

bool read_source(const std::string& text, MidiSource& out) {
  std::istringstream in(text);
  std::string kind, number, ch, channel, extra;
  in >> kind >> number;
  if (kind == "cc") out.kind = MidiSource::Cc;
  else if (kind == "note") out.kind = MidiSource::Note;
  else return false;
  if (!read_int(number, 0, 127, out.number)) return false;
  out.channel = -1;
  if (in >> ch) {
    if (ch != "ch" || !(in >> channel) || !read_int(channel, 1, 16, out.channel)) return false;
    out.channel -= 1;
  }
  return !(in >> extra);
}

bool read_param(const std::string& s, ParamId& out) {
  int v = 0;
  if (!read_int(s, 1, 65535, v) || !param_info(ParamId(v))) return false;
  out = ParamId(v);
  return true;
}

bool read_target(const std::string& text, MidiTarget& out) {
  for (const ActionName& a : kActions)
    if (text == a.file) {
      out.kind = MidiTarget::Action;
      out.action = a.action;
      return true;
    }
  std::istringstream in(text);
  std::string kind, a, b, extra;
  in >> kind >> a >> b >> extra;
  if (!extra.empty()) return false;
  if (kind == "current" && b.empty()) {
    out.kind = MidiTarget::Current;
    return read_param(a, out.param);
  }
  if (kind == "master" && b.empty()) {
    out.kind = MidiTarget::Master;
    return read_param(a, out.param) && out.param >= 300;
  }
  if (kind == "sound" && b.empty()) {
    out.kind = MidiTarget::Slot;
    if (!read_int(a, 1, kSoundSlots, out.slot)) return false;
    out.slot -= 1;
    return true;
  }
  if (kind == "track") {
    out.kind = MidiTarget::Track;
    if (!read_int(a, 1, 64, out.track)) return false;
    out.track -= 1;
    return read_param(b, out.param);
  }
  return false;
}

std::string target_text(const MidiTarget& t) {
  switch (t.kind) {
    case MidiTarget::Current: return "current " + std::to_string(int(t.param));
    case MidiTarget::Slot: return "sound " + std::to_string(t.slot + 1);
    case MidiTarget::Track: return "track " + std::to_string(t.track + 1) + " " + std::to_string(int(t.param));
    case MidiTarget::Master: return "master " + std::to_string(int(t.param));
    case MidiTarget::Action: return midi_action_name(t.action);
    case MidiTarget::None: break;
  }
  return "";
}

// A word or two on what a line does, after it as a comment, for someone reading the file.
std::string target_comment(const MidiTarget& t) {
  const ParamInfo* info = param_info(t.param);
  const std::string name = info ? info->name : "";
  switch (t.kind) {
    case MidiTarget::Current: return "the current track's " + name;
    case MidiTarget::Slot: return "the current track's sound setting " + std::to_string(t.slot + 1);
    case MidiTarget::Track: return "track " + std::to_string(t.track + 1) + "'s " + name;
    case MidiTarget::Master: return name;
    case MidiTarget::Action:
      return t.action == MidiAction::Ignore ? "does nothing: a knob's twin from another port, or a bank button" : "";
    default: return "";
  }
}

}  // namespace

const char* midi_action_name(MidiAction a) {
  for (const ActionName& n : kActions)
    if (n.action == a) return n.file;
  return "none";
}

std::string midi_action_label(MidiAction a) {
  for (const ActionName& n : kActions)
    if (n.action == a) return n.label;
  return "Nothing";
}

bool MidiSource::matches(const MidiMessage& m) const {
  if (channel >= 0 && m.channel() != channel) return false;
  if (kind == Cc) return m.type() == 0xB0 && m.data1 == number;
  return (m.type() == 0x90 || m.type() == 0x80) && m.data1 == number;
}

std::string MidiSource::label() const {
  std::string s = kind == Cc ? "CC " + std::to_string(number)
                             : "Note " + std::string(kNoteNames[number % 12]) + std::to_string(number / 12 - 1);
  if (channel >= 0) s += " ch " + std::to_string(channel + 1);
  return s;
}

std::vector<ParamId> sound_slot_params(const Track& t) {
  if (t.instrument == InstrumentType::Macro) return {kParamHarmonics, kParamTimbre, kParamMorph, kParamCutoff};
  if (t.instrument != InstrumentType::Sampler) return {};
  switch (t.sampler.mode) {
    case SamplerMode::Kit: return {kParamCutoff, kParamResonance, kParamDrive, kParamRelease};
    case SamplerMode::Multi: return {kParamAttack, kParamCutoff, kParamResonance, kParamRelease};
    default: return {kParamSampleStart, kParamCutoff, kParamResonance, kParamRelease};
  }
}

bool param_applies(const Track& t, ParamId id) {
  if (!param_info(id)) return false;
  if (id >= 300 || (id >= 100 && id < 200)) return true;  // the mix, the track's mixer
  if (id == kParamMidiCcA || id == kParamMidiCcB) return false;  // no value kept: lanes only
  const bool synth = t.instrument == InstrumentType::Macro, sampler = t.instrument == InstrumentType::Sampler;
  if (id >= 40 && id < 60) return synth || sampler;
  if (id >= 20 && id < 40) return sampler;
  return synth && id != kParamPitch;
}

MidiMap MidiMap::parse(const std::string& text, int* bad) {
  MidiMap map;
  int wrong = 0;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    const size_t hash = line.find('#');
    if (hash != std::string::npos) line.resize(hash);
    line = trim(line);
    if (line.empty()) continue;
    const size_t eq = line.find('=');
    MidiMapping m;
    if (eq == std::string::npos || !read_source(trim(line.substr(0, eq)), m.source) ||
        !read_target(trim(line.substr(eq + 1)), m.target)) {
      ++wrong;
      continue;
    }
    map.add(m);
  }
  if (bad) *bad = wrong;
  return map;
}

std::string MidiMap::text() const {
  std::string s =
      "# Twill Studio: what a MIDI controller's knobs, faders and buttons do.\n"
      "# Learned in the app: Select + Y on a setting in the sound or mixer view, or\n"
      "# Main menu > Set up a controller. One control a line: what sends it = what it does.\n"
      "#   cc <number> [ch <1-16>] or note <number> [ch <1-16>]   (no ch: any channel)\n"
      "#   current <setting> | sound <1-4> | track <n> <setting> | master <setting> |\n"
      "#   play | stop | record | loop | rewind | forward | previous track | next track | ignore\n";
  for (const MidiMapping& m : list) {
    std::string line = (m.source.kind == MidiSource::Cc ? "cc " : "note ") + std::to_string(m.source.number);
    if (m.source.channel >= 0) line += " ch " + std::to_string(m.source.channel + 1);
    line += " = " + target_text(m.target);
    const std::string comment = target_comment(m.target);
    if (!comment.empty()) line += "  # " + comment;
    s += line + "\n";
  }
  return s;
}

int MidiMap::index_of(const MidiMessage& m) const {
  for (size_t i = 0; i < list.size(); ++i)
    if (list[i].source.matches(m)) return int(i);
  return -1;
}

const MidiMapping* MidiMap::find(const MidiMessage& m) const {
  const int i = index_of(m);
  return i < 0 ? nullptr : &list[size_t(i)];
}

void MidiMap::set(const MidiMapping& m) {
  const bool ignored = m.target.kind == MidiTarget::Action && m.target.action == MidiAction::Ignore;
  if (!ignored) forget(m.target);
  add(m);
}

void MidiMap::add(const MidiMapping& m) {
  for (size_t i = 0; i < list.size();) {
    const MidiSource& s = list[i].source;
    // The same control: the same kind and number, on a channel either would hear.
    const bool same_control = s.kind == m.source.kind && s.number == m.source.number &&
                              (s.channel < 0 || m.source.channel < 0 || s.channel == m.source.channel);
    if (same_control) list.erase(list.begin() + long(i));
    else ++i;
  }
  list.push_back(m);
}

bool MidiMap::forget(const MidiTarget& t) {
  bool had = false;
  for (size_t i = 0; i < list.size();) {
    if (list[i].target == t) {
      list.erase(list.begin() + long(i));
      had = true;
    } else {
      ++i;
    }
  }
  return had;
}

const MidiMapping* MidiMap::for_target(const MidiTarget& t) const {
  for (const MidiMapping& m : list)
    if (m.target == t) return &m;
  return nullptr;
}

bool MidiMap::operator==(const MidiMap& o) const {
  if (list.size() != o.list.size()) return false;
  for (size_t i = 0; i < list.size(); ++i)
    if (!(list[i].source == o.list[i].source) || !(list[i].target == o.list[i].target)) return false;
  return true;
}

MidiMap MidiMap::defaults() {
  MidiMap map;
  MidiMapping wheel;
  wheel.source = MidiSource{MidiSource::Cc, -1, 1};
  wheel.target.kind = MidiTarget::Current;
  wheel.target.param = kParamCutoff;
  map.list.push_back(wheel);
  return map;
}

bool Pickup::take(int value, float current, int on_track, float tolerance) {
  const float in = float(value) / 127.0f;
  // Changed some other way since (by hand, an undo), or another track: reach it again first.
  if (on_track != track || (held && std::fabs(current - written) > 1e-4f)) held = false;
  track = on_track;
  if (!held) {
    const bool near = std::fabs(in - current) <= tolerance;
    const bool crossed = last_in >= 0 && (float(last_in) / 127.0f - current) * (in - current) <= 0;
    held = near || crossed;
  }
  last_in = value;
  return held;
}

}  // namespace twill
