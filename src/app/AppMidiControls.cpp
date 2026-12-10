// A MIDI controller's knobs, faders, buttons, pedal and pitch wheel (this fork, 2026-12-09): see
// model/MidiMap.h for what a control can do and how the map is kept, and App.h for Learn and the
// setup.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "app/App.h"
#include "app/InstrumentView.h"
#include "app/MixerView.h"

namespace twill {

namespace {

constexpr uint64_t kLearnWaitUs = 10000000;  // Learn gives up after this long with nothing moved

bool is_cc(const MidiMessage& m) { return m.type() == 0xB0; }

std::string bend_text(float semitones) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%+.1f", double(semitones));
  return buf;
}

}  // namespace

// --- The map ------------------------------------------------------------------------------------

void App::load_midi_map() {
  std::vector<uint8_t> bytes;
  midi_map_text_.clear();
  if (!p_.read_file(kMidiMapFile, bytes)) {
    midi_map_ = MidiMap::defaults();  // written once something is learned
  } else {
    int bad = 0;
    midi_map_text_.assign(bytes.begin(), bytes.end());
    midi_map_ = MidiMap::parse(midi_map_text_, &bad);
    if (bad > 0) p_.log((std::string(kMidiMapFile) + ": " + std::to_string(bad) + " lines not understood, skipped").c_str());
  }
  pickups_.assign(midi_map_.list.size(), Pickup{});
  midi_map_checked_us_ = p_.micros();
  invalidate_all();  // the views mark what a knob moves
}

void App::refresh_midi_map() {
  midi_map_checked_us_ = p_.micros();
  std::vector<uint8_t> bytes;
  if (!p_.read_file(kMidiMapFile, bytes)) return;  // none (yet), or gone: keep what we have
  if (std::string(bytes.begin(), bytes.end()) == midi_map_text_) return;
  load_midi_map();
  p_.log("midimap.txt changed on disk: read again");
}

void App::save_midi_map() {
  const std::string text = midi_map_.text();
  if (p_.write_file(kMidiMapFile, std::vector<uint8_t>(text.begin(), text.end()))) midi_map_text_ = text;
  else p_.log("midimap.txt not saved");
}

void App::set_midi_mapping(const MidiMapping& m, bool also) {
  refresh_midi_map();  // the other device's learning, if it came meanwhile, is kept
  if (also) midi_map_.add(m);
  else midi_map_.set(m);
  pickups_.assign(midi_map_.list.size(), Pickup{});
  save_midi_map();
  invalidate_all();
}

std::string App::last_midi_text() const {
  if (!have_last_in_) return "nothing yet";
  const MidiMessage& m = last_in_;
  const std::string ch = " ch " + std::to_string(m.channel() + 1) +
                         (m.port > 0 ? " (port " + std::to_string(m.port + 1) + ")" : "");
  if (m.type() == 0xB0) return "CC " + std::to_string(m.data1) + ch + ": " + std::to_string(m.data2);
  if (m.type() == 0xE0) {
    const int v = m.data1 | (m.data2 << 7);
    return "Pitch wheel" + ch + ": " + bend_text(float(v - 8192) / 8192.0f * 2);
  }
  const std::string note = MidiSource{MidiSource::Note, m.channel(), m.data1}.label();
  return m.is_note_on() ? note : note + " off";
}

bool App::has_knob(int track, ParamId id) const {
  const bool current = track >= 0 && track == track_ && track < int(project_.tracks.size());
  for (const MidiMapping& m : midi_map_.list) {
    const MidiTarget& t = m.target;
    if (t.kind == MidiTarget::Master && t.param == id) return true;
    if (t.kind == MidiTarget::Track && t.track == track && t.param == id) return true;
    if (!current) continue;
    const Track& tr = project_.tracks[size_t(track)];
    if (tr.instrument == InstrumentType::MidiOut) continue;  // its CCs go on to the synth
    if (t.kind == MidiTarget::Current && t.param == id && param_applies(tr, id)) return true;
    if (t.kind == MidiTarget::Slot) {
      const std::vector<ParamId> slots = sound_slot_params(tr);
      if (t.slot < int(slots.size()) && slots[size_t(t.slot)] == id) return true;
    }
  }
  return false;
}

// --- Learn --------------------------------------------------------------------------------------

void App::learn_selected() {
  MidiTarget t;
  std::string name;
  if (inspector_open()) {  // a panel's row: the effects' settings say which mix setting they are
    const InspectorField& f = inspector_fields_[size_t(inspector_sel_)];
    if (f.param != kParamNone) {
      t.kind = MidiTarget::Master;
      t.param = f.param;
      name = f.label;
    }
  } else if (view_ == View::Mixer) {
    t = mixer_->learn_target(name);
  } else if (view_ == View::Instrument && track_ < int(project_.tracks.size())) {
    const ParamId id = instrument_->selected_param();
    if (id != kParamNone && param_applies(project_.tracks[size_t(track_)], id)) {
      t.kind = MidiTarget::Current;
      t.param = id;
      name = param_name(project_.tracks[size_t(track_)], id);
    }
  }
  if (t.kind == MidiTarget::None) {
    message("Select a setting with a value, then " + key_name("Sel+Y") + " to learn a knob for it", 4);
    return;
  }
  if (learning_midi() && learn_ == t) {  // pressed again: forget its control
    learn_ = MidiTarget{};
    refresh_midi_map();
    const bool had = midi_map_.forget(t);
    if (had) {
      pickups_.assign(midi_map_.list.size(), Pickup{});
      save_midi_map();
      invalidate_all();
    }
    message(had ? name + ": its knob is forgotten" : name + " had no knob", 3);
    return;
  }
  learn_ = t;
  learn_name_ = name;
  learn_until_us_ = p_.micros() + kLearnWaitUs;
  const MidiMapping* had = midi_map_.for_target(t);
  message("Move a knob or fader for " + name +
              (had ? " (now " + had->source.label() + "; " + key_name("Sel+Y") + " again forgets it)" : ""),
          10);
}

bool App::learn_feed(const MidiMessage& m) {
  // Only a CC: a knob or a fader. The pedal is the pedal's (CC 64), and keys go on playing.
  if (!is_cc(m) || m.data1 == 64) return false;
  MidiMapping mp;
  mp.source = MidiSource{MidiSource::Cc, m.channel(), m.data1};
  mp.target = learn_;
  learn_ = MidiTarget{};
  set_midi_mapping(mp);
  const int i = midi_map_.index_of(m);
  if (i >= 0) pickups_[size_t(i)].last_in = m.data2;
  message(mp.source.label() + " now moves " + learn_name_, 3);
  watch_twin(m);
  return true;
}

// --- A knob sent twice --------------------------------------------------------------------------
// Some keyboards send each knob and fader on two of their ports at once, with different numbers
// (the Oxygen Pro: CC 120-123 on its own port, 22-25 on its DAW port). Just learned, a control's
// twin follows at once from another port with a value it has just sent (one may come a message or
// two behind the other): one of the two is kept and the other ignored, written so in midimap.txt.
// Kept: one that isn't a reserved number (120-127: "all notes off" and the like), else the first
// port's (the one a handheld reads for certain). The watch goes on while the control moves, and
// ends with its twin, or a tenth of a second after it stops (logged: a twin missed shows there).

bool App::ignored(const MidiMessage& m) const {
  const MidiMapping* mp = midi_map_.find(m);
  return mp && mp->target.kind == MidiTarget::Action && mp->target.action == MidiAction::Ignore;
}

void App::watch_twin(const MidiMessage& m) {
  twin_of_ = m;
  twin_us_ = twin_start_us_ = int64_t(p_.micros());
  twin_values_.assign(128, false);
  twin_values_[m.data2 & 127] = true;
  twin_watch_ = true;
}

bool App::take_twin(const MidiMessage& m) {
  if (!twin_watch_) return false;
  const MidiMessage& was = twin_of_;
  const int64_t now = int64_t(p_.micros());
  // The control just learned, still moving: watched on (for a couple of seconds at most), its
  // values kept, as its twin may come a message or two behind.
  if (m.status == was.status && m.data1 == was.data1 && m.source == was.source && m.port == was.port) {
    if (now - twin_start_us_ < 2000000) {
      twin_values_[m.data2 & 127] = true;
      twin_of_ = m;
      twin_us_ = now;
    }
    return false;
  }
  // At once: within a frame or so of its last message, and by the times they came (when the
  // platform stamps them) within a few hundredths of a second.
  const bool stamped = m.time_us != 0 && was.time_us != 0;
  if (now - twin_us_ > 100000 || (stamped && std::llabs(m.time_us - was.time_us) > 30000)) {
    twin_watch_ = false;
    p_.log(("MIDI: " + MidiSource{MidiSource::Cc, was.channel(), was.data1}.label() +
            (was.port > 0 ? " (port " + std::to_string(was.port + 1) + ")" : "") +
            " learned; no twin came from another port")
               .c_str());
    return false;
  }
  if (!is_cc(m) || m.data1 == 64 || m.data1 == 1 || m.source != was.source || m.port == was.port ||
      !twin_values_[m.data2 & 127] || (m.data1 == was.data1 && m.channel() == was.channel()))
    return false;
  twin_watch_ = false;
  const MidiMapping* learned = midi_map_.find(was);
  if (!learned) return false;
  const MidiSource first{MidiSource::Cc, was.channel(), was.data1}, twin{MidiSource::Cc, m.channel(), m.data1};
  const bool first_reserved = was.data1 >= 120, twin_reserved = m.data1 >= 120;
  const bool keep_twin = first_reserved != twin_reserved ? first_reserved : m.port < was.port;
  MidiTarget nothing;
  nothing.kind = MidiTarget::Action;
  nothing.action = MidiAction::Ignore;
  int step = -1;  // the setup's step that learned it
  for (size_t i = 0; i < setup_got_.size(); ++i)
    if (setup_got_[i] == first) step = int(i);
  if (keep_twin) {
    const MidiTarget target = learned->target;
    set_midi_mapping(MidiMapping{twin, target}, true);  // beside the first, which is then ignored:
    set_midi_mapping(MidiMapping{first, nothing});      // another bank's knob for it stays
    if (step >= 0) setup_got_[size_t(step)] = twin;
    setup_twins_.push_back({first, step});
    const int i = midi_map_.index_of(m);
    if (i >= 0 && target.is_value()) pickups_[size_t(i)].last_in = m.data2;
  } else {
    set_midi_mapping(MidiMapping{twin, nothing});
    setup_twins_.push_back({twin, step});
  }
  return true;
}

// --- The setup ----------------------------------------------------------------------------------

std::vector<App::SetupStep> App::controller_setup_steps() {
  std::vector<SetupStep> v;
  // The knobs on the current track's sound settings and the faders on tracks 1-4; in the second
  // bank, the knobs again (a second control for each) and the faders on tracks 5-8.
  auto knobs_and_faders = [&v](int bank) {
    const std::string second = bank == 2 ? ", second bank" : "", mark = bank == 2 ? " (bank 2)" : "";
    for (int i = 0; i < kSoundSlots; ++i) {
      MidiTarget t;
      t.kind = MidiTarget::Slot;
      t.slot = i;
      const std::string n = std::to_string(i + 1);
      v.push_back({"Turn knob " + n + second, "Knob " + n + mark, t, false, bank, bank == 2});
    }
    for (int i = 0; i < 4; ++i) {
      MidiTarget t;
      t.kind = MidiTarget::Track;
      t.track = (bank - 1) * 4 + i;
      t.param = kParamLevel;
      const std::string n = std::to_string(i + 1);
      v.push_back({"Move fader " + n + second, "Fader " + n + mark, t, false, bank, false});
    }
  };
  knobs_and_faders(1);
  const struct {
    MidiAction a;
    const char* prompt;
    const char* label;
  } buttons[] = {
      {MidiAction::Play, "Press Play", "Play"},
      {MidiAction::Stop, "Press Stop", "Stop"},
      {MidiAction::Record, "Press Record", "Record"},
      {MidiAction::Loop, "Press Loop", "Loop"},
      {MidiAction::Rewind, "Press << (rewind)", "<< (rewind)"},
      {MidiAction::Forward, "Press >> (forward)", ">> (forward)"},
      {MidiAction::PrevTrack, "Press Track < (not Bank)", "Track <"},
      {MidiAction::NextTrack, "Press Track > (not Bank)", "Track >"},
  };
  for (const auto& b : buttons) {
    MidiTarget t;
    t.kind = MidiTarget::Action;
    t.action = b.a;
    v.push_back({b.prompt, b.label, t, true});
  }
  // The bank buttons: they switch what the knobs and faders send, and do nothing else here.
  MidiTarget nothing;
  nothing.kind = MidiTarget::Action;
  nothing.action = MidiAction::Ignore;
  v.push_back({"Press Bank > (nothing? Bank <)", "Bank button", nothing, true, 2, false});
  knobs_and_faders(2);
  v.push_back({"Press the other Bank button", "Other bank button", nothing, true, 2, false});
  return v;
}

void App::open_controller_setup() {
  setup_steps_ = controller_setup_steps();
  setup_got_.assign(setup_steps_.size(), MidiSource{MidiSource::Cc, -1, -1});
  setup_twins_.clear();
  setup_down_ = MidiSource{MidiSource::Cc, -1, -1};
  setup_step_ = 0;
  learn_ = MidiTarget{};
  setup_panel();
  message("Move each control as asked. A on Skip if one sends nothing", 6);
}

void App::setup_panel() {
  std::vector<InspectorField> f;
  f.push_back({"Now", [this] {
                 return setup_step_ < int(setup_steps_.size()) ? setup_steps_[size_t(setup_step_)].prompt
                                                               : std::string("Done: B to close");
               },
               nullptr});
  f.push_back({"Last received", [this] { return last_midi_text(); }, nullptr});
  f.push_back({"Skip this one", [] { return std::string(); }, nullptr, [this] {
                 if (setup_step_ < int(setup_steps_.size())) setup_next();
               }});
  f.push_back({"Back one", [] { return std::string(); }, nullptr, [this] {
                 if (setup_step_ > 0) setup_step_ = std::min(setup_step_, int(setup_steps_.size())) - 1;
               }});
  f.push_back({"Learned", nullptr, nullptr, nullptr, true});
  for (size_t i = 0; i < setup_steps_.size(); ++i) {
    f.push_back({setup_steps_[i].label,
                 [this, i] {
                   if (setup_got_[i].number >= 0) return setup_got_[i].label();
                   if (int(i) == setup_step_) return std::string("waiting");
                   return std::string(int(i) < setup_step_ ? "skipped" : "-");
                 },
                 nullptr, [this, i] { setup_step_ = int(i); }});  // A: learn it again
  }
  open_inspector(kSetupTitle, std::move(f));
  inspector_live_ = true;
  select_inspector_row(2);  // Skip this one: A skips
}

int App::setup_bank_step() const {
  for (size_t i = 0; i < setup_steps_.size(); ++i)
    if (setup_steps_[i].bank == 2 && setup_steps_[i].button) return int(i);
  return -1;
}

void App::setup_next() {
  ++setup_step_;
  if (setup_step_ == int(setup_steps_.size())) {
    setup_order_banks();
    int got = 0;
    for (const MidiSource& s : setup_got_) got += s.number >= 0;
    message("Controller set up: " + std::to_string(got) + " controls learned", 6);
  } else if (setup_step_ == setup_bank_step()) {
    message("A second bank? Press the keyboard's Bank > (if nothing comes, Bank <); Skip if none", 8);
  }
  invalidate_all();
}

// The faders' two banks in order: the one with the lower numbers on tracks 1-4, whichever the
// keyboard was on when the setup began.
void App::setup_order_banks() {
  std::vector<int> first, second;  // the fader steps of each bank, in order
  for (size_t i = 0; i < setup_steps_.size(); ++i)
    if (setup_steps_[i].target.kind == MidiTarget::Track)
      (setup_steps_[i].bank == 1 ? first : second).push_back(int(i));
  int compare = -1;  // the first fader learned in both
  for (size_t k = 0; k < first.size() && k < second.size() && compare < 0; ++k)
    if (setup_got_[size_t(first[k])].number >= 0 && setup_got_[size_t(second[k])].number >= 0) compare = int(k);
  if (compare < 0 || setup_got_[size_t(second[size_t(compare)])].number > setup_got_[size_t(first[size_t(compare)])].number)
    return;
  for (size_t k = 0; k < first.size() && k < second.size(); ++k) {
    MidiSource& a = setup_got_[size_t(first[k])];
    MidiSource& b = setup_got_[size_t(second[k])];
    if (a.number < 0 || b.number < 0) continue;
    set_midi_mapping(MidiMapping{a, setup_steps_[size_t(second[k])].target});
    set_midi_mapping(MidiMapping{b, setup_steps_[size_t(first[k])].target});
    std::swap(a, b);
  }
}

bool App::setup_feed(const MidiMessage& m) {
  const bool cc = is_cc(m), on = m.is_note_on();
  if (!cc && !on) return false;                              // a key let go, the pitch wheel: as ever
  if (cc && (m.data1 == 64 || m.data1 == 1)) return false;   // the pedal and the mod wheel go on working
  if (setup_step_ >= int(setup_steps_.size())) return true;  // done: nothing acts till it's closed
  const SetupStep& st = setup_steps_[size_t(setup_step_)];
  const MidiSource src{cc ? MidiSource::Cc : MidiSource::Note, m.channel(), m.data1};
  // The button just learned, let go: a 0, or 127 again soon after (the Oxygen Pro's bank buttons),
  // as when playing (midi_control()). Not taken for the next step's button.
  if (cc && setup_down_ == src) {
    const bool let_go = m.data2 < 64 || int64_t(p_.micros()) - setup_down_us_ < 1500000;
    setup_down_ = MidiSource{MidiSource::Cc, -1, -1};
    if (let_go) return true;
  }
  if (!st.button && !cc) return true;                        // a key isn't a knob (and plays nothing now)
  if (st.button && cc && m.data2 < 64) return true;          // a button let go
  if (st.button && !cc && m.channel() == keys_channel_) {    // a key, not a pad or a button
    message("That's a key (channel " + std::to_string(keys_channel_ + 1) + "): press the button, or Skip", 3);
    return true;
  }
  // A knob or fader of the first bank while the second's is asked for: the keyboard is still on
  // its first bank. Back to the bank button.
  auto still_first_bank = [&](int learned_at) {
    if (st.bank != 2 || st.button || learned_at < 0 || setup_steps_[size_t(learned_at)].bank != 1 ||
        setup_steps_[size_t(learned_at)].button)
      return;
    setup_step_ = setup_bank_step();
    message("Still the first bank: press the other Bank button, then move it again", 6);
    invalidate_all();
  };
  // A twin ignored in this setup, still turning. (One ignored before can be learned again: on a
  // handheld that doesn't hear the other port, it's the only one there.)
  for (const auto& tw : setup_twins_)
    if (tw.first.matches(m)) {
      still_first_bank(tw.second);
      return true;
    }
  // Is step i one of the Bank buttons' steps? Track < or >?
  auto bank_button = [&](size_t i) {
    return setup_steps_[i].button && setup_steps_[i].target.kind == MidiTarget::Action &&
           setup_steps_[i].target.action == MidiAction::Ignore;
  };
  auto track_button = [&](size_t i) {
    return setup_steps_[i].button && setup_steps_[i].target.kind == MidiTarget::Action &&
           (setup_steps_[i].target.action == MidiAction::PrevTrack ||
            setup_steps_[i].target.action == MidiAction::NextTrack);
  };
  for (size_t i = 0; i < setup_got_.size(); ++i)  // one learned already: still turning, or let go
    if (int(i) != setup_step_ && setup_got_[i] == src) {
      // A keyboard with no Track buttons: its Bank button pressed at Track < or >. It's a bank
      // button after all, no longer a track one.
      if (bank_button(size_t(setup_step_)) && track_button(i)) {
        setup_got_[i] = MidiSource{MidiSource::Cc, -1, -1};
        break;
      }
      if (bank_button(size_t(setup_step_)) && bank_button(i))
        message("That Bank button is learned: press the other one, or Skip", 4);
      still_first_bank(int(i));
      return true;
    }
  setup_got_[size_t(setup_step_)] = src;
  set_midi_mapping(MidiMapping{src, st.target}, st.also);
  const int i = midi_map_.index_of(m);
  if (i >= 0 && !st.button) pickups_[size_t(i)].last_in = m.data2;
  if (!st.button) watch_twin(m);  // buttons: none seen sent twice, and the next button mustn't be taken for one
  if (st.button && cc) {
    setup_down_ = src;
    setup_down_us_ = int64_t(p_.micros());
  }
  setup_next();
  return true;
}

// --- Playing ------------------------------------------------------------------------------------

bool App::midi_control(const MidiMessage& m) {
  const int i = midi_map_.index_of(m);
  if (i < 0) return false;
  if (pickups_.size() != midi_map_.list.size()) pickups_.assign(midi_map_.list.size(), Pickup{});
  const MidiMapping& mp = midi_map_.list[size_t(i)];
  if (mp.target.kind == MidiTarget::Action) {
    if (mp.target.action == MidiAction::Ignore) return true;  // a knob's twin: dropped
    // A button: on its press (a CC at 64 or more, a note on); its release does nothing.
    if (mp.source.kind == MidiSource::Note) {
      if (m.is_note_on()) midi_action(mp.target.action);
      return true;
    }
    Pickup& b = pickups_[size_t(i)];
    if (m.data2 < 64) {
      b.down = false;
      return true;
    }
    // Some buttons send 127 when let go too (the Oxygen Pro's bank buttons): a second 127 soon
    // after, with no 0 between, is the button let go, not pressed again.
    const int64_t now = int64_t(p_.micros());
    if (b.down && now - b.down_us < 1500000) {
      b.down = false;
      return true;
    }
    b.down = true;
    b.down_us = now;
    midi_action(mp.target.action);
    return true;
  }
  if (!is_cc(m)) return true;  // a note learned for a setting (by hand in the file): taken, not played
  midi_value(size_t(i), m);
  return true;
}

void App::midi_value(size_t index, const MidiMessage& m) {
  const MidiTarget& t = midi_map_.list[index].target;
  int tr = -1;
  ParamId id = t.param;
  if (t.kind == MidiTarget::Current || t.kind == MidiTarget::Slot) {
    if (track_ >= int(project_.tracks.size())) return;
    tr = track_;
    const Track& cur = project_.tracks[size_t(tr)];
    if (cur.instrument == InstrumentType::MidiOut) {
      // A MIDI Out track's synth has its own knobs: the CC goes on to it, on the track's channel.
      if (MidiPort* port = p_.midi())
        port->send_except(MidiMessage{uint8_t(0xB0 | (cur.midi_channel & 15)), m.data1, m.data2}, m.source);
      return;
    }
    if (t.kind == MidiTarget::Slot) {
      const std::vector<ParamId> slots = sound_slot_params(cur);
      if (t.slot >= int(slots.size())) {
        message(std::string(sound_name(cur)) + ": no setting for knob " + std::to_string(t.slot + 1), 2);
        return;
      }
      id = slots[size_t(t.slot)];
    }
  } else if (t.kind == MidiTarget::Track) {
    tr = t.track;
    if (tr >= int(project_.tracks.size())) {
      message("This song has no track " + std::to_string(tr + 1), 2);
      return;
    }
  }
  const ParamInfo* info = param_info(id);
  if (!info) return;
  if (tr >= 0 && !param_applies(project_.tracks[size_t(tr)], id)) {
    message(std::string(info->name) + " isn't a setting of " + project_.tracks[size_t(tr)].name + "'s sound", 2);
    return;
  }
  const float span = info->max - info->min;
  auto norm = [&](float v) { return span > 0 ? (v - info->min) / span : 0.0f; };
  auto value = [&] { return tr >= 0 ? project_.track_param(tr, id) : project_.mix.get(id); };
  auto shown = [&](float v) {
    return tr >= 0 ? format_track_param(project_.tracks[size_t(tr)], id, v) : format_param(id, v);
  };
  std::string name = tr >= 0 ? param_name(project_.tracks[size_t(tr)], id) : std::string(info->name);
  if (t.kind == MidiTarget::Track) name = project_.tracks[size_t(tr)].name + " " + name;
  const float tolerance = std::max(1.5f / 127.0f, info->integer && span > 0 ? 0.5f / span : 0.0f);
  Pickup& pk = pickups_[index];
  // The pickup's place: the track and the setting (a sound slot's setting changes with the sound).
  if (!pk.take(m.data2, norm(value()), tr * 1000 + int(id), tolerance)) {
    message(name + " is at " + shown(value()) + ": move the control there to take it over", 2);
    return;
  }
  float v = info->min + float(m.data2) / 127.0f * span;
  if (info->integer) v = std::round(v);
  const bool filter_off = id == kParamCutoff && tr >= 0 && project_.tracks[size_t(tr)].tone.filter == FilterType::Off;
  if (filter_off) {  // the cutoff of a filter that's off does nothing: it comes on, a low-pass
    history_.begin_group();
    history_.set_track_param(tr, kParamFilterType, float(int(FilterType::LowPass)));
    history_.set_track_param(tr, id, v);
    history_.end_group();
  } else if (tr >= 0) {
    history_.set_track_param(tr, id, v);
  } else {
    history_.set_project_param(id, v);
  }
  pk.written = norm(value());
  message(name + ": " + shown(value()) + (filter_off ? " (filter on, low-pass)" : ""), 1);
}

void App::midi_action(MidiAction a) {
  switch (a) {
    case MidiAction::Play:
      if (!engine_->playing()) start_or_stop();
      break;
    case MidiAction::Stop:
      if (engine_->playing()) {
        engine_->stop();
        invalidate(top_bar_);
      }
      break;
    case MidiAction::Record:
      toggle_recording();
      break;
    case MidiAction::Loop:
      loop_off_ = !loop_off_;
      project_.loop = !loop_off_;
      ++transport_changes_;
      message(loop_off_ ? "Loop off: the song plays on past its end" : "Loop on", 2);
      invalidate(top_bar_);
      break;
    case MidiAction::Rewind:
    case MidiAction::Forward: {
      if (!engine_->playing()) {
        message("Rewind and forward move the song while it plays", 2);
        break;
      }
      const Tick bar = std::max<Tick>(1, project_.bar_ticks());
      const Tick pos = engine_->position();
      const Tick in_bar = pos / bar;
      Tick to;
      if (a == MidiAction::Forward) to = (in_bar + 1) * bar;
      else to = (pos - in_bar * bar < bar / 4 ? in_bar - 1 : in_bar) * bar;  // early in a bar: the one before
      Tick lo = 0, hi = std::max(bar, project_.round_up_to_bar(project_.song_end()));
      if (project_.loop && project_.loop_end > project_.loop_start) lo = project_.loop_start, hi = project_.loop_end;
      to = std::max(lo, std::min(hi - 1, to));
      engine_->locate(to);
      invalidate(top_bar_);
      break;
    }
    case MidiAction::PrevTrack:
    case MidiAction::NextTrack: {
      const int before = track_;
      set_track(track_ + (a == MidiAction::NextTrack ? 1 : -1));
      if (track_ != before && track_ < int(project_.tracks.size()))
        message("Track " + std::to_string(track_ + 1) + ": " + project_.tracks[size_t(track_)].name, 1);
      break;
    }
    case MidiAction::None:
    case MidiAction::Ignore:
      break;
  }
}

void App::midi_live(const MidiMessage& m, bool to_midi_out) {
  MidiPort* port = p_.midi();
  const Track* cur = track_ < int(project_.tracks.size()) ? &project_.tracks[size_t(track_)] : nullptr;
  if (to_midi_out && cur && port)  // the synth on a MIDI Out track bends and sustains itself
    port->send_except(MidiMessage{uint8_t(m.type() | (cur->midi_channel & 15)), m.data1, m.data2}, m.source);
  if (m.type() == 0xE0) {
    if (to_midi_out) return;
    const int v = m.data1 | (m.data2 << 7);
    bend_ = float(v - 8192) / 8192.0f * 2;  // two semitones either way
    if (bend_track_ >= 0 && bend_track_ != track_) engine_->set_live_bend(bend_track_, 0);
    bend_track_ = track_;
    engine_->set_live_bend(track_, bend_);
    return;
  }
  // The sustain pedal (CC 64): keys let go of while it's down sound on until it comes up. "PEDAL"
  // shows in the top bar meanwhile, so one that's stuck down is plain to see.
  const bool down = m.data2 >= 64;
  if (down != sustain_) invalidate(top_bar_);
  if (down) {
    sustain_ = true;
  } else if (sustain_) {
    sustain_ = false;
    pedal_up();
  }
}

void App::pedal_up() {
  // A few a frame: the engine takes 64 commands per callback, and a pedalled run can hold more.
  int sent = 0;
  for (int p = 0; p < 128 && sent < 24; ++p)
    if (pedal_held_[size_t(p)] >= 0) {
      engine_->live_note(pedal_held_[size_t(p)], uint8_t(p), 0);
      pedal_held_[size_t(p)] = -1;
      ++sent;
    }
  pedal_release_ = std::any_of(pedal_held_.begin(), pedal_held_.end(), [](int8_t t) { return t >= 0; });
}

void App::reset_live_midi() {
  if (sustain_) invalidate(top_bar_);
  sustain_ = false;
  pedal_up();
  if (bend_track_ >= 0) engine_->set_live_bend(bend_track_, 0);
  bend_ = 0;
  bend_track_ = -1;
}

}  // namespace twill
